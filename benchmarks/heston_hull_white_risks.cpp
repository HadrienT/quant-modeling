// The adjoint risks of Heston-Hull-White against central bumps of the pricing
// model on the same draws (issue #749): HestonHullWhiteAadModel in forward
// mode (its tape gives the same numbers, tests/testHestonHullWhiteAad.cpp),
// and the time of the tape against the price's.
//
//     build/qm_heston_hull_white_risks [paths=4000000] [threads=4] [bump scale=1]
//
// Two markets at one year: BENCHOP-SLV problem 3 with rates correlations
// (2 kappa theta / xi^2 = 0.04) and a fit of SPY's shape (0.25). A row per
// parameter: the adjoint, the bump, their paired difference in its own
// standard errors. The bumps are 1 % x scale of the parameter (0.1 % of the
// spot, whose h^2 term shows at 1 %).

#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/dual.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace quantModeling::dual
{
    template <int N>
    double to_double(const Dual<N> &x) // found by the model's calls
    {
        return x.v;
    }
} // namespace quantModeling::dual

using namespace quantModeling;
using scripting::ScriptModelSpec;

namespace
{
    constexpr int kParams = 12, kPayoffs = 4;
    using D = dual::Dual<kParams>;
    const char *const kPayoffNames[kPayoffs] = {"put 100", "call 120", "Asian call", "digital, 5 % spread"};

    ScriptModelSpec market(bool benchop)
    {
        ScriptModelSpec s;
        s.model = "heston_hull_white";
        s.spot = 100.0;
        s.dividend = 0.012;
        s.heston = benchop ? HestonParams{0.04, 0.5, 0.04, 1.0, -0.9} : HestonParams{0.0165, 3.05, 0.0535, 1.132, -0.76};
        s.hw_mean_reversion = benchop ? 0.08 : 0.05;
        s.hw_sigma = benchop ? 0.09 : 0.01;
        s.hw_rho = benchop ? -0.5 : 0.2;
        s.hw_rho_variance = benchop ? 0.5 : -0.2;
        for (const double t : {0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0})
        {
            s.curve_times.push_back(t);
            s.curve_dfs.push_back(std::exp(-(benchop ? 0.1 : 0.04 - 0.0005 * t) * t));
        }
        s.max_dt = 1.0 / 64.0; // the API's step
        s.curve_factor_basis.assign(s.curve_times.size(), 1.0);
        s.curve_factor_labels = {"curve_parallel"};
        s.curve_factor_mean_reversion = s.curve_factor_sigma = {0.0}; // the mean reversion's risk too
        return s;
    }

    ScriptModelSpec bumped(ScriptModelSpec s, int i, double h)
    {
        double *const field[kParams] = {&s.spot, &s.dividend, &s.heston.v0, &s.heston.kappa, &s.heston.theta,
                                        &s.heston.xi, &s.heston.rho, &s.hw_sigma, &s.hw_rho, &s.hw_rho_variance,
                                        nullptr, &s.hw_mean_reversion};
        if (field[i])
            *field[i] += h;
        else
            for (std::size_t j = 0; j < s.curve_times.size(); ++j)
                s.curve_dfs[j] *= std::exp(-h * s.curve_times[j]);
        return s;
    }

    template <class Path, class T>
    void payoffs(const Path &path, T *out)
    {
        const auto positive = [](const T &x)
        { return x > 0.0 ? x : T(0.0); };
        const std::size_t n = path.size();
        const T &S = path[n - 1].spots[0];
        const T df = 1.0 / path[n - 1].numeraire;
        T mean(0.0);
        for (const auto &sample : path)
            mean += sample.spots[0] / static_cast<double>(n);
        T step = (S - 97.5) / 5.0;
        step = step > 1.0 ? T(1.0) : positive(step);
        out[0] = positive(T(100.0 - S)) * df;
        out[1] = positive(T(S - 120.0)) * df;
        out[2] = positive(T(mean - 100.0)) * df;
        out[3] = 100.0 * step * df;
    }

    /// Per payoff and parameter: sums of the adjoint, its square, the bump,
    /// its square, their difference, its square.
    struct Sums
    {
        double q[kPayoffs][kParams][6] = {};
    };

