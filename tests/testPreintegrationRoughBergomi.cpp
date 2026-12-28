#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad2.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/rough_bergomi_sim_model.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

// Analytic preintegration (issue #747) under rough Bergomi: the variance is
// driven by W1 and the Volterra integral, so ln S is affine in the spot's own
// Brownian motion W2. tests/testPreintegration.cpp has Heston's and
// Black-Scholes' versions of these properties.

namespace quantModeling
{
    namespace
    {
        using aad::Number;

        ValuationContext ctx()
        {
            return ValuationContext{Date::from_iso("2026-01-01")};
        }

        std::string dated(const std::string &frequency, const std::string &knock_outs, const std::string &payment)
        {
            return "schedule(2026-01-02, 2026-12-31, " + frequency + ", US, F)\n" + knock_outs + "2027-01-01\n" +
                   knock_outs + "    pays " + payment + "\n";
        }
        struct Named
        {
            const char *name;
            std::string script;
            bool one_date; ///< the flat-xi0 form prices it
        };
        const std::string kBoth = "    knockOutBelow(80)\n    knockOutAbove(130)\n";
        const std::vector<Named> kProducts = {
            {"digital", "2027-01-01\n    if spot() > 100 then pays 100 endIf\n", true},
            {"up-and-out", dated("1D", "    knockOutAbove(130)\n", "max(spot() - 100, 0)"), false},
            {"double no-touch", dated("1D", kBoth, "100"), false},
            {"double barrier", dated("1W", kBoth, "max(spot() - 100, 0)"), false},
            // Rates and forwards at the event's own date, and knock-out sets
            // that differ from one payment to the next.
            {"coupons",
             "2026-02-02\n    if spot() > 95 then pays 5 endIf\n"
             "2026-04-01\n    knockOutBelow(80)\n"
             "2026-09-01\n    knockOutBelow(80)\n    pays 7 * df(2027-06-01)\n"
             "2027-01-01\n    knockOutBelow(85)\n    pays fwd(2027-07-01) + max(spot() - 110, 0)\n",
             false},
            // Not affine in one date's spot: the control-variate draw is y.
            {"power", "2027-01-01\n    if spot() > 105 then pays (spot() - 90) * (spot() - 90) / 50 endIf\n", true}};

        template <class T = Real>
        ScriptedProduct<T> product(const std::string &script)
        {
            ScriptSettings s;
            s.preintegration = true;
            return ScriptedProduct<T>(script, ctx(), s);
        }
        /// The same script as a hard one: thresholds for knock-outs.
        ScriptedProduct<Real> hard(const std::string &script)
        {
            ScriptSettings s;
            s.knock_outs_as_thresholds = true;
            return ScriptedProduct<Real>(script, ctx(), s);
        }

        /// spot, rate, dividend, xi0, eta, rho.
        using Params = std::vector<double>;
        const Params kParams{100.0, 0.05, 0.02, 0.04, 1.9, -0.9};

        /// The dated form on a curve that is not flat. The 50 steps a year of
        /// most tests make daily events share grid steps.
        template <class T = Real>
        RoughBergomiSimModel<T> dated_model(const Params &p = kParams, int steps_per_year = 50)
        {
            return RoughBergomiSimModel<T>(T(p[0]), T(p[1]), T(p[2]), ForwardVarianceCurve{{0.25, 1.0}, {0.035, 0.045}},
                                           T(p[4]), T(p[5]), 0.1, steps_per_year);
        }
        template <class T = Real>
        RoughBergomiSimModel<T> flat_model(const Params &p = kParams, std::size_t n_steps = 50)
        {
            return RoughBergomiSimModel<T>(T(p[0]), T(p[1]), T(p[2]), T(p[3]), T(p[4]), T(p[5]), 0.1, n_steps);
        }
        ForwardCurve curve()
        {
            return ForwardCurve::from_pillars(100.0, {0.25, 0.5, 1.5}, {101.5, 101.0, 106.0}, {0.988, 0.975, 0.93});
        }

