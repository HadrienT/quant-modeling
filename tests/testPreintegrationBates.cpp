#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad2.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// The analytic preintegration of testPreintegration.cpp under Bates: Heston
// with jumps (issue #747). The jumps are independent of the spot's own
// Brownian motion, so the log-spot stays affine in it.

namespace quantModeling
{
    namespace
    {
        using aad::Number;

        ValuationContext ctx()
        {
            return ValuationContext{Date::from_iso("2026-01-01")};
        }

        // ── products ────────────────────────────────────────────────────────

        std::string dated(const std::string &frequency, const std::string &knock_outs, const std::string &payment)
        {
            return "schedule(2026-01-02, 2026-12-31, " + frequency + ", US, F)\n" + knock_outs + "2027-01-01\n" +
                   knock_outs + "    pays " + payment + "\n";
        }
        const std::string kBoth = "    knockOutBelow(80)\n    knockOutAbove(130)\n";
        const std::string kDigital = "2027-01-01\n    if spot() > 100 then pays 100 endIf\n";
        const std::string kLastStepDigital = "2027-01-01\n    pays 100 * lastStepDigital(100)\n";
        const std::string kUpAndOut = dated("1D", "    knockOutAbove(130)\n", "max(spot() - 100, 0)");
        const std::string kDoubleBarrier = dated("1W", kBoth, "max(spot() - 100, 0)");
        const std::string kNoTouch = dated("1D", kBoth, "100");
        // Not affine in one date's spot between its roots.
        const std::string kPower = "2026-07-01\n    pays spot() / 10\n"
                                   "2027-01-01\n    if spot() > 105 then pays (spot() - 90) * (spot() - 90) / 50 endIf\n";
        struct Named
        {
            const char *name;
            const std::string &script;
        };
        const std::vector<Named> kProducts = {{"digital", kDigital},
                                              {"up-and-out", kUpAndOut},
                                              {"double barrier", kDoubleBarrier},
                                              {"double no-touch", kNoTouch},
                                              {"power", kPower}};

        template <class T = Real>
        ScriptedProduct<T> product(const std::string &script, bool preintegration = true)
        {
            ScriptSettings s;
            s.preintegration = preintegration;
            return ScriptedProduct<T>(script, ctx(), s);
        }
        /// The product's script as a hard one: thresholds for knock-outs.
        ScriptedProduct<Real> hard(const std::string &script)
        {
            ScriptSettings s;
            s.knock_outs_as_thresholds = true;
            return ScriptedProduct<Real>(script, ctx(), s);
        }

        // ── the model ───────────────────────────────────────────────────────

        /// spot, rate, dividend, v0, kappa, theta, xi, rho, lambda, jump
        /// mean, jump vol: the order of the model's parameters.
        using Params = std::vector<double>;
        // SPY's fit of 2026-11-18 (Feller 0.13) with jumps.
        const Params kSpy{100.0, 0.05, 0.02, 0.0485, 3.314, 0.0374, 1.377, -0.70, 0.5, -0.1, 0.15};
        // Four times the jumps: most paths have some.
        const Params kManyJumps{100.0, 0.05, 0.02, 0.0485, 3.314, 0.0374, 1.377, -0.70, 2.0, -0.1, 0.15};
        // Above Feller (2.7).
        const Params kFeller{100.0, 0.05, 0.02, 0.04, 3.0, 0.04, 0.3, -0.7, 2.0, -0.1, 0.15};
        constexpr std::size_t kLambda = 8;
        /// For the tests exact to rounding. as_generated()'s rotation rounds
        /// Euler's draws, and below Feller each passage of the variance near 0
        /// multiplies that rounding by xi sqrt(dt / v+) / 2: up to 4e-8 on a
        /// log-spot at SPY's parameters, with jumps or without. QE has no
        /// rotation.
        const Params &exact_params(bool qe)
        {
            return qe ? kManyJumps : kFeller;
        }

