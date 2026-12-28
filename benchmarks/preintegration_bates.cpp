// Issue #747: the analytic preintegration (engines/mc/preintegration.hpp) under
// Bates, where today's conditioned writings (knockOutAbove / Below,
// lastStepDigital) are refused: a jump makes the last step a mixture. What is
// left without it is the hard script's price and a smoothed script's greeks.
// Results and reading: WP 26, "§ #747".
//
//   check <paths> <seeds> <first seed>   preintegrated - hard on the same
//                           paths, z-scores, Euler and QE; a path's variance
//   delta <paths> <seed>    per-path AAD risks (spot, intensity, jump mean,
//                           jump vol): mean, error, variance, kurtosis
//   tail  <paths> <seed>    the preintegrated no-touch's delta without and with
//                           jumps: variance, kurtosis, and its largest paths
//                           with the barrier date nearest a root's peak
//   bump  <paths> <seeds>   the hard price's delta by a central bump of 1 % on
//                           common draws: the unsmoothed reference
//   price <paths>           Sobol RQMC (32 replicates): price, error
//   time  <paths> <repeats> microseconds a path, price and adjoint, one thread
//   merton <paths> <seeds>  the variance frozen: the digital's price and risks
//                           against Merton's series, z-scores by seed
//
// Writings: `hard`, thresholds; `eps1`, `eps3`, the hard script smoothed over
// a width of 1 % and 3 % of the spot; `pre`, the preintegration.

