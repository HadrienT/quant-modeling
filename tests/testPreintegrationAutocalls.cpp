#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad2.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// Knock-outs with a rebate under the analytic preintegration (issue #747):
// the library's phoenix, whose redemptions are rebates (#370).

namespace quantModeling
{
    namespace
    {
        using aad::Number;

        const Date kToday = Date::from_iso("2027-01-04"); // the library's first date
        const std::map<Date, std::vector<double>> kFixings{{kToday, {100.0}}};

        std::string library(const std::string &name)
        {
            std::ifstream in(std::string(QM_PRODUCT_LIBRARY_DIR) + "/" + name + ".qms");
            std::stringstream text;
            text << in.rdbuf();
            EXPECT_FALSE(text.str().empty()) << name;
            return text.str();
        }

        /// The phoenix at the library's terms, written by hand: a flag and
        /// comparisons, no knock-out and no last-step quantity. `redeem` and
        /// `barrier` by observation date.
        std::string flags(const std::vector<double> &redeem, const std::vector<double> &barrier)
        {
            const char *dates[] = {"2027-07-06", "2028-01-04", "2028-07-06"};
            std::string s = "2027-01-04\n    alive = 1\n    miss = 0\n";
            for (std::size_t d = 0; d < 3; ++d)
                s += std::string(dates[d]) + "\n    if spot() >= " + std::to_string(redeem[d]) +
                     " then\n        pays alive * 1000 * (1 + 0.05 * (miss + 1))\n        alive = 0\n    endIf\n"
                     "    if spot() >= " +
                     std::to_string(barrier[d]) +
                     " then\n        pays alive * 1000 * 0.05 * (miss + 1)\n        miss = 0\n    else\n"
                     "        miss = miss + 1\n    endIf\n";
            return s + "2029-01-04\n    if spot() > 70 then\n        pays alive * 1000 * (1 + 0.05 * (miss + 1))\n    else\n"
                       "        if spot() > 60 then\n            pays alive * 1000\n        else\n"
                       "            pays alive * 10 * spot()\n        endIf\n    endIf\n";
        }
        /// The same on rebates, with levels by date.
        std::string rebates(const std::vector<double> &redeem, const std::vector<double> &barrier)
        {
            const char *dates[] = {"2027-07-06", "2028-01-04", "2028-07-06"};
            std::string s = "2027-01-04\n    miss = 0\n";
            for (std::size_t d = 0; d < 3; ++d)
                s += std::string(dates[d]) + "\n    knockOutAbove(" + std::to_string(redeem[d]) +
                     ", 1000 * (1 + 0.05 * (miss + 1)))\n    if spot() >= " + std::to_string(barrier[d]) +
                     " then\n        pays 1000 * 0.05 * (miss + 1)\n        miss = 0\n    else\n"
                     "        miss = miss + 1\n    endIf\n";
            return s + "2029-01-04\n    pays 1000 * (1 + 0.05 * (miss + 1)) * lastStepDigital(70) + 1000 * "
                       "(lastStepDigital(60) - lastStepDigital(70)) + 10 * (60 * (1 - lastStepDigital(60)) - "
                       "lastStepPut(60))\n";
        }

