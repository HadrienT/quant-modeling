// Issue #747: the analytic preintegration along the spot's own Brownian motion
// (engines/mc/preintegration.hpp) against the library's writings of the same
// products, on the CPU. Results and reading: WP 26, "§ #747".
//
//   check <paths> <seeds> <first seed>   preintegrated - hard on the same
//                           paths, z-scores
//   delta <paths>           per-path AAD delta: mean, error, variance,
//                           kurtosis, the largest path's share of sum d^2
//   price <paths>           Sobol RQMC (32 replicates): price, error, time,
//                           and time x variance
//   time  <paths> <repeats> microseconds a path, price and adjoint, one thread
//   crn   <paths>           the variance parameters' risks by common random
//                           numbers (#311) on each writing's price
//
// Writings: `hard`, thresholds only; `today`, knockOutAbove / Below and
// lastStepDigital (conditioned over the last step); `fuzzy`, the hard script
// smoothed over a width of 3 (what the website's greeks run uses for a digital
// under Heston); `pre`, the preintegration.

#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/engines/mc/variance_risks_crn.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace qm = quantModeling;
using qm::Real;
using qm::aad::Number;

namespace
{
    std::string daily(const std::string &knock_outs, const std::string &payment)
    {
        return "schedule(2026-01-02, 2026-12-31, 1D, US, F)\n" + knock_outs + "2027-01-01\n" + knock_outs +
               "    pays " + payment + "\n";
    }
    struct Product
    {
        const char *name;
        std::string script;
    };
    const std::vector<Product> kProducts = {
        {"digital", "2027-01-01\n    pays 100 * lastStepDigital(100)\n"},
        {"up-and-out", daily("    knockOutAbove(130)\n", "max(spot() - 100, 0)")},
        {"double-ko", daily("    knockOutBelow(80)\n    knockOutAbove(130)\n", "max(spot() - 100, 0)")},
        {"no-touch", daily("    knockOutBelow(80)\n    knockOutAbove(130)\n", "100")},
    };
    const std::string kHardDigital = "2027-01-01\n    if spot() > 100 then pays 100 endIf\n";

    enum Writing
    {
        Hard,
        Today,
        Fuzzy,
        Pre
    };
    const char *const kWriting[] = {"hard", "today", "fuzzy", "pre"};

    template <class T>
    qm::ScriptedProduct<T> product(const Product &p, Writing w)
    {
        const qm::ValuationContext ctx{qm::Date::from_iso("2026-01-01")};
        qm::ScriptSettings s;
        s.preintegration = w == Pre;
        s.knock_outs_as_thresholds = w == Hard || w == Fuzzy;
        s.fuzzy = w == Fuzzy;
        s.default_eps = 3.0;
        const bool digital = std::string(p.name) == "digital";
        return qm::ScriptedProduct<T>(digital && w != Today ? kHardDigital : p.script, ctx, s);
    }

    struct Law
    {
        const char *name;
        bool heston, qe;
        double v0, kappa, theta, xi, rho;
    };
    const std::vector<Law> kLaws = {
        {"black-scholes", false, false, 0, 0, 0, 0, 0},
        {"heston-study-euler", true, false, 0.04, 1.5, 0.04, 0.8, -0.7},        // Feller 0.19
        {"heston-spy-euler", true, false, 0.0485, 3.314, 0.0374, 1.377, -0.70}, // SPY 2026-11-18, 0.13
        {"heston-spy-qe", true, true, 0.0485, 3.314, 0.0374, 1.377, -0.70},
    };
    template <class T>
    std::unique_ptr<qm::ISimulationModel<T>> model(const Law &l)
    {
        if (!l.heston)
            return std::make_unique<qm::BlackScholesSimModel<T>>(T(100.0), T(0.05), T(0.02), T(0.2));
        auto m = std::make_unique<qm::BatesSimModel<T>>(T(100.0), T(0.05), T(0.02), T(l.v0), T(l.kappa), T(l.theta),
                                                        T(l.xi), T(l.rho), T(0.0), T(0.0), T(0.0), 1.0 / 252.0);
        m->set_variance_scheme(l.qe ? qm::mc::VarianceScheme::QE : qm::mc::VarianceScheme::Euler);
        return m;
    }

    struct Moments
    {
        double n = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0, largest = 0;
        void add(double x)
        {
            n += 1, s1 += x, s2 += x * x, s3 += x * x * x, s4 += x * x * x * x;
            largest = std::max(largest, x * x);
        }
        double mean() const { return s1 / n; }
        double variance() const { return (s2 / n - mean() * mean()) * n / (n - 1); }
        double error() const { return std::sqrt(variance() / n); }
        double kurtosis() const
        {
            const double m = mean(), v = s2 / n - m * m;
            return v > 0.0 ? (s4 / n - 4 * m * s3 / n + 6 * m * m * s2 / n - 3 * m * m * m * m) / (v * v) : 0.0;
        }
    };

