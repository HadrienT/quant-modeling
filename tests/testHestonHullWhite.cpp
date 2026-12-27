#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_exact.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_h1.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/hybrid/heston_hull_white_sim_model.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "quantModeling/aad/number.hpp"
#include "support/heston_lewis_oracle.hpp"
#include "support/short_rate_oracle.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <random>
#include <thread>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Heston-Hull-White as a script model (issue #519):
// models/hybrid/heston_hull_white_sim_model.hpp.
namespace quantModeling
{
    namespace
    {
        namespace orc = test_support::rates;
        using scripting::make_script_model;
        using scripting::ScriptModelSpec;

        const Date kToday = Date::from_iso("2024-06-03");

        double years(const Date &d)
        {
            return (d - kToday) / 365.0;
        }

        /// An upward-sloping curve (continuously compounded zero rates 3 % to 4.5 %).
        std::vector<double> curve_times()
        {
            return {0.5, 1, 2, 3, 5, 7, 10, 15, 20};
        }
        std::vector<double> curve_dfs()
        {
            std::vector<double> out;
            for (double t : curve_times())
                out.push_back(std::exp(-(0.03 + 0.0015 * std::min(t, 10.0)) * t));
            return out;
        }

        /// BENCHOP-SLV problem 3 (von Sydow et al. 2019, Table A7): Vasicek
        /// rates (a = 0.08, b = 0.10, sigma = 0.09, r0 = 0.10), here as
        /// Hull-White fitted to the Vasicek curve on quarterly pillars --
        /// the same short-rate law, so the same prices.
        ScriptModelSpec benchop(double spot, double max_dt)
        {
            ScriptModelSpec s;
            s.model = "heston_hull_white";
            s.spot = spot;
            s.heston = HestonParams{0.04, 0.5, 0.04, 1.0, -0.9};
            s.hw_mean_reversion = 0.08;
            s.hw_sigma = 0.09;
            for (int i = 1; i <= 80; ++i)
            {
                s.curve_times.push_back(0.25 * i);
                s.curve_dfs.push_back(orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 0.25 * i));
            }
            s.max_dt = max_dt;
            return s;
        }

        ScriptModelSpec hybrid(double rho_sr, double rho_vr, double xi = 0.5, double hw_sigma = 0.012)
        {
            ScriptModelSpec s;
            s.model = "heston_hull_white";
            s.spot = 100.0;
            s.dividend = 0.01;
            s.heston = HestonParams{0.04, 1.5, 0.04, xi, -0.5};
            s.hw_mean_reversion = 0.05;
            s.hw_sigma = hw_sigma;
            s.hw_rho = rho_sr;
            s.hw_rho_variance = rho_vr;
            s.curve_times = curve_times();
            s.curve_dfs = curve_dfs();
            s.max_dt = 1.0 / 12.0;
            return s;
        }

        SimulationMCResult run(const std::string &script, const ScriptModelSpec &spec, int paths,
                               bool control_variate = true, int seed = 3)
        {
            ScriptedProduct<Real> product(script, ValuationContext{kToday});
            auto model = make_script_model<Real>(spec);
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = seed;
            s.mc_control_variate = control_variate;
            ThreadPool pool;
            pool.start(7); // eight threads with the caller
            return simulate<Real>(product, *model, s, &pool);
        }

        std::string call(const Date &T, double K)
        {
            return T.to_iso() + "\n    pays max(spot() - " + std::to_string(K) + ", 0)\n";
        }

        std::string put(const Date &T, double K)
        {
            return T.to_iso() + "\n    pays max(" + std::to_string(K) + " - spot(), 0)\n";
        }

        /// A mean and its standard error.
        struct Estimate
        {
            double mean = 0.0, se = 0.0;
        };

        /// The mean of x with control variates y of known mean 0, by the
        /// in-sample regression (its bias is O(1/n)).
        class ControlledMean
        {
          public:
            static constexpr int kCv = 4;
            void add(double x, const std::array<double, kCv> &y)
            {
                n_ += 1.0, x_ += x, xx_ += x * x;
                for (int i = 0; i < kCv; ++i)
                {
                    y_[i] += y[i], xy_[i] += x * y[i];
                    for (int j = 0; j < kCv; ++j)
                        yy_[i][j] += y[i] * y[j];
                }
            }
            void merge(const ControlledMean &o)
            {
                n_ += o.n_, x_ += o.x_, xx_ += o.xx_;
                for (int i = 0; i < kCv; ++i)
                {
                    y_[i] += o.y_[i], xy_[i] += o.xy_[i];
                    for (int j = 0; j < kCv; ++j)
                        yy_[i][j] += o.yy_[i][j];
                }
            }
            Estimate plain() const
            {
                const double m = x_ / n_;
                return {m, std::sqrt(std::max(xx_ / n_ - m * m, 0.0) / n_)};
            }
            Estimate controlled() const
            {
                const double m = x_ / n_;
                double my[kCv], a[kCv][kCv], b[kCv];
                for (int i = 0; i < kCv; ++i)
                    my[i] = y_[i] / n_;
                for (int i = 0; i < kCv; ++i)
                {
                    b[i] = xy_[i] / n_ - m * my[i];
                    for (int j = 0; j < kCv; ++j)
                        a[i][j] = yy_[i][j] / n_ - my[i] * my[j];
                }
                // The covariance is positive semi-definite: elimination
                // without pivoting, a control whose variance left is nil
                // (constant, or a combination of the others: e.g. the
                // discount factor's when no draw of the rates depends on
                // the variance) dropped with a zero coefficient.
                double l[kCv][kCv], r[kCv], c[kCv] = {};
                bool used[kCv];
                std::copy(&a[0][0], &a[0][0] + kCv * kCv, &l[0][0]);
                std::copy(b, b + kCv, r);
                for (int k = 0; k < kCv; ++k)
                {
                    used[k] = a[k][k] > 1e-24 && l[k][k] > 1e-10 * a[k][k]; // sd > 1e-12
                    if (!used[k])
                        continue;
                    for (int i = k + 1; i < kCv; ++i)
                    {
                        const double f = l[i][k] / l[k][k];
                        for (int j = k; j < kCv; ++j)
                            l[i][j] -= f * l[k][j];
                        r[i] -= f * r[k];
                    }
                }
                for (int k = kCv - 1; k >= 0; --k)
                {
                    if (!used[k])
                        continue;
                    double s = r[k];
                    for (int j = k + 1; j < kCv; ++j)
                        s -= l[k][j] * c[j];
                    c[k] = s / l[k][k];
                }
                double mean = m, var = xx_ / n_ - m * m;
                for (int i = 0; i < kCv; ++i)
                    mean -= c[i] * my[i], var -= c[i] * b[i];
                return {mean, std::sqrt(std::max(var, 0.0) / n_)};
            }