        std::vector<double> draws(std::size_t n, std::uint64_t seed, std::uint64_t path)
        {
            std::vector<double> z(n);
            for (std::size_t j = 0; j < n; ++j)
                z[j] = inverse_normal_cdf(philox_uniform(seed, path, static_cast<std::uint32_t>(j)));
            return z;
        }
        /// W2(T) / sqrt(T) of the draws: the third gaussian of every step.
        double own(const std::vector<double> &z)
        {
            double sum = 0.0;
            for (std::size_t j = 2; j < z.size(); j += 3)
                sum += z[j];
            return sum / std::sqrt(static_cast<double>(z.size() / 3));
        }
        /// z with that value replaced by y.
        std::vector<double> at(std::vector<double> z, double y)
        {
            const double shift = (y - own(z)) / std::sqrt(static_cast<double>(z.size() / 3));
            for (std::size_t j = 2; j < z.size(); j += 3)
                z[j] += shift;
            return z;
        }

        struct Moments
        {
            double n = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0;
            void add(double x) { n += 1, s1 += x, s2 += x * x, s3 += x * x * x, s4 += x * x * x * x; }
            double mean() const { return s1 / n; }
            double variance() const { return (s2 / n - mean() * mean()) * n / (n - 1); }
            double std_error() const { return std::sqrt(variance() / n); }
            double kurtosis() const
            {
                const double m = mean(), v = s2 / n - m * m;
                return (s4 / n - 4 * m * s3 / n + 6 * m * m * s2 / n - 3 * m * m * m * m) / (v * v);
            }
        };

        PricingSettings cpu(int paths, SamplerKind sampler = SamplerKind::PseudoRandom)
        {
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = 747;
            s.mc_rng = RngKind::Philox;
            s.mc_sampler = sampler;
            s.mc_antithetic = false;
            s.mc_device = ComputeDevice::Cpu;
            return s;
        }
    } // namespace

    // ── the path ────────────────────────────────────────────────────────────

    // On the same draws, whatever the curve; and A, c do not move with y,
    // which is the draws' own W2(T) / sqrt(T).
    TEST(PreintegrationRoughBergomi, TheAffineLogSpotIsGeneratePathsLogSpot)
    {
        const ScriptedProduct<Real> p = product(kProducts[1].script);
        const std::vector<SampleDef> defline = hard_defline(p.defline());
        // the whole past, then the scripts' six factors (issue #949)
        for (const int terms : {0, DeviceModel::Roughness::kFactors})
            for (const auto &[steps_per_year, on_curve] :
                 {std::pair{50, false}, {50, true}, {252, false}, {252, true}, {365, false}, {365, true}})
            {
                RoughBergomiSimModel<Real> m = dated_model(kParams, steps_per_year);
                m.set_kernel_terms(terms);
                if (on_curve)
                {
                    ASSERT_TRUE(m.set_forward_curve(curve()));
                }
                m.init(p.timeline(), defline);
                ASSERT_TRUE(m.prepare_affine_log_spot());
                Scenario<Real> path;
                allocate_scenario(path, defline, 1);
                std::vector<Real> A(defline.size()), c(defline.size()), A2(defline.size()), c2(defline.size());
                double worst = 0.0, moved = 0.0, y_error = 0.0;
                for (std::uint64_t k = 0; k < 50; ++k)
                {
                    const std::vector<double> z = draws(m.sim_dim(), 1, k);
                    double y = 0.0, y2 = 0.0;
                    m.affine_log_spot(z, A, c, y);
                    m.affine_log_spot(at(z, 1.7), A2, c2, y2);
                    m.generate_path(z, path);
                    y_error = std::max({y_error, std::fabs(y - own(z)), std::fabs(y2 - 1.7)});
                    for (std::size_t e = 0; e < path.size(); ++e)
                    {
                        worst = std::max(worst, std::fabs(std::log(path[e].spots[0]) - A[e] - c[e] * y));
                        moved = std::max({moved, std::fabs(A[e] - A2[e]), std::fabs(c[e] - c2[e])});
                        EXPECT_GT(c[e], 0.0);
                    }
                }
                EXPECT_LT(worst, 1e-12) << steps_per_year << on_curve << terms;
                EXPECT_LT(moved, 1e-13) << steps_per_year << on_curve << terms;
                EXPECT_LT(y_error, 1e-12) << steps_per_year << on_curve << terms;
            }
    }

