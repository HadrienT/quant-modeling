#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "support/rqmc_tolerance.hpp"

#include <cmath>
#include <string>
#include <utility>
#include <vector>

// The hybrids' carry term structure (issue 635): hull_white and
// heston_hull_white step the equity on a deterministic carry curve
// C(t) = exp(-integral of q) on top of the scalar dividend, so that the
// equity forward S e^{-qT} C(T) / P(0, T) can be put on the option market's
// at every expiry while the rates stay on the government curve.
namespace quantModeling
{
    namespace
    {
        using scripting::make_script_model;
        using scripting::ScriptModelSpec;

        const Date kToday = Date::from_iso("2024-06-03");

        double years(const Date &d)
        {
            return (d - kToday) / 365.0;
        }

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

        /// A non-flat carry: q(T) T = 0.5 % at 3 months, 0.2 % at 1 year
        /// (a negative forward carry, an implied repo), 2.6 % at 2 years,
        /// 7.5 % at 4 years -- forward carries of 2 %, -0.4 %, 2.4 %, 2.45 %.
        std::vector<double> carry_times()
        {
            return {0.25, 1.0, 2.0, 4.0};
        }
        std::vector<double> carry_dfs()
        {
            return {std::exp(-0.005), std::exp(-0.002), std::exp(-0.026), std::exp(-0.075)};
        }

        ScriptModelSpec hull_white(double rho)
        {
            ScriptModelSpec s;
            s.model = "hull_white";
            s.spot = 100.0;
            s.dividend = 0.004;
            s.vol = 0.25;
            s.hw_mean_reversion = 0.05;
            s.hw_sigma = 0.012;
            s.hw_rho = rho;
            s.curve_times = curve_times();
            s.curve_dfs = curve_dfs();
            s.carry_times = carry_times();
            s.carry_dfs = carry_dfs();
            return s;
        }

        ScriptModelSpec heston_hull_white(double rho_sr, double rho_vr)
        {
            ScriptModelSpec s = hull_white(rho_sr);
            s.model = "heston_hull_white";
            s.heston = HestonParams{0.04, 1.5, 0.04, 0.8, -0.5};
            s.hw_sigma = 0.015;
            s.hw_rho_variance = rho_vr;
            s.max_dt = 1.0 / 12.0;
            return s;
        }

        SimulationMCResult run(const std::string &script, const ScriptModelSpec &spec, int paths,
                               bool control_variate = false)
        {
            ScriptedProduct<Real> product(script, ValuationContext{kToday});
            auto model = make_script_model<Real>(spec);
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = 5;
            s.mc_control_variate = control_variate;
            return simulate<Real>(product, *model, s);
        }

        /// S0 e^{-qT} C(T): what S(T) / B(T) has for mean.
        double deflated_forward(const ScriptModelSpec &s, double T)
        {
            const DiscountCurve carry(s.carry_times, s.carry_dfs, CurveExtrapolation::FlatZeroRate);
            return s.spot * std::exp(-s.dividend * T) * carry.discount(T);
        }
    } // namespace

    TEST(HybridCarryCurve, FlatZeroRateExtrapolatesTheFirstAndLastCarryRates)
    {
        // Log-linear inside, -ln DF(t_1) / t_1 before the first pillar and
        // -ln DF(t_n) / t_n past the last: q(T) flat outside the pillars.
        const DiscountCurve c(carry_times(), carry_dfs(), CurveExtrapolation::FlatZeroRate);
        EXPECT_NEAR(-std::log(c.discount(0.1)) / 0.1, 0.02, 1e-14);
        EXPECT_NEAR(-std::log(c.discount(1.5)), 0.5 * (0.002 + 0.026), 1e-14);
        EXPECT_NEAR(-std::log(c.discount(9.0)) / 9.0, 0.075 / 4.0, 1e-14);
        for (std::size_t i = 0; i < carry_times().size(); ++i)
            EXPECT_DOUBLE_EQ(c.discount(carry_times()[i]), carry_dfs()[i]);
        // log_discount_weights agrees with discount() everywhere.
        std::vector<std::pair<std::size_t, Real>> w;
        for (const double t : {0.1, 0.25, 0.7, 1.0, 3.3, 4.0, 9.0})
        {
            c.log_discount_weights(t, w);
            double log_df = 0.0;
            for (const auto &[j, wj] : w)
                log_df += wj * std::log(carry_dfs()[j]);
            EXPECT_NEAR(log_df, std::log(c.discount(t)), 1e-15) << t;
        }
    }