    /// Path p's draws (Heston's jump draws stay 0: unused).
    void draw(std::vector<double> &z, bool heston, std::uint64_t seed, std::uint64_t p)
    {
        for (std::size_t j = 0; j < z.size(); ++j)
            if (!heston || j % 4 < 2)
                z[j] = qm::inverse_normal_cdf(qm::philox_uniform(seed, p, static_cast<std::uint32_t>(j)));
    }

    qm::PricingSettings settings(int paths, bool sobol)
    {
        qm::PricingSettings s;
        s.mc_paths = paths;
        s.mc_seed = 747;
        s.mc_rng = qm::RngKind::Philox;
        s.mc_sampler = sobol ? qm::SamplerKind::Sobol : qm::SamplerKind::PseudoRandom;
        s.mc_rqmc_batches = 32;
        s.mc_antithetic = false;
        s.mc_device = qm::ComputeDevice::Cpu;
        return s;
    }

    void check(long long paths, int seeds, std::uint64_t first)
    {
        std::printf("%-20s %-11s %12s %10s   z by seed, then together\n", "model", "product", "pre - hard", "error");
        for (const Law &l : kLaws)
            for (const Product &pr : kProducts)
            {
                const auto p = product<Real>(pr, Pre), h = product<Real>(pr, Hard);
                auto m = model<Real>(l), g = model<Real>(l);
                if (!qm::preintegrates(p, *m))
                    std::abort();
                g->init(h.timeline(), h.defline());
                qm::Preintegrator<Real> pre(p, *m, nullptr);
                qm::Scenario<Real> path;
                qm::allocate_scenario(path, h.defline(), 1);
                std::vector<double> z(m->sim_dim(), 0.0);
                std::vector<Real> out;
                Moments all;
                std::string zs;
                for (int s = 0; s < seeds; ++s)
                {
                    Moments d;
                    for (long long k = 0; k < paths; ++k)
                    {
                        draw(z, l.heston, first + static_cast<std::uint64_t>(s), static_cast<std::uint64_t>(k));
                        const double a = pre(z);
                        if (l.heston && !l.qe) // the same path, as generate_path() reads its draws
                            for (std::size_t i = 0; i < z.size(); i += 4)
                            {
                                const double perp = z[i], v = z[i + 1], rb = std::sqrt(1.0 - l.rho * l.rho);
                                z[i] = l.rho * v + rb * perp, z[i + 1] = rb * v - l.rho * perp;
                            }
                        g->generate_path(z, path);
                        h.payoffs(path, out);
                        d.add(a - out[0]), all.add(a - out[0]);
                    }
                    char b[16];
                    std::snprintf(b, sizeof b, " %5.2f", d.mean() / d.error());
                    zs += b;
                }
                std::printf("%-20s %-11s %12.2e %10.2e  %s | %5.2f\n", l.name, pr.name, all.mean(), all.error(),
                            zs.c_str(), all.mean() / all.error());
            }
    }

    void delta(long long paths)
    {
        std::printf("%-20s %-11s %-6s %9s %9s %11s %10s %8s\n", "model", "product", "", "delta", "error", "variance",
                    "kurtosis", "largest");
        for (const Law &l : kLaws)
        {
            if (l.qe)
                continue; // the adjoint steps by Euler
            for (const Product &pr : kProducts)
                for (const Writing w : {Today, Fuzzy, Pre})
                {
                    const auto p = product<Number>(pr, w);
                    auto m = model<Number>(l);
                    qm::aad::Tape &tape = *Number::tape;
                    tape.rewind();
                    m->put_parameters_on_tape();
                    std::optional<qm::Preintegrator<Number>> pre;
                    qm::Scenario<Number> path;
                    if (w == Pre)
                    {
                        if (!qm::preintegrates(p, *m))
                            std::abort();
                        pre.emplace(p, *m, nullptr);
                    }
                    else
                    {
                        m->init(p.timeline(), p.defline());
                        qm::allocate_scenario(path, p.defline(), 1);
                    }
                    tape.mark();
                    std::vector<double> z(m->sim_dim(), 0.0);
                    std::vector<Number> out(1);
                    Moments d;
                    for (long long k = 0; k < paths; ++k)
                    {
                        tape.rewind_to_mark();
                        tape.reset_adjoints_before_mark();
                        draw(z, l.heston, 4242, static_cast<std::uint64_t>(k));
                        if (pre)
                            out[0] = (*pre)(z);
                        else
                        {
                            m->generate_path(z, path);
                            p.payoffs(path, out);
                        }
                        out[0].propagate_to_mark();
                        Number::propagate_mark_to_start();
                        d.add(m->parameters()[0]->adjoint());
                    }
                    tape.clear();
                    std::printf("%-20s %-11s %-6s %9.5f %9.5f %11.4g %10.4g %8.4f\n", l.name, pr.name, kWriting[w],
                                d.mean(), d.error(), d.variance(), d.kurtosis(), d.s2 > 0 ? d.largest / d.s2 : 0.0);
                }
        }
    }

