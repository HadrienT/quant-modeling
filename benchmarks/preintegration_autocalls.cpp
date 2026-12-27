// Issue #747: the library's autocalls under the analytic preintegration
// (engines/mc/preintegration.hpp) against the Pricing page's greeks route, on
// the CPU, at the library's terms and started today. <dir>:
// api/app/product_library; <law>: black-scholes, study or spy; <steps> a year
// besides the script's dates (Heston).
//
//   site <dir> <law> <steps> <paths> <seeds> <threads>   Sobol, seeds 1 to
//                 <seeds>, paired: price, delta, gamma (the adjoint's bump at
//                 +-1 %), each route's error and the width's bias
//   path <dir> <law> <steps> <paths>   one path's delta and price: variance,
//                 kurtosis, the largest path's share of the sum of squares
//   time <dir> <law> <steps> <paths> <repeats>   microseconds a path, one thread
//
// Routes: `site`, the page's greeks run (pricing_service._knock_out_library
// and the `# greeks: separate` case) -- fuzzy at the script's `# eps:`; for the
// phoenix under Heston the knock-outs are thresholds and the last step's
// quantities are written as product_templates.smoothed_last_step does, under
// Black-Scholes both stay conditioned. `written`, the script as it is. `pre`,
// the preintegration.

#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace qm = quantModeling;
using qm::Real;
using qm::aad::Number;

namespace
{
    constexpr double kSpot = 100.0;
    const char *const kToday = "2027-01-04"; // the library's first date

    struct Law
    {
        std::string name;
        bool heston = false;
        double v0 = 0, kappa = 0, theta = 0, xi = 0, rho = 0;
        double max_dt = 1.0;
    };
    Law law(const std::string &name, int steps)
    {
        if (name == "black-scholes")
            return {name};
        if (name == "study") // Feller 0.19
            return {name, true, 0.04, 1.5, 0.04, 0.8, -0.7, 1.0 / steps};
        if (name == "spy") // SPY 2026-11-18, 0.13
            return {name, true, 0.0485, 3.314, 0.0374, 1.377, -0.70, 1.0 / steps};
        throw std::runtime_error("law: black-scholes, study or spy");
    }
    template <class T>
    std::unique_ptr<qm::ISimulationModel<T>> model(const Law &l, double spot = kSpot)
    {
        if (!l.heston)
            return std::make_unique<qm::BlackScholesSimModel<T>>(T(spot), T(0.05), T(0.02), T(0.2));
        return std::make_unique<qm::BatesSimModel<T>>(T(spot), T(0.05), T(0.02), T(l.v0), T(l.kappa), T(l.theta),
                                                      T(l.xi), T(l.rho), T(0.0), T(0.0), T(0.0), l.max_dt);
    }

    std::string number(double x)
    {
        char b[32];
        std::snprintf(b, sizeof b, "%.12g", x);
        return b;
    }
    /// product_templates.smoothed_last_step, on one underlying: every
    /// lastStepDigital(K) and lastStepPut(K), whatever K; comments left.
    std::string smoothed_last_step(const std::string &script, double eps)
    {
        std::stringstream lines(script);
        std::string out, line;
        while (std::getline(lines, line))
        {
            const std::size_t hash = line.find('#');
            std::string code = line.substr(0, hash);
            for (const std::string name : {"lastStepDigital(", "lastStepPut("})
                for (std::size_t at = 0; (at = code.find(name, at)) != std::string::npos;)
                {
                    std::size_t end = at + name.size();
                    for (int depth = 1; depth > 0; ++end)
                    {
                        if (end >= code.size())
                            throw std::runtime_error("unbalanced parentheses");
                        depth += (code[end] == '(') - (code[end] == ')');
                    }
                    const std::string k = "(" + code.substr(at + name.size(), end - 1 - at - name.size()) + ")";
                    const std::string text = name == "lastStepPut("
                                                 ? "(" + k + " - spot()) * smooth(" + k + " - spot(), " + number(eps) + ")"
                                                 : "smooth(spot() - " + k + ", " + number(eps) + ")";
                    code.replace(at, end - at, text);
                    at += text.size();
                }
            if (code.find("lastStep") != std::string::npos)
                throw std::runtime_error("a last-step quantity is left: " + code);
            out += code + (hash == std::string::npos ? "" : line.substr(hash)) + "\n";
        }
        return out;
    }

    enum Route
    {
        Site,
        Written,
        Pre
    };
    const char *const kRoute[] = {"site", "written", "pre"};

