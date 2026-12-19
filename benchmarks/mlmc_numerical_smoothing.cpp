// Issue #748: numerical smoothing (Bayer, Ben Hammouda & Tempone,
// arxiv-2003.05708; engines/mc/numerical_smoothing.hpp) as the level
// estimator of the library's multilevel runs, against the conditioned
// writings (knockOutAbove / Below, lastStepDigital, the coarse path
// conditioned on the fine one) on the same draws.
//
//   qm_mlmc_numerical_smoothing_bench mlmc  [paths/level] [finest] [threads] [filter] [seed] [first level]
//   qm_mlmc_numerical_smoothing_bench mlqmc [points/replicate] [finest] [threads] [filter] [seed] [first level]
//   qm_mlmc_numerical_smoothing_bench time  [paths/level] [finest] [repeats] [filter]
//
// mlmc:  i.i.d. draws. Per level, both estimators' variance, the kurtosis,
//        the paired difference of their means in standard errors (z), and the
//        smoothed sample's path evaluations; beta over the corrections and
//        the multilevel cost (sum_l sqrt(V_l C_l))^2 in model steps. None of
//        these depends on the machine's load.
// mlqmc: 32 digitally shifted Sobol replicates (MlqmcSettings), V_l the
//        variance per point; the two estimates are compared through their
//        replicates' errors.
// time:  one thread, the time of a sample per level (the least of `repeats`
//        runs) and the multilevel cost in seconds: an idle machine only.
//
// The skewed 5 x 3 surface of qm_mlmc_conditional_bench, level 0 daily for
// the barriers and the digital; log-Euler, then Milstein before the dates.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/mlmc.hpp"
#include "quantModeling/engines/mc/mlqmc.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/utils/rng.hpp"
#include "quantModeling/utils/thread_pool.hpp"

namespace qm = quantModeling;

namespace
{
    struct Case
    {
        const char *name, *script;
    };
    const Case kCases[] = {
        {"digital K=100 pays 100", "2027-01-01\n    pays 100 * lastStepDigital(100)\n"},
        {"up-and-out call K=100 B=130, daily closes",
         "schedule(2026-01-02, 2026-12-31, 1D, US, F)\n    knockOutAbove(130)\n"
         "2027-01-01\n    knockOutAbove(130)\n    pays max(spot() - 100, 0)\n"},
        {"double knock-out call K=100, 80-130, daily closes",
         "schedule(2026-01-02, 2026-12-31, 1D, US, F)\n    knockOutBelow(80)\n    knockOutAbove(130)\n"
         "2027-01-01\n    knockOutBelow(80)\n    knockOutAbove(130)\n    pays max(spot() - 100, 0)\n"},
        {"double no-touch 80-130 pays 100, daily closes",
         "schedule(2026-01-02, 2026-12-31, 1D, US, F)\n    knockOutBelow(80)\n    knockOutAbove(130)\n"
         "2027-01-01\n    knockOutBelow(80)\n    knockOutAbove(130)\n    pays 100\n"},
    };

    qm::LocalVolSimModel<qm::Real> surface(bool before)
    {
        qm::LocalVolSimModel<qm::Real> m(100.0, 0.05, 0.02, {50.0, 80.0, 100.0, 120.0, 200.0}, {0.0, 0.5, 2.0},
                                         {0.80, 0.70, 0.60, 0.45, 0.40, 0.35, 0.25, 0.24, 0.22, 0.16, 0.15, 0.14,
                                          0.10, 0.10, 0.10},
                                         1.0 / 252.0);
        m.set_milstein_before_dates(before);
        return m;
    }