        struct Case
        {
            const char *name;
            std::string script;
            std::string reference; ///< the hard script; empty: the thresholds of `script`
        };
        const std::vector<Case> &cases()
        {
            static const std::vector<Case> all = {
                {"library phoenix", library("phoenix-autocall"), flags({100, 100, 100}, {70, 70, 70})},
                // The coupon barrier meets the autocall level on the second
                // date and passes it on the third, where no coupon is left.
                {"crossing levels", rebates({105, 95, 85}, {80, 95, 100}), flags({105, 95, 85}, {80, 95, 100})},
                // A coupon before every knock-out, one date with a barrier
                // and no payment before a rebate, the two sides, nothing paid at last.
                {"two sides",
                 "2027-03-01\n    if spot() > 95 then pays 3 endIf\n"
                 "2027-07-06\n    knockOutBelow(70)\n"
                 "2028-01-04\n    knockOutAbove(110, 104)\n    if spot() < 90 then pays 1 endIf\n"
                 "2028-07-06\n    knockOutBelow(75, 20)\n"
                 "2029-01-04\n    knockOutAbove(120, 130)\n    if spot() > 100 then pays 100 endIf\n",
                 ""},
                // Payments on several dates' spots, one of them a rebate's,
                // read off an earlier date, and one on a counter.
                {"several spots",
                 "2027-07-06\n    n = 0\n    x = spot()\n    pays max(spot() - 90, 0) / 10\n    if spot() < 95 then n = 1 endIf\n"
                 "2028-01-04\n    knockOutAbove(115, 50 + max(x - 80, 0))\n    pays (1 + n) * min(spot(), 105) / 20\n"
                 "2029-01-04\n    knockOutAbove(120, 100 + n)\n    pays max(105 - spot(), 0) + n * spot()\n",
                 ""},
                // Not affine: the nodes and their correction, after a rebate.
                {"power",
                 "2027-07-06\n    knockOutAbove(110, 40)\n    pays spot() * spot() / 1000\n"
                 "2029-01-04\n    if spot() > 95 then pays spot() * spot() / 200 endIf\n",
                 ""},
                // Affine payments on two dates beside one that is not.
                {"mixed",
                 "2027-07-06\n    knockOutAbove(110, 40)\n    pays spot() / 20\n"
                 "2028-07-06\n    pays spot() * spot() / 1000\n"
                 "2029-01-04\n    if spot() > 95 then pays spot() / 2 endIf\n",
                 ""},
            };
            return all;
        }

        template <class T = Real>
        ScriptedProduct<T> product(const std::string &script)
        {
            ScriptSettings s;
            s.preintegration = true;
            return ScriptedProduct<T>(script, ValuationContext{kToday}, s, kFixings);
        }
        ScriptedProduct<Real> hard(const Case &c)
        {
            ScriptSettings s;
            s.knock_outs_as_thresholds = c.reference.empty();
            return ScriptedProduct<Real>(c.reference.empty() ? c.script : c.reference, ValuationContext{kToday}, s,
                                         kFixings);
        }

        /// spot, rate, dividend, v0, kappa, theta, xi, rho, as in
        /// testPreintegration.cpp: the study's (Feller 0.19), SPY's fit of
        /// 2026-11-18 (0.13), and one above Feller (2.7).
        using Params = std::vector<double>;
        const Params kStudy{100.0, 0.05, 0.02, 0.04, 1.5, 0.04, 0.8, -0.7};
        const Params kSpy{100.0, 0.05, 0.02, 0.0485, 3.314, 0.0374, 1.377, -0.70};
        const Params kFeller{100.0, 0.05, 0.02, 0.04, 3.0, 0.04, 0.3, -0.7};

        template <class T = Real>
        BatesSimModel<T> heston(const Params &p, Time max_dt = 1.0 / 32.0)
        {
            return BatesSimModel<T>(T(p[0]), T(p[1]), T(p[2]), T(p[3]), T(p[4]), T(p[5]), T(p[6]), T(p[7]), T(0.0),
                                    T(0.0), T(0.0), max_dt);
        }
        template <class T = Real>
        BlackScholesSimModel<T> black_scholes(double spot = 100.0, double vol = 0.2)
        {
            return BlackScholesSimModel<T>(T(spot), T(0.05), T(0.02), T(vol));
        }
        enum class Law
        {
            BlackScholes,
            Euler,
            QE,
        };
        const std::vector<std::pair<const char *, Law>> kLaws = {
            {"Black-Scholes", Law::BlackScholes}, {"Heston Euler", Law::Euler}, {"Heston QE", Law::QE}};
        std::unique_ptr<ISimulationModel<Real>> model(Law law)
        {
            if (law == Law::BlackScholes)
                return std::make_unique<BlackScholesSimModel<Real>>(black_scholes());
            auto m = std::make_unique<BatesSimModel<Real>>(heston(kStudy));
            m->set_variance_scheme(law == Law::QE ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler);
            return m;
        }