    // Given the other draws the sample is the integral over y of the hard
    // script's payoff on generate_path()'s paths: no Monte Carlo here. The
    // power averages to it over the draws' own y. On a curve too: numeraires
    // and forwards per unit of spot are then each event's own.
    TEST(PreintegrationRoughBergomi, GivenTheOtherDrawsTheSampleIsTheHardPayoffsIntegral)
    {
        std::vector<double> x(20), w(20);
        gauss_legendre_rule(20, x.data(), w.data());
        for (const auto &[on_curve, terms] : {std::pair{false, 0}, {true, 0}, {true, DeviceModel::Roughness::kFactors}})
            for (const Named &n : kProducts)
            {
                const ScriptedProduct<Real> p = product(n.script), h = hard(n.script);
                ASSERT_NE(p.preintegration_plan(), nullptr) << n.name << p.preintegration_refusal();
                RoughBergomiSimModel<Real> m = dated_model();
                m.set_kernel_terms(terms);
                if (on_curve)
                {
                    ASSERT_TRUE(m.set_forward_curve(curve()));
                }
                RoughBergomiSimModel<Real> g = m;
                ASSERT_TRUE(preintegrates(p, m));
                g.init(h.timeline(), h.defline());
                Preintegrator<Real> pre(p, m, nullptr);
                Scenario<Real> path;
                allocate_scenario(path, h.defline(), 1);
                std::vector<Real> out;
                const bool sampled = !p.preintegration_plan()->affine_payments;
                double worst = 0.0;
                for (std::uint64_t k = 0; k < 12; ++k)
                {
                    const std::vector<double> z = draws(m.sim_dim(), 2, k);
                    double mean = 0.0;
                    if (!sampled)
                        mean = pre(z);
                    else
                        for (double left = -9.0; left < 9.0; left += 0.5)
                            for (std::size_t j = 0; j < x.size(); ++j)
                            {
                                const double y = left + 0.25 * (1.0 + x[j]);
                                mean += 0.25 * w[j] * norm_pdf(y) * pre(at(z, y));
                            }
                    // The integral in y, panels of width 1/2 between the roots.
                    pre(z);
                    std::vector<double> cuts = pre.roots();
                    for (double c = -9.0; c <= 9.0; c += 0.5)
                        cuts.push_back(c);
                    std::sort(cuts.begin(), cuts.end());
                    double integral = 0.0;
                    for (std::size_t i = 0; i + 1 < cuts.size(); ++i)
                        if (cuts[i] >= -9.0 && cuts[i + 1] <= 9.0 && cuts[i + 1] > cuts[i])
                            for (std::size_t j = 0; j < x.size(); ++j)
                            {
                                const double half = 0.5 * (cuts[i + 1] - cuts[i]);
                                const double y = 0.5 * (cuts[i] + cuts[i + 1]) + half * x[j];
                                g.generate_path(at(z, y), path);
                                h.payoffs(path, out);
                                integral += half * w[j] * norm_pdf(y) * out.at(0);
                            }
                    worst = std::max(worst, std::fabs(mean - integral));
                }
                EXPECT_LT(worst, 1e-10) << n.name << (on_curve ? " on a curve" : "") << ", terms " << terms;
            }
    }

