// Black & Cox (1976) first-passage structural model (issue #530): BlackCoxFirm
// prices through the Reiner-Rubinstein closed form; the independent oracle is
// the method-of-images derivation of tests/support/credit_oracle.hpp.

#include <gtest/gtest.h>

#include "quantModeling/models/credit/merton_structural.hpp"
#include "support/credit_oracle.hpp"

#include <cmath>

namespace quantModeling
{
    namespace
    {
        namespace orc = test_support::credit;

        orc::BlackCoxFirm oracle(const BlackCoxFirm &f)
        {
            return {f.asset_value, f.asset_vol, f.rate, 0.0, f.barrier, f.barrier_growth};
        }

        /// A grid of firms whose boundary starts below the assets.
        template <class F>
        void for_each_firm(F &&check)
        {
            const Real V = 100.0, r = 0.04;
            for (const Real sigma : {0.15, 0.35})
                for (const Real D : {60.0, 90.0})
                    for (const Real gamma : {0.0, 0.02, r})
                        for (const Real C : {20.0, 50.0, 85.0})
                            for (const Time T : {0.25, 1.0, 5.0, 10.0})
                            {
                                const BlackCoxFirm f{V, sigma, D, r, C, gamma};
                                if (C >= V * std::exp(gamma * T))
                                    continue;
                                check(f, T);
                            }
        }

        // Measured over this grid: survival within 2.8e-16 of the oracle,
        // equity within 1.3e-13 (V = 100).
        TEST(BlackCoxStructural, SurvivalIsTheOraclesNoTouchProbability)
        {
            for_each_firm([](const BlackCoxFirm &f, Time T)
                          { EXPECT_NEAR(f.survival_probability(T), orc::black_cox_survival(oracle(f), T), 1e-14)
                                << "C=" << f.barrier << " gamma=" << f.barrier_growth << " T=" << T; });
        }

        TEST(BlackCoxStructural, EquityIsTheOraclesStock)
        {
            for_each_firm(
                [](const BlackCoxFirm &f, Time T)
                {
                    const Real expected = orc::black_cox_stock(oracle(f), f.debt_face, T);
                    EXPECT_NEAR(f.equity_value(T), expected, 1e-12 * f.asset_value)
                        << "C=" << f.barrier << " gamma=" << f.barrier_growth << " T=" << T;
                    EXPECT_NEAR(f.debt_value(T), f.asset_value - expected, 1e-12 * f.asset_value);
                });
        }

        // ∂S/∂D = -e^{-rT} Q(not touched, V_T > max(D, C)): the oracle's stock
        // differentiated in its strike (Richardson on central differences)
        // gives the probability of being repaid without any of the library's
        // code.
        TEST(BlackCoxStructural, DefaultProbabilityIsTheStrikeDerivativeOfTheStock)
        {
            for_each_firm(
                [](const BlackCoxFirm &f, Time T)
                {
                    const auto o = oracle(f);
                    auto central = [&](Real h)
                    {
                        return (orc::black_cox_stock(o, f.debt_face + h, T) -
                                orc::black_cox_stock(o, f.debt_face - h, T)) /
                               (2.0 * h);
                    };
                    const Real h = 1e-3 * f.debt_face;
                    const Real dS_dD = (4.0 * central(0.5 * h) - central(h)) / 3.0;
                    const Real repaid = -std::exp(f.rate * T) * dS_dD;
                    // At D = C the stock has a kink in D: the derivative is one-sided.
                    if (std::fabs(f.debt_face - f.barrier) > h)
                    {
                        EXPECT_NEAR(f.default_probability(T), 1.0 - repaid, 1e-8)
                            << "D=" << f.debt_face << " C=" << f.barrier << " gamma=" << f.barrier_growth
                            << " T=" << T;
                    }
                    // Default by the covenant or at T: never less likely than either.
                    EXPECT_GE(f.default_probability(T), 1.0 - f.survival_probability(T) - 1e-15);
                    const MertonFirm merton{f.asset_value, f.asset_vol, f.debt_face, f.rate};
                    EXPECT_GE(f.default_probability(T), merton.default_probability(T) - 1e-14);
                });
        }

        TEST(BlackCoxStructural, AVanishingBoundaryIsMerton)
        {
            const Real V = 100.0, D = 80.0, r = 0.03, sigma = 0.3;
            const MertonFirm merton{V, sigma, D, r};
            for (const Time T : {0.5, 1.0, 5.0, 10.0})
            {
                const BlackCoxFirm bc{V, sigma, D, r, 1e-6, 0.0};
                EXPECT_NEAR(bc.equity_value(T), merton.equity_value(T), 1e-11) << T;
                EXPECT_NEAR(bc.debt_value(T), merton.debt_value(T), 1e-11) << T;
                EXPECT_NEAR(bc.equity_vol(T), merton.equity_vol(T), 1e-11) << T;
                EXPECT_NEAR(bc.credit_spread(T), merton.credit_spread(T), 1e-12) << T;
                EXPECT_NEAR(bc.default_probability(T), merton.default_probability(T), 1e-13) << T;
                EXPECT_NEAR(bc.survival_probability(T), 1.0, 1e-13) << T;
            }
        }