          private:
            double n_ = 0.0, x_ = 0.0, xx_ = 0.0;
            double y_[kCv] = {}, xy_[kCv] = {}, yy_[kCv][kCv] = {};
        };

        /// The model of `spec` at step max_dt, initialised on {T}.
        std::unique_ptr<ISimulationModel<Real>> terminal_model(const ScriptModelSpec &spec, double T)
        {
            auto model = make_script_model<Real>(spec);
            model->init({T}, std::vector<SampleDef>(1));
            return model;
        }

        /// The scheme's draws for Rao-Blackwellised estimates: blocks of
        /// paths, each with its own generator, run on up to eight threads and
        /// summed in block order, so that the result does not depend on the
        /// thread count. f(block, paths, acc) adds one block's paths to its
        /// `outputs` accumulators.
        template <class F>
        std::vector<ControlledMean> in_blocks(int log2_paths, std::size_t outputs, F f)
        {
            constexpr int kBlocks = 64;
            const long long per_block = (1LL << log2_paths) / kBlocks;
            std::vector<std::vector<ControlledMean>> acc(kBlocks, std::vector<ControlledMean>(outputs));
            const unsigned threads = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
            std::vector<std::thread> pool;
            for (unsigned t = 0; t < threads; ++t)
                pool.emplace_back(
                    [&, t]
                    {
                        for (int b = static_cast<int>(t); b < kBlocks; b += static_cast<int>(threads))
                            f(b, per_block, acc[static_cast<std::size_t>(b)]);
                    });
            for (auto &th : pool)
                th.join();
            std::vector<ControlledMean> total(outputs);
            for (const auto &block : acc)
                for (std::size_t i = 0; i < outputs; ++i)
                    total[i].merge(block[i]);
            return total;
        }

        /// What the controls read from one conditional law: the conditional
        /// deflated spot and discount factor, V_T and the trapezoid of int v.
        std::array<double, 4> control_values(const HestonHullWhiteSimModel::ConditionalLaw &law, double s0)
        {
            return {s0 * std::exp(law.mean_y + 0.5 * law.var_y), law.discount * std::exp(law.mean_z + 0.5 * law.var_z),
                    law.variance, law.integrated_variance};
        }

        /// The controls' exact means on the model's grid: S0 e^{-qT} (the
        /// deflated spot is a martingale of the scheme), P(0, T), E[V_T]
        /// (QE matches the conditional mean), the trapezoid of E[v_t].
        std::array<double, 4> control_means(const HestonHullWhiteSimModel &m, const ScriptModelSpec &spec, double T)
        {
            const auto Ev = [&](double t)
            { return spec.heston.theta + (spec.heston.v0 - spec.heston.theta) * std::exp(-spec.heston.kappa * t); };
            double trap = 0.0, prev = 0.0;
            for (const double t : m.sim_timeline())
                trap += 0.5 * (Ev(prev) + Ev(t)) * (t - prev), prev = t;
            double spot = 0.0;
            m.deflated_spot_mean(0, T, spot);
            return {spot, m.rates().discount().discount(T), Ev(T), trap};
        }

        /// The option at T (call or put, strike K) on the scheme at step
        /// spec.max_dt, Rao-Blackwellised given the variance's draws
        /// (HestonHullWhiteSimModel::conditional_option, issue 722), with
        /// the four controls of known mean: the same expectation as a full
        /// simulation of the scheme, a fraction of its variance.
        Estimate conditional_price(const ScriptModelSpec &spec, double T, double K, bool is_call, int log2_paths,
                                   unsigned seed)
        {
            const auto owner = terminal_model(spec, T);
            const auto &m = dynamic_cast<const HestonHullWhiteSimModel &>(*owner);
            const auto known = control_means(m, spec, T);
            const std::size_t n = m.sim_timeline().size();
            return in_blocks(log2_paths, 1,
                             [&](int b, long long paths, std::vector<ControlledMean> &acc)
                             {
                                 std::mt19937_64 rng(seed * 1000003ULL + static_cast<unsigned long long>(b));
                                 std::normal_distribution<double> N;
                                 std::vector<double> z(n);
                                 for (long long p = 0; p < paths; ++p)
                                 {
                                     for (double &x : z)
                                         x = N(rng);
                                     const auto law = m.conditional_terminal_law(z);
                                     const auto c = control_values(law, spec.spot);
                                     acc[0].add(m.conditional_option(law, K, is_call),
                                                {c[0] - known[0], c[1] - known[1], c[2] - known[2], c[3] - known[3]});
                                 }
                             })[0]
                .controlled();
        }

        /// Price differences between the steps dts (decreasing, each a
        /// whole multiple of the last) on coupled draws: the last level's
        /// draws drive it, a coarser step's draw is the normalised sum of
        /// the finer ones it spans. Rao-Blackwellised and controlled as
        /// conditional_price. Returns P(dts[i]) - P(dts[i + 1]) (successive
        /// levels) or P(dts[i]) - P(dts.back()) (against the finest), for
        /// every i but the last.
        std::vector<Estimate> coupled_differences(ScriptModelSpec spec, double T, const std::vector<double> &dts,
                                                  double K, bool is_call, int log2_paths, unsigned seed,
                                                  bool against_finest)
        {
            const std::size_t L = dts.size();
            std::vector<std::unique_ptr<ISimulationModel<Real>>> owners;
            std::vector<const HestonHullWhiteSimModel *> models;
            std::vector<std::array<double, 4>> known;
            for (const double dt : dts)
            {
                spec.max_dt = dt;
                owners.push_back(terminal_model(spec, T));
                models.push_back(&dynamic_cast<const HestonHullWhiteSimModel &>(*owners.back()));
                known.push_back(control_means(*models.back(), spec, T));
            }
            const std::size_t nf = models.back()->sim_timeline().size();
            std::vector<std::size_t> ratio(L);
            for (std::size_t l = 0; l < L; ++l)
            {
                const std::size_t n = models[l]->sim_timeline().size();
                EXPECT_EQ(nf % n, 0u) << "dt=" << dts[l];
                ratio[l] = nf / n;
            }
            std::vector<ControlledMean> acc = in_blocks(
                log2_paths, L - 1,
                [&](int b, long long paths, std::vector<ControlledMean> &out)
                {
                    std::mt19937_64 rng(seed * 1000003ULL + static_cast<unsigned long long>(b));
                    std::normal_distribution<double> N;
                    std::vector<std::vector<double>> z(L);
                    for (std::size_t l = 0; l < L; ++l)
                        z[l].resize(nf / ratio[l]);
                    std::vector<double> price(L);
                    std::vector<std::array<double, 4>> ctl(L);
                    for (long long p = 0; p < paths; ++p)
                    {
                        for (double &x : z[L - 1])
                            x = N(rng);
                        for (std::size_t l = 0; l < L; ++l)
                        {
                            if (l + 1 < L)
                            {
                                const double norm = 1.0 / std::sqrt(static_cast<double>(ratio[l]));
                                for (std::size_t k = 0; k < z[l].size(); ++k)
                                {
                                    double sum = 0.0;
                                    for (std::size_t j = 0; j < ratio[l]; ++j)
                                        sum += z[L - 1][k * ratio[l] + j];
                                    z[l][k] = sum * norm;
                                }
                            }
                            const auto law = models[l]->conditional_terminal_law(z[l]);
                            price[l] = models[l]->conditional_option(law, K, is_call);
                            ctl[l] = control_values(law, spec.spot);
                            for (std::size_t i = 0; i < 4; ++i)
                                ctl[l][i] -= known[l][i];
                        }
                        for (std::size_t l = 0; l + 1 < L; ++l)
                        {
                            const std::size_t f = against_finest ? L - 1 : l + 1;
                            std::array<double, 4> y{};
                            for (std::size_t i = 0; i < 4; ++i)
                                y[i] = ctl[l][i] - ctl[f][i];
                            out[l].add(price[l] - price[f], y);
                        }
                    }
                });
            std::vector<Estimate> result;
            for (const ControlledMean &a : acc)
                result.push_back(a.controlled());
            return result;
        }