        template <class T = Real>
        BatesSimModel<T> bates(const Params &p, Time max_dt = 1.0 / 50.0, bool qe = false)
        {
            auto m = BatesSimModel<T>(T(p[0]), T(p[1]), T(p[2]), T(p[3]), T(p[4]), T(p[5]), T(p[6]), T(p[7]), T(p[8]), T(p[9]),
                                      T(p[10]), max_dt);
            m.set_variance_scheme(qe ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler);
            return m;
        }

        // ── draws ───────────────────────────────────────────────────────────

        std::vector<double> draws(std::size_t n, std::uint64_t seed, std::uint64_t path)
        {
            std::vector<double> z(n);
            for (std::size_t j = 0; j < n; ++j)
                z[j] = inverse_normal_cdf(philox_uniform(seed, path, static_cast<std::uint32_t>(j)));
            return z;
        }
        /// The draws generate_path() needs to follow the path affine_log_spot
        /// builds from z: only Euler reads the first two differently.
        std::vector<double> as_generated(bool qe, std::vector<double> z, double rho)
        {
            if (!qe)
                for (std::size_t i = 0; i < z.size(); i += 4)
                {
                    const double perp = z[i], v = z[i + 1], rb = std::sqrt(1.0 - rho * rho);
                    z[i] = rho * v + rb * perp;
                    z[i + 1] = rb * v - rho * perp;
                }
            return z;
        }
        /// z with the terminal value of W_perp / sqrt(T) replaced by y.
        std::vector<double> at(const TimeLine &times, bool qe, std::vector<double> z, double y)
        {
            std::vector<double> d;
            double prev = 0.0, own = 0.0;
            for (const Time t : times)
                d.push_back(std::sqrt((t - prev) / times.back())), prev = t;
            const std::size_t first = qe ? 1 : 0;
            for (std::size_t k = 0; k < d.size(); ++k)
                own += d[k] * z[4 * k + first];
            for (std::size_t k = 0; k < d.size(); ++k)
                z[4 * k + first] += (y - own) * d[k];
            return z;
        }