        // First passage: a firm far above its debt but near its covenant has
        // a short-dated default probability Merton puts at zero. The spread
        // does not follow: with no default cost the bondholders take over a
        // firm worth the boundary, so the equity is a down-and-out call, below
        // Merton's call, and the debt is worth more than Merton's.
        TEST(BlackCoxStructural, ShortDatedDefaultWithoutAShortDatedSpread)
        {
            const Real V = 100.0, D = 40.0, r = 0.03, sigma = 0.3;
            const MertonFirm merton{V, sigma, D, r};
            const Time T = 0.1;
            EXPECT_LT(merton.default_probability(T), 1e-20);
            const BlackCoxFirm bc = black_cox_covenant(V, sigma, D, r, 2.2); // boundary ~88 at t = 0
            EXPECT_GT(bc.default_probability(T), 0.1);
            EXPECT_LE(bc.credit_spread(T), merton.credit_spread(T));
            for (const Real ratio : {0.2, 0.5, 0.8, 0.95})
                for (const Time t : {0.5, 2.0, 10.0})
                {
                    const BlackCoxFirm f = black_cox_covenant(V, sigma, 90.0, r, ratio);
                    const MertonFirm m{V, sigma, 90.0, r};
                    EXPECT_GE(f.debt_value(t), m.debt_value(t) - 1e-12) << ratio << " " << t;
                    EXPECT_LE(f.credit_spread(t), m.credit_spread(t) + 1e-12) << ratio << " " << t;
                    EXPECT_GE(f.default_probability(t), m.default_probability(t) - 1e-15) << ratio << " " << t;
                }
        }

        TEST(BlackCoxStructural, FullCovenantMakesTheDebtRiskless)
        {
            // Black-Cox section III, rho = 1: the boundary is the debt's
            // riskless value, never touched means V_T > D.
            const BlackCoxFirm f = black_cox_covenant(100.0, 0.3, 90.0, 0.05, 1.0);
            for (const Time T : {1.0, 5.0})
            {
                EXPECT_NEAR(f.debt_value(T), 90.0 * std::exp(-0.05 * T), 1e-11) << T;
                EXPECT_NEAR(f.credit_spread(T), 0.0, 1e-12) << T;
            }
        }

        TEST(BlackCoxStructural, ATakenOverFirmHasNoEquity)
        {
            const BlackCoxFirm f{50.0, 0.3, 90.0, 0.04, 60.0, 0.0};
            EXPECT_EQ(f.equity_value(1.0), 0.0);
            EXPECT_EQ(f.debt_value(1.0), 50.0);
            EXPECT_EQ(f.survival_probability(1.0), 0.0);
            EXPECT_EQ(f.default_probability(1.0), 1.0);
            EXPECT_THROW((void)f.equity_vol(1.0), InvalidInput);
            EXPECT_THROW((void)(BlackCoxFirm{100.0, 0.3, 90.0, 0.04, 0.0, 0.0}.equity_value(1.0)), InvalidInput);
            EXPECT_THROW((void)black_cox_covenant(100.0, 0.3, 90.0, 0.04, 0.0), InvalidInput);
        }

        // The equity vol is Itô's, its delta from the closed form's AD, checked against a central
        // difference of the equity in V.
        TEST(BlackCoxStructural, EquityVolIsTheDeltaTimesTheLeverage)
        {
            for_each_firm(
                [](const BlackCoxFirm &f, Time T)
                {
                    const Real h = 1e-3 * f.asset_value;
                    if ((f.asset_value - h) * std::exp(f.barrier_growth * T) <= f.barrier)
                        return;
                    auto central = [&](Real step)
                    {
                        BlackCoxFirm up = f, dn = f;
                        up.asset_value += step;
                        dn.asset_value -= step;
                        return (up.equity_value(T) - dn.equity_value(T)) / (2.0 * step);
                    };
                    const Real dE_dV = (4.0 * central(0.5 * h) - central(h)) / 3.0; // Richardson
                    const Real E = f.equity_value(T);
                    EXPECT_NEAR(f.equity_vol(T), dE_dV * f.asset_value * f.asset_vol / E,
                                1e-9 * f.equity_vol(T))
                        << "C=" << f.barrier << " gamma=" << f.barrier_growth << " T=" << T;
                });
        }

        TEST(BlackCoxStructural, CalibrationRecoversTheFirm)
        {
            const Real r = 0.04;
            for (const Real sigma : {0.15, 0.3, 0.6})
                for (const Real D : {30.0, 70.0, 95.0})
                    for (const Real ratio : {0.4, 0.8})
                        for (const Time T : {1.0, 3.0})
                        {
                            const BlackCoxFirm truth = black_cox_covenant(100.0, sigma, D, r, ratio);
                            const Real E = truth.equity_value(T), sE = truth.equity_vol(T);
                            const BlackCoxCalibration c =
                                calibrate_black_cox(E, sE, D, r, truth.barrier, truth.barrier_growth, T);
                            ASSERT_TRUE(c.converged) << sigma << " " << D << " " << ratio << " " << T;
                            EXPECT_LT(c.relative_residual, 1e-10);
                            EXPECT_NEAR(c.firm.asset_value, 100.0, 1e-8) << sigma << " " << D << " " << ratio;
                            EXPECT_NEAR(c.firm.asset_vol, sigma, 1e-9) << sigma << " " << D << " " << ratio;
                            EXPECT_NEAR(c.firm.equity_value(T), E, 1e-10 * E);
                            EXPECT_NEAR(c.firm.equity_vol(T), sE, 1e-10 * sE);
                        }
        }

        TEST(BlackCoxStructural, CalibrationRejectsBadInputs)
        {
            EXPECT_THROW((void)calibrate_black_cox(0.0, 0.3, 50.0, 0.04, 20.0, 0.04), InvalidInput);
            EXPECT_THROW((void)calibrate_black_cox(50.0, 0.3, 50.0, 0.04, 0.0, 0.04), InvalidInput);
            EXPECT_THROW((void)calibrate_black_cox(50.0, 0.3, 50.0, 0.04, 20.0, 0.04, 0.0), InvalidInput);
        }

    } // namespace
} // namespace quantModeling