        /// The least-squares slope of log |d| against log dt.
        double log_log_slope(const std::vector<double> &dts, const std::vector<double> &d)
        {
            const double n = static_cast<double>(dts.size());
            double mx = 0.0, my = 0.0;
            for (std::size_t i = 0; i < dts.size(); ++i)
                mx += std::log(dts[i]) / n, my += std::log(std::abs(d[i])) / n;
            double sxy = 0.0, sxx = 0.0;
            for (std::size_t i = 0; i < dts.size(); ++i)
            {
                const double x = std::log(dts[i]) - mx;
                sxy += x * (std::log(std::abs(d[i])) - my), sxx += x * x;
            }
            return sxy / sxx;
        }

        // Path counts of the Rao-Blackwellised tests (issue 733), log2.
        constexpr int kPathsBenchop = 17, kPathsFeller = 20, kPathsCorrelated = 18, kPathsZeroRho = 21,
                      kPathsH1 = 17;
    } // namespace

    TEST(HestonHullWhite, ConditionalLawIsTheSimulations)
    {
        // conditional_terminal_law (issue 722) integrates out the draws the
        // log-spot and the rates take linearly, given the variance's: the
        // Rao-Blackwellised price must be the full simulation's, on every
        // cross term (rho_{S,v}, rho_{S,r}, rho_{v,r} all set), with a
        // dividend yield, for calls and puts.
        const Date T = kToday + 1826;
        auto spec = hybrid(0.3, -0.4, 0.8, 0.015);
        spec.max_dt = 1.0 / 8;
        for (const bool is_call : {true, false})
            for (const double K : {80.0, 115.0})
            {
                const auto sim = run(is_call ? call(T, K) : put(T, K), spec, 1 << 18);
                const auto rb = conditional_price(spec, years(T), K, is_call, 18, 5);
                std::cout << "[hhw] " << (is_call ? "call" : "put") << " K = " << K << ": simulation " << sim.npv()
                          << " +- " << sim.std_error() << ", conditional " << rb.mean << " +- " << rb.se << "\n";
                EXPECT_NEAR(rb.mean, sim.npv(), 4.0 * std::hypot(rb.se, sim.std_error())) << is_call << " K=" << K;
            }
    }

    TEST(HestonHullWhite, ReproducesBenchopSlvProblem3)
    {
        // BENCHOP-SLV problem 3 (Table A7, Fourier-Gauss-Laguerre, error
        // ~1e-16): T = 10, Feller violated (2 kappa eta / sigma1^2 = 0.04),
        // rho12 = -0.9, rho13 = rho23 = 0. Only QE's own error is left
        // (heston_hull_white_sim_model.hpp). At 16 steps a year its bias on
        // the Heston part (sigma_r -> 0, S0 = K = 100), measured over 16
        // seeds of 2^17 paths, is 0.001 +- 0.011 (-0.002 for the "heston"
        // script model by QE): below the noise here (~0.02 %). The scheme's
        // price is read Rao-Blackwellised given the variance draws, with
        // its controls (conditional_price; ConditionalLawIsTheSimulations
        // holds it to the simulation): 2^17 paths give a standard error of
        // 0.004 to 0.006 in 2 s, where 2^21 simulated Sobol paths took
        // 153.6 s on the CI (issue 733). Measured 2026-12-17: gaps +0.006,
        // +0.008, +0.010 (1.6 standard errors, the same draws for the three
        // spots), -0.002 at 2^19 paths on another seed.
        const Date T = kToday + 3650;
        const double published[3] = {35.437896876285350, 54.728065308229503, 75.397596834993621};
        const double spots[3] = {75, 100, 125};
        for (int i = 0; i < 3; ++i)
        {
            const auto r = conditional_price(benchop(spots[i], 1.0 / 16), years(T), 100.0, true, kPathsBenchop, 7);
            std::cout << "[hhw] BENCHOP-SLV 3, S0 = " << spots[i] << ": " << r.mean << " +- " << r.se
                      << " (published " << published[i] << ", gap " << r.mean - published[i] << ")\n";
            EXPECT_NEAR(r.mean, published[i], 4.0 * r.se) << "S0=" << spots[i];
            EXPECT_LT(r.se, 4e-4 * published[i]);
        }
    }

    TEST(HestonHullWhite, TimeStepErrorConvergesFasterThanFirstOrder)
    {
        // The equity-variance step's error against the exact price (the Lewis
        // oracle, rho_{S,r} = rho_{v,r} = 0), Feller satisfied: halving the
        // step more than halves it. Measured 2026-12-13 by simulation (2^22
        // paths, standard error 0.0034): -0.039, -0.032, -0.015, -0.0083 at
        // 1, 1/2, 1/4, 1/8 years, read as a slope of 1. Rao-Blackwellised
        // (conditional_price, issue 733; standard errors 0.0002 to 0.0007)
        // the errors are -0.0393, -0.0292, -0.0116, -0.0037, -0.0013,
        // -0.0003 from 1 to 1/32 years: from 1/2 on they fall faster than
        // first order (slope 1.50 on 1/2 to 1/8 at 2^20 paths, 1.57 on
        // another seed), the yearly step being before the asymptotic
        // regime. Engine runs at 2^25 Sobol paths agree (-0.0068 +- 0.0017
        // and -0.0017 +- 0.0021 at 1/8 on two seeds). The bounds come from
        // the slope's spread over 16 seeds of this test (101 to 116,
        // 2026-12-17): 1.41 to 1.76, mean 1.54, standard deviation 0.12;
        // [1.25, 1.85] is about 2.5 standard deviations either side
        // (maintainer's choice, issue 722), above first order and below
        // the second order of QE's own one-step variance error (dt^3 a
        // step, WP 34 §10).
        const Date T = kToday + 3650;
        const orc::HestonHullWhiteOracle oracle{100.0 * std::exp(-0.01 * 10.0), 10.0, std::exp(-0.045 * 10.0),
                                                0.04, 1.5, 0.04, 0.3, -0.5, 0.05, 0.03};
        const double exact = oracle.call(100.0);
        std::vector<double> dts, errs;
        for (const double dt : {0.5, 0.25, 0.125})
        {
            auto spec = hybrid(0.0, 0.0, 0.3, 0.03);
            spec.max_dt = dt;
            const auto r = conditional_price(spec, years(T), 100.0, true, kPathsFeller, 9);
            const double err = r.mean - exact;
            std::cout << "[hhw] dt = " << dt << ": error " << err << " +- " << r.se << "\n";
            EXPECT_GT(-err, 2.0 * r.se) << "dt=" << dt; // a bias, below the exact price
            dts.push_back(dt);
            errs.push_back(err);
        }
        const double slope = log_log_slope(dts, errs);
        std::cout << "[hhw] log-log slope " << slope << "\n";
        EXPECT_GT(slope, 1.25);
        EXPECT_LT(slope, 1.85);
    }

    TEST(HestonHullWhite, CorrelatedTimeStepErrorIsFirstOrderWithFellerViolated)
    {
        // BENCHOP-SLV problem 3's parameters (2 kappa theta / xi^2 = 0.04)
        // with rho_{S,r} = -0.5 and rho_{v,r} = 0.5 (issue 616): no closed
        // form, so the error is read against dt = 1/32. With the cross
        // terms as they were (the trapezoid of int sqrt(v), z_v's Gaussian
        // copula unscaled) the at-the-money call moved by 0.072, 0.070,
        // 0.048, 0.030 from dt = 0.625 to 0.039 (2^22 paths), a slope near
        // 0.3: both cross terms erred by O(1) near v = 0. With their
        // corrections (detail::HhwCouplingTable) the put's errors are
        // 0.209, 0.125, 0.060, 0.027 at dt = 2.5 to 0.3125 (2026-12-14,
        // independent runs of 2^22 paths), a slope of 0.99. Since issue
        // 733 each P(dt) - P(1/32) is read on coupled draws (the coarse
        // draw the normalised sum of the fine ones it spans) and
        // Rao-Blackwellised given the variance draws (coupled_differences):
        // 0.197, 0.119, 0.052, 0.025 (+- 0.005 to 0.006, 2^18 paths, 5 s
        // where the independent runs took 247.6 s on the CI), a slope of
        // 1.02. The put rather than the call: same bias (the discounted
        // spot is a martingale of the scheme), less variance.
        const Date T = kToday + 3650;
        auto spec = benchop(100.0, 1.0);
        spec.hw_rho = -0.5;
        spec.hw_rho_variance = 0.5;
        const std::vector<double> dts{2.5, 1.25, 0.625, 0.3125, 1.0 / 32};
        const auto errs = coupled_differences(spec, years(T), dts, 100.0, false, kPathsCorrelated, 11, true);
        std::vector<double> steps, err;
        for (std::size_t i = 0; i < errs.size(); ++i)
        {
            std::cout << "[hhw] dt = " << dts[i] << ": P(dt) - P(1/32) = " << errs[i].mean << " +- " << errs[i].se
                      << "\n";
            EXPECT_GT(errs[i].mean, 3.0 * errs[i].se) << "dt=" << dts[i]; // the bias is from above
            if (dts[i] >= 1.0)
            {
                EXPECT_GT(errs[i].mean, 10.0 * errs[i].se) << "dt=" << dts[i];
            }
            steps.push_back(dts[i]);
            err.push_back(errs[i].mean);
        }
        const double slope = log_log_slope(steps, err);
        std::cout << "[hhw] log-log slope " << slope << "\n";
        EXPECT_GT(slope, 0.75);
        EXPECT_LT(slope, 1.25);
    }

    TEST(HestonHullWhite, FirstOrderWithoutSpotVarianceCorrelation)
    {
        // Issue 722: the same case at rho_{S,v} = 0 (beta = -0.58: the
        // equity-rates cross term carries the spot's whole independent
        // part). A first measurement, by coupled simulations (2^24 to 2^26
        // paths), read successive level differences of 0.022, 0.013,
        // 0.015, 0.008 (+- 0.002 to 0.003) from dt = 0.3125 to 0.039: order
        // about 1/2. Rao-Blackwellised given the variance draws, with four
        // controls (benchmarks/heston_hull_white_order.cpp, 2^23 paths,
        // 2026-12-17) they are 0.0179, 0.0117, 0.0061, 0.0021 (+- 0.0004):
        // a slope of 0.91 on the first three, 1.01 on all four; the plain
        // coupled differences on the same draws, 0.0183, 0.0110, 0.0058,
        // 0.0038 (+- 0.0012), agree with both within their noise, which
        // the first reading had underestimated. No term is off by O(1) near
        // v = 0 here: the cap on the spot's rate loading, load^2 <= (1 -
        // rho_{S,v}^2) m2, the suspect, bound on none of 8e9 steps (2^23
        // paths at dt = 0.156 to 0.0195, counted on an instrumented copy).
        // Here 2^21 paths: standard errors 0.0008, the slope's about 0.1
        // (measured 0.91, 31 s on the server).
        const Date T = kToday + 3650;
        auto spec = benchop(100.0, 1.0);
        spec.heston.rho = 0.0;
        spec.hw_rho = -0.5;
        spec.hw_rho_variance = 0.5;
        const std::vector<double> dts{0.3125, 0.15625, 0.078125, 0.0390625};
        const auto diffs = coupled_differences(spec, years(T), dts, 100.0, false, kPathsZeroRho, 13, false);
        std::vector<double> steps, d;
        for (std::size_t i = 0; i < diffs.size(); ++i)
        {
            std::cout << "[hhw] rho_sv = 0: P(" << dts[i] << ") - P(" << dts[i + 1] << ") = " << diffs[i].mean
                      << " +- " << diffs[i].se << "\n";
            EXPECT_GT(diffs[i].mean, 3.0 * diffs[i].se) << "dt=" << dts[i];
            steps.push_back(dts[i]);
            d.push_back(diffs[i].mean);
        }
        const double slope = log_log_slope(steps, d);
        std::cout << "[hhw] log-log slope " << slope << "\n";
        EXPECT_GT(slope, 0.8);
    }

    TEST(HestonHullWhite, H1HwApproximatesTheVarianceRatesCoupling)
    {
        // rho_{v,r} has no closed form; Grzelak-Oosterlee's H1-HW
        // (heston_hull_white_h1.hpp) replaces sqrt(v) by its mean in the
        // cross terms. Its price and the move from rho_{v,r} = -0.5 to +0.5
        // against this model's: same sign, the size within H1-HW's own
        // approximation. Measured 2026-12-14 on a flat 4 % curve (dt = 1/96,
        // 2^20 paths): the move -0.992 here, -0.939 +- 0.026 by an
        // independent full-truncation Euler at dt = 1/100 (8e6 paths),
        // -0.864 by H1-HW, which also prices 0.1 % and 0.4 % above. Here
        // (dt = 1/48): -0.992 against -0.890 (90 %), prices 40.988 / 41.014
        // and 39.996 / 40.124 (MC / H1-HW). H1-HW thus underestimates the
        // coupling by about 10 %: a calibration aid, not a pricer. The
        // model's price Rao-Blackwellised (conditional_price, issue 733),
        // both correlations on the same draws.
        const Date T = kToday + 3650;
        const DiscountCurve curve(curve_times(), curve_dfs(), CurveExtrapolation::FlatForward);
        const double P = curve.discount(years(T)), F = 100.0 * std::exp(-0.01 * years(T)) / P;
        double mc[2], mc_se[2], h1[2], hl[2];
        for (int i = 0; i < 2; ++i)
        {
            const double rho_vr = i == 0 ? -0.5 : 0.5;
            auto spec = hybrid(0.3, rho_vr, 0.5, 0.03);
            spec.max_dt = 1.0 / 48;
            const auto r = conditional_price(spec, years(T), 100.0, true, kPathsH1, 15);
            mc[i] = r.mean;
            mc_se[i] = r.se;
            h1[i] = h1hw_cos_prices(F, {100.0}, years(T), P, spec.heston, {0.05, 0.03, 0.3, rho_vr}, true)[0];
            hl[i] = h1linear_hw_cos_prices(F, {100.0}, years(T), P, spec.heston, {0.05, 0.03, 0.3, rho_vr}, true)[0];
            std::cout << "[hhw] rho_vr = " << rho_vr << ": MC " << r.mean << " +- " << r.se << ", H1-HW " << h1[i]
                      << ", linear stand-in " << hl[i] << "\n";
            EXPECT_NEAR(h1[i], mc[i], 6e-3 * mc[i]) << "rho_vr=" << rho_vr;
        }
        const double move_mc = mc[1] - mc[0], move_h1 = h1[1] - h1[0];
        EXPECT_LT(move_mc, -10.0 * std::hypot(mc_se[0], mc_se[1]));
        EXPECT_LT(move_h1, 0.0);
        EXPECT_GT(move_h1 / move_mc, 0.75);
        EXPECT_LT(move_h1 / move_mc, 1.0);
        // The linear stand-in (issue 714):
        // measured 2026-12-17, -0.944 (95 % of the move, the independent
        // Euler's -0.939 +- 0.026), prices within 0.07 % (40.966 / 40.022).
        const double move_hl = hl[1] - hl[0];
        std::cout << "[hhw] coupling move: MC " << move_mc << ", H1-HW " << move_h1 << ", linear stand-in " << move_hl
                  << "\n";
        for (int i = 0; i < 2; ++i)
            EXPECT_NEAR(hl[i], mc[i], 1.5e-3 * mc[i]);
        EXPECT_GT(move_hl / move_mc, move_h1 / move_mc);
        EXPECT_GT(move_hl / move_mc, 0.9);
        EXPECT_LT(move_hl / move_mc, 1.0);
    }

    TEST(HestonHullWhite, QeStepPricesBenchopSlv3WithRatesCorrelations)
    {
        // Issue 770: the reference recorded at BENCHOP-SLV 3's at-the-money
        // cell (QE, dt = 1/48, rho_{S,r} -0.5) is 3.1 bp above the exact
        // route (heston_hull_white_exact.hpp). It is that run's noise, not
        // the step's bias: Rao-Blackwellised, the same scheme is +0.0012
        // +- 0.0017 (0.1 +- 0.2 bp) off it over five seeds of 2^20 paths
        // (WP 34 "§ #770"). Bound: three standard errors (about 3 and 6 bp
        // here), noise only.
        for (const double rho_sr : {-0.5, 0.5})
        {
            auto spec = benchop(100.0, 1.0 / 48);
            spec.hw_rho = rho_sr;
            spec.hw_rho_variance = -rho_sr;
            const double T = 10.0, P = orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, T), F = 100.0 / P;
            const Estimate mc = conditional_price(spec, T, F, true, kPathsBenchop, 21);
            const double exact =
                hhw_exact_cos_prices(F, {F}, T, P, spec.heston, {0.08, 0.09, rho_sr, -rho_sr}, true)[0];
            std::cout << "[hhw] BENCHOP-SLV 3, rho_sr " << rho_sr << ": QE " << mc.mean << " +- " << mc.se << ", exact "
                      << exact << "\n";
            EXPECT_NEAR(mc.mean, exact, 3.0 * mc.se) << "rho_sr=" << rho_sr;
            EXPECT_LT(mc.se, 5e-4 * exact);
        }
    }

    TEST(HestonHullWhite, CalibrationRouteMatchesTheModelAtSpysFittedParameters)
    {
        // Issue 746 item 2, as the maintainer restated #714's SPY criterion on
        // 2026-12-17: at the fitted parameters, what the calibration prices
        // with minus the Monte-Carlo model is under 1 paired standard error
        // + 1 bp of implied vol. SPY's stored surface of 2026-12-16 fitted by
        // the exact route (issue 769), a = 0.03, sigma_r = 1 %, its historical
        // rho_{S,r}, at rho_{v,r} = 0 and -0.29; the strikes are the fit's
        // own at the expiries next to 1 and 2 years. The Monte Carlo is
        // Rao-Blackwellised on the fit's flat curve. H1-HW's linear extension
        // (issue 714), the calibration's route before, is printed beside: at
        // 2^21 paths it misses the criterion on two of these cells, by up to
        // 2.0 bp for a standard error of 0.07, where the exact route is
        // within 0.15 bp (WP 34 "§ #746 item 2").
        struct Fit
        {
            double rho_vr;
            HestonParams h;
        };
        struct Expiry
        {
            double T;
            std::vector<double> moneyness;
        };
        const double rate = 0.0497, dividend = 0.0107, rho_sr = 0.2765;
        for (const Fit &fit : {Fit{0.0, {0.048372, 3.12039, 0.057771, 1.13706, -0.74504}},
                               Fit{-0.29, {0.048362, 3.21547, 0.057545, 1.14988, -0.74060}}})
        {
            auto spec = hybrid(rho_sr, fit.rho_vr, fit.h.xi, 0.01);
            spec.heston = fit.h;
            spec.dividend = dividend;
            spec.hw_mean_reversion = 0.03;
            spec.max_dt = 1.0 / 96;
            spec.curve_dfs.clear();
            for (const double t : spec.curve_times)
                spec.curve_dfs.push_back(std::exp(-rate * t));
            const HullWhiteRatesForEquity rates{0.03, 0.01, rho_sr, fit.rho_vr};
            for (const Expiry &e : {Expiry{0.925, {0.684, 0.827, 1.0, 1.1, 1.209, 1.330}},
                                    Expiry{2.0, {0.577, 0.760, 1.0, 1.147, 1.316, 1.510}}})
            {
                const double P = std::exp(-rate * e.T), F = spec.spot * std::exp((rate - dividend) * e.T);
                for (const double m : e.moneyness)
                {
                    const double K = m * F;
                    const bool call = K >= F;
                    const Estimate mc = conditional_price(spec, e.T, K, call, kPathsH1, 46);
                    const double iv = black76_implied_vol(call ? mc.mean : mc.mean + P * (F - K), F, K, e.T, P);
                    const double se = 1e4 * mc.se / black76_vega(F, K, e.T, iv, P);
                    const double exact =
                        1e4 * (black76_implied_vol(hhw_exact_cos_prices(F, {K}, e.T, P, fit.h, rates, true)[0], F, K, e.T, P) - iv);
                    const double linear =
                        1e4 * (black76_implied_vol(h1linear_hw_cos_prices(F, {K}, e.T, P, fit.h, rates, true)[0], F, K, e.T, P) - iv);
                    std::cout << "[hhw] SPY rho_vr " << fit.rho_vr << " T " << e.T << " K/F " << m << ": exact - MC " << exact
                              << " bp, linear - MC " << linear << " bp (se " << se << ")\n";
                    EXPECT_LT(std::abs(exact), se + 1.0) << "rho_vr=" << fit.rho_vr << " T=" << e.T << " K/F=" << m;
                }
            }
        }
    }

    TEST(HestonHullWhite, H2HwRemovesH1HwsHighStrikeBiasAtHighEquityRatesCorrelation)
    {
        // Grzelak & Oosterlee 2011, section 4.3 and Table 4.1 (kappa 1.2,
        // theta 0.06 = v0, xi 0.5, rho_{x,v} -0.3, Hull-White lambda 1.2,
        // eta 0.05, theta_r = r0 = 0.04, T = 10): at rho_{x,r} = 0.8 "the
        // deterministic approach generates somewhat more bias for high
        // strikes, whereas the stochastic approach is essentially bias-free".
        // Measured 2026-12-17 against this model (2^22 paths, dt = 1/48):
        // H1-HW +0.16 % and +2.08 % at K = 100 and 260, H2-HW -0.009 % and
        // -0.24 % (standard errors 0.006 % and 0.079 %); the paper's printed
        // errors are smaller for both (their Monte Carlo's own deviations,
        // 0.008 to 0.032, are as large as the errors), so only the ordering
        // is checked here (benchmarks/heston_hull_white_h2.cpp table41).
        const Date T = kToday + 3650;
        ScriptModelSpec spec;
        spec.model = "heston_hull_white";
        spec.spot = 100.0;
        spec.heston = HestonParams{0.06, 1.2, 0.06, 0.5, -0.3};
        spec.hw_mean_reversion = 1.2;
        spec.hw_sigma = 0.05;
        spec.hw_rho = 0.8;
        for (int i = 1; i <= 40; ++i)
        {
            spec.curve_times.push_back(0.25 * i);
            spec.curve_dfs.push_back(orc::vasicek_zcb(1.2, 0.04, 0.05, 0.04, 0.25 * i));
        }
        spec.max_dt = 1.0 / 48;
        const double P = spec.curve_dfs.back(), F = 100.0 / P;
        const HullWhiteRatesForEquity h1r{1.2, 0.05, 0.8, 0.0};
        HullWhiteRatesForEquity h2r = h1r;
        h2r.approximation = HestonHullWhiteApproximation::H2;
        for (const double K : {100.0, 260.0})
        {
            const bool is_call = K >= F; // the out-of-the-money option: less variance, the same bias
            const auto r = run(is_call ? call(T, K) : put(T, K), spec, 1 << 20);
            const double h1 = h1hw_cos_prices(F, {K}, 10.0, P, spec.heston, h1r, is_call)[0];
            const double h2 = h2hw_cos_prices(F, {K}, 10.0, P, spec.heston, h2r, is_call)[0];
            std::cout << "[hhw] Table 4.1, rho_xr 0.8, K = " << K << (is_call ? " call" : " put") << ": MC "
                      << r.npv() << " +- " << r.std_error()
                      << ", H1-HW " << h1 << ", H2-HW " << h2 << "\n";
            EXPECT_LT(std::abs(h2 - r.npv()), 4.0 * r.std_error()) << "K=" << K;
            EXPECT_GT(h1 - r.npv(), 8.0 * r.std_error()) << "K=" << K;
            EXPECT_LT(std::abs(h2 - r.npv()), 0.25 * std::abs(h1 - r.npv())) << "K=" << K;
        }
    }

    TEST(HestonHullWhite, VanishingVolOfVolIsBlackScholesUnderHullWhite)
    {
        // xi -> 0 with v0 = theta: Black-Scholes at sqrt(theta) under
        // Hull-White rates, for any rho_{S,r} (Rabinovitch's closed form);
        // the gap left is O(xi), xi = 1e-5. With rho_{S,v} = 0 the step is
        // then exact: one step a year prices it. With rho_{S,v} != 0,
        // Andersen's trapezoid for the integral of v (its part through
        // (V' - V) / xi) leaves an O((kappa dt)^2) error a step -- measured
        // 0.02 to 0.06 at dt = 1, kappa = 1.5 --, below the noise at a month.
        const Date T = kToday + 3650;
        const double P = std::exp(-0.045 * 10.0);
        for (const double rho_sr : {-0.4, 0.0, 0.6})
            for (const auto &[rho_sv, max_dt] : std::vector<std::pair<double, double>>{{0.0, 1.0}, {-0.5, 1.0 / 12}})
            {
                auto spec = hybrid(rho_sr, 0.3, 1e-5, 0.02);
                spec.heston.rho = rho_sv;
                spec.max_dt = max_dt;
                const double V = orc::hybrid_forward_variance(0.2, 0.05, 0.02, rho_sr, 10.0);
                for (const double K : {70.0, 120.0})
                {
                    const auto r = run(call(T, K), spec, 1 << 18);
                    const double exact = orc::black_forward_call(100.0, K, 0.01, P, 10.0, V);
                    EXPECT_NEAR(r.npv(), exact, 4.0 * r.std_error() + 1e-4)
                        << "rho_sr=" << rho_sr << " rho_sv=" << rho_sv << " dt=" << max_dt << " K=" << K;
                    EXPECT_LT(r.std_error(), 0.02);
                }
            }
    }

    TEST(HestonHullWhite, VanishingRateVolIsHeston)
    {
        // sigma_r -> 0: Heston on today's curve (the Lewis oracle on a flat
        // 3 % rate), whatever the rates correlations.
        const Date T = kToday + 1095;
        ScriptModelSpec spec;
        spec.model = "heston_hull_white";
        spec.spot = 100.0;
        spec.rate = 0.03; // no pillars: a flat curve
        spec.heston = HestonParams{0.04, 1.5, 0.05, 0.6, -0.5};
        spec.hw_mean_reversion = 0.1;
        spec.hw_sigma = 1e-9;
        spec.hw_rho = 0.3;
        spec.hw_rho_variance = -0.2;
        spec.max_dt = 1.0 / 32;
        const test_support::HestonLewisOracle heston{100.0, 0.03, 0.0, 3.0, 0.04, 1.5, 0.05, 0.6, -0.5};
        for (const double K : {80.0, 110.0, 140.0})
        {
            const auto r = run(call(T, K), spec, 1 << 19);
            EXPECT_NEAR(r.npv(), heston.call(K), 4.0 * r.std_error()) << "K=" << K;
            EXPECT_LT(r.std_error(), 2e-3 * heston.call(K));
        }
    }

    TEST(HestonHullWhite, BondsAndTheDeflatedSpotAreMartingalesUnderCorrelation)
    {
        // With rho_{S,r} and rho_{v,r} != 0: pays 1 at T is worth P(0, T),
        // so is df(T) read at an earlier date and paid there; the deflated
        // spot has mean S0 e^{-qT}, so a forward at F = S0 e^{-qT} / P(0, T)
        // is worth zero. Control variates off: the estimate is the plain one.
        const Date t1 = kToday + 730, T = kToday + 2555;
        const DiscountCurve curve(curve_times(), curve_dfs(), CurveExtrapolation::FlatForward);
        const double P = curve.discount(years(T));
        const double F = 100.0 * std::exp(-0.01 * years(T)) / P;
        for (const auto &[rho_sr, rho_vr] : std::vector<std::pair<double, double>>{{-0.5, 0.4}, {0.6, -0.3}})
        {
            const ScriptModelSpec spec = hybrid(rho_sr, rho_vr, 0.8, 0.015);
            const auto zcb = run(T.to_iso() + "\n    pays 1\n", spec, 1 << 18, false);
            EXPECT_NEAR(zcb.npv(), P, 4.0 * zcb.std_error() + 1e-12) << rho_sr;
            const auto via_df = run(t1.to_iso() + "\n    pays df(" + T.to_iso() + ")\n", spec, 1 << 18, false);
            EXPECT_NEAR(via_df.npv(), P, 4.0 * via_df.std_error() + 1e-12) << rho_sr;
            const auto fwd = run(T.to_iso() + "\n    pays spot() - " + std::to_string(F) + "\n", spec, 1 << 18, false);
            EXPECT_NEAR(fwd.npv(), 0.0, 4.0 * fwd.std_error()) << rho_sr;
            EXPECT_LT(fwd.std_error(), 0.05);
        }
    }

    TEST(HestonHullWhite, ThePricesFollowTheEquityRatesCorrelation)
    {
        // With rho_{S,r} > 0 the stock is high when the bank account is: the
        // forward measure's terminal law widens and a long call gains
        // (Brigo & Mercurio 2006, §18.3), as under Hull-White alone.
        const std::string c = call(kToday + 3650, 150.0);
        const auto low = run(c, hybrid(-0.3, 0.0), 1 << 18);
        const auto high = run(c, hybrid(0.3, 0.0), 1 << 18);
        EXPECT_GT(high.npv() - low.npv(), 4.0 * std::hypot(high.std_error(), low.std_error()));
    }

    TEST(HestonHullWhite, CouplingTablesAreSharedAndRepricingIsUnchanged)
    {
        // Issue 667: a table is a pure function of (kappa, theta, xi, dt),
        // shared by every model, clone and call; the second pricing reads the
        // first one's tables and gives the same bits.
        mc::HestonParamsT<double> h{};
        h.v0 = 0.04;
        h.kappa = 1.5;
        h.theta = 0.04;
        h.xi = 0.5;
        h.rho = -0.5;
        const auto a = detail::shared_coupling_table(h, 1.0 / 12.0);
        EXPECT_EQ(a.get(), detail::shared_coupling_table(h, 1.0 / 12.0).get());
        h.xi = 0.6;
        EXPECT_NE(a.get(), detail::shared_coupling_table(h, 1.0 / 12.0).get());
        const std::string c = call(kToday + 730, 100.0);
        const auto first = run(c, hybrid(0.3, 0.2), 1 << 12);
        const auto second = run(c, hybrid(0.3, 0.2), 1 << 12);
        EXPECT_EQ(first.npv(), second.npv());
    }

    TEST(HestonHullWhite, CouplingTableMatchesTheOneStepMomentsOfQe)
    {
        // The first-order step with Feller violated (issue 616) rests on two
        // one-step moments given V, which detail::HhwCouplingTable builds from
        // closed forms (2ab, Stein's lemma, E sqrt(V')) and interpolates on a
        // grid in s = sqrt(V) / (xi sqrt(dt)). Here they are recomputed from
        // the step itself: QE's map z_v -> V' (mc::qe_variance_step)
        // integrated against the normal density by quadrature, and
        // M = E[int_0^dt sqrt(v) du | V] / dt by a quadrature in u of its own:
        //   copula    = xi M sqrt(dt) / ((1 + kappa dt / 2) E[V' z_v])
        //   trapezoid = M / E[(sqrt(V) + sqrt(V')) / 2]
        // On 150 values of s from 1e-5 to 100 (log-spaced, off the nodes),
        // s = 0, either side of QE's switch of branch (where both factors
        // jump), and past the table (the mean-path closed form). Measured
        // 2026-12-17, worst relative gap on the table (copula, trapezoid):
        // BENCHOP-SLV problem 3's variance (2 kappa theta / xi^2 = 0.04)
        // 2.3e-4, 1.4e-4; kappa = 1.5, xi = 0.5 (the hybrid tests') 6.2e-5,
        // 2.7e-5; xi = 2 (2 kappa theta / xi^2 = 0.01) 2.9e-4, 2.7e-3, at
        // dt = 0.625 or 1/64. The grid on log(1 + s) with the switch
        // interpolated, before, erred by 1.7e-2, 5.3e-2; 4.4e-2, 1.2e-2;
        // 3.2e-2, 0.38. The bounds are about twice the worst measured.
        struct Case
        {
            double kappa, theta, xi, copula_tol, trapezoid_tol;
        };
        // Composite 10-point Gauss-Legendre on [lo, hi] in n panels.
        const auto integrate = [](auto f, double lo, double hi, int n)
        {
            static constexpr double gx[5] = {0.1488743389816312, 0.4333953941292472, 0.6794095682990244,
                                             0.8650633666889845, 0.9739065285171717};
            static constexpr double gw[5] = {0.2955242247147529, 0.2692667193099963, 0.2190863625159820,
                                             0.1494513491505806, 0.0666713443086881};
            const double w = (hi - lo) / n;
            double acc = 0.0;
            for (int p = 0; p < n; ++p)
            {
                const double m = lo + (p + 0.5) * w, r = 0.5 * w;
                for (int i = 0; i < 5; ++i)
                    acc += r * gw[i] * (f(m - r * gx[i]) + f(m + r * gx[i]));
            }
            return acc;
        };
        constexpr double inv_sqrt2pi = 0.39894228040143267794;
        for (const Case &c : {Case{0.5, 0.04, 1.0, 5e-4, 3e-4}, Case{1.5, 0.04, 0.5, 1.3e-4, 6e-5},
                              Case{0.5, 0.04, 2.0, 6e-4, 5.5e-3}})
        {
            mc::HestonParamsT<double> h{};
            h.kappa = c.kappa;
            h.theta = c.theta;
            h.xi = c.xi;
            h.rho = -0.9;
            for (const double dt : {0.625, 1.0 / 64.0})
            {
                const auto table = detail::HhwCouplingTable::build(h, dt);
                // QE switches branch inside the table on all three (xi^2 / (2 kappa theta) > 1.5).
                ASSERT_GT(table.jump_s, 0.0);
                std::vector<double> points{0.0};
                for (int k = 0; k < 150; ++k)
                    points.push_back(1e-5 * std::pow(1e7, k / 149.0));
                for (const double f : {0.999, 0.9999, 1.0001, 1.001})
                    points.push_back(table.jump_s * f);
                points.push_back(150.0);
                points.push_back(400.0);
                double worst_copula = 0.0, worst_trap = 0.0, worst_far = 0.0;
                for (const double s : points)
                {
                    const double sv = s * h.xi * std::sqrt(dt), V = sv * sv;
                    // E[int_0^dt sqrt(v_u) du] / dt, u = dt w^2 (the sqrt(u) start is smooth in w).
                    const double M = integrate(
                        [&](double w)
                        { return 2.0 * w * heston_expected_sqrt_variance(V, h.kappa, h.theta, h.xi, dt * w * w); },
                        0.0, 1.0, 32);
                    const auto moment = [&](bool sqrt_v)
                    {
                        const auto f = [&](double z)
                        {
                            double v = V, mean = 0.0, sd = 0.0;
                            mc::qe_variance_step(h, 1.0, 0.0, 0.0, v, dt, z, mean, sd);
                            return (sqrt_v ? std::sqrt(std::max(v, 0.0)) : v * z) * inv_sqrt2pi *
                                   std::exp(-0.5 * z * z);
                        };
                        return integrate(f, -12.0, 0.0, 2000) + integrate(f, 0.0, 12.0, 2000);
                    };
                    const double copula = h.xi * M * std::sqrt(dt) / ((1.0 + 0.5 * h.kappa * dt) * moment(false));
                    const double trap = M / (0.5 * (sv + moment(true)));
                    double c_tab = 0.0, t_tab = 0.0;
                    table.lookup(V, c_tab, t_tab);
                    const double ec = std::abs(c_tab / copula - 1.0), et = std::abs(t_tab / trap - 1.0);
                    if (s <= detail::HhwCouplingTable::kSMax)
                        worst_copula = std::max(worst_copula, ec), worst_trap = std::max(worst_trap, et);
                    else
                        worst_far = std::max({worst_far, ec, et});
                }
                std::cout << "[hhw] kappa = " << c.kappa << ", xi = " << c.xi << ", dt = " << dt
                          << ": switch at s = " << table.jump_s << ", worst relative gap " << worst_copula
                          << " (copula), " << worst_trap << " (trapezoid), past the table " << worst_far << "\n";
                EXPECT_LT(worst_copula, c.copula_tol) << "xi=" << c.xi << " dt=" << dt;
                EXPECT_LT(worst_trap, c.trapezoid_tol) << "xi=" << c.xi << " dt=" << dt;
                EXPECT_LT(worst_far, 5e-6) << "xi=" << c.xi << " dt=" << dt; // measured 2.4e-6
            }
        }
    }

    TEST(HestonHullWhite, RefusesWhatItCannotDo)
    {
        // A correlation matrix that is not positive semi-definite.
        auto bad = hybrid(0.9, 0.9);
        bad.heston.rho = -0.9;
        EXPECT_THROW(make_script_model<Real>(bad), InvalidInput);
        // Prices only: QE has no adjoint form.
        EXPECT_THROW(make_script_model<aad::Number>(hybrid(0.2, 0.1)), std::invalid_argument);
        // CPU only: no device description, so the GPU route refuses it by name.
        auto model = make_script_model<Real>(hybrid(0.2, 0.1));
        ScriptedProduct<Real> product(call(kToday + 365, 100.0), ValuationContext{kToday});
        model->init(product.timeline(), product.defline());
        DeviceModel dm;
        EXPECT_FALSE(model->describe_device(dm));
        PricingSettings gpu;
        gpu.mc_paths = 1024;
        gpu.mc_device = ComputeDevice::Gpu;
        try
        {
            simulate_script(product, *model, gpu);
            ADD_FAILURE() << "a GPU run was accepted";
        }
        catch (const InvalidInput &e)
        {
            EXPECT_NE(std::string(e.what()).find("runs on the CPU only"), std::string::npos) << e.what();
        }
        // A forward curve is the equity models' carry, not this one's.
        auto curved = hybrid(0.2, 0.1);
        curved.forward_curve = ForwardCurve::flat(100.0, 0.03, 0.0);
        EXPECT_THROW(make_script_model<Real>(curved), InvalidInput);
    }
} // namespace quantModeling
