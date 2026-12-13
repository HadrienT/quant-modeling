// Seasoned variance and volatility swaps (issue 573): a swap whose
// observation period started before the valuation date, priced from its
// realised sum of squares, its last fixing and its whole annualisation.
//
// Acceptance (the issue's): a swap priced mid-life on a path whose past
// fixings are given equals the fresh swap's conditional expectation, by a
// closed form for the Black-Scholes variance swap, and the library's own
// template priced by Monte Carlo with those fixings replayed.

#include <gtest/gtest.h>

#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/pricers/adapters/equity_vol_swap.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "support/library_product.hpp"
#include "support/variance_swap_oracle.hpp"

#include <cmath>
#include <map>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr double kS = 100.0, kR = 0.04, kQ = 0.01, kVol = 0.25;

        /// A rendered template seen from a later date: every event on or
        /// before it fixed on the given path, the rest still to come.
        struct Seasoned
        {
            library_test::RenderedCase c;
            Date valuation;
            std::map<Date, std::vector<double>> fixings;
            std::vector<double> future; ///< event times after the valuation date (ACT/365F)
            double realised = 0.0;      ///< sum of ln^2 over the past fixings
            double last = 0.0;          ///< the last past fixing
            double annualisation = 0.0; ///< the template's 252 / n
        };

        Seasoned season(const std::string &id, int days_in, const std::vector<double> &path)
        {
            Seasoned s;
            s.c = library_test::rendered(id);
            s.valuation = s.c.valuation + days_in;
            // every date, the product seen from the day before its start
            const ScriptedProduct<Real> all(s.c.script, ValuationContext{s.c.valuation - 1});
            const std::vector<Date> dates = all.event_dates();
            std::vector<double> past;
            for (const Date &d : dates)
            {
                if (d <= s.valuation)
                {
                    s.fixings[d] = {path.at(past.size())};
                    past.push_back(path.at(past.size()));
                }
                else
                    s.future.push_back(static_cast<double>(d - s.valuation) / 365.0);
            }
            for (std::size_t i = 1; i < past.size(); ++i)
                s.realised += std::pow(std::log(past[i] / past[i - 1]), 2);
            s.last = past.back();
            s.annualisation = 252.0 / static_cast<double>(dates.size() - 1);
            return s;
        }

        VarianceSwapBSInput bs_variance(const Seasoned &s, double spot)
        {
            VarianceSwapBSInput in{};
            in.spot = spot;
            in.rate = kR;
            in.dividend = kQ;
            in.vol = kVol;
            in.maturity = s.future.back();
            in.strike_var = 0.04; // the template's 20 % strike
            in.notional = 10000.0;
            in.observation_dates = s.future;
            in.realised_sum_sq = s.realised;
            in.last_fixing = s.last;
            in.annualisation = s.annualisation;
            return in;
        }

        VolatilitySwapBSInput bs_volatility(const Seasoned &s, double spot)
        {
            VolatilitySwapBSInput in{};
            in.spot = spot;
            in.rate = kR;
            in.dividend = kQ;
            in.vol = kVol;
            in.maturity = s.future.back();
            in.strike_vol = 0.2;
            in.notional = 100.0 * 1000.0; // vega notional 1,000 per point
            in.observation_dates = s.future;
            in.realised_sum_sq = s.realised;
            in.last_fixing = s.last;
            in.annualisation = s.annualisation;
            return in;
        }

        /// The seasoned template by Monte Carlo under Black-Scholes, its past
        /// replayed on the fixings.
        SimulationMCResult seasoned_mc(const Seasoned &s, double spot, int paths, int seed)
        {
            auto fixings = s.fixings;
            fixings[s.valuation] = {spot};
            const ScriptedProduct<Real> product(s.c.script, ValuationContext{s.valuation}, {}, fixings);
            auto model = scripting::make_script_model<Real>(library_test::black_scholes(spot, kR, kQ, kVol));
            return simulate_script(product, *model, library_test::paths(paths, seed));
        }

        // A path that has moved: the first five monthly fixings of the
        // template (start included), then today's spot apart from the last.
        const std::vector<double> kPath{100.0, 106.0, 97.5, 101.0, 92.0, 95.5};
        constexpr double kToday = 98.7;
        constexpr int kDaysIn = 140; // 2026-10-19, between two monthly fixings
    } // namespace

    TEST(SeasonedVarianceSwap, BlackScholesMidLifeIsTheConditionalExpectation)
    {
        // E[A (R + (c + X_1)^2 + sum X_i^2)] with c = ln(S / S_last) and X_i
        // ~ N(mu dt_i, sigma^2 dt_i): R + c^2 + 2 c mu dt_1 + sum (sigma^2
        // dt_i + mu^2 dt_i^2).
        const Seasoned s = season("variance_swap_1m_1y", kDaysIn, kPath);
        ASSERT_EQ(s.fixings.size(), kPath.size());
        const double mu = kR - kQ - 0.5 * kVol * kVol, c = std::log(kToday / s.last);
        double expected = s.realised + c * c + 2.0 * c * mu * s.future.front(), prev = 0.0;
        for (const double t : s.future)
        {
            expected += kVol * kVol * (t - prev) + mu * mu * (t - prev) * (t - prev);
            prev = t;
        }
        const double T = s.future.back();
        const double closed = 10000.0 * std::exp(-kR * T) * (s.annualisation * expected - 0.04);
        const PricingResult engine = default_registry().price(
            {InstrumentKind::VarianceSwap, ModelKind::BlackScholes, EngineKind::Analytic, bs_variance(s, kToday)});
        EXPECT_NEAR(engine.npv, closed, 1e-11 * std::abs(closed));
    }

    TEST(SeasonedVarianceSwap, BlackScholesMidLifeMatchesTheTemplateWithItsFixingsReplayed)
    {
        // The library's variance and volatility swap scripts, priced mid-life
        // with their past fixings given by hand: the Monte Carlo is within 3
        // standard errors of the seasoned closed forms, which differ from the
        // fresh swap's by far more than that.
        int seed = 5;
        for (const char *id : {"variance_swap_1m_1y", "volatility_swap_1m_1y"})
        {
            const Seasoned s = season(id, kDaysIn, kPath);
            const bool variance = std::string(id).rfind("variance", 0) == 0;
            const double engine = variance ? price_variance_swap_bs_analytic(bs_variance(s, kToday)).npv
                                           : price_volatility_swap_bs_analytic(bs_volatility(s, kToday)).npv;
            const auto mc = seasoned_mc(s, kToday, 400000, seed++);
            const double v = library_test::npv(mc), se = library_test::std_error(mc);
            std::cout << "[seasoned] " << id << " engine=" << engine << " mc=" << v << " se=" << se
                      << " z=" << (v - engine) / se << "\n";
            EXPECT_NEAR(v, engine, 3.0 * se) << id;

            // the realised part matters: dropped, the price moves by many
            // standard errors
            Seasoned fresh = s;
            fresh.realised = 0.0;
            fresh.last = kToday;
            const double without = variance ? price_variance_swap_bs_analytic(bs_variance(fresh, kToday)).npv
                                            : price_volatility_swap_bs_analytic(bs_volatility(fresh, kToday)).npv;
            EXPECT_GT(std::abs(without - engine), 20.0 * se) << id;
        }
    }

    TEST(SeasonedVarianceSwap, AFreshSwapIsTheSeasonedOneWithNothingRealised)
    {
        // Seasoned on its start date (no past return, the last fixing the
        // spot) a swap is the fresh one annualised the same; with A = 1 / T
        // it is the library's fresh swap.
        const std::vector<double> dates{0.25, 0.5, 0.75, 1.0};
        for (const double last : {0.0, kS})
        {
            VarianceSwapBSInput in{kS, kR, kQ, kVol, 1.0, 0.05, 100.0, dates};
            const double fresh = price_variance_swap_bs_analytic(in).npv;
            in.last_fixing = last;
            in.annualisation = 1.0;
            EXPECT_NEAR(price_variance_swap_bs_analytic(in).npv, fresh, 1e-14) << last;

            VolatilitySwapBSInput vol{kS, kR, kQ, kVol, 1.0, 0.2, 100.0, dates};
            const double fresh_vol = price_volatility_swap_bs_analytic(vol).npv;
            vol.last_fixing = last;
            vol.annualisation = 1.0;
            EXPECT_NEAR(price_volatility_swap_bs_analytic(vol).npv, fresh_vol, 1e-12) << last;
        }
    }

    TEST(SeasonedVarianceSwap, ContinuousVolatilitySwapUnderBlackScholesIsTheRootOfItsKnownVariance)
    {
        // Continuous monitoring under a flat vol: the whole variance is known,
        // A (R + sigma^2 T), so the Laplace route with the realised offset
        // must return its root, for every realised part.
        for (const double realised : {0.0, 0.003, 0.02, 0.4})
        {
            VolatilitySwapBSInput in{kS, kR, kQ, kVol, 0.5, 0.0, 1.0, {}};
            in.realised_sum_sq = realised;
            in.annualisation = 1.0 / 1.5; // a year and a half, a year gone
            const double fair = price_volatility_swap_bs_analytic(in).npv / std::exp(-kR * 0.5);
            EXPECT_NEAR(fair, std::sqrt((realised + kVol * kVol * 0.5) / 1.5), 1e-14) << realised;
        }
    }

    TEST(SeasonedVarianceSwap, HestonAndBatesSeasonedAgainstTheOracle)
    {
        // Variance: A (R + c^2 + 2 c E[X_1 + J_1] + the oracle's sum of the
        // fresh second moments). Continuous volatility: the oracle's Laplace
        // quadrature with the realised offset e^{-s A R}.
        const test_support::HestonSV p{0.05, 2.0, 0.04, 0.6, -0.7};
        const test_support::LogJumps j{0.5, -0.1, 0.15};
        const std::vector<double> dates{0.1, 0.35, 0.6, 0.85};
        const double R = 0.012, last = 103.0, A = 1.0 / 1.25, T = 0.85;
        for (const bool jumps : {false, true})
        {
            const test_support::LogJumps jj = jumps ? j : test_support::LogJumps{};
            RealisedVarianceHestonInput in{};
            in.spot = kS;
            in.rate = kR;
            in.dividend = kQ;
            in.heston = HestonParams{p.v0, p.kappa, p.theta, p.xi, p.rho};
            in.jump_intensity = jj.lambda;
            in.jump_mean = jj.a;
            in.jump_vol = jj.b;
            in.maturity = T;
            in.strike = 0.0;
            in.notional = 1.0;
            in.observation_dates = dates;
            in.realised_sum_sq = R;
            in.last_fixing = last;
            in.annualisation = A;
            const ModelKind mk = jumps ? ModelKind::Bates : ModelKind::Heston;
            const double df = std::exp(-kR * T);
            const double ours =
                default_registry().price({InstrumentKind::VarianceSwap, mk, EngineKind::Analytic, in}).npv / df;
            const double c = std::log(kS / last);
            const auto [EX, EX2] = test_support::heston_log_moments(p, 0.0, dates.front(), kR - kQ - jj.compensator());
            (void)EX2;
            const double oracle =
                A * (R + c * c + 2.0 * c * (EX + jj.mean(dates.front())) +
                     test_support::heston_sum_squared_returns(p, dates, kR, kQ, jj));
            EXPECT_NEAR(ours, oracle, 1e-13 * oracle) << jumps;

            in.observation_dates.clear();
            in.last_fixing = 0.0;
            const double vol =
                default_registry().price({InstrumentKind::VolatilitySwap, mk, EngineKind::Analytic, in}).npv / df;
            const double vol_oracle = test_support::expected_sqrt(
                [&](double s)
                {
                    return -s * A * R + test_support::heston_integrated_variance_log_laplace(p, T, s * A) +
                           test_support::jump_square_log_laplace(jj, T, s * A);
                });
            EXPECT_NEAR(vol, vol_oracle, 1e-12 * vol_oracle) << jumps;
            in.realised_sum_sq = 0.0;
            in.annualisation = 0.0;
            const double fresh =
                default_registry().price({InstrumentKind::VolatilitySwap, mk, EngineKind::Analytic, in}).npv / df;
            EXPECT_GT(vol, fresh * std::sqrt(T * A)) << jumps; // the realised part adds under the root
        }
    }

    TEST(SeasonedVarianceSwap, RefusesASeasonedSwapWithoutItsAnnualisation)
    {
        // Annualised by the time left (the bug of issue 573), a seasoned swap
        // would be wrong silently: its annualisation is required. A
        // continuous swap has no last fixing.
        VarianceSwapBSInput in{kS, kR, kQ, kVol, 0.5, 0.04, 100.0, {0.25, 0.5}};
        in.realised_sum_sq = 0.01;
        EXPECT_THROW(price_variance_swap_bs_analytic(in), InvalidInput);
        in.realised_sum_sq = 0.0;
        in.last_fixing = 101.0;
        EXPECT_THROW(price_variance_swap_bs_analytic(in), InvalidInput);
        in.annualisation = 1.0;
        EXPECT_NO_THROW(price_variance_swap_bs_analytic(in));
        in.observation_dates.clear();
        EXPECT_THROW(price_variance_swap_bs_analytic(in), InvalidInput);
        in.last_fixing = 0.0;
        in.realised_sum_sq = -0.1;
        EXPECT_THROW(price_variance_swap_bs_analytic(in), InvalidInput);
    }
} // namespace quantModeling