    TEST(HybridCarryCurve, TheForwardReadsTheCarryCurveExactly)
    {
        // fwd(T) / spot() read at t1 is e^{-q (T - t1)} C(T) / C(t1) / P(t1, T):
        // deterministic once sigma_r -> 0 (P(t1, T) = P(0, T) / P(0, t1)),
        // whatever the equity's law, and paid at t1 its price is that times
        // P(0, t1). Inside the carry pillars, on one and past the last.
        const DiscountCurve gov(curve_times(), curve_dfs(), CurveExtrapolation::FlatForward);
        const Date t1 = kToday + 30;
        for (ScriptModelSpec spec : {hull_white(0.3), heston_hull_white(0.3, -0.2)})
        {
            spec.hw_sigma = 1e-14;
            const DiscountCurve carry(spec.carry_times, spec.carry_dfs, CurveExtrapolation::FlatZeroRate);
            const double s = years(t1), P1 = gov.discount(s);
            for (const int days : {60, 365, 1000, 2500})
            {
                const Date T = t1 + days;
                const double t = years(T);
                const auto r =
                    run(t1.to_iso() + "\n    pays fwd(" + T.to_iso() + ") / spot()\n", spec, 1024);
                const double expected = P1 * std::exp(-spec.dividend * (t - s)) * carry.discount(t) /
                                        carry.discount(s) * P1 / gov.discount(t);
                EXPECT_NEAR(r.npv(), expected, 1e-12 * expected) << spec.model << " " << days;
            }
        }
    }

    TEST(HybridCarryCurve, TheDeflatedSpotIsAMartingaleOnTheCarryCurve)
    {
        // E[S(T) / B(T)] = S0 e^{-qT} C(T) under any correlation, on a
        // non-flat carry with a negative forward segment; so is the forward
        // read at an earlier date and paid there with its bond. Control
        // variates off (they regress on this very mean). Sobol, 16 RQMC
        // batches: the standard error has 15 degrees of freedom, so the
        // threshold is rqmc_z(4.0), the t(15) quantile with the two-sided
        // tail of 4 Gaussian standard errors (6.3e-5; issue #494).
        const Date t1 = kToday + 200, T = kToday + 1100;
        const double z = test_support::rqmc_z(4.0);
        for (const ScriptModelSpec &spec : {hull_white(-0.5), hull_white(0.6), heston_hull_white(-0.5, 0.4),
                                            heston_hull_white(0.6, -0.3)})
        {
            const double mean = deflated_forward(spec, years(T));
            const auto spot = run(T.to_iso() + "\n    pays spot()\n", spec, 1 << 17);
            EXPECT_NEAR(spot.npv(), mean, z * spot.std_error()) << spec.model << " " << spec.hw_rho;
            EXPECT_LT(spot.std_error(), 2e-3 * mean);
            const auto fwd =
                run(t1.to_iso() + "\n    pays fwd(" + T.to_iso() + ") * df(" + T.to_iso() + ")\n", spec, 1 << 17);
            EXPECT_NEAR(fwd.npv(), mean, z * fwd.std_error()) << spec.model << " " << spec.hw_rho;
        }
    }

    TEST(HybridCarryCurve, NoEquityOrRateVolLeavesTheCarryForwardOnEveryPath)
    {
        // hull_white with sigma_S = 0 and sigma_r -> 0: every path's S(T) / B(T)
        // is S0 e^{-qT} C(T), so the price is that to rounding, its standard
        // error zero to rounding -- exactness on the grid, not in the mean.
        ScriptModelSpec spec = hull_white(0.0);
        spec.vol = 0.0;
        spec.hw_sigma = 1e-14;
        for (const int days : {30, 400, 1500, 3000})
        {
            const Date T = kToday + days;
            const auto r = run(T.to_iso() + "\n    pays spot()\n", spec, 4096);
            const double mean = deflated_forward(spec, years(T));
            EXPECT_NEAR(r.npv(), mean, 1e-12 * mean) << days;
            EXPECT_LT(r.std_error(), 1e-12 * mean) << days;
        }
    }

    TEST(HybridCarryCurve, AFlatCarryCurveIsTheScalarDividend)
    {
        // A carry curve at a flat q, the scalar at 0, prices as the scalar q
        // with no curve: the same paths, the drift's q dt read as a
        // difference of logs instead (1e-12 relative: rounding).
        const std::string call = (kToday + 1500).to_iso() + "\n    pays max(spot() - 105, 0)\n";
        for (const std::string model : {"hull_white", "heston_hull_white"})
        {
            ScriptModelSpec scalar = model == "hull_white" ? hull_white(0.4) : heston_hull_white(0.4, -0.2);
            scalar.dividend = 0.015;
            scalar.carry_times.clear();
            scalar.carry_dfs.clear();
            ScriptModelSpec curve = scalar;
            curve.dividend = 0.0;
            curve.carry_times = {0.5, 2.0, 3.0};
            for (const double t : curve.carry_times)
                curve.carry_dfs.push_back(std::exp(-0.015 * t));
            const auto a = run(call, scalar, 1 << 14, true);
            const auto b = run(call, curve, 1 << 14, true);
            EXPECT_NEAR(b.npv(), a.npv(), 1e-12 * a.npv()) << model;
            EXPECT_NEAR(b.std_error(), a.std_error(), 1e-9 * a.std_error()) << model;
        }
    }

    TEST(HybridCarryCurve, RefusesMismatchedCarryPillars)
    {
        ScriptModelSpec spec = hull_white(0.0);
        spec.carry_dfs.pop_back();
        EXPECT_THROW(make_script_model<Real>(spec), InvalidInput);
    }

} // namespace quantModeling