#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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
        {"digital", "2027-01-01\n    if spot() > 100 then pays 100 endIf\n"},
        {"up-and-out", daily("    knockOutAbove(130)\n", "max(spot() - 100, 0)")},
        {"no-touch", daily("    knockOutBelow(80)\n    knockOutAbove(130)\n", "100")},
    };

    enum Writing
    {
        Hard,
        Eps1,
        Eps3,
        Pre
    };
    const char *const kWriting[] = {"hard", "eps1", "eps3", "pre"};

    template <class T>
    qm::ScriptedProduct<T> product(const Product &p, Writing w)
    {
        const qm::ValuationContext ctx{qm::Date::from_iso("2026-01-01")};
        qm::ScriptSettings s;
        s.preintegration = w == Pre;
        s.knock_outs_as_thresholds = w != Pre;
        s.fuzzy = w == Eps1 || w == Eps3;
        s.default_eps = w == Eps1 ? 1.0 : 3.0;
        return qm::ScriptedProduct<T>(p.script, ctx, s);
    }

    /// The parameters in the model's order; SPY's Heston fit of 2026-11-18
    /// (Feller 0.13) with jumps.
    using Params = std::vector<double>;
    const Params kSpy{100.0, 0.05, 0.02, 0.0485, 3.314, 0.0374, 1.377, -0.70, 0.5, -0.1, 0.15};

    template <class T>
    qm::BatesSimModel<T> model(const Params &p, bool qe = false, double max_dt = 1.0 / 252.0)
    {
        auto m = qm::BatesSimModel<T>(T(p[0]), T(p[1]), T(p[2]), T(p[3]), T(p[4]), T(p[5]), T(p[6]), T(p[7]), T(p[8]),
                                      T(p[9]), T(p[10]), max_dt);
        m.set_variance_scheme(qe ? qm::mc::VarianceScheme::QE : qm::mc::VarianceScheme::Euler);
        return m;
    }

    struct Moments
    {
        double n = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0;
        void add(double x) { n += 1, s1 += x, s2 += x * x, s3 += x * x * x, s4 += x * x * x * x; }
        double mean() const { return s1 / n; }
        double variance() const { return (s2 / n - mean() * mean()) * n / (n - 1); }
        double error() const { return std::sqrt(variance() / n); }
        double kurtosis() const
        {
            const double m = mean(), v = s2 / n - m * m;
            return v > 0.0 ? (s4 / n - 4 * m * s3 / n + 6 * m * m * s2 / n - 3 * m * m * m * m) / (v * v) : 0.0;
        }
    };

    void draw(std::vector<double> &z, std::uint64_t seed, std::uint64_t p)
    {
        for (std::size_t j = 0; j < z.size(); ++j)
            z[j] = qm::inverse_normal_cdf(qm::philox_uniform(seed, p, static_cast<std::uint32_t>(j)));
    }

    qm::PricingSettings settings(int paths)
    {
        qm::PricingSettings s;
        s.mc_paths = paths;
        s.mc_seed = 747;
        s.mc_rng = qm::RngKind::Philox;
        s.mc_sampler = qm::SamplerKind::Sobol;
        s.mc_rqmc_batches = 32;
        s.mc_antithetic = false;
        s.mc_device = qm::ComputeDevice::Cpu;
        return s;
    }

    void check(int paths, int seeds, std::uint64_t first)
    {
        std::printf("%-6s %-11s %12s %10s   variance a path: hard, pre | z by seed, then together\n", "", "product", "pre - hard", "error");
        for (const bool qe : {false, true})
            for (const Product &pr : kProducts)
            {
                const auto p = product<Real>(pr, Pre), h = product<Real>(pr, Hard);
                auto m = model<Real>(kSpy, qe), g = m;
                if (!qm::preintegrates(p, m))
                    std::abort();
                g.init(h.timeline(), h.defline());
                qm::Preintegrator<Real> pre(p, m, nullptr);
                qm::Scenario<Real> path;
                qm::allocate_scenario(path, h.defline(), 1);
                std::vector<double> z(m.sim_dim());
                std::vector<Real> out;
                Moments all, plain, smooth;
                std::string zs;
                const double rho = kSpy[7], rb = std::sqrt(1.0 - rho * rho);
                for (int s = 0; s < seeds; ++s)
                {
                    Moments d;
                    for (int k = 0; k < paths; ++k)
                    {
                        draw(z, first + static_cast<std::uint64_t>(s), static_cast<std::uint64_t>(k));
                        const double a = pre(z);
                        if (!qe) // the same path, as generate_path() reads its draws
                            for (std::size_t i = 0; i < z.size(); i += 4)
                            {
                                const double perp = z[i], v = z[i + 1];
                                z[i] = rho * v + rb * perp, z[i + 1] = rb * v - rho * perp;
                            }
                        g.generate_path(z, path);
                        h.payoffs(path, out);
                        d.add(a - out[0]), all.add(a - out[0]), plain.add(out[0]), smooth.add(a);
                    }
                    char b[16];
                    std::snprintf(b, sizeof b, " %5.2f", d.mean() / d.error());
                    zs += b;
                }
                std::printf("%-6s %-11s %12.2e %10.2e   %8.1f %8.1f | %s | %5.2f\n", qe ? "qe" : "euler", pr.name, all.mean(),
                            all.error(), plain.variance(), smooth.variance(), zs.c_str(), all.mean() / all.error());
            }
    }

    void delta(int paths, std::uint64_t seed)
    {
        const std::pair<std::size_t, const char *> risks[] = {
            {0, "delta"}, {8, "intensity"}, {9, "jump mean"}, {10, "jump vol"}};
        std::printf("%-11s %-10s %-5s %10s %9s %11s %10s\n", "product", "risk", "", "mean", "error", "variance",
                    "kurtosis");
        for (const Product &pr : kProducts)
        {
            Moments d[4][4];
            for (const Writing w : {Eps1, Eps3, Pre})
            {
                const auto p = product<Number>(pr, w);
                auto m = model<Number>(kSpy);
                qm::aad::Tape &tape = *Number::tape;
                tape.rewind();
                m.put_parameters_on_tape();
                std::optional<qm::Preintegrator<Number>> pre;
                qm::Scenario<Number> path;
                if (w == Pre)
                {
                    if (!qm::preintegrates(p, m))
                        std::abort();
                    pre.emplace(p, m, nullptr);
                }
                else
                {
                    m.init(p.timeline(), p.defline());
                    qm::allocate_scenario(path, p.defline(), 1);
                }
                tape.mark();
                std::vector<double> z(m.sim_dim());
                std::vector<Number> out(1);
                std::vector<Real> score(m.num_params());
                for (int k = 0; k < paths; ++k)
                {
                    tape.rewind_to_mark();
                    tape.reset_adjoints_before_mark();
                    draw(z, seed, static_cast<std::uint64_t>(k));
                    if (pre)
                        out[0] = (*pre)(z);
                    else
                    {
                        m.generate_path(z, path);
                        p.payoffs(path, out);
                    }
                    std::fill(score.begin(), score.end(), 0.0);
                    m.add_path_score(score);
                    const double f = out[0].value();
                    out[0].propagate_to_mark();
                    Number::propagate_mark_to_start();
                    for (int r = 0; r < 4; ++r)
                        d[w][r].add(m.parameters()[risks[r].first]->adjoint() + f * score[risks[r].first]);
                }
                tape.clear();
            }
            for (int r = 0; r < 4; ++r)
                for (const Writing w : {Eps1, Eps3, Pre})
                    std::printf("%-11s %-10s %-5s %10.5f %9.5f %11.4g %10.4g\n", pr.name, risks[r].second, kWriting[w],
                                d[w][r].mean(), d[w][r].error(), d[w][r].variance(), d[w][r].kurtosis());
        }
    }

    void tail(int paths, std::uint64_t seed)
    {
        for (const double lambda : {0.0, kSpy[8]})
        {
            Params law = kSpy;
            law[8] = lambda;
            const auto p = product<Number>(kProducts[2], Pre);
            auto m = model<Number>(law);
            qm::aad::Tape &tape = *Number::tape;
            tape.rewind();
            m.put_parameters_on_tape();
            if (!qm::preintegrates(p, m))
                std::abort();
            qm::Preintegrator<Number> pre(p, m, nullptr);
            tape.mark();
            std::vector<double> z(m.sim_dim());
            Moments d;
            std::vector<std::pair<double, int>> top;
            for (int k = 0; k < paths; ++k)
            {
                tape.rewind_to_mark();
                tape.reset_adjoints_before_mark();
                draw(z, seed, static_cast<std::uint64_t>(k));
                Number v = pre(z);
                v.propagate_to_mark();
                Number::propagate_mark_to_start();
                const double x = m.parameters()[0]->adjoint();
                d.add(x);
                top.push_back({x, k});
                if (top.size() > 1000)
                {
                    std::sort(top.begin(), top.end(), [](const auto &a, const auto &b)
                              { return std::fabs(a.first) > std::fabs(b.first); });
                    top.resize(6);
                }
            }
            tape.clear();
            std::sort(top.begin(), top.end(), [](const auto &a, const auto &b)
                      { return std::fabs(a.first) > std::fabs(b.first); });
            std::printf("lambda %.2f: delta %.5f +- %.5f, variance %.4g, kurtosis %.4g\n", lambda, d.mean(), d.error(),
                        d.variance(), d.kurtosis());
            auto same = model<Real>(law);
            const auto q = product<Real>(kProducts[2], Pre);
            if (!qm::preintegrates(q, same))
                std::abort();
            const std::size_t n = q.timeline().size();
            std::vector<Real> A(n), c(n);
            for (std::size_t i = 0; i < std::min<std::size_t>(6, top.size()); ++i)
            {
                draw(z, seed, static_cast<std::uint64_t>(top[i].second));
                double y = 0.0, peak = 0.0;
                std::size_t at = 0;
                same.affine_log_spot(z, A, c, y);
                for (std::size_t e = 0; e < n; ++e)
                    for (const double level : {80.0, 130.0})
                        if (const double w = qm::norm_pdf((std::log(level) - A[e]) / c[e]) / c[e]; w > peak)
                            peak = w, at = e;
                std::printf("    delta %9.2f, date %3zu of %zu: slope c %.2e, e^A %.3f\n", top[i].first, at + 1, n, c[at],
                            std::exp(A[at]));
            }
        }
    }

    void bump(int paths, int seeds)
    {
        std::printf("%-11s %-5s %10s %9s   (central, spot +-1 %%)\n", "product", "", "delta", "error");
        for (const Product &pr : kProducts)
            for (const Writing w : {Hard, Pre})
            {
                const auto p = product<Real>(pr, w);
                Moments d;
                for (int k = 1; k <= seeds; ++k)
                {
                    Params up = kSpy, down = kSpy;
                    up[0] += 1.0, down[0] -= 1.0;
                    auto a = model<Real>(up), b = model<Real>(down);
                    qm::PricingSettings s = settings(paths);
                    s.mc_seed = k;
                    d.add((qm::simulate<Real>(p, a, s).npv() - qm::simulate<Real>(p, b, s).npv()) / 2.0);
                }
                std::printf("%-11s %-5s %10.5f %9.5f\n", pr.name, kWriting[w], d.mean(), d.error());
            }
    }

    double seconds(const std::chrono::steady_clock::time_point &t0)
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    void price(int paths)
    {
        std::printf("%-6s %-11s %-5s %10s %10s\n", "", "product", "", "price", "error");
        for (const bool qe : {false, true})
            for (const Product &pr : kProducts)
                for (const Writing w : {Hard, Pre})
                {
                    auto m = model<Real>(kSpy, qe);
                    const qm::SimulationMCResult r = qm::simulate<Real>(product<Real>(pr, w), m, settings(paths));
                    std::printf("%-6s %-11s %-5s %10.5f %10.2e\n", qe ? "qe" : "euler", pr.name, kWriting[w], r.npv(),
                                r.std_error());
                }
    }

    void timing(int paths, int repeats)
    {
        std::printf("us a path, the fastest of %d interleaved runs of %d paths\n%-11s | %8s %8s | %8s %8s | %8s %8s "
                    "%8s\n",
                    repeats, paths, "product", "euler", "pre", "qe", "pre", "aad eps1", "aad eps3", "aad pre");
        for (const Product &pr : kProducts)
        {
            double t[7];
            std::fill(std::begin(t), std::end(t), 1e300);
            for (int k = 0; k < repeats; ++k)
            {
                int i = 0;
                for (const bool qe : {false, true})
                    for (const Writing w : {Hard, Pre})
                    {
                        auto m = model<Real>(kSpy, qe);
                        const auto p = product<Real>(pr, w);
                        const auto t0 = std::chrono::steady_clock::now();
                        (void)qm::simulate<Real>(p, m, settings(paths));
                        t[i] = std::min(t[i], seconds(t0)), ++i;
                    }
                for (const Writing w : {Eps1, Eps3, Pre})
                {
                    auto m = model<Number>(kSpy);
                    const auto p = product<Number>(pr, w);
                    const auto t0 = std::chrono::steady_clock::now();
                    (void)qm::simulate_aad(p, m, static_cast<std::size_t>(paths), 747, qm::first_aad_payoff,
                                           qm::RngKind::Philox, qm::SamplerKind::Sobol);
                    t[i] = std::min(t[i], seconds(t0)), ++i;
                }
            }
            for (double &x : t)
                x *= 1e6 / paths;
            std::printf("%-11s | %8.2f %8.2f | %8.2f %8.2f | %8.2f %8.2f %8.2f\n", pr.name, t[0], t[1], t[2], t[3],
                        t[4], t[5], t[6]);
        }
    }

    void merton(int paths, int seeds)
    {
        const Params p{100.0, 0.05, 0.02, 0.04, 1.5, 0.04, 1e-9, -0.7, 0.5, -0.1, 0.15};
        const auto pr = product<Number>(kProducts[0], Pre);
        const double T = pr.timeline().back();
        const auto series = [&](const Params &a)
        {
            const double k = std::exp(a[9] + 0.5 * a[10] * a[10]) - 1.0;
            double sum = 0.0, weight = std::exp(-a[8] * T);
            for (int n = 0; n < 60; ++n)
            {
                if (n > 0)
                    weight *= a[8] * T / n;
                const double mean = std::log(a[0] / 100.0) + (a[1] - a[2] - a[8] * k - 0.5 * a[3]) * T + n * a[9];
                sum += weight * qm::norm_cdf(mean / std::sqrt(a[3] * T + n * a[10] * a[10]));
            }
            return 100.0 * std::exp(-a[1] * T) * sum;
        };
        const std::size_t risks[] = {0, 1, 2, 8, 9, 10};
        double exact[7] = {series(p)};
        for (int i = 0; i < 6; ++i)
        {
            Params up = p, down = p;
            up[risks[i]] += 1e-5, down[risks[i]] -= 1e-5;
            exact[i + 1] = (series(up) - series(down)) / 2e-5;
        }
        Moments pooled[7];
        std::printf("%-5s %8s %8s %8s %8s %8s %8s %8s   (z against the series)\n", "seed", "price", "spot", "rate", "div",
                    "lambda", "jumpmean", "jumpvol");
        for (int s = 1; s <= seeds; ++s)
        {
            auto m = model<Number>(p, false, 1.0 / 12.0);
            const auto r = qm::simulate_aad(pr, m, static_cast<std::size_t>(paths), 1000 + static_cast<std::uint64_t>(s),
                                            qm::first_aad_payoff, qm::RngKind::Philox);
            std::printf("%-5d", 1000 + s);
            for (int i = 0; i < 7; ++i)
            {
                const double x = i == 0 ? r.price : r.risks[risks[i - 1]];
                const double e = i == 0 ? r.price_std_error : r.risk_std_errors[risks[i - 1]];
                pooled[i].add(x - exact[i]);
                std::printf(" %8.2f", (x - exact[i]) / e);
            }
            std::printf("\n");
        }
        std::printf("%-5s", "all");
        for (const Moments &m : pooled)
            std::printf(" %8.2f", m.mean() / m.error());
        std::printf("\nexact");
        for (const double x : exact)
            std::printf(" %8.3f", x);
        std::printf("\n");
    }
} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "";
    const auto number = [&](int i, int otherwise)
    { return argc > i ? std::atoi(argv[i]) : otherwise; };
    if (mode == "check")
        check(number(2, 20000), number(3, 4), static_cast<std::uint64_t>(number(4, 9000)));
    else if (mode == "delta")
        delta(number(2, 50000), static_cast<std::uint64_t>(number(3, 4242)));
    else if (mode == "tail")
        tail(number(2, 200000), static_cast<std::uint64_t>(number(3, 1)));
    else if (mode == "bump")
        bump(number(2, 1 << 14), number(3, 8));
    else if (mode == "price")
        price(number(2, 1 << 15));
    else if (mode == "time")
        timing(number(2, 1 << 13), number(3, 5));
    else if (mode == "merton")
        merton(number(2, 1 << 17), number(3, 8));
    else
    {
        std::fprintf(stderr, "mode: check, delta, tail, bump, price, time or merton\n");
        return 2;
    }
    return 0;
}