    double seconds(const std::chrono::steady_clock::time_point &t0)
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    void price(int paths)
    {
        std::printf("%-20s %-11s %-6s %10s %10s %8s %12s\n", "model", "product", "", "price", "error", "s", "s x var");
        for (const Law &l : kLaws)
            for (const Product &pr : kProducts)
                for (const Writing w : {Hard, Today, Pre})
                {
                    auto m = model<Real>(l);
                    const auto p = product<Real>(pr, w);
                    const auto t0 = std::chrono::steady_clock::now();
                    const qm::SimulationMCResult r = qm::simulate<Real>(p, *m, settings(paths, true));
                    const double s = seconds(t0);
                    std::printf("%-20s %-11s %-6s %10.5f %10.2e %8.3f %12.3e\n", l.name, pr.name, kWriting[w], r.npv(),
                                r.std_error(), s, s * r.std_error() * r.std_error());
                }
    }

    void timing(int paths, int repeats)
    {
        std::printf("us a path, the fastest of %d interleaved runs\n%-20s %-11s %8s %8s %8s | %8s %8s | %s\n", repeats,
                    "model", "product", "hard", "today", "pre", "hard aad", "pre aad", "pre / hard: price, aad");
        for (const Law &l : kLaws)
            for (const Product &pr : kProducts)
            {
                double best[4] = {1e9, 1e9, 1e9, 1e9}, aad[4] = {1e9, 1e9, 1e9, 1e9};
                for (int k = 0; k < repeats; ++k)
                    for (const Writing w : {Hard, Today, Pre})
                    {
                        {
                            auto m = model<Real>(l);
                            const auto p = product<Real>(pr, w);
                            const auto t0 = std::chrono::steady_clock::now();
                            (void)qm::simulate<Real>(p, *m, settings(paths, true));
                            best[w] = std::min(best[w], seconds(t0) / paths * 1e6);
                        }
                        if (l.qe || w == Today)
                            continue;
                        auto m = model<Number>(l);
                        const auto p = product<Number>(pr, w);
                        const auto t0 = std::chrono::steady_clock::now();
                        (void)qm::simulate_aad(p, *m, static_cast<std::size_t>(paths), 747, qm::first_aad_payoff,
                                               qm::RngKind::Philox, qm::SamplerKind::Sobol);
                        aad[w] = std::min(aad[w], seconds(t0) / paths * 1e6);
                    }
                std::printf("%-20s %-11s %8.2f %8.2f %8.2f |", l.name, pr.name, best[Hard], best[Today], best[Pre]);
                if (l.qe) // the adjoint steps by Euler
                    std::printf(" %8s %8s | %5.2f\n", "", "", best[Pre] / best[Hard]);
                else
                    std::printf(" %8.2f %8.2f | %5.2f %5.2f\n", aad[Hard], aad[Pre], best[Pre] / best[Hard],
                                aad[Pre] / aad[Hard]);
            }
    }

    void crn(int paths)
    {
        for (const Law &l : kLaws)
        {
            if (!l.heston || l.qe)
                continue;
            qm::scripting::ScriptModelSpec spec;
            spec.model = "heston";
            spec.spot = 100.0, spec.rate = 0.05, spec.dividend = 0.02;
            spec.heston = {l.v0, l.kappa, l.theta, l.xi, l.rho};
            spec.max_dt = 1.0 / 252.0;
            for (const Product &pr : kProducts)
                for (const Writing w : {Today, Pre})
                {
                    std::string why;
                    const auto r = qm::variance_parameter_risks_crn(product<Real>(pr, w), spec, settings(paths, true),
                                                                    nullptr, why);
                    std::printf("%-20s %-11s %-6s", l.name, pr.name, kWriting[w]);
                    if (!r)
                        std::printf(" %s", why.c_str());
                    else
                        for (std::size_t i = 0; i < r->labels.size(); ++i)
                            std::printf("  %s %.4g +- %.2g", r->labels[i].c_str(), r->values[i], r->std_errors[i]);
                    std::printf("\n");
                }
        }
    }
} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "";
    const int n = argc > 2 ? std::atoi(argv[2]) : 0, k = argc > 3 ? std::atoi(argv[3]) : 0;
    if (mode == "check")
        check(n > 0 ? n : 20000, k > 0 ? k : 4, argc > 4 ? std::strtoull(argv[4], nullptr, 10) : 9000);
    else if (mode == "delta")
        delta(n > 0 ? n : 50000);
    else if (mode == "price")
        price(n > 0 ? n : 1 << 15);
    else if (mode == "time")
        timing(n > 0 ? n : 1 << 13, k > 0 ? k : 5);
    else if (mode == "crn")
        crn(n > 0 ? n : 1 << 13);
    else
    {
        std::fprintf(stderr, "mode: check, delta, price, time or crn\n");
        return 2;
    }
    return 0;
}