    // The sums of one level on one stream.
    struct Sums
    {
        double n = 0, x[5] = {}, c[5] = {}, d[3] = {}, evaluations = 0, tangents = 0, steps = 0, samples = 0;
        void add(double smooth, double cond)
        {
            double px = 1.0, pc = 1.0;
            for (int k = 1; k <= 4; ++k)
                px *= smooth, pc *= cond, x[k] += px, c[k] += pc;
            const double diff = smooth - cond;
            n += 1, d[1] += diff, d[2] += diff * diff;
        }
        void add(const Sums &o)
        {
            for (int k = 0; k < 5; ++k)
                x[k] += o.x[k], c[k] += o.c[k];
            n += o.n, d[1] += o.d[1], d[2] += o.d[2];
            evaluations += o.evaluations, tangents += o.tangents, steps += o.steps, samples += o.samples;
        }
    };
    double variance(const double *s, double n)
    {
        const double m = s[1] / n;
        return (s[2] / n - m * m) * n / (n - 1);
    }
    double kurtosis(const double *s, double n)
    {
        const double m = s[1] / n, v = s[2] / n - m * m;
        return (s[4] / n - 4 * m * s[3] / n + 6 * m * m * s[2] / n - 3 * m * m * m * m) / (v * v);
    }
    double beta(const std::vector<double> &v)
    {
        return -qm::mlmc_detail::log2_slope(v, 0.0);
    }
    double cost(const std::vector<double> &v, const std::vector<double> &c)
    {
        double s = 0.0;
        for (std::size_t l = 0; l < v.size(); ++l)
            s += std::sqrt(v[l] * c[l]);
        return s * s;
    }
} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "mlmc";
    const long long n = argc > 2 ? std::atoll(argv[2]) : (mode == "mlqmc" ? 4096 : 100000);
    const int finest = argc > 3 ? std::atoi(argv[3]) : 4;
    const int last = argc > 4 ? std::atoi(argv[4]) : (mode == "time" ? 3 : 6);
    const std::string only = argc > 5 ? argv[5] : "";
    const std::uint64_t seed = argc > 6 ? std::strtoull(argv[6], nullptr, 10) : 748;
    const int coarsest = argc > 7 ? std::atoi(argv[7]) : 0; // to check one level again
    if (mode != "mlmc" && mode != "mlqmc" && mode != "time")
    {
        std::fprintf(stderr, "mode: mlmc, mlqmc or time\n");
        return 2;
    }
    const qm::ValuationContext ctx{qm::Date::from_iso("2026-01-01")};
    qm::ScriptSettings smoothing;
    smoothing.numerical_smoothing = true;
    qm::ThreadPool pool; // with the calling thread, `last` of them
    if (mode != "time" && last > 1)
        pool.start(static_cast<std::size_t>(last - 1));

    // Each product and scheme draws its own streams: the z are independent.
    std::uint64_t run = 0;
    for (const Case &c : kCases)
        for (const bool before : {false, true})
        {
            ++run;
            const std::string title = std::string(c.name) + ", " + (before ? "Milstein before the dates" : "log-Euler");
            if (!only.empty() && title.find(only) == std::string::npos)
                continue;
            const qm::ScriptedProduct<qm::Real> cond(c.script, ctx), smooth(c.script, ctx, smoothing);
            const auto model = surface(before);
            std::printf("\n### %s (%s, %lld a level)\n", title.c_str(), mode.c_str(), n);
            std::vector<double> vs, vc, cs, cc;

            if (mode == "mlmc")
            {
                std::printf("%-5s %11s %11s %6s %7s %11s %6s %9s %9s %10s\n", "level", "V cond", "V smooth", "k cond",
                            "k smth", "smth-cond", "z", "evals", "tangents", "E smooth");
                double diff = 0.0, diff_var = 0.0, value = 0.0, value_var = 0.0;
                for (int l = coarsest; l <= finest; ++l)
                {
                    // 50 streams, folded in order: the same numbers on any
                    // number of threads.
                    constexpr std::size_t kStreams = 50;
                    std::vector<Sums> part(kStreams);
                    double cond_cost = 0.0;
                    qm::run_in_chunks(&pool, kStreams, 1,
                                      [&](std::size_t first, std::size_t end)
                                      {
                                          for (std::size_t s = first; s < end; ++s)
                                          {
                                              qm::mlmc_detail::LevelSampler a(cond, model, l, 1), b(smooth, model, l, 1);
                                              Pcg32 rng(seed, 100000 * run + 1000 * static_cast<std::uint64_t>(l) + s);
                                              NormalBoxMuller bm;
                                              for (long long p = 0; p < n / static_cast<long long>(kStreams); ++p)
                                              {
                                                  for (double &z : a.draws())
                                                      z = bm(rng);
                                                  b.draws() = a.draws();
                                                  part[s].add(b.evaluate(), a.evaluate());
                                              }
                                              const qm::SmoothingWork *w = b.smoothing_work();
                                              part[s].evaluations = static_cast<double>(w->paths);
                                              part[s].tangents = static_cast<double>(w->tangents);
                                              part[s].samples = static_cast<double>(w->samples);
                                              part[s].steps = b.cost() * static_cast<double>(w->samples);
                                              if (s == 0)
                                                  cond_cost = a.cost();
                                          }
                                      });
                    Sums all;
                    for (const Sums &s : part)
                        all.add(s);
                    const double d = all.d[1] / all.n, dv = variance(all.d, all.n) / all.n;
                    vs.push_back(variance(all.x, all.n)), vc.push_back(variance(all.c, all.n));
                    cs.push_back(all.steps / all.samples), cc.push_back(cond_cost);
                    diff += d, diff_var += dv;
                    value += all.x[1] / all.n, value_var += vs.back() / all.n;
                    std::printf("%-5d %11.4e %11.4e %6.0f %7.1f %11.3e %6.2f %9.2f %9.2f %10.6f\n", l, vc.back(),
                                vs.back(), kurtosis(all.c, all.n), kurtosis(all.x, all.n), d, d / std::sqrt(dv),
                                all.evaluations / all.samples, all.tangents / all.samples, all.x[1] / all.n);
                }
                std::printf("sum: smoothed %.6f +- %.6f, smoothed - conditioned %.3e, z %.2f\n", value,
                            std::sqrt(value_var), diff, diff / std::sqrt(diff_var));
                std::printf("beta: conditioned %.2f, smoothed %.2f; cost in steps: conditioned %.4g, smoothed %.4g "
                            "(conditioned / smoothed %.2f)\n",
                            beta(vc), beta(vs), cost(vc, cc), cost(vs, cs), cost(vc, cc) / cost(vs, cs));
            }
            else if (mode == "mlqmc")
            {
                qm::MlqmcSettings s;
                if (argc > 6)
                    s.seed = seed;
                std::printf("%-5s %11s %11s %11s %6s %12s %12s\n", "level", "V cond", "V smooth", "smth-cond", "z",
                            "steps cond", "steps smth");
                double diff = 0.0, diff_var = 0.0;
                for (int l = coarsest; l <= finest; ++l)
                {
                    qm::mlqmc_detail::QmcLevel a(cond, model, l, s, &pool), b(smooth, model, l, s, &pool);
                    a.add(n), b.add(n);
                    const double points = static_cast<double>(n) * s.replicates;
                    const double d = b.mean() - a.mean(), dv = a.estimator_variance() + b.estimator_variance();
                    vc.push_back(a.estimator_variance() * points), vs.push_back(b.estimator_variance() * points);
                    cc.push_back(a.cost()), cs.push_back(b.cost());
                    diff += d, diff_var += dv;
                    std::printf("%-5d %11.4e %11.4e %11.3e %6.2f %12.0f %12.0f\n", l, vc.back(), vs.back(), d,
                                d / std::sqrt(dv), cc.back(), cs.back());
                }
                std::printf("sum: smoothed - conditioned %.3e, z %.2f\n", diff, diff / std::sqrt(diff_var));
                std::printf("beta: conditioned %.2f, smoothed %.2f; cost in steps: conditioned %.4g, smoothed %.4g "
                            "(conditioned / smoothed %.2f)\n",
                            beta(vc), beta(vs), cost(vc, cc), cost(vs, cs), cost(vc, cc) / cost(vs, cs));
            }
            else
            {
                std::printf("%-5s %14s %14s %8s\n", "level", "us cond", "us smoothed", "ratio");
                for (int l = 0; l <= finest; ++l)
                {
                    double t[2] = {1e300, 1e300};
                    for (int which = 0; which < 2; ++which)
                        for (int r = 0; r < last; ++r)
                        {
                            qm::mlmc_detail::LevelSampler sampler(which ? smooth : cond, model, l, 1);
                            qm::MlmcLevel acc;
                            const auto t0 = std::chrono::steady_clock::now();
                            sampler.run(n, acc);
                            t[which] = std::min(
                                t[which], std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() /
                                              static_cast<double>(n));
                            if (r == 0)
                                (which ? vs : vc).push_back(acc.variance());
                        }
                    cc.push_back(t[0]), cs.push_back(t[1]);
                    std::printf("%-5d %14.2f %14.2f %8.1f\n", l, 1e6 * t[0], 1e6 * t[1], t[1] / t[0]);
                }
                std::printf("multilevel cost in seconds (variance 1): conditioned %.4g, smoothed %.4g "
                            "(conditioned / smoothed %.2f)\n",
                            cost(vc, cc), cost(vs, cs), cost(vc, cc) / cost(vs, cs));
            }
        }
    return 0;
}