    struct Script
    {
        std::string name, text;
        double eps = 0.0;
    };
    std::vector<Script> scripts(const std::string &dir)
    {
        std::vector<Script> out;
        for (const char *name : {"phoenix-autocall", "athena-autocall"})
        {
            std::ifstream in(dir + "/" + name + ".qms");
            std::stringstream text;
            text << in.rdbuf();
            const std::size_t eps = text.str().find("# eps: ");
            if (eps == std::string::npos)
                throw std::runtime_error(std::string("no width in ") + name);
            out.push_back({name, text.str(), std::stod(text.str().substr(eps + 7))});
        }
        return out;
    }
    template <class T>
    qm::ScriptedProduct<T> product(const Script &s, Route r, const Law &l)
    {
        const qm::Date today = qm::Date::from_iso(kToday);
        qm::ScriptSettings set;
        set.terms_as_parameters = true;
        set.preintegration = r == Pre;
        std::string text = s.text;
        if (r == Site)
        {
            set.fuzzy = true;
            set.default_eps = s.eps * kSpot;
            set.knock_outs_as_thresholds = l.heston;
            if (l.heston)
                text = smoothed_last_step(text, set.default_eps);
        }
        qm::ScriptedProduct<T> p(text, qm::ValuationContext{today}, set, {{today, {kSpot}}});
        if (r == Pre && !p.preintegration_plan())
            throw std::runtime_error(s.name + ": " + p.preintegration_refusal());
        return p;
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
            return (s4 / n - 4 * m * s3 / n + 6 * m * m * s2 / n - 3 * m * m * m * m) / (v * v);
        }
    };

    qm::AADSimulResults adjoint(const qm::ScriptedProduct<Number> &p, const Law &l, double spot, int paths, int seed,
                                std::vector<std::vector<Real>> *batches, qm::ThreadPool *pool)
    {
        const auto m = model<Number>(l, spot);
        return qm::simulate_aad(p, *m, static_cast<std::size_t>(paths), static_cast<std::uint64_t>(seed),
                                qm::first_aad_payoff, qm::RngKind::Philox, qm::SamplerKind::Sobol, batches, pool);
    }
    void gamma(const qm::ScriptedProduct<Number> &p, const Law &l, int paths, int seed, qm::ThreadPool *pool,
               double &value, double &error)
    {
        std::vector<std::vector<Real>> up, down;
        const double h = 0.01 * kSpot;
        (void)adjoint(p, l, kSpot + h, paths, seed, &up, pool);
        (void)adjoint(p, l, kSpot - h, paths, seed, &down, pool);
        Moments d;
        for (std::size_t b = 0; b < up.size(); ++b)
            d.add((up[b][0] - down[b][0]) / (2.0 * h));
        value = d.mean(), error = d.error();
    }

    /// One greek over the paired seeds.
    struct Paired
    {
        Moments site, pre, gap;
        double site_var = 0.0, pre_var = 0.0;
        void add(double s, double s_err, double p, double p_err)
        {
            site.add(s), pre.add(p), gap.add(s - p);
            site_var += s_err * s_err, pre_var += p_err * p_err;
        }
        void print(const char *greek) const
        {
            const double n = site.n, run = std::sqrt(site_var / n);
            std::printf("  %-6s %11.5g %9.2g | %11.5g %9.2g | %10.2g +- %-8.2g z %6.1f, %5.1f run errors | %8.1f\n",
                        greek, site.mean(), run, pre.mean(), std::sqrt(pre_var / n), gap.mean(), gap.error(),
                        gap.mean() / gap.error(), gap.mean() / run, site_var / pre_var);
        }
    };

    void site(const std::string &dir, const Law &l, int paths, int seeds, int threads)
    {
        qm::ThreadPool pool;
        if (threads > 1)
            pool.start(static_cast<std::size_t>(threads - 1));
        std::printf("         %11s %9s | %11s %9s | %s | %s\n", "site", "error", "pre", "error", "site - pre, paired",
                    "variance ratio");
        for (const Script &s : scripts(dir))
        {
            const auto a = product<Number>(s, Site, l), b = product<Number>(s, Pre, l);
            Paired price, delta, second;
            for (int k = 1; k <= seeds; ++k)
            {
                const auto ra = adjoint(a, l, kSpot, paths, k, nullptr, &pool);
                const auto rb = adjoint(b, l, kSpot, paths, k, nullptr, &pool);
                price.add(ra.price, ra.price_std_error, rb.price, rb.price_std_error);
                delta.add(ra.risks[0], ra.risk_std_errors[0], rb.risks[0], rb.risk_std_errors[0]);
                double ga, gae, gb, gbe;
                gamma(a, l, paths, k, &pool, ga, gae);
                gamma(b, l, paths, k, &pool, gb, gbe);
                second.add(ga, gae, gb, gbe);
            }
            std::printf("%s\n", s.name.c_str());
            price.print("price"), delta.print("delta"), second.print("gamma");
        }
    }

    void path(const std::string &dir, const Law &l, long long paths)
    {
        std::printf("%-17s %-8s | %9s %8s %9s | %9s %8s %10s %9s %8s\n", "product", "route", "price", "error",
                    "variance", "delta", "error", "variance", "kurtosis", "largest");
        for (const Script &s : scripts(dir))
            for (const Route r : {Written, Site, Pre})
            {
                const auto p = product<Number>(s, r, l);
                const auto m = model<Number>(l);
                qm::aad::Tape &tape = *Number::tape;
                tape.rewind();
                m->put_parameters_on_tape();
                std::optional<qm::Preintegrator<Number>> pre;
                qm::Scenario<Number> x;
                if (r == Pre)
                {
                    if (!qm::preintegrates(p, *m))
                        throw std::runtime_error("not preintegrated");
                    pre.emplace(p, *m, nullptr);
                }
                else
                {
                    m->init(p.timeline(), p.defline());
                    qm::allocate_scenario(x, p.defline(), 1);
                }
                tape.mark();
                std::vector<double> z(m->sim_dim(), 0.0);
                std::vector<Number> out(1);
                Moments price, delta;
                for (long long k = 0; k < paths; ++k)
                {
                    tape.rewind_to_mark();
                    tape.reset_adjoints_before_mark();
                    for (std::size_t j = 0; j < z.size(); ++j)
                        if (!l.heston || j % 4 < 2)
                            z[j] = qm::inverse_normal_cdf(qm::philox_uniform(4242, static_cast<std::uint64_t>(k),
                                                                             static_cast<std::uint32_t>(j)));
                    if (pre)
                        out[0] = (*pre)(z);
                    else
                    {
                        m->generate_path(z, x);
                        p.payoffs(x, out);
                    }
                    price.add(static_cast<double>(out[0]));
                    out[0].propagate_to_mark();
                    Number::propagate_mark_to_start();
                    delta.add(m->parameters()[0]->adjoint());
                }
                tape.clear();
                std::printf("%-17s %-8s | %9.3f %8.3f %9.0f | %9.4f %8.4f %10.4g %9.4g %8.4f\n", s.name.c_str(),
                            kRoute[r], price.mean(), price.error(), price.variance(), delta.mean(), delta.error(),
                            delta.variance(), delta.kurtosis(), delta.largest / delta.s2);
            }
    }

    void timing(const std::string &dir, const Law &l, int paths, int repeats)
    {
        std::printf("us a path, one thread, the fastest of %d interleaved runs of %d paths\n", repeats, paths);
        for (const Script &s : scripts(dir))
        {
            const auto written = product<Real>(s, Written, l), real = product<Real>(s, Pre, l);
            const auto smooth = product<Number>(s, Site, l), pre = product<Number>(s, Pre, l);
            double best[4] = {1e300, 1e300, 1e300, 1e300};
            const auto timed = [&](int i, auto &&run)
            {
                const auto t0 = std::chrono::steady_clock::now();
                run();
                const std::chrono::duration<double> d = std::chrono::steady_clock::now() - t0;
                best[i] = std::min(best[i], d.count() / paths * 1e6);
            };
            qm::PricingSettings set;
            set.mc_paths = paths;
            set.mc_seed = 1;
            set.mc_sampler = qm::SamplerKind::Sobol;
            set.mc_device = qm::ComputeDevice::Cpu;
            for (int k = 0; k < repeats; ++k)
            {
                timed(0, [&]
                      { (void)qm::simulate<Real>(written, *model<Real>(l), set); });
                timed(1, [&]
                      { (void)qm::simulate<Real>(real, *model<Real>(l), set); });
                timed(2, [&]
                      { (void)adjoint(smooth, l, kSpot, paths, 1, nullptr, nullptr); });
                timed(3, [&]
                      { (void)adjoint(pre, l, kSpot, paths, 1, nullptr, nullptr); });
            }
            std::printf("%-17s price: written %8.2f pre %8.2f ratio %5.2f | adjoint: site %8.2f pre %8.2f ratio %5.2f\n",
                        s.name.c_str(), best[0], best[1], best[1] / best[0], best[2], best[3], best[3] / best[2]);
        }
    }
} // namespace

int main(int argc, char **argv)
try
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 6)
        throw std::runtime_error("site|path|time <dir> <law> <steps> <paths> [<seeds or repeats>] [<threads>]");
    const std::string mode = argv[1], dir = argv[2];
    const int steps = std::atoi(argv[4]), paths = std::atoi(argv[5]);
    const int k = argc > 6 ? std::atoi(argv[6]) : (mode == "site" ? 16 : 5);
    const Law l = law(argv[3], steps);
    std::printf("\n== %s: %s, %d steps a year, %d paths\n", mode.c_str(), l.name.c_str(), l.heston ? steps : 0, paths);
    if (mode == "site")
        site(dir, l, paths, k, argc > 7 ? std::atoi(argv[7]) : 1);
    else if (mode == "path")
        path(dir, l, paths);
    else if (mode == "time")
        timing(dir, l, paths, k);
    else
        throw std::runtime_error("mode: site, path or time");
    return 0;
}
catch (const std::exception &e)
{
    std::fprintf(stderr, "%s\n", e.what());
    return 2;
}