        /// d log p / d lambda of the model's last path.
        template <class T>
        double score(const BatesSimModel<T> &m)
        {
            std::vector<Real> s(m.num_params(), 0.0);
            m.add_path_score(s);
            return s[kLambda];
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

    TEST(PreintegrationBates, TheAffineLogSpotAndItsScoreAreGeneratePaths)
    {
        const ScriptedProduct<Real> p = product(kUpAndOut);
        const std::vector<SampleDef> defline = hard_defline(p.defline());
        const ForwardCurve curve =
            ForwardCurve::from_pillars(100.0, {0.25, 0.5, 1.5}, {101.5, 101.0, 106.0}, {0.988, 0.975, 0.93});
        // Several jumps in one step: 20 a year on steps of 1/50, 6 % of them.
        Params crowded = kFeller;
        crowded[kLambda] = 20.0;
        for (const auto &[qe, on_curve, many] :
             {std::tuple{false, false, false}, std::tuple{false, true, false}, std::tuple{true, false, false},
              std::tuple{true, true, false}, std::tuple{false, false, true}, std::tuple{true, false, true}})
        {
            const Params &params = many ? crowded : exact_params(qe);
            auto m = bates(params, many ? 1.0 / 50.0 : 1.0 / 252.0, qe);
            if (on_curve)
            {
                ASSERT_TRUE(m.set_forward_curve(curve));
            }
            m.init(p.timeline(), defline);
            ASSERT_TRUE(m.prepare_affine_log_spot());
            Scenario<Real> path;
            allocate_scenario(path, defline, 1);
            std::vector<Real> A(defline.size()), c(defline.size());
            double worst = 0.0, jumped = 0.0;
            const double T = p.timeline().back();
            for (std::uint64_t k = 0; k < 50; ++k)
            {
                const std::vector<double> z = draws(m.sim_dim(), 1, k);
                double y = 0.0;
                m.affine_log_spot(z, A, c, y);
                const double affine = score(m);
                m.generate_path(as_generated(qe, z, params[7]), path);
                EXPECT_EQ(affine, score(m));
                jumped += affine > -T + 0.25 ? 1.0 : 0.0; // N >= 1: N / lambda - T
                for (std::size_t e = 0; e < path.size(); ++e)
                    worst = std::max(worst, std::fabs(std::log(path[e].spots[0]) - A[e] - c[e] * y));
            }
            EXPECT_LT(worst, 1e-12) << (qe ? "QE" : "Euler") << (on_curve ? " on a curve" : "");
            EXPECT_GT(jumped, 35.0); // 1 - e^-2 = 86 %
        }
    }

    // The adjoint of a payoff integrated by nodes divides by the density at
    // the root: 1 / norm_pdf(37.8) is infinite, and the sample was NaN.
    TEST(PreintegrationBates, ARootFarInTheTailLeavesTheAdjointFinite)
    {
        const ScriptedProduct<Real> p = product(kPower);
        const std::vector<SampleDef> defline = hard_defline(p.defline());
        BatesSimModel<Real> m = bates(kFeller);
        m.init(p.timeline(), defline);
        ASSERT_TRUE(m.prepare_affine_log_spot());
        const std::vector<double> z = draws(m.sim_dim(), 6, 0);
        std::vector<Real> A(defline.size()), c(defline.size());
        double y = 0.0;
        m.affine_log_spot(z, A, c, y);
        for (const double root : {36.9, 37.8, -36.9, -37.8})
        {
            Params moved = kFeller; // the level 105 of the last date at `root`
            moved[0] *= std::exp(std::log(105.0) - A.back() - c.back() * root);
            const ScriptedProduct<Number> q = product<Number>(kPower);
            BatesSimModel<Number> n = bates<Number>(moved);
            aad::Tape &tape = *Number::tape;
            tape.rewind();
            n.put_parameters_on_tape();
            ASSERT_TRUE(preintegrates(q, n));
            Preintegrator<Number> pre(q, n, nullptr);
            tape.mark();
            Number v = pre(z);
            v.propagate_to_mark();
            Number::propagate_mark_to_start();
            EXPECT_TRUE(std::isfinite(v.value())) << root;
            for (std::size_t j = 0; j < n.num_params(); ++j)
                EXPECT_TRUE(std::isfinite(n.parameters()[j]->adjoint())) << root << ", parameter " << j;
            tape.clear();
        }
    }

    // At no jumps a central bump of the intensity asks for a negative one.
    TEST(PreintegrationBates, ABumpBelowNoJumpsIsRefused)
    {
        Params p = kSpy;
        p[kLambda] = 0.0;
        BatesSimModel<Number> m = bates<Number>(p);
        EXPECT_THROW(simulate_aad_bumped_second_order(product<Number>(kDigital), m, kLambda, 64), InvalidInput);
        EXPECT_EQ(m.parameters()[kLambda]->value(), 0.0);
        EXPECT_NO_THROW(simulate_aad_bumped_second_order(product<Number>(kDigital), m, 0, 64));
    }

    // ── the integral, path by path ──────────────────────────────────────────

    // testPreintegration.cpp's test, with jumps: given the other draws the
    // sample is the integral over y of the hard script's payoff on
    // generate_path()'s paths.
    TEST(PreintegrationBates, GivenTheOtherDrawsTheSampleIsTheHardPayoffsIntegral)
    {
        std::vector<double> x(20), w(20);
        gauss_legendre_rule(20, x.data(), w.data());
        for (const bool qe : {false, true})
            for (const Named &n : kProducts)
            {
                const ScriptedProduct<Real> p = product(n.script), h = hard(n.script);
                ASSERT_NE(p.preintegration_plan(), nullptr) << n.name << p.preintegration_refusal();
                const Params &params = exact_params(qe);
                auto m = bates(params, 1.0 / 50.0, qe), g = m;
                ASSERT_TRUE(preintegrates(p, m));
                g.init(h.timeline(), h.defline());
                Preintegrator<Real> pre(p, m, nullptr);
                Scenario<Real> path;
                allocate_scenario(path, h.defline(), 1);
                std::vector<Real> out;
                const auto payoff = [&](const std::vector<double> &z, double y)
                {
                    g.generate_path(as_generated(qe, at(m.sim_timeline(), qe, z, y), params[7]), path);
                    h.payoffs(path, out);
                    return out.at(0);
                };
                const bool sampled = !p.preintegration_plan()->affine_payments;
                double worst = 0.0;
                for (std::uint64_t k = 0; k < 8; ++k)
                {
                    const std::vector<double> z = draws(m.sim_dim(), 2, k);
                    double mean = 0.0;
                    if (!sampled)
                        mean = pre(z);
                    else // over the draws' own y
                        for (double left = -9.0; left < 9.0; left += 0.5)
                            for (std::size_t j = 0; j < x.size(); ++j)
                            {
                                const double y = left + 0.25 * (1.0 + x[j]);
                                mean += 0.25 * w[j] * norm_pdf(y) * pre(at(m.sim_timeline(), qe, z, y));
                            }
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
                                integral += half * w[j] * norm_pdf(y) * payoff(z, y);
                            }
                    worst = std::max(worst, std::fabs(mean - integral));
                }
                EXPECT_LT(worst, 1e-10) << (qe ? "QE, " : "Euler, ") << n.name;
            }
    }