    // Neither vol of vol nor correlation: every path is the closed form.
    TEST(PreintegrationRoughBergomi, WithoutVolOfVolADigitalIsItsClosedForm)
    {
        RoughBergomiSimModel<Number> m(Number(100.0), Number(0.05), Number(0.02), ForwardVarianceCurve{{1.0}, {0.04}},
                                       Number(0.0), Number(0.0), 0.1, 252);
        const AADSimulResults r = simulate_aad(product<Number>(kProducts[0].script), m, 256, 1);
        const double df = std::exp(-0.05), density = 100.0 * df * norm_pdf(0.05);
        EXPECT_NEAR(r.price, 100.0 * df * norm_cdf(0.05), 1e-11);
        EXPECT_LT(r.price_std_error, 1e-12);
        EXPECT_NEAR(r.risks[0], density / 20.0, 1e-12);
        EXPECT_NEAR(r.risks[1], density / 0.2 - r.price, 1e-10);
    }

    // ── Monte Carlo ─────────────────────────────────────────────────────────

    // On the same paths, so that the error is the difference's. 24 comparisons
    // judged together, as in Preintegration.PricesAreTheHardScripts...: at
    // most 3 beyond 2 standard errors, sum of z^2 under chi-square's 99.9 %.
    TEST(PreintegrationRoughBergomi, PricesAreTheHardScriptsWithinTwoStandardErrors)
    {
        int beyond = 0;
        double chi_square = 0.0;
        for (const Named &n : kProducts)
        {
            const ScriptedProduct<Real> p = product(n.script), h = hard(n.script);
            RoughBergomiSimModel<Real> m = dated_model(), g = dated_model();
            ASSERT_TRUE(preintegrates(p, m));
            g.init(h.timeline(), h.defline());
            Preintegrator<Real> pre(p, m, nullptr);
            Scenario<Real> path;
            allocate_scenario(path, h.defline(), 1);
            std::vector<Real> out;
            for (std::uint64_t seed = 1; seed <= 4; ++seed)
            {
                Moments difference, plain, smooth;
                for (std::uint64_t k = 0; k < 10000; ++k)
                {
                    const std::vector<double> z = draws(m.sim_dim(), seed, k);
                    const double s = pre(z);
                    g.generate_path(z, path);
                    h.payoffs(path, out);
                    difference.add(s - out[0]), plain.add(out[0]), smooth.add(s);
                }
                const double z_score = difference.mean() / difference.std_error();
                chi_square += z_score * z_score;
                if (std::fabs(z_score) > 2.0)
                {
                    ++beyond;
                    std::printf("%s, seed %d: %g +- %g\n", n.name, static_cast<int>(seed), difference.mean(),
                                difference.std_error());
                }
                EXPECT_LT(smooth.variance(), plain.variance()) << n.name;
            }
        }
        EXPECT_LE(beyond, 3);
        EXPECT_LT(chi_square, 51.2); // 24 degrees of freedom
    }

    // On the same paths, so to the bump's own error. Every parameter: the
    // variance is an exponential, with no floor to differentiate through.
    TEST(PreintegrationRoughBergomi, AadIsTheBumpOfThePreintegratedPriceInEveryParameter)
    {
        const int paths = 2048;
        const std::vector<std::string> labels = {"spot", "rate", "div", "xi0", "eta", "rho"};
        // the scripts' six factors too (issue #949)
        for (const auto &[flat, terms] : {std::pair{false, 0}, {true, 0}, {false, DeviceModel::Roughness::kFactors}})
            for (const Named &n : kProducts)
            {
                if (flat && !n.one_date)
                    continue;
                const auto build = [&, flat = flat, terms = terms]<class T>(const Params &q, T)
                {
                    RoughBergomiSimModel<T> m = flat ? flat_model<T>(q) : dated_model<T>(q);
                    m.set_kernel_terms(terms);
                    return m;
                };
                const ScriptedProduct<Real> p = product(n.script);
                RoughBergomiSimModel<Number> m = build(kParams, Number(0.0));
                const AADSimulResults r =
                    simulate_aad(product<Number>(n.script), m, paths, 747, first_aad_payoff, RngKind::Philox);
                ASSERT_EQ(r.risk_labels, labels);
                RoughBergomiSimModel<Real> same = build(kParams, 0.0);
                EXPECT_NEAR(r.price, simulate(p, same, cpu(paths)).npv(), 1e-11) << n.name;
                for (std::size_t j = 0; j < labels.size(); ++j)
                {
                    const double h = j == 0 ? 1e-3 : 1e-6;
                    Params up = kParams, down = kParams;
                    up[j] += h, down[j] -= h;
                    RoughBergomiSimModel<Real> a = build(up, 0.0), b = build(down, 0.0);
                    const double bump =
                        (simulate(p, a, cpu(paths)).npv() - simulate(p, b, cpu(paths)).npv()) / (2.0 * h);
                    EXPECT_NEAR(r.risks[j], bump, 1e-6 * std::max(1.0, std::fabs(bump))) << n.name << ", " << labels[j];
                }
                EXPECT_EQ(r.risks[3] == 0.0, !flat) << "xi0 is market data on a curve";
            }
    }