        std::vector<double> draws(std::size_t n, std::uint64_t seed, std::uint64_t path, Law law)
        {
            std::vector<double> z(n);
            for (std::size_t j = 0; j < n; ++j)
                if (law == Law::BlackScholes || j % 4 < 2) // Heston reads no jump draw
                    z[j] = inverse_normal_cdf(philox_uniform(seed, path, static_cast<std::uint32_t>(j)));
            return z;
        }
        /// The draws with which generate_path() follows affine_log_spot's path.
        std::vector<double> as_generated(Law law, std::vector<double> z)
        {
            const double rho = kStudy[7], rb = std::sqrt(1.0 - rho * rho);
            if (law == Law::Euler)
                for (std::size_t i = 0; i + 3 < z.size(); i += 4)
                {
                    const double perp = z[i], v = z[i + 1];
                    z[i] = rho * v + rb * perp;
                    z[i + 1] = rb * v - rho * perp;
                }
            return z;
        }
        /// z with the terminal value of W_perp replaced by y.
        std::vector<double> at(Law law, const TimeLine &times, std::vector<double> z, double y)
        {
            const std::size_t first = law == Law::QE ? 1 : 0, stride = law == Law::BlackScholes ? 1 : 4;
            std::vector<double> d;
            double own = 0.0, prev = 0.0;
            for (const Time t : times)
                d.push_back(std::sqrt((t - prev) / times.back())), prev = t;
            for (std::size_t k = 0; k < d.size(); ++k)
                own += d[k] * z[k * stride + first];
            for (std::size_t k = 0; k < d.size(); ++k)
                z[k * stride + first] += (y - own) * d[k];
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

    TEST(PreintegrationAutocalls, ThePhoenixsPlanHasTwoSetsARedemptionDate)
    {
        const ScriptedProduct<Real> p = product(cases()[0].script);
        ASSERT_NE(p.preintegration_plan(), nullptr) << p.preintegration_refusal();
        const SmoothingPlan &plan = *p.preintegration_plan();
        EXPECT_TRUE(plan.rebates);
        EXPECT_TRUE(plan.affine_payments);
        EXPECT_FALSE(plan.zero_once_knocked_out);
        // Up to d1, to d2, to d3: the set before a date is the one up to the
        // date before. Three coupon barriers, two levels at maturity.
        ASSERT_EQ(plan.knock_outs.size(), 3u);
        for (std::size_t s = 0; s < 3; ++s)
            EXPECT_EQ(plan.knock_outs[s].above.size(), s + 1);
        EXPECT_EQ(plan.thresholds.size(), 5u);

        // A barrier that pays nothing at its date is a set of its own only
        // for the rebate that follows it: {}, {d1}, {d1, d2}.
        const ScriptedProduct<Real> q =
            product("2027-07-06\n    knockOutAbove(120)\n2028-01-04\n    knockOutAbove(110, 5)\n");
        ASSERT_NE(q.preintegration_plan(), nullptr) << q.preintegration_refusal();
        EXPECT_EQ(q.preintegration_plan()->knock_outs.size(), 2u);
        EXPECT_TRUE(q.preintegration_plan()->zero_once_knocked_out); // the first one pays nothing
    }

    // The numerical smoothing (#748) shares the planner: it refuses a rebate
    // as before, with the same words.
    TEST(PreintegrationAutocalls, TheNumericalSmoothingStillRefusesARebate)
    {
        ScriptSettings s;
        s.numerical_smoothing = true;
        for (const std::string &script :
             {cases()[0].script, std::string("2028-01-04\n    knockOutAbove(110, 5)\n    pays 1\n")})
            try
            {
                const ScriptedProduct<Real> p(script, ValuationContext{kToday}, s, kFixings);
                FAIL() << "accepted";
            }
            catch (const InvalidInput &e)
            {
                EXPECT_STREQ(e.what(), "numerical smoothing cannot take this script: a knock-out's rebate is paid at "
                                       "the date it is hit, one jump per date");
            }
    }

    // testPreintegration.cpp's strongest test, on the rebates: given the other
    // draws, the sample is the integral over y of the hard script on
    // generate_path()'s own paths. No Monte Carlo.
    TEST(PreintegrationAutocalls, GivenTheOtherDrawsTheSampleIsTheHardPayoffsIntegral)
    {
        std::vector<double> x(20), w(20);
        gauss_legendre_rule(20, x.data(), w.data());
        for (const auto &[law_name, law] : kLaws)
            for (const Case &c : cases())
            {
                const ScriptedProduct<Real> p = product(c.script), h = hard(c);
                ASSERT_NE(p.preintegration_plan(), nullptr) << c.name << p.preintegration_refusal();
                auto m = model(law), g = model(law);
                ASSERT_TRUE(preintegrates(p, *m));
                g->init(h.timeline(), h.defline());
                Preintegrator<Real> pre(p, *m, nullptr);
                const TimeLine times = m->sim_timeline();
                Scenario<Real> path;
                allocate_scenario(path, h.defline(), 1);
                std::vector<Real> out;
                const bool sampled = std::string(c.name) == "power" || std::string(c.name) == "mixed";
                double worst = 0.0, scale = 0.0;
                for (std::uint64_t k = 0; k < 40; ++k)
                {
                    const std::vector<double> z = draws(m->sim_dim(), 2, k, law);
                    double mean = 0.0;
                    if (!sampled)
                        mean = pre(z);
                    else // over the draws' own y
                        for (double left = -9.0; left < 9.0; left += 0.5)
                            for (std::size_t j = 0; j < x.size(); ++j)
                            {
                                const double y = left + 0.25 * (1.0 + x[j]);
                                mean += 0.25 * w[j] * norm_pdf(y) * pre(at(law, times, z, y));
                            }
                    pre(z);
                    std::vector<double> cuts = pre.roots();
                    for (int i = -18; i <= 18; ++i)
                        cuts.push_back(0.5 * i);
                    std::sort(cuts.begin(), cuts.end());
                    double integral = 0.0;
                    for (std::size_t i = 0; i + 1 < cuts.size(); ++i)
                        if (cuts[i] >= -9.0 && cuts[i + 1] <= 9.0 && cuts[i + 1] > cuts[i])
                            for (std::size_t j = 0; j < x.size(); ++j)
                            {
                                const double half = 0.5 * (cuts[i + 1] - cuts[i]);
                                const double y = 0.5 * (cuts[i] + cuts[i + 1]) + half * x[j];
                                g->generate_path(as_generated(law, at(law, times, z, y)), path);
                                h.payoffs(path, out);
                                integral += half * w[j] * norm_pdf(y) * out.at(0);
                            }
                    worst = std::max(worst, std::fabs(mean - integral)), scale = std::max(scale, integral);
                }
                EXPECT_LT(worst, 1e-12 * scale) << law_name << ", " << c.name << " (of " << scale << ")";
            }
    }

    TEST(PreintegrationAutocalls, PaymentsOnSeveralDatesSpotsNeedNoNodes)
    {
        const ScriptedProduct<Real> p = product(cases()[3].script);
        const SmoothingPlan &plan = *p.preintegration_plan();
        EXPECT_FALSE(plan.affine_payments);
        EXPECT_EQ(plan.linear_events, (std::vector<std::size_t>{0, 1, 2}));
        auto m = model(Law::Euler);
        ASSERT_TRUE(preintegrates(p, *m));
        Preintegrator<Real> pre(p, *m, nullptr);
        // Nothing left to draw along y.
        const TimeLine times = m->sim_timeline();
        for (std::uint64_t k = 0; k < 20; ++k)
        {
            const std::vector<double> z = draws(m->sim_dim(), 5, k, Law::Euler);
            const double here = pre(z);
            EXPECT_NEAR(pre(at(Law::Euler, times, z, -1.5)), here, 1e-12 * here);
        }
        EXPECT_TRUE(product(cases()[4].script).preintegration_plan()->linear_events.empty());
    }

    TEST(PreintegrationAutocalls, PricesAreTheHardScriptsWithinTwoStandardErrors)
    {
        int beyond = 0;
        double chi_square = 0.0;
        std::uint64_t seed = 200;
        for (const auto &[law_name, law] : kLaws)
            for (const Case &c : cases())
            {
                const ScriptedProduct<Real> p = product(c.script), h = hard(c);
                auto m = model(law), g = model(law);
                ASSERT_TRUE(preintegrates(p, *m));
                g->init(h.timeline(), h.defline());
                Preintegrator<Real> pre(p, *m, nullptr);
                Scenario<Real> path;
                allocate_scenario(path, h.defline(), 1);
                std::vector<Real> out;
                for (int s = 0; s < 4; ++s)
                {
                    Moments difference, plain, smooth;
                    ++seed;
                    for (std::uint64_t k = 0; k < 5000; ++k)
                    {
                        const std::vector<double> z = draws(m->sim_dim(), seed, k, law);
                        const double v = pre(z);
                        g->generate_path(as_generated(law, z), path);
                        h.payoffs(path, out);
                        difference.add(v - out[0]), plain.add(out[0]), smooth.add(v);
                    }
                    const double score = difference.mean() / difference.std_error();
                    chi_square += score * score;
                    if (std::fabs(score) > 2.0)
                    {
                        ++beyond;
                        std::printf("%s, %s: %g +- %g\n", law_name, c.name, difference.mean(), difference.std_error());
                    }
                    EXPECT_LT(smooth.variance(), plain.variance()) << law_name << ", " << c.name;
                }
            }
        // 60 comparisons, 2.7 expected beyond by chance: more than 7 has a
        // probability of 0.5 %; 99.6 is the chi-square's 99.9 % quantile.
        std::printf("beyond 2 SE: %d of 60, chi-square %g\n", beyond, chi_square);
        EXPECT_LE(beyond, 7);
        EXPECT_LT(chi_square, 99.6);
    }

    // On the same paths, so to the bump's own error. The variance parameters
    // above Feller only (#311). Two things a plain bump would trip on, both
    // seen on "two sides" and traced to their paths:
    //  - the price has corners where the first date to knock out changes: at
    //    1e-3 the spot bump straddles one on 2 of the 1,024 paths under SPY's
    //    fit and is 1.2e-3 relative off; from 1e-4 to 1e-6 none is;
    //  - one path above Feller has a variance near 0, whose square root bends:
    //    theta's bump of 1e-6 is 2.4e-4 off (2e-6 at 1e-7: O(h^2)). Hence
    //    the two bumps extrapolated.
    TEST(PreintegrationAutocalls, AadIsTheBumpOfThePreintegratedPrice)
    {
        const int paths = 1024;
        for (const auto &[params, checked] : {std::pair{kFeller, std::size_t{8}}, std::pair{kSpy, std::size_t{3}}})
            for (const Case &c : cases())
            {
                const ScriptedProduct<Real> p = product(c.script);
                BatesSimModel<Number> m = heston<Number>(params);
                const AADSimulResults r =
                    simulate_aad(product<Number>(c.script), m, paths, 747, first_aad_payoff, RngKind::Philox);
                BatesSimModel<Real> same = heston(params);
                EXPECT_NEAR(r.price, simulate(p, same, cpu(paths)).npv(), 1e-12 * r.price) << c.name;
                for (std::size_t j = 0; j < checked; ++j)
                {
                    const auto central = [&](double h)
                    {
                        Params up = params, down = params;
                        up[j] += h, down[j] -= h;
                        BatesSimModel<Real> a = heston(up), b = heston(down);
                        return (simulate(p, a, cpu(paths)).npv() - simulate(p, b, cpu(paths)).npv()) / (2.0 * h);
                    };
                    const double h = j == 0 ? 1e-4 : 1e-6;
                    const double bump = (4.0 * central(0.5 * h) - central(h)) / 3.0;
                    EXPECT_NEAR(r.risks[j], bump, 1e-6 * std::max(1.0, std::fabs(bump))) << c.name << ", " << j;
                }
            }
        // Black-Scholes: spot and volatility.
        for (const Case &c : cases())
        {
            const ScriptedProduct<Real> p = product(c.script);
            const auto price = [&](double spot, double vol)
            {
                BlackScholesSimModel<Real> m = black_scholes(spot, vol);
                return simulate(p, m, cpu(paths)).npv();
            };
            BlackScholesSimModel<Number> m = black_scholes<Number>();
            const AADSimulResults r =
                simulate_aad(product<Number>(c.script), m, paths, 747, first_aad_payoff, RngKind::Philox);
            const double ds = (price(100.0001, 0.2) - price(99.9999, 0.2)) / 2e-4;
            const double dv = (price(100.0, 0.2 + 1e-6) - price(100.0, 0.2 - 1e-6)) / 2e-6;
            EXPECT_NEAR(r.risks[0], ds, 1e-6 * std::max(1.0, std::fabs(ds))) << c.name;
            EXPECT_NEAR(r.risks[3], dv, 1e-6 * std::max(1.0, std::fabs(dv))) << c.name;
        }
    }

    // A payment worth 0 at today's parameters may still have a risk: at a zero
    // rate 1 - df(...) is 0 and its derivative is not.
    TEST(PreintegrationAutocalls, APaymentWorthZeroTodayKeepsItsRisks)
    {
        const std::string pay = "    pays spot() * (1 - df(2030-01-04))\n", rebate = "2027-07-06\n    knockOutAbove(110, 5)\n";
        for (const std::string &script :
             std::vector<std::string>{rebate + "2028-01-04\n" + pay + "2029-01-04\n" + pay, rebate + "2029-01-04\n" + pay,
                                      "2029-01-04\n    if spot() > 100 then pays spot() * (1 - df(2030-01-04)) endIf\n",
                                      "2029-01-04\n    if spot() > 100 then pays 100 * (1 - df(2030-01-04)) endIf\n"})
        {
            const ScriptedProduct<Real> p = product(script);
            ASSERT_NE(p.preintegration_plan(), nullptr) << p.preintegration_refusal();
            const auto at_rate = [](auto rate)
            {
                using T = decltype(rate);
                return BlackScholesSimModel<T>(T(100.0), rate, T(0.02), T(0.2));
            };
            BlackScholesSimModel<Number> m = at_rate(Number(0.0));
            const AADSimulResults r = simulate_aad(product<Number>(script), m, 256, 747, first_aad_payoff, RngKind::Philox);
            ASSERT_NE(r.diagnostics.find("analytic preintegration"), std::string::npos) << r.diagnostics;
            const double h = 1e-5;
            BlackScholesSimModel<Real> up = at_rate(h), down = at_rate(-h);
            const double bump = (simulate(p, up, cpu(256)).npv() - simulate(p, down, cpu(256)).npv()) / (2.0 * h);
            EXPECT_GT(bump, 10.0) << script;
            EXPECT_NEAR(r.risks[1], bump, 1e-6 * bump) << script;
        }
    }

    // The delta's kurtosis is under the issue's 50 under Black-Scholes (3.3)
    // and above Feller (27), NOT below it: over 400,000 paths, 168 and 199
    // under the study's parameters, 257 and 459 under SPY's (two seeds). A
    // redemption moves the payoff by hundreds at the first date, where the
    // volatility since today, 1 / the root's slope, varies most. The variance
    // is finite (that volatility is at least the first step's, v0 > 0) and
    // settles: 20,000 paths of another seed give the 400,000 paths' within four
    // sampling errors of a variance, v sqrt(kurtosis / n).
    TEST(PreintegrationAutocalls, ThePhoenixDeltasVarianceIsFinite)
    {
        const struct
        {
            const char *name;
            const Params *params;      ///< null: Black-Scholes
            double variance, kurtosis; ///< 400,000 paths' (above Feller, 100,000)
        } laws[] = {{"Black-Scholes", nullptr, 1.325, 3.28}, {"above Feller", &kFeller, 16.08, 27.4}, {"study", &kStudy, 35.12, 168.0}, {"SPY", &kSpy, 47.29, 257.0}};
        for (const auto &l : laws)
        {
            const ScriptedProduct<Number> p = product<Number>(cases()[0].script);
            std::unique_ptr<ISimulationModel<Number>> m;
            if (l.params)
                m = std::make_unique<BatesSimModel<Number>>(heston<Number>(*l.params, 1.0 / 64.0));
            else
                m = std::make_unique<BlackScholesSimModel<Number>>(black_scholes<Number>());
            aad::Tape &tape = *Number::tape;
            tape.rewind();
            m->put_parameters_on_tape();
            ASSERT_TRUE(preintegrates(p, *m));
            Preintegrator<Number> pre(p, *m, nullptr);
            tape.mark();
            Moments delta;
            for (std::uint64_t k = 0; k < 20000; ++k)
            {
                tape.rewind_to_mark();
                tape.reset_adjoints_before_mark();
                Number v = pre(draws(m->sim_dim(), 4, k, l.params ? Law::Euler : Law::BlackScholes));
                v.propagate_to_mark();
                Number::propagate_mark_to_start();
                const double d = m->parameters()[0]->adjoint();
                delta.add(d);
            }
            tape.clear();
            std::printf("%s: delta %g +- %g, variance %g, kurtosis %g\n", l.name, delta.mean(),
                        delta.std_error(), delta.variance(), delta.kurtosis());
            EXPECT_NEAR(delta.variance(), l.variance, 4.0 * l.variance * std::sqrt(l.kurtosis / delta.n)) << l.name;
            if (l.kurtosis < 50.0)
            {
                EXPECT_LT(delta.kurtosis(), 50.0) << l.name;
            }
        }
    }

    TEST(PreintegrationAutocalls, ARebateOnOneDateHasASecondOrderAndThePhoenixDoesNot)
    {
        const std::string one = "2028-01-04\n    knockOutAbove(110, 30)\n    pays max(spot() - 100, 0)\n";
        auto m2 = heston<SecondOrderNumber>(kSpy);
        auto m1 = heston<Number>(kSpy);
        const AADSecondOrderResults a = simulate_aad_second_order(product<SecondOrderNumber>(one), m2, 0, 1024, 747);
        const AADSecondOrderResults b =
            simulate_aad_bumped_second_order(product<Number>(one), m1, 0, 1024, 747, 1e-5);
        EXPECT_NEAR(a.price, b.price, 1e-10 * std::abs(b.price));
        for (const std::size_t j : {0, 1, 2})
            EXPECT_NEAR(a.second[j], b.second[j], 1e-5 * std::abs(b.second[j]) + 1e-9) << j;
        auto m = heston<SecondOrderNumber>(kSpy);
        EXPECT_THROW((void)simulate_aad_second_order(product<SecondOrderNumber>(cases()[0].script), m, 0, 64),
                     InvalidInput);
    }

    TEST(PreintegrationAutocalls, TheBitsDoNotDependOnTheThreadsTheCloneOrTheEvaluator)
    {
        ThreadPool pool;
        pool.start(3);
        ScriptSettings tree;
        tree.preintegration = true;
        tree.bytecode = false;
        for (const SamplerKind sampler : {SamplerKind::PseudoRandom, SamplerKind::Sobol})
            for (const Case &c : cases())
            {
                const ScriptedProduct<Real> p = product(c.script);
                const auto m = model(Law::Euler), clone = m->clone();
                const SimulationMCResult a = simulate(p, *m, cpu(2048, sampler)),
                                         b = simulate(p, *clone, cpu(2048, sampler), &pool);
                EXPECT_NE(a.diagnostics.find("analytic preintegration"), std::string::npos) << a.diagnostics;
                EXPECT_EQ(a.npv(), b.npv()) << c.name;
                EXPECT_EQ(a.std_error(), b.std_error()) << c.name;
                const ScriptedProduct<Real> t(c.script, ValuationContext{kToday}, tree, kFixings);
                EXPECT_EQ(simulate(t, *m, cpu(2048, sampler)).npv(), a.npv()) << c.name;

                const ScriptedProduct<Number> q = product<Number>(c.script);
                BatesSimModel<Number> one = heston<Number>(kStudy), many = one;
                const AADSimulResults d = simulate_aad(q, one, 2048, 5, first_aad_payoff, RngKind::Philox, sampler);
                const AADSimulResults e =
                    simulate_aad(q, many, 2048, 5, first_aad_payoff, RngKind::Philox, sampler, nullptr, &pool);
                EXPECT_EQ(d.price, e.price) << c.name;
                EXPECT_EQ(d.risks, e.risks) << c.name;
                EXPECT_EQ(d.risk_std_errors, e.risk_std_errors) << c.name;
            }
    }

} // namespace quantModeling