    // ── Merton's closed form ────────────────────────────────────────────────

    // The variance frozen (v0 = theta, xi = 1e-9): the digital is Merton's
    // (1976) series, a Black-Scholes digital per number of jumps, and its
    // central differences are the risks, the intensity's included.
    TEST(PreintegrationBates, WithTheVarianceFrozenADigitalIsMertonsSeries)
    {
        const Params p{100.0, 0.05, 0.02, 0.04, 1.5, 0.04, 1e-9, -0.7, 0.5, -0.1, 0.15};
        const double T = ctx().t(Date::from_iso("2027-01-01"));
        const auto merton = [&](const Params &a)
        {
            const double lambda = a[8], mu = a[9], delta = a[10], k = std::exp(mu + 0.5 * delta * delta) - 1.0;
            double sum = 0.0, weight = std::exp(-lambda * T);
            for (int n = 0; n < 60; ++n)
            {
                if (n > 0)
                    weight *= lambda * T / n;
                const double mean = std::log(a[0] / 100.0) + (a[1] - a[2] - lambda * k - 0.5 * a[3]) * T + n * mu;
                sum += weight * norm_cdf(mean / std::sqrt(a[3] * T + n * delta * delta));
            }
            return 100.0 * std::exp(-a[1] * T) * sum;
        };
        const auto bumped = [&](std::size_t j, double h)
        {
            Params up = p, down = p;
            up[j] += h, down[j] -= h;
            return std::pair{merton(up), merton(down)};
        };
        BatesSimModel<Number> m = bates<Number>(p, 1.0 / 12.0);
        const AADSimulResults r = simulate_aad(product<Number>(kDigital), m, 1 << 18, 3, first_aad_payoff,
                                               RngKind::Philox);
        EXPECT_NE(r.diagnostics.find("analytic preintegration"), std::string::npos) << r.diagnostics;
        std::printf("price %.6f +- %.6f, Merton %.6f\n", r.price, r.price_std_error, merton(p));
        EXPECT_NEAR(r.price, merton(p), 3.0 * r.price_std_error);
        // Below the hard digital's: the integral takes 1 - rho^2 of the diffusion's
        // variance, not the jumps'.
        const double p_up = merton(p) / (100.0 * std::exp(-p[1] * T));
        EXPECT_LT(r.price_std_error, 0.75 * 100.0 * std::exp(-p[1] * T) * std::sqrt(p_up * (1.0 - p_up) / (1 << 18)));
        for (const std::size_t j : {0, 1, 2, 8, 9, 10})
        {
            const auto [up, down] = bumped(j, 1e-5);
            const double exact = (up - down) / 2e-5;
            std::printf("%-15s %10.6f +- %.6f, Merton %10.6f\n", r.risk_labels[j].c_str(), r.risks[j],
                        r.risk_std_errors[j], exact);
            EXPECT_NEAR(r.risks[j], exact, 3.0 * r.risk_std_errors[j]) << r.risk_labels[j];
        }
        // Gamma, by the bump of the preintegrated adjoint.
        const AADSecondOrderResults g =
            simulate_aad_bumped_second_order(product<Number>(kDigital), m, 0, 1 << 16, 3, 1e-3);
        const auto [up, down] = bumped(0, 0.05);
        EXPECT_NEAR(g.second[0], (up - 2.0 * merton(p) + down) / 0.0025, 3.0 * g.second_std_errors[0]);
    }