    // On a forward curve the pillars' shifts are risks too. Shifting them all
    // by the same amount is shifting the rate, or the dividend yield.
    TEST(PreintegrationRoughBergomi, ThePillarsRisksOfACurveSumToTheRatesRisks)
    {
        for (const Named &n : kProducts)
        {
            RoughBergomiSimModel<Number> m = dated_model<Number>(kParams);
            ASSERT_TRUE(m.set_forward_curve(curve()));
            const AADSimulResults r =
                simulate_aad(product<Number>(n.script), m, 1024, 747, first_aad_payoff, RngKind::Philox);
            ASSERT_NE(r.diagnostics.find("analytic preintegration"), std::string::npos) << r.diagnostics;
            double zero = 0.0, dividend = 0.0;
            int pillars = 0;
            for (std::size_t j = 0; j < r.risks.size(); ++j)
                if (r.risk_labels[j].starts_with("zero["))
                    zero += r.risks[j], ++pillars;
                else if (r.risk_labels[j].starts_with("div_yield["))
                    dividend += r.risks[j];
            EXPECT_GT(pillars, 1);
            EXPECT_NE(r.risks[2], 0.0) << n.name;
            EXPECT_NEAR(zero, r.risks[1], 1e-9 * std::max(1.0, std::fabs(r.risks[1]))) << n.name;
            EXPECT_NEAR(dividend, r.risks[2], 1e-9 * std::max(1.0, std::fabs(r.risks[2]))) << n.name;
        }
    }

    // Path by path, at the calibrated type of parameters on the daily grid:
    // finite in every parameter, and no path that holds the delta's variance.
    TEST(PreintegrationRoughBergomi, EveryPathwiseRiskIsFiniteAndTheDeltasKurtosisBounded)
    {
        for (const Named &n : {kProducts[0], kProducts[1], kProducts[2]})
        {
            const ScriptedProduct<Number> p = product<Number>(n.script);
            RoughBergomiSimModel<Number> m = dated_model<Number>(kParams, 252);
            aad::Tape &tape = *Number::tape;
            tape.rewind();
            m.put_parameters_on_tape();
            ASSERT_TRUE(preintegrates(p, m));
            Preintegrator<Number> pre(p, m, nullptr);
            tape.mark();
            std::vector<Moments> risks(m.parameters().size());
            bool finite = true;
            for (std::uint64_t k = 0; k < 10000; ++k)
            {
                tape.rewind_to_mark();
                tape.reset_adjoints_before_mark();
                Number v = pre(draws(m.sim_dim(), 3, k));
                v.propagate_to_mark();
                Number::propagate_mark_to_start();
                for (std::size_t j = 0; j < risks.size(); ++j)
                {
                    risks[j].add(m.parameters()[j]->adjoint());
                    finite = finite && std::isfinite(m.parameters()[j]->adjoint());
                }
            }
            tape.clear();
            EXPECT_TRUE(finite) << n.name;
            EXPECT_LT(risks[0].kurtosis(), 50.0) << n.name; // delta's, #747's criterion
            for (const std::size_t j : {0, 1, 2, 4, 5})     // not xi0: the curve's
            {
                EXPECT_GT(risks[j].variance(), 0.0) << n.name << ", " << m.parameter_labels()[j];
            }
        }
    }

