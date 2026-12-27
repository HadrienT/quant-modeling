// Issue #747: the analytic preintegration under rough Bergomi against the
// smoothed thresholds the website's greeks read there (the model has no closed
// form over its last step, so lastStepDigital's delta is zero). CPU, one
// thread. Results: benchmarks/results/2026-12-27-747-preintegration-rough.txt.
//
//   greeks <paths> <seeds>  per path, on the same draws: delta and the risks
//                           to xi0 (digital only, flat form), eta and rho:
//                           mean, error, variance, kurtosis; and the width's
//                           bias, smoothed - preintegrated, with its own error
//   price  <paths> <seeds>  prices less the hard script's on the same draws,
//                           and the +-1 % spot bump less the hard script's
//   time   <paths> <repeats>   microseconds a path, price and adjoint, and the
//                           errors those Sobol runs report
//
// The calibrated type: forward variance flat at 0.04, H 0.1, eta 1.9,
// rho -0.9, 252 steps a year, one year, r 5 %, q 2 %. Widths are the ramp's
// half-width in % of the spot, as the library's `# eps:`.

#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/equity/rough_bergomi_sim_model.hpp"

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
        bool one_date;
    };
    const std::vector<Product> kProducts = {
        {"digital", "2027-01-01\n    if spot() > 100 then pays 100 endIf\n", true},
        {"up-and-out", daily("    knockOutAbove(130)\n", "max(spot() - 100, 0)"), false},
        {"no-touch", daily("    knockOutBelow(80)\n    knockOutAbove(130)\n", "100"), false},
    };

    /// eps > 0: smoothed; 0: hard; < 0: preintegrated.
    constexpr double kHard = 0.0, kPre = -1.0;
    const std::vector<double> kWidths = {0.5, 1.0, 3.0};
    std::string writing(double eps)
    {
        if (eps == kHard)
            return "hard";
        if (eps < 0.0)
            return "pre";
        char b[16];
        std::snprintf(b, sizeof b, "eps %.1f", eps);
        return b;
    }

    template <class T>
    qm::ScriptedProduct<T> product(const Product &p, double eps)
    {
        qm::ScriptSettings s;
        s.preintegration = eps < 0.0;
        s.knock_outs_as_thresholds = eps >= 0.0;
        s.fuzzy = eps > 0.0;
        s.default_eps = eps > 0.0 ? eps : s.default_eps;
        return qm::ScriptedProduct<T>(p.script, qm::ValuationContext{qm::Date::from_iso("2026-01-01")}, s);
    }

    template <class T>
    qm::RoughBergomiSimModel<T> model(const Product &p, double spot = 100.0)
    {
        if (p.one_date) // the same paths, with xi0 a parameter
            return qm::RoughBergomiSimModel<T>(T(spot), T(0.05), T(0.02), T(0.04), T(1.9), T(-0.9), 0.1,
                                               std::size_t{252});
        return qm::RoughBergomiSimModel<T>(T(spot), T(0.05), T(0.02), qm::ForwardVarianceCurve{{1.0}, {0.04}}, T(1.9),
                                           T(-0.9), 0.1, 252);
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

    /// One writing of a product, path by path.
    template <class T>
    class Run
    {
      public:
        Run(const Product &p, double eps, double spot = 100.0)
            : product_(product<T>(p, eps)), model_(model<T>(p, spot))
        {
            model_.put_parameters_on_tape();
            if (eps < 0.0)
            {
                if (!qm::preintegrates(product_, model_))
                    std::abort();
                pre_.emplace(product_, model_, nullptr);
                return;
            }
            model_.init(product_.timeline(), product_.defline());
            qm::allocate_scenario(path_, product_.defline(), 1);
        }
        Run(const Run &) = delete;

        std::size_t dim() const { return model_.sim_dim(); }
        T operator()(const std::vector<double> &z)
        {
            if (pre_)
                return (*pre_)(z);
            model_.generate_path(z, path_);
            product_.payoffs(path_, out_);
            return out_.front();
        }
        const std::vector<T *> &parameters() const { return model_.parameters(); }

      private:
        qm::ScriptedProduct<T> product_;
        qm::RoughBergomiSimModel<T> model_;
        std::optional<qm::Preintegrator<T>> pre_;
        qm::Scenario<T> path_;
        std::vector<T> out_;
    };

    void greeks(long long paths, int seeds)
    {
        const struct
        {
            const char *name;
            std::size_t index;
        } risks[] = {{"delta", 0}, {"xi0", 3}, {"eta", 4}, {"rho", 5}};
        std::printf("%-11s %-6s %-8s %10s %9s %10s %9s | %10s %9s %8s\n", "product", "risk", "", "mean", "error",
                    "variance", "kurtosis", "bias", "error", "of mean");
        for (const Product &pr : kProducts)
        {
            std::vector<double> writings = {kPre};
            writings.insert(writings.end(), kWidths.begin(), kWidths.end());
            const std::size_t n = static_cast<std::size_t>(paths) * static_cast<std::size_t>(seeds);
            std::vector<double> reference(4 * n);
            struct Row
            {
                Moments m[4], bias[4];
            };
            std::vector<Row> rows(writings.size());
            for (std::size_t w = 0; w < writings.size(); ++w)
            {
                qm::aad::Tape &tape = *Number::tape;
                tape.rewind();
                Run<Number> run(pr, writings[w]);
                tape.mark();
                std::vector<double> z(run.dim());
                for (std::size_t k = 0; k < n; ++k)
                {
                    draw(z, 1 + k / static_cast<std::size_t>(paths), k % static_cast<std::size_t>(paths));
                    tape.rewind_to_mark();
                    tape.reset_adjoints_before_mark();
                    Number v = run(z);
                    v.propagate_to_mark();
                    Number::propagate_mark_to_start();
                    for (std::size_t j = 0; j < 4; ++j)
                    {
                        const double x = run.parameters()[risks[j].index]->adjoint();
                        if (!std::isfinite(x))
                            std::printf("not finite: %s, %s, path %zu\n", pr.name, risks[j].name, k);
                        if (w == 0)
                            reference[4 * k + j] = x;
                        rows[w].m[j].add(x);
                        rows[w].bias[j].add(x - reference[4 * k + j]);
                    }
                }
                tape.clear();
            }
            for (std::size_t j = 0; j < 4; ++j)
            {
                if (risks[j].index == 3 && !pr.one_date)
                    continue; // a curve is market data
                for (std::size_t w = 0; w < writings.size(); ++w)
                {
                    const Moments &m = rows[w].m[j], &b = rows[w].bias[j];
                    std::printf("%-11s %-6s %-8s %10.5f %9.5f %10.4g %9.4g", pr.name, risks[j].name,
                                writing(writings[w]).c_str(), m.mean(), m.error(), m.variance(), m.kurtosis());
                    if (w > 0)
                        std::printf(" | %10.5f %9.5f %7.1f%%", b.mean(), b.error(),
                                    100.0 * b.mean() / rows[0].m[j].mean());
                    std::printf("\n");
                }
            }
            std::fflush(stdout);
        }
    }

    void price(long long paths, int seeds)
    {
        std::printf("%-11s %-8s %10s %9s %10s | %10s %9s | %s\n", "product", "", "price", "error", "variance",
                    "less hard", "error", "z by seed | spot bump +-1 less hard's, error");
        for (const Product &pr : kProducts)
        {
            std::vector<double> writings = {kHard, kPre};
            writings.insert(writings.end(), kWidths.begin(), kWidths.end());
            std::vector<std::vector<double>> hard(3);
            for (const double w : writings)
            {
                Run<Real> at(pr, w), up(pr, w, 101.0), down(pr, w, 99.0);
                std::vector<double> z(at.dim());
                Moments m, difference, bump;
                std::string zs;
                for (int s = 0; s < seeds; ++s)
                {
                    Moments d;
                    for (long long k = 0; k < paths; ++k)
                    {
                        const std::size_t i = static_cast<std::size_t>(s) * static_cast<std::size_t>(paths) +
                                              static_cast<std::size_t>(k);
                        draw(z, 1001 + static_cast<std::uint64_t>(s), static_cast<std::uint64_t>(k));
                        const double v = at(z), slope = 0.5 * (up(z) - down(z));
                        if (w == kHard)
                            hard[0].push_back(v), hard[1].push_back(slope);
                        m.add(v), d.add(v - hard[0][i]), difference.add(v - hard[0][i]), bump.add(slope - hard[1][i]);
                    }
                    char b[16];
                    std::snprintf(b, sizeof b, " %5.2f", w == kHard ? 0.0 : d.mean() / d.error());
                    zs += b;
                }
                std::printf("%-11s %-8s %10.5f %9.5f %10.4g | %10.5f %9.5f |%s | %9.5f %9.5f\n", pr.name,
                            writing(w).c_str(), m.mean(), m.error(), m.variance(), difference.mean(),
                            difference.error(), zs.c_str(), bump.mean(), bump.error());
                std::fflush(stdout);
            }
        }
    }

    double seconds(const std::chrono::steady_clock::time_point &t0)
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    void timing(int paths, int repeats)
    {
        qm::PricingSettings s;
        s.mc_paths = paths;
        s.mc_seed = 747;
        s.mc_rng = qm::RngKind::Philox;
        s.mc_sampler = qm::SamplerKind::Sobol;
        s.mc_antithetic = false;
        s.mc_device = qm::ComputeDevice::Cpu;
        std::printf("us a path, the fastest of %d interleaved runs, one thread\n%-11s %-8s %8s %8s | %s\n", repeats,
                    "product", "", "price", "adjoint", "Sobol: price, error, delta, error");
        for (const Product &pr : kProducts)
        {
            const std::vector<double> writings = {kHard, kPre, 0.5, 1.0, 3.0};
            std::vector<double> best(writings.size(), 1e9), aad(writings.size(), 1e9);
            std::vector<std::string> sobol(writings.size());
            for (int k = 0; k < repeats; ++k)
                for (std::size_t w = 0; w < writings.size(); ++w)
                {
                    const auto p = product<Real>(pr, writings[w]);
                    auto m = model<Real>(pr);
                    auto t0 = std::chrono::steady_clock::now();
                    const qm::SimulationMCResult r = qm::simulate<Real>(p, m, s);
                    best[w] = std::min(best[w], seconds(t0) / paths * 1e6);
                    const auto q = product<Number>(pr, writings[w]);
                    auto n = model<Number>(pr);
                    t0 = std::chrono::steady_clock::now();
                    const qm::AADSimulResults a = qm::simulate_aad(q, n, static_cast<std::size_t>(paths), 747, qm::first_aad_payoff,
                                                                   qm::RngKind::Philox, qm::SamplerKind::Sobol);
                    aad[w] = std::min(aad[w], seconds(t0) / paths * 1e6);
                    char b[80];
                    std::snprintf(b, sizeof b, "%9.4f %8.4f %8.4f %8.4f", r.npv(), r.std_error(), a.risks[0],
                                  a.risk_std_errors[0]);
                    sobol[w] = b;
                }
            for (std::size_t w = 0; w < writings.size(); ++w)
                std::printf("%-11s %-8s %8.2f %8.2f | %s\n", pr.name, writing(writings[w]).c_str(), best[w], aad[w], sobol[w].c_str());
        }
    }
} // namespace

int main(int argc, char **argv)
{
    const std::string what = argc > 3 ? argv[1] : "";
    if (what == "greeks")
        greeks(std::atoll(argv[2]), std::atoi(argv[3]));
    else if (what == "price")
        price(std::atoll(argv[2]), std::atoi(argv[3]));
    else if (what == "time")
        timing(std::atoi(argv[2]), std::atoi(argv[3]));
    else
    {
        std::printf("usage: %s greeks|price <paths> <seeds> | time <paths> <repeats>\n", argv[0]);
        return 1;
    }
    return 0;
}