    // ── Monte Carlo ─────────────────────────────────────────────────────────

    // Paired on the same paths, judged together as in testPreintegration.cpp:
    // of 30 comparisons 1.4 are expected beyond 2 standard errors.
    TEST(PreintegrationBates, PricesAreTheHardScriptsWithinTwoStandardErrors)
    {
        int beyond = 0;
        double chi_square = 0.0;
        for (const bool qe : {false, true})
            for (const Named &n : kProducts)
            {
                const ScriptedProduct<Real> p = product(n.script), h = hard(n.script);
                auto m = bates(kSpy, 1.0 / 50.0, qe), g = m;
                ASSERT_TRUE(preintegrates(p, m));
                g.init(h.timeline(), h.defline());
                Preintegrator<Real> pre(p, m, nullptr);
                Scenario<Real> path;
                allocate_scenario(path, h.defline(), 1);
                std::vector<Real> out;
                for (std::uint64_t seed = 100; seed < 103; ++seed)
                {
                    Moments difference, plain, smooth;
                    for (std::uint64_t k = 0; k < 6000; ++k)
                    {
                        const std::vector<double> z = draws(m.sim_dim(), seed, k);
                        const double s = pre(z);
                        g.generate_path(as_generated(qe, z, kSpy[7]), path);
                        h.payoffs(path, out);
                        difference.add(s - out[0]), plain.add(out[0]), smooth.add(s);
                    }
                    const double z_score = difference.mean() / difference.std_error();
                    chi_square += z_score * z_score;
                    beyond += std::fabs(z_score) > 2.0 ? 1 : 0;
                    std::printf("%s, %s: %g +- %g\n", qe ? "QE" : "Euler", n.name, difference.mean(),
                                difference.std_error());
                    EXPECT_LT(smooth.variance(), plain.variance()) << n.name;
                }
            }
        EXPECT_LE(beyond, 4);        // probability 1.5 % of more
        EXPECT_LT(chi_square, 59.7); // 30 degrees of freedom, 99.9 %
    }

    // Knock-outs and last steps conditioned on the last step need it
    // lognormal, so a model with jumps refuses them; the integral does not.
    TEST(PreintegrationBates, KnockOutsArePricedWhereTheConditionedWritingIsRefused)
    {
        auto m = bates(kSpy);
        for (const std::string &script : {kUpAndOut, kNoTouch, kLastStepDigital})
        {
            // Unconditioned, a last step is the simulated spot's payoff; a knock-out has no such fallback.
            if (script == kLastStepDigital)
                EXPECT_EQ(simulate(product(script, false), m, cpu(200)).npv(),
                          simulate(product(kDigital, false), m, cpu(200)).npv());
            else
                EXPECT_THROW((void)simulate(product(script, false), m, cpu(200)), InvalidInput) << script;
            const SimulationMCResult r = simulate(product(script), m, cpu(200));
            EXPECT_NE(r.diagnostics.find("+ analytic preintegration"), std::string::npos) << r.diagnostics;
        }
        EXPECT_EQ(simulate(product(kLastStepDigital), m, cpu(2000)).npv(), simulate(product(kDigital), m, cpu(2000)).npv());
        // Without the flag nothing changes: the hard digital is priced, on its own route.
        EXPECT_EQ(simulate(product(kDigital, false), m, cpu(200)).diagnostics.find("preintegration"), std::string::npos);
    }

    // ── risks ───────────────────────────────────────────────────────────────