    void against_bumps(const ScriptModelSpec &spec, const char *name, long paths, int threads, double scale)
    {
        const double size[kParams] = {0.1 * spec.spot, 0.1, spec.heston.v0, spec.heston.kappa, spec.heston.theta,
                                      spec.heston.xi, 0.1, spec.hw_sigma, 0.1, 0.1, 0.1, 0.1};
        const TimeLine dates{0.25, 0.5, 0.75, 1.0};
        const std::vector<SampleDef> defs(dates.size());
        std::vector<Sums> sums(static_cast<std::size_t>(threads));
        std::vector<std::string> labels;
        {
            const auto m = scripting::make_script_model<aad::Number>(spec);
            labels = m->parameter_labels();
        }
        std::vector<std::thread> workers;
        for (int w = 0; w < threads; ++w)
            workers.emplace_back(
                [&, w]
                {
                    const auto model = scripting::make_script_model<D>(spec);
                    for (int i = 0; i < kParams; ++i)
                        model->parameters()[static_cast<std::size_t>(i)]->d[i] = 1.0;
                    model->init(dates, defs);
                    std::vector<std::unique_ptr<ISimulationModel<Real>>> up, down;
                    for (int i = 0; i < kParams; ++i)
                    {
                        const double h = 0.01 * scale * size[i];
                        up.push_back(scripting::make_script_model<Real>(bumped(spec, i, h)));
                        down.push_back(scripting::make_script_model<Real>(bumped(spec, i, -h)));
                        up.back()->init(dates, defs);
                        down.back()->init(dates, defs);
                    }
                    std::mt19937_64 gen(static_cast<std::uint64_t>(1000 + w));
                    std::normal_distribution<double> gauss;
                    std::vector<double> z(model->sim_dim());
                    Scenario<D> pd(dates.size());
                    Scenario<Real> pr(dates.size());
                    Sums &s = sums[static_cast<std::size_t>(w)];
                    for (long path = 0; path < paths / threads; ++path)
                    {
                        for (double &x : z)
                            x = gauss(gen);
                        model->generate_path(z, pd);
                        D ad[kPayoffs];
                        payoffs(pd, ad);
                        double score[kParams] = {};
                        if (model->has_path_score())
                            model->add_path_score(score);
                        for (int i = 0; i < kParams; ++i)
                        {
                            double u[kPayoffs], d[kPayoffs];
                            up[static_cast<std::size_t>(i)]->generate_path(z, pr);
                            payoffs(pr, u);
                            down[static_cast<std::size_t>(i)]->generate_path(z, pr);
                            payoffs(pr, d);
                            for (int k = 0; k < kPayoffs; ++k)
                            {
                                const double a = ad[k].d[i] + ad[k].v * score[i], b = (u[k] - d[k]) / (0.02 * scale * size[i]);
                                double *q = s.q[k][i];
                                q[0] += a, q[1] += a * a, q[2] += b, q[3] += b * b, q[4] += a - b, q[5] += (a - b) * (a - b);
                            }
                        }
                    }
                });
        for (std::thread &t : workers)
            t.join();
        const double n = static_cast<double>(paths / threads * threads);
        std::printf("%s, %.0f paths\n", name, n);
        for (int k = 0; k < kPayoffs; ++k)
        {
            std::printf("  %-20s %12s %10s %12s %10s %12s %8s\n", kPayoffNames[k], "adjoint", "s.e.", "bump", "s.e.",
                        "difference", "in s.e.");
            for (int i = 0; i < kParams; ++i)
            {
                double q[6] = {};
                for (const Sums &s : sums)
                    for (int c = 0; c < 6; ++c)
                        q[c] += s.q[k][i][c] / n;
                const auto se = [&](int c)
                { return std::sqrt(std::max(q[c + 1] - q[c] * q[c], 0.0) / n); };
                std::printf("  %-20s %12.5f %10.5f %12.5f %10.5f %12.6f %8.2f\n", labels[static_cast<std::size_t>(i)].c_str(),
                            q[0], se(0), q[2], se(2), q[4], q[4] / se(4));
            }
        }
        std::fflush(stdout);
    }

    void timings(const ScriptModelSpec &spec, int threads)
    {
        ThreadPool pool;
        pool.start(static_cast<std::size_t>(threads - 1));
        const Date today = Date::from_iso("2024-06-03");
        for (const int years : {1, 5})
        {
            const std::string script = (today + 365 * years).to_iso() + "\n    pays max(spot() - 100, 0)\n";
            double best[2] = {1e300, 1e300};
            for (int repeat = 0; repeat < 3; ++repeat)
                for (const int adjoint : {0, 1})
                {
                    const auto t0 = std::chrono::steady_clock::now();
                    if (adjoint)
                    {
                        ScriptedProduct<aad::Number> product(script, ValuationContext{today});
                        const auto model = scripting::make_script_model<aad::Number>(spec);
                        simulate_aad(product, *model, 50000, 1, first_aad_payoff, RngKind::Philox, SamplerKind::Sobol,
                                     nullptr, &pool);
                    }
                    else
                    {
                        ScriptedProduct<Real> product(script, ValuationContext{today});
                        const auto model = scripting::make_script_model<Real>(spec);
                        PricingSettings s;
                        s.mc_paths = 50000;
                        s.mc_rng = RngKind::Philox;
                        s.mc_sampler = SamplerKind::Sobol;
                        simulate_script(product, *model, s, &pool);
                    }
                    best[adjoint] = std::min(
                        best[adjoint], std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
                }
            std::printf("European call, %d y, 50,000 paths, %d threads: price %.2f s, adjoint %.2f s\n", years, threads,
                        best[0], best[1]);
        }
    }
} // namespace

int main(int argc, char **argv)
{
    const long paths = argc > 1 ? std::atol(argv[1]) : 4000000;
    const int threads = argc > 2 ? std::atoi(argv[2]) : 4;
    const double scale = argc > 3 ? std::atof(argv[3]) : 1.0;
    timings(market(false), 2);
    against_bumps(market(true), "BENCHOP-SLV 3, rho_{S,r} -0.5, rho_{v,r} 0.5", paths, threads, scale);
    against_bumps(market(false), "SPY's shape, rho_{S,r} 0.2, rho_{v,r} -0.2", paths, threads, scale);
    return 0;
}