    // With one level date the integral is smooth in every parameter, xi0, eta
    // and rho included: Heston's floor on the variance is not there.
    TEST(PreintegrationRoughBergomi, TheHessianRowIsTheBumpOfTheAdjointInEveryParameter)
    {
        const std::string &script = kProducts[0].script;
        const auto p2 = product<SecondOrderNumber>(script);
        const auto p1 = product<Number>(script);
        for (const std::size_t row : {0, 3, 4, 5}) // spot, xi0, eta, rho
        {
            auto m2 = flat_model<SecondOrderNumber>(kParams, 32);
            auto m1 = flat_model<Number>(kParams, 32);
            const AADSecondOrderResults a = simulate_aad_second_order(p2, m2, row, 2048, 747);
            const AADSecondOrderResults b = simulate_aad_bumped_second_order(p1, m1, row, 2048, 747, 1e-5);
            EXPECT_NEAR(a.price, b.price, 1e-10 * std::abs(b.price));
            EXPECT_NEAR(a.first, b.first, 1e-9 * std::abs(b.first));
            for (std::size_t j = 0; j < a.second.size(); ++j)
                EXPECT_NEAR(a.second[j], b.second[j], 1e-5 * std::abs(b.second[j]) + 1e-7) << row << ", " << j;
        }
    }

    // ── the engines ─────────────────────────────────────────────────────────

    TEST(PreintegrationRoughBergomi, TheBitsDoNotDependOnTheThreads)
    {
        ThreadPool pool;
        pool.start(2);
        for (const SamplerKind sampler : {SamplerKind::PseudoRandom, SamplerKind::Sobol})
            for (const Named &n : {kProducts[1], kProducts[5]})
            {
                const ScriptedProduct<Real> p = product(n.script);
                RoughBergomiSimModel<Real> m = dated_model();
                const SimulationMCResult a = simulate(p, m, cpu(4096, sampler)),
                                         b = simulate(p, m, cpu(4096, sampler), &pool);
                EXPECT_NE(a.diagnostics.find("+ analytic preintegration"), std::string::npos) << a.diagnostics;
                EXPECT_EQ(a.npv(), b.npv()) << n.name;
                EXPECT_EQ(a.std_error(), b.std_error()) << n.name;

                const ScriptedProduct<Number> q = product<Number>(n.script);
                RoughBergomiSimModel<Number> one = dated_model<Number>(), many = one;
                const AADSimulResults c = simulate_aad(q, one, 2048, 5, first_aad_payoff, RngKind::Philox, sampler);
                const AADSimulResults d =
                    simulate_aad(q, many, 2048, 5, first_aad_payoff, RngKind::Philox, sampler, nullptr, &pool);
                EXPECT_EQ(c.price, d.price) << n.name;
                EXPECT_EQ(c.risks, d.risks) << n.name;
                EXPECT_EQ(c.risk_std_errors, d.risk_std_errors) << n.name;
            }
    }

    TEST(PreintegrationRoughBergomi, WithoutABrownianMotionOfItsOwnTheRouteIsUnchanged)
    {
        ScriptSettings off;
        const ScriptedProduct<Real> asked = product(kProducts[0].script), plain(kProducts[0].script, ctx(), off);
        for (const double rho : {-1.0, 1.0})
        {
            Params p = kParams;
            p[5] = rho;
            RoughBergomiSimModel<Real> m = dated_model(p);
            const SimulationMCResult a = simulate(asked, m, cpu(2000)), b = simulate(plain, m, cpu(2000));
            EXPECT_EQ(a.npv(), b.npv());
            EXPECT_EQ(a.std_error(), b.std_error());
            EXPECT_NE(a.diagnostics.find("no analytic preintegration"), std::string::npos) << a.diagnostics;
        }
    }

} // namespace quantModeling