    // Same paths on both sides, so to the bump's own error. The intensity's
    // risk has a likelihood-ratio part (#495): its bump holds the jumps and
    // moves their density and the compensator,
    //     E[f] at lambda + h = E[(1 + h / lambda)^N e^{-h T} f(compensator at lambda + h)],
    // the compensator's move -h k being a dividend's.
    TEST(PreintegrationBates, AadIsTheBumpOfThePreintegratedPrice)
    {
        const std::size_t paths = 1024;
        for (const auto &[params, above_feller] : {std::pair{kFeller, true}, std::pair{kManyJumps, false}})
            for (const Named &n : kProducts)
            {
                const ScriptedProduct<Real> p = product(n.script);
                BatesSimModel<Number> m = bates<Number>(params);
                const AADSimulResults r =
                    simulate_aad(product<Number>(n.script), m, paths, 747, first_aad_payoff, RngKind::Philox);
                /// The mean over the run's paths, weighted for lambda + h.
                const auto mean = [&](const Params &q, double h)
                {
                    BatesSimModel<Real> same = bates(q);
                    EXPECT_TRUE(preintegrates(p, same));
                    Preintegrator<Real> pre(p, same, nullptr);
                    const double T = p.timeline().back(), lambda = q[kLambda];
                    double sum = 0.0;
                    for (std::size_t k = 0; k < paths; ++k)
                    {
                        const double f = pre(draws(same.sim_dim(), 747, k));
                        const double jumps = lambda * (score(same) + T);
                        sum += f * std::exp(jumps * std::log1p(h / lambda) - h * T);
                    }
                    return sum / static_cast<double>(paths);
                };
                EXPECT_NEAR(r.price, mean(params, 0.0), 1e-11) << n.name;
                for (std::size_t j = 0; j < params.size(); ++j)
                {
                    if (!above_feller && j >= 3 && j <= 7)
                        continue; // Euler's truncated variance (#311)
                    const double h = j == 0 ? 1e-3 : 1e-6;
                    Params up = params, down = params;
                    const double k = std::exp(params[9] + 0.5 * params[10] * params[10]) - 1.0;
                    const std::size_t moved = j == kLambda ? 2 : j;
                    const double by = j == kLambda ? h * k : h;
                    up[moved] += by, down[moved] -= by;
                    const double bump =
                        (mean(up, j == kLambda ? h : 0.0) - mean(down, j == kLambda ? -h : 0.0)) / (2.0 * h);
                    EXPECT_NEAR(r.risks[j], bump, 1e-6 * std::max(1.0, std::fabs(bump)))
                        << n.name << ", " << r.risk_labels[j];
                }
            }
    }

    // Below Feller, against the only writing Bates had: the hard script
    // smoothed, here over a width of 3 % of the spot. The kurtosis is
    // held to 50 for the digital and the up-and-out only. The no-touch's is
    // not: a jump that lands next to the low barrier in the first weeks meets
    // a slope c(t) still near 0, and the root's slope is 1 / (S0 c(t)). Over
    // 400,000 to 1.5 million paths it is 95 to 670 by sample, 20 without jumps
    // (WP 26 "§ #747").
    TEST(PreintegrationBates, TheDeltasVarianceIsBelowTheSmoothedScripts)
    {
        for (const Named &n : {kProducts[0], kProducts[1], kProducts[3]})
        {
            ScriptSettings smoothed;
            smoothed.knock_outs_as_thresholds = smoothed.fuzzy = true;
            smoothed.default_eps = 3.0;
            const ScriptedProduct<Number> p = product<Number>(n.script), f(n.script, ctx(), smoothed);
            Moments delta[2];
            for (const bool pre : {false, true})
            {
                BatesSimModel<Number> m = bates<Number>(kSpy, 1.0 / 252.0);
                aad::Tape &tape = *Number::tape;
                tape.rewind();
                m.put_parameters_on_tape();
                std::optional<Preintegrator<Number>> integral;
                Scenario<Number> path;
                std::vector<Number> out(1);
                if (pre)
                {
                    ASSERT_TRUE(preintegrates(p, m));
                    integral.emplace(p, m, nullptr);
                }
                else
                {
                    m.init(f.timeline(), f.defline());
                    allocate_scenario(path, f.defline(), 1);
                }
                tape.mark();
                for (std::uint64_t k = 0; k < 10000; ++k)
                {
                    tape.rewind_to_mark();
                    tape.reset_adjoints_before_mark();
                    const std::vector<double> z = draws(m.sim_dim(), 3, k);
                    if (pre)
                        out[0] = (*integral)(z);
                    else
                    {
                        m.generate_path(z, path);
                        f.payoffs(path, out);
                    }
                    out[0].propagate_to_mark();
                    Number::propagate_mark_to_start();
                    delta[pre].add(m.parameters()[0]->adjoint());
                }
                tape.clear();
            }
            std::printf("%s: variance %g smoothed, %g preintegrated, kurtosis %g\n", n.name, delta[0].variance(),
                        delta[1].variance(), delta[1].kurtosis());
            EXPECT_GT(delta[1].variance(), 0.0);
            EXPECT_LT(delta[1].variance(), 0.5 * delta[0].variance()) << n.name;
            if (n.script != kNoTouch)
            {
                EXPECT_LT(delta[1].kurtosis(), 50.0) << n.name;
            }
        }
    }

