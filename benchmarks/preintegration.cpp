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
//   site  <dir> <paths> <seeds> <threads>   the library's own scripts (<dir>:
//                           api/app/product_library) as the Pricing page runs
//                           their Heston greeks -- started today, 64 steps a
//                           year, Sobol, smoothed at their `# eps:` -- against
//                           the preintegration on the same seeds 1..<seeds>
//   site-time <dir> <paths> <repeats>       the same runs' times, one thread
//   gpu <dir> <paths> <seeds>       the site's comparison on the GPU: the
//                           kernels generated from the IR, each route as the
//                           page runs it, then the preintegrated one
//   gpu-time <dir> <paths> <repeats>        those runs' times, one card, and
//                           the preintegrated risks by the tangent's kernel
//   tangent <paths>         gamma by adjoint over tangent against the bump of
//                           the adjoint, on scripts with one level date
//
// Writings: `hard`, thresholds only; `today`, knockOutAbove / Below and
// lastStepDigital (conditioned over the last step); `fuzzy`, the hard script
// smoothed over a width of 3 (what the website's greeks run uses for a digital
// under Heston); `pre`, the preintegration.

#include "smoothed_last_step.hpp"

#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad2.hpp"
#include "quantModeling/engines/mc/sobol_bridge_host.hpp"
#include "quantModeling/engines/mc/variance_risks_crn.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/script.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/scripting/ir_preintegration.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace qm = quantModeling;
using qm::Real;
using qm::aad::Number;
using qm::bench::smoothed_last_step;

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

    // ── the site's own scripts ──────────────────────────────────────────────

    /// Every library script starts on this date: with it as the valuation
    /// date, their first fixing is today's spot, as on the Pricing page.
    const char *const kLibraryStart = "2027-01-04";
    constexpr double kSiteSpot = 100.0, kSiteMaxDt = 1.0 / 64.0; // HESTON_STEPS_PER_YEAR

    struct SiteScript
    {
        std::string name, script;
        double eps = 0.0; ///< its `# eps:`, a fraction of the initial level
    };
    /// The products on one underlying with a measured width, the signed
    /// knock-out part of those the page prices as parts under Heston.
    std::vector<SiteScript> site_scripts(const std::string &dir)
    {
        std::vector<SiteScript> out;
        for (const auto &file : std::filesystem::directory_iterator(dir))
        {
            if (file.path().extension() != ".qms")
                continue;
            std::ifstream in(file.path());
            std::stringstream text;
            text << in.rdbuf();
            const std::string all = text.str();
            const std::size_t eps = all.find("# eps: ");
            if (eps == std::string::npos || all.find("# underlyings: 1\n") == std::string::npos)
                continue;
            SiteScript s{file.path().stem().string(), all, std::stod(all.substr(eps + 7))};
            if (const std::size_t part = all.find("# part: "); part != std::string::npos)
                for (std::size_t at = part; at != std::string::npos;)
                {
                    const std::size_t next = all.find("# part: ", at + 1);
                    const std::string one = all.substr(at, next == std::string::npos ? next : next - at);
                    if (one.find("    knockOut") != std::string::npos)
                        s.name += " (part)", s.script = one;
                    at = next;
                }
            out.push_back(std::move(s));
        }
        std::sort(out.begin(), out.end(), [](const SiteScript &a, const SiteScript &b)
                  { return a.name < b.name; });
        return out;
    }
    /// The page's greeks run under Heston (pricing_service._knock_out_library,
    /// _last_step_fallback), or the preintegration.
    template <class T>
    qm::ScriptedProduct<T> site_product(const SiteScript &s, bool pre)
    {
        const qm::ValuationContext ctx{qm::Date::from_iso(kLibraryStart)};
        const std::map<qm::Date, std::vector<double>> today{{qm::Date::from_iso(kLibraryStart), {kSiteSpot}}};
        qm::ScriptSettings set;
        set.terms_as_parameters = true;
        set.preintegration = pre;
        if (pre)
            return qm::ScriptedProduct<T>(s.script, ctx, set, today);
        set.fuzzy = true;
        set.knock_outs_as_thresholds = true;
        set.default_eps = s.eps * kSiteSpot;
        return qm::ScriptedProduct<T>(smoothed_last_step(s.script, set.default_eps), ctx, set, today);
    }
    template <class T>
    qm::BatesSimModel<T> site_model(const Law &l, double spot = kSiteSpot)
    {
        return qm::BatesSimModel<T>(T(spot), T(0.05), T(0.02), T(l.v0), T(l.kappa), T(l.theta), T(l.xi), T(l.rho),
                                    T(0.0), T(0.0), T(0.0), kSiteMaxDt);
    }
    qm::AADSimulResults site_adjoint(const qm::ScriptedProduct<Number> &p, const Law &l, double spot, int paths,
                                     std::uint64_t seed, std::vector<std::vector<Real>> *batches, qm::ThreadPool *pool)
    {
        auto m = site_model<Number>(l, spot);
        return qm::simulate_aad(p, m, static_cast<std::size_t>(paths), seed, qm::first_aad_payoff,
                                qm::RngKind::Philox, qm::SamplerKind::Sobol, batches, pool);
    }
    /// The page's second order: the spot bumped by +-rel on the adjoint, the
    /// error the replicates'. Gamma, d delta / d rate.
    void site_gamma(const qm::ScriptedProduct<Number> &p, const Law &l, int paths, std::uint64_t seed, double rel,
                    qm::ThreadPool *pool, double (&value)[2], double (&error)[2])
    {
        std::vector<std::vector<Real>> up, down;
        const double h = rel * kSiteSpot;
        (void)site_adjoint(p, l, kSiteSpot + h, paths, seed, &up, pool);
        (void)site_adjoint(p, l, kSiteSpot - h, paths, seed, &down, pool);
        for (const int j : {0, 1})
        {
            Moments d;
            for (std::size_t b = 0; b < up.size(); ++b)
                d.add((up[b][static_cast<std::size_t>(j)] - down[b][static_cast<std::size_t>(j)]) / (2.0 * h));
            value[j] = d.mean(), error[j] = d.error();
        }
    }
    qm::scripting::ScriptModelSpec site_spec(const Law &l)
    {
        qm::scripting::ScriptModelSpec spec;
        spec.model = "heston";
        spec.spot = kSiteSpot, spec.rate = 0.05, spec.dividend = 0.02;
        spec.heston = {l.v0, l.kappa, l.theta, l.xi, l.rho};
        spec.max_dt = kSiteMaxDt;
        return spec;
    }
    qm::PricingSettings site_settings(int paths, int seed)
    {
        qm::PricingSettings s;
        s.mc_paths = paths;
        s.mc_seed = seed;
        s.mc_sampler = qm::SamplerKind::Sobol;
        s.mc_device = qm::ComputeDevice::Cpu;
        return s;
    }
    /// The page's price run: the script as written (conditioned knock-outs and
    /// last steps, no width), the variance by QE.
    qm::ScriptedProduct<Real> site_priced(const SiteScript &s, bool pre)
    {
        const qm::Date start = qm::Date::from_iso(kLibraryStart);
        qm::ScriptSettings set;
        set.terms_as_parameters = true;
        set.preintegration = pre;
        return qm::ScriptedProduct<Real>(s.script, qm::ValuationContext{start}, set, {{start, {kSiteSpot}}});
    }
    qm::SimulationMCResult site_price(const qm::ScriptedProduct<Real> &p, const Law &l, int paths, int seed,
                                      qm::ThreadPool *pool)
    {
        auto m = site_model<Real>(l);
        m.set_variance_scheme(qm::mc::VarianceScheme::QE);
        return qm::simulate<Real>(p, m, site_settings(paths, seed), pool);
    }
    std::vector<SiteScript> accepted_site_scripts(const std::string &dir, bool print)
    {
        std::vector<SiteScript> out;
        for (SiteScript &s : site_scripts(dir))
        {
            const std::string why = site_product<Real>(s, true).preintegration_refusal();
            if (print && !why.empty())
                std::printf("refused: %-32s %s\n", s.name.c_str(), why.c_str());
            if (why.empty())
                out.push_back(std::move(s));
        }
        return out;
    }
    const Law &kSiteLaw = kLaws[2]; // SPY's fit

    /// One greek over the paired seeds: each route's mean and variance, and
    /// the mean of the differences.
    struct Paired
    {
        Moments site, pre, gap;
        double site_var = 0.0, pre_var = 0.0; ///< sums of the reported errors squared
        void add(double s, double s_err, double p, double p_err)
        {
            site.add(s), pre.add(p), gap.add(s - p);
            site_var += s_err * s_err, pre_var += p_err * p_err;
        }
        void print(const std::string &product, const char *greek) const
        {
            const double n = site.n;
            std::printf("%-24s %-8s %11.5g %9.2g | %11.5g %9.2g | %10.2g %9.2g %6.1f | %8.1f %8.1f\n", product.c_str(),
                        greek, site.mean(), std::sqrt(site_var / n), pre.mean(), std::sqrt(pre_var / n), gap.mean(),
                        gap.error(), gap.mean() / gap.error(), site_var / pre_var, site.variance() / pre.variance());
        }
    };

    void site(const std::string &dir, int paths, int seeds, int threads)
    {
        qm::ThreadPool pool;
        if (threads > 1)
            pool.start(static_cast<std::size_t>(threads - 1));
        const std::vector<SiteScript> scripts = accepted_site_scripts(dir, true);
        for (const Law *l : {&kSiteLaw})
        {
            std::printf("\n%s, %d paths, seeds 1 to %d. error: one run's, root mean square; gap: site - pre, paired\n"
                        "%-24s %-8s %11s %9s | %11s %9s | %10s %9s %6s | %8s %8s\n",
                        l->name, paths, seeds, "product", "greek", "site", "error", "pre", "error", "gap", "error", "z",
                        "variance", "(spread)");
            for (const SiteScript &s : scripts)
            {
                const auto smoothed = site_product<Number>(s, false), pre = site_product<Number>(s, true);
                const auto smoothed_real = site_product<Real>(s, false), pre_real = site_product<Real>(s, true);
                const auto priced = site_priced(s, false), priced_pre = site_priced(s, true);
                Paired qe, price, delta, rate, gamma, cross, gamma_h;
                std::vector<Paired> variance(5);
                std::vector<std::string> labels;
                for (int k = 1; k <= seeds; ++k)
                {
                    const auto seed = static_cast<std::uint64_t>(k);
                    const auto a = site_adjoint(smoothed, *l, kSiteSpot, paths, seed, nullptr, &pool);
                    const auto b = site_adjoint(pre, *l, kSiteSpot, paths, seed, nullptr, &pool);
                    const auto qa = site_price(priced, *l, paths, k, &pool);
                    const auto qb = site_price(priced_pre, *l, paths, k, &pool);
                    qe.add(qa.npv(), qa.std_error(), qb.npv(), qb.std_error());
                    price.add(a.price, a.price_std_error, b.price, b.price_std_error);
                    delta.add(a.risks[0], a.risk_std_errors[0], b.risks[0], b.risk_std_errors[0]);
                    rate.add(a.risks[1], a.risk_std_errors[1], b.risks[1], b.risk_std_errors[1]);
                    double ga[2], gae[2], gb[2], gbe[2], gc[2], gce[2];
                    site_gamma(smoothed, *l, paths, seed, 1e-2, &pool, ga, gae);
                    site_gamma(pre, *l, paths, seed, 1e-2, &pool, gb, gbe);
                    site_gamma(pre, *l, paths, seed, 2.5e-3, &pool, gc, gce);
                    gamma.add(ga[0], gae[0], gb[0], gbe[0]);
                    cross.add(ga[1], gae[1], gb[1], gbe[1]);
                    gamma_h.add(gb[0], gbe[0], gc[0], gce[0]);
                    std::string why;
                    const auto va = qm::variance_parameter_risks_crn(smoothed_real, site_spec(*l),
                                                                     site_settings(paths, k), &pool, why);
                    const auto vb = qm::variance_parameter_risks_crn(pre_real, site_spec(*l), site_settings(paths, k),
                                                                     &pool, why);
                    if (!va || !vb)
                        throw qm::InvalidInput(why);
                    labels = va->labels;
                    for (std::size_t j = 0; j < variance.size(); ++j)
                        variance[j].add(va->values[j], va->std_errors[j], vb->values[j], vb->std_errors[j]);
                }
                qe.print(s.name, "price");
                price.print(s.name, "(Euler)"); // the greeks run's own price
                delta.print(s.name, "delta");
                rate.print(s.name, "rate");
                gamma.print(s.name, "gamma");
                cross.print(s.name, "d2/dSdr");
                for (std::size_t j = 0; j < variance.size(); ++j)
                    variance[j].print(s.name, labels[j].c_str());
                gamma_h.print(s.name, "h1%/h.25%"); // both preintegrated: the bump's own bias
            }
        }
    }

    /// The fastest of the calls to each run, interleaved.
    std::vector<double> fastest(int repeats, const std::vector<std::function<void()>> &runs)
    {
        std::vector<double> best(runs.size(), 1e300);
        for (int k = 0; k < repeats; ++k)
            for (std::size_t i = 0; i < runs.size(); ++i)
            {
                const auto t0 = std::chrono::steady_clock::now();
                runs[i]();
                best[i] = std::min(best[i], seconds(t0));
            }
        return best;
    }

    void site_time(const std::string &dir, int paths, int repeats)
    {
        std::printf("us a path, one thread, the fastest of %d interleaved runs of %d paths\n"
                    "%-20s %-24s %9s %9s %6s | %9s %9s %6s | %9s %9s %6s\n",
                    repeats, paths, "model", "product", "adjoint", "pre", "ratio", "gamma", "pre", "ratio", "price",
                    "pre", "ratio");
        for (const Law *l : {&kSiteLaw})
            for (const SiteScript &s : accepted_site_scripts(dir, false))
            {
                const auto smoothed = site_product<Number>(s, false), pre = site_product<Number>(s, true);
                const auto priced = site_priced(s, false), priced_pre = site_priced(s, true);
                double v[2], e[2];
                const std::vector<double> t = fastest(
                    repeats, {[&]
                              { (void)site_adjoint(smoothed, *l, kSiteSpot, paths, 1, nullptr, nullptr); },
                              [&]
                              { (void)site_adjoint(pre, *l, kSiteSpot, paths, 1, nullptr, nullptr); },
                              [&]
                              { site_gamma(smoothed, *l, paths, 1, 1e-2, nullptr, v, e); },
                              [&]
                              { site_gamma(pre, *l, paths, 1, 1e-2, nullptr, v, e); },
                              [&]
                              { (void)site_price(priced, *l, paths, 1, nullptr); },
                              [&]
                              { (void)site_price(priced_pre, *l, paths, 1, nullptr); }});
                std::printf("%-20s %-24s", l->name, s.name.c_str());
                for (std::size_t i = 0; i < t.size(); i += 2)
                    std::printf(" %9.2f %9.2f %6.2f %s", t[i] / paths * 1e6, t[i + 1] / paths * 1e6, t[i + 1] / t[i],
                                i + 2 < t.size() ? "|" : "\n");
            }
    }

    // ── the same on the GPU ─────────────────────────────────────────────────

    /// The engine's risks on Sobol replicates: the tangent kernel for the
    /// page's smoothed greeks, the adjoint's when preintegrated.
    qm::AADSimulResults gpu_risks(const qm::ScriptedProduct<Real> &p, const Law &l, double spot, int paths,
                                  std::uint64_t seed, int cards)
    {
        auto m = site_model<Real>(l, spot);
        std::string why;
        auto r = qm::simulate_script_aad_gpu(p, m, static_cast<std::size_t>(paths), seed, why,
                                             qm::SamplerKind::Sobol, cards);
        if (!r)
            throw qm::InvalidInput(why);
        return *r;
    }
    qm::SimulationMCResult gpu_price(const qm::ScriptedProduct<Real> &p, const Law &l, int paths, int seed, int cards)
    {
        auto m = site_model<Real>(l);
        m.set_variance_scheme(qm::mc::VarianceScheme::QE);
        qm::PricingSettings s = site_settings(paths, seed);
        s.mc_device = qm::ComputeDevice::Gpu;
        s.mc_gpus = cards;
        return qm::simulate_script(p, m, s);
    }
    /// The preintegrated risks by the tangent's kernel, which the engine does
    /// not take under Heston.
    void gpu_tangent_risks(const qm::ScriptedProduct<Real> &p, const Law &l, int paths, std::uint64_t seed)
    {
        namespace ir = qm::scripting::ir;
        auto m = site_model<Real>(l);
        qm::DeviceModel dm;
        std::string why;
        if (!qm::preintegrates(p, m) || !m.describe_device(dm))
            throw qm::InvalidInput("not preintegrated");
        dm.variance_scheme = qm::mc::VarianceScheme::Euler;
        const ir::Script script = ir::preintegrated_script(p.ir(), *p.preintegration_plan(), why);
        if (!why.empty())
            throw qm::InvalidInput(why);
        dm = ir::with_piece_steps(std::move(dm), script);
        std::vector<std::vector<qm::Time>> mats;
        for (const qm::SampleDef &d : p.defline())
            mats.push_back(d.discount_mats);
        qm::gpu::ScriptGpuRequest req;
        req.program = &p.program();
        req.ir = &script;
        req.model = &dm;
        req.baseline = p.baseline();
        req.discount_mats = ir::with_piece_events(std::move(mats), script);
        req.antithetic = false;
        req.seed = seed;
        req.n_units = static_cast<std::uint64_t>(qm::sobol_points_per_replicate(
            static_cast<std::size_t>(paths), static_cast<std::size_t>(qm::kAadRqmcReplicates)));
        const qm::mc::SobolTables tables =
            qm::mc::sobol_tables(m.sim_dim(), seed, qm::kAadRqmcReplicates, m.brownian_layout(), true);
        req.sobol = &tables;
        (void)qm::gpu::simulate_script_duals(req);
    }

    /// The scripts of `dir` the kernels preintegrate; the others, and why.
    std::vector<SiteScript> gpu_site_scripts(const std::string &dir, bool print)
    {
        std::vector<SiteScript> out;
        for (SiteScript &s : accepted_site_scripts(dir, print))
        {
            const auto p = site_product<Real>(s, true);
            std::string why;
            (void)qm::scripting::ir::preintegrated_script(p.ir(), *p.preintegration_plan(), why);
            if (why.empty())
                out.push_back(std::move(s));
            else if (print)
                std::printf("on the CPU: %-29s %s\n", s.name.c_str(), why.c_str());
        }
        return out;
    }

    void gpu_site(const std::string &dir, int paths, int seeds)
    {
        const std::vector<SiteScript> scripts = gpu_site_scripts(dir, true);
        const Law &l = kSiteLaw;
        std::printf("\n%s, %s, %d paths, seeds 1 to %d. error: one run's, root mean square; gap: site - pre, paired\n"
                    "%-24s %-8s %11s %9s | %11s %9s | %10s %9s %6s | %8s %8s\n",
                    qm::gpu::device_name(0).c_str(), l.name, paths, seeds, "product", "greek", "site", "error", "pre",
                    "error", "gap", "error", "z", "variance", "(spread)");
        for (const SiteScript &s : scripts)
        {
            const auto smoothed = site_product<Real>(s, false), pre = site_product<Real>(s, true);
            const auto priced = site_priced(s, false), priced_pre = site_priced(s, true);
            Paired qe, euler, gamma;
            std::vector<Paired> risks;
            std::vector<std::string> labels;
            for (int k = 1; k <= seeds; ++k)
            {
                const auto seed = static_cast<std::uint64_t>(k);
                const auto qa = gpu_price(priced, l, paths, k, 0), qb = gpu_price(priced_pre, l, paths, k, 0);
                qe.add(qa.npv(), qa.std_error(), qb.npv(), qb.std_error());
                const auto a = gpu_risks(smoothed, l, kSiteSpot, paths, seed, 0);
                const auto b = gpu_risks(pre, l, kSiteSpot, paths, seed, 0);
                euler.add(a.price, a.price_std_error, b.price, b.price_std_error);
                labels = a.risk_labels;
                risks.resize(labels.size());
                for (std::size_t j = 0; j < risks.size(); ++j)
                    risks[j].add(a.risks[j], a.risk_std_errors[j], b.risks[j], b.risk_std_errors[j]);
                // the page's second order: the spot bumped by 1 % on the delta, replicate by replicate
                double value[2], error[2];
                for (const int i : {0, 1})
                {
                    const auto &p = i == 0 ? smoothed : pre;
                    const double h = 1e-2 * kSiteSpot;
                    const auto up = gpu_risks(p, l, kSiteSpot + h, paths, seed, 0);
                    const auto down = gpu_risks(p, l, kSiteSpot - h, paths, seed, 0);
                    Moments d;
                    for (std::size_t r = 0; r < up.replicate_risks.size(); r += labels.size())
                        d.add((up.replicate_risks[r] - down.replicate_risks[r]) / (2.0 * h));
                    value[i] = d.mean(), error[i] = d.error();
                }
                gamma.add(value[0], error[0], value[1], error[1]);
            }
            qe.print(s.name, "price");
            euler.print(s.name, "(Euler)"); // the greeks run's own price
            for (std::size_t j = 0; j < risks.size() && labels[j].rfind("jump", 0) != 0; ++j)
                risks[j].print(s.name, labels[j].c_str());
            gamma.print(s.name, "gamma");
        }
    }

    void gpu_time(const std::string &dir, int paths, int repeats)
    {
        std::printf("ms a run of %d paths, %s, one card, kernels compiled, the fastest of %d interleaved runs\n"
                    "%-24s %9s %9s %6s %9s | %9s %9s %6s\n",
                    paths, qm::gpu::device_name(0).c_str(), repeats, "product", "greeks", "pre", "ratio", "tangent",
                    "price", "pre", "ratio");
        const Law &l = kSiteLaw;
        for (const SiteScript &s : gpu_site_scripts(dir, false))
        {
            const auto smoothed = site_product<Real>(s, false), pre = site_product<Real>(s, true);
            const auto priced = site_priced(s, false), priced_pre = site_priced(s, true);
            const std::vector<std::function<void()>> runs = {[&]
                                                             { (void)gpu_risks(smoothed, l, kSiteSpot, paths, 1, 1); },
                                                             [&]
                                                             { (void)gpu_risks(pre, l, kSiteSpot, paths, 1, 1); },
                                                             [&]
                                                             { gpu_tangent_risks(pre, l, paths, 1); },
                                                             [&]
                                                             { (void)gpu_price(priced, l, paths, 1, 1); },
                                                             [&]
                                                             { (void)gpu_price(priced_pre, l, paths, 1, 1); }};
            for (const auto &run : runs) // compiled, or read from the cache
                run();
            const std::vector<double> t = fastest(repeats, runs);
            std::printf("%-24s %9.2f %9.2f %6.2f %9.2f | %9.2f %9.2f %6.2f\n", s.name.c_str(), 1e3 * t[0], 1e3 * t[1],
                        t[1] / t[0], 1e3 * t[2], 1e3 * t[3], 1e3 * t[4], t[4] / t[3]);
        }
    }

    void tangent(int paths)
    {
        const std::vector<Product> products = {
            {"digital", kHardDigital},
            {"call", "2027-01-01\n    pays max(spot() - 100, 0)\n"},
            {"corridor", "2027-01-01\n    if spot() > 90 then if spot() < 110 then pays 100 endIf endIf\n"}};
        std::printf("%-20s %-9s | %-31s | %-31s\n%-30s | %10s %10s %9s | %10s %10s %9s\n", "model", "product",
                    "adjoint over tangent", "bump of the adjoint, +-1 %", "", "gamma", "error", "us/path", "gamma",
                    "error", "us/path");
        for (const Law &l : kLaws)
        {
            if (l.qe)
                continue;
            for (const Product &pr : products)
            {
                const qm::ValuationContext ctx{qm::Date::from_iso("2026-01-01")};
                qm::ScriptSettings s;
                s.preintegration = true;
                const qm::ScriptedProduct<qm::SecondOrderNumber> p2(pr.script, ctx, s);
                const qm::ScriptedProduct<Number> p1(pr.script, ctx, s);
                qm::AADSecondOrderResults a, b;
                const auto n = static_cast<std::size_t>(paths);
                const std::vector<double> t = fastest(3, {[&]
                                                          {
                                                              auto m = model<qm::SecondOrderNumber>(l);
                                                              a = qm::simulate_aad_second_order(p2, *m, 0, n, 747);
                                                          },
                                                          [&]
                                                          {
                                                              auto m = model<Number>(l);
                                                              b = qm::simulate_aad_bumped_second_order(p1, *m, 0, n, 747);
                                                          }});
                std::printf("%-20s %-9s | %10.6f %10.2e %9.2f | %10.6f %10.2e %9.2f\n", l.name, pr.name, a.second[0],
                            a.second_std_errors[0], t[0] / paths * 1e6, b.second[0], b.second_std_errors[0],
                            t[1] / paths * 1e6);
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
    else if (mode == "tangent")
        tangent(n > 0 ? n : 1 << 14);
    else if ((mode == "site" || mode == "site-time" || mode == "gpu" || mode == "gpu-time") && argc > 2)
    {
        const auto number = [&](int i, int otherwise)
        { return argc > i ? std::atoi(argv[i]) : otherwise; };
        if (mode == "site")
            site(argv[2], number(3, 50000), number(4, 16), number(5, 1));
        else if (mode == "site-time")
            site_time(argv[2], number(3, 1 << 12), number(4, 5));
        else if (qm::gpu::device_count() == 0)
        {
            std::fprintf(stderr, "no CUDA device\n");
            return 1;
        }
        else if (mode == "gpu")
            gpu_site(argv[2], number(3, 1 << 16), number(4, 16));
        else
            gpu_time(argv[2], number(3, 1 << 18), number(4, 5));
    }
    else
    {
        std::fprintf(stderr, "mode: check, delta, price, time, crn, site, site-time, gpu, gpu-time or tangent\n");
        return 2;
    }
    return 0;
}