    TEST(PreintegrationBates, TheTangentIsRefusedWithJumps)
    {
        auto m = bates<SecondOrderNumber>(kSpy);
        EXPECT_THROW((void)simulate_aad_second_order(product<SecondOrderNumber>(kDigital), m, 0, 64), InvalidInput);
    }

    // ── bits ────────────────────────────────────────────────────────────────

    TEST(PreintegrationBates, WithoutIntensityTheJumpsAreNotRead)
    {
        Params heston = kSpy, idle = kSpy;
        heston[8] = heston[9] = heston[10] = 0.0;
        idle[8] = 0.0;
        for (const bool qe : {false, true})
            for (const Named &n : kProducts)
            {
                const ScriptedProduct<Real> p = product(n.script);
                auto a = bates(heston, 1.0 / 50.0, qe), b = bates(idle, 1.0 / 50.0, qe);
                ASSERT_TRUE(preintegrates(p, a));
                ASSERT_TRUE(preintegrates(p, b));
                Preintegrator<Real> pa(p, a, nullptr), pb(p, b, nullptr);
                for (std::uint64_t k = 0; k < 200; ++k)
                {
                    const std::vector<double> z = draws(a.sim_dim(), 5, k);
                    std::vector<double> none = z;
                    for (std::size_t i = 0; i < z.size(); i += 4)
                        none[i + 2] = none[i + 3] = 0.0;
                    ASSERT_EQ(pa(none), pb(z)) << n.name;
                }
            }
    }

    TEST(PreintegrationBates, TheBitsDoNotDependOnTheThreadsNorOnTheClone)
    {
        ThreadPool pool;
        pool.start(3);
        for (const SamplerKind sampler : {SamplerKind::PseudoRandom, SamplerKind::Sobol})
            for (const Named &n : {kProducts[2], kProducts[4]})
            {
                const ScriptedProduct<Real> p = product(n.script);
                for (const bool qe : {false, true})
                {
                    auto m = bates(kManyJumps, 1.0 / 50.0, qe);
                    const auto copy = m.clone();
                    const SimulationMCResult a = simulate(p, m, cpu(4096, sampler)),
                                             b = simulate(p, *copy, cpu(4096, sampler), &pool);
                    EXPECT_EQ(a.npv(), b.npv()) << n.name;
                    EXPECT_EQ(a.std_error(), b.std_error()) << n.name;
                }
                const ScriptedProduct<Number> q = product<Number>(n.script);
                BatesSimModel<Number> one = bates<Number>(kManyJumps), many = one;
                const AADSimulResults c = simulate_aad(q, one, 2048, 5, first_aad_payoff, RngKind::Philox, sampler);
                const AADSimulResults d =
                    simulate_aad(q, many, 2048, 5, first_aad_payoff, RngKind::Philox, sampler, nullptr, &pool);
                EXPECT_EQ(c.price, d.price) << n.name;
                EXPECT_EQ(c.risks, d.risks) << n.name; // the score's part included
                EXPECT_EQ(c.risk_std_errors, d.risk_std_errors) << n.name;
            }
    }

} // namespace quantModeling
