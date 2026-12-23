#include <gtest/gtest.h>

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/analytic/short_rate.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/rates/short_rate_sim_model.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/instruments/rates/bond_option.hpp"
#include "quantModeling/instruments/rates/capfloor.hpp"
#include "quantModeling/instruments/rates/fixed_rate_bond.hpp"
#include "quantModeling/instruments/rates/zero_coupon_bond.hpp"
#include "quantModeling/models/rates/cir.hpp"
#include "quantModeling/models/rates/hull_white.hpp"
#include "quantModeling/models/rates/short_rate_model.hpp"
#include "quantModeling/models/rates/vasicek.hpp"
#include "quantModeling/pricers/adapters/rates_short_rate.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "support/bond_yield_oracle.hpp"

#include <Eigen/Dense>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

using namespace quantModeling;

// ═════════════════════════════════════════════════════════════════════════════
//  Model construction & parameter access
// ═════════════════════════════════════════════════════════════════════════════

TEST(ShortRateModels, VasicekConstruction)
{
    VasicekModel m(0.5, 0.05, 0.01, 0.03);
    EXPECT_DOUBLE_EQ(m.r0(), 0.03);
    EXPECT_DOUBLE_EQ(m.mean_reversion(), 0.5);
    EXPECT_DOUBLE_EQ(m.long_term_rate(), 0.05);
    EXPECT_DOUBLE_EQ(m.volatility(), 0.01);
    EXPECT_EQ(m.model_name(), "VasicekModel");
}

TEST(ShortRateModels, VasicekInvalidParams)
{
    EXPECT_THROW(VasicekModel(-0.1, 0.05, 0.01, 0.03), InvalidInput); // a <= 0
    EXPECT_THROW(VasicekModel(0.5, 0.05, -0.01, 0.03), InvalidInput); // sigma <= 0
}

TEST(ShortRateModels, CIRConstruction)
{
    CIRModel m(0.5, 0.05, 0.01, 0.04);
    EXPECT_DOUBLE_EQ(m.r0(), 0.04);
    EXPECT_DOUBLE_EQ(m.mean_reversion(), 0.5);
    EXPECT_DOUBLE_EQ(m.long_term_rate(), 0.05);
    EXPECT_DOUBLE_EQ(m.volatility(), 0.01);
    EXPECT_EQ(m.model_name(), "CIRModel");
    EXPECT_TRUE(m.feller_satisfied());
}

TEST(ShortRateModels, CIRBelowFellerIsAcceptedByTheMonteCarloToo)
{
    // sigma^2 = 1.0, 2ab = 2*0.5*0.05 = 0.05 < 1.0: a valid CIR (#544), which
    // the short-rate Monte Carlo now steps exactly (#605) instead of refusing.
    auto m = std::make_shared<CIRModel>(0.5, 0.05, 1.0, 0.04);
    EXPECT_FALSE(m->feller_satisfied());
    EXPECT_NO_THROW(ShortRateSimModel{m});
    EXPECT_NO_THROW(ShortRateSimModel{std::make_shared<CIRModel>(0.5, 0.05, 0.01, 0.04)});
}

namespace
{
    /// Probabilists' Gauss-Hermite nodes and weights (summing to 1), Golub-Welsch.
    void gauss_hermite_nodes(int m, std::vector<double> &x, std::vector<double> &w)
    {
        Eigen::MatrixXd J = Eigen::MatrixXd::Zero(m, m);
        for (int k = 1; k < m; ++k)
            J(k, k - 1) = J(k - 1, k) = std::sqrt(static_cast<double>(k));
        Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(J);
        x.resize(m);
        w.resize(m);
        for (int k = 0; k < m; ++k)
        {
            x[k] = es.eigenvalues()(k);
            w[k] = es.eigenvectors()(0, k) * es.eigenvectors()(0, k);
        }
    }
} // namespace

// #605: the exact CIR step and its conditional discount. Averaged over the
// step's end by Gauss-Hermite in the gaussian that draws it, the transition
// has the CIR mean and the conditional discount gives back the bond
// P(s, s + dt | r_s): E[E[exp(-int r) | r_s, r_t] | r_s] = P. From one-day
// steps (terms of order r / (sigma^2 dt) ~ 1e6, which the differences must
// not cancel) to five years, with Feller's condition and without (index
// 2ab/sigma^2 - 1 = -0.9 and -0.6), and from r_s = 0.
TEST(CIRExactStep, ConditionalDiscountAveragesToTheBondAndTheStepToTheMean)
{
    struct Case
    {
        Real a, b, sigma, r;
    };
    const Case cases[] = {{0.5, 0.05, 0.01, 0.04}, {0.1, 0.1, 0.1, 0.05}, {0.5, 0.05, 0.3, 0.04}, {0.1, 0.02, 0.1, 0.03}, {0.5, 0.05, 0.1, 0.0}, {2.0, 0.03, 0.2, 0.15}};
    std::vector<double> z, w;
    gauss_hermite_nodes(160, z, w);
    for (const Case &c : cases)
    {
        const CIRModel m(c.a, c.b, c.sigma, c.r);
        // Measured (2026-12-13): 1e-15 to 9e-14 on the discount with Feller;
        // below it the quadrature, not the code, limits: r_t(z) has an
        // algebraic tail at 0 that Gauss-Hermite resolves to 1.8e-10.
        const bool smooth = m.feller_satisfied();
        for (const Time dt : {1.0 / 252.0, 1.0 / 12.0, 0.25, 1.0, 5.0})
        {
            Real disc = 0.0, mean = 0.0;
            for (std::size_t i = 0; i < z.size(); ++i)
            {
                const Real rt = m.exact_step(c.r, dt, z[i]);
                ASSERT_TRUE(rt >= 0.0 && std::isfinite(rt));
                const Real ld = m.log_conditional_discount(c.r, rt, dt);
                ASSERT_TRUE(std::isfinite(ld)) << c.sigma << " " << dt << " " << z[i];
                disc += w[i] * std::exp(ld);
                mean += w[i] * rt;
            }
            const Real P = m.zcb_price(0.0, dt, c.r);
            const Real want_mean = c.b + (c.r - c.b) * std::exp(-c.a * dt);
            EXPECT_NEAR(disc, P, (smooth ? 2e-13 : 5e-10) * P) << c.a << " " << c.sigma << " r=" << c.r << " dt=" << dt;
            EXPECT_NEAR(mean, want_mean, (smooth ? 1e-14 : 1e-9) * want_mean + 1e-17) // + rounding at r = 0
                << c.a << " " << c.sigma << " r=" << c.r << " dt=" << dt;
        }
    }
}

// Over a short step the conditional discount tends to the trapezoid,
// -(r_s + r_t) dt / 2, with an O(dt^2) correction; and it is symmetric in
// its two ends (the bridge is reversible given both).
TEST(CIRExactStep, ConditionalDiscountTendsToTheTrapezoidAndIsSymmetric)
{
    const CIRModel m(0.5, 0.05, 0.1, 0.04);
    for (const Real dt : {1e-2, 1e-3, 1e-4})
    {
        const Real rs = 0.04, rt = 0.043;
        const Real ld = m.log_conditional_discount(rs, rt, dt);
        EXPECT_NEAR(ld, -0.5 * (rs + rt) * dt, 2.0 * dt * dt) << dt;
        EXPECT_EQ(m.log_conditional_discount(rt, rs, dt), ld) << dt;
    }
    EXPECT_EQ(m.log_conditional_discount(0.04, 0.05, 0.0), 0.0);
}

TEST(ShortRateModels, CIRNegativeR0)
{
    EXPECT_THROW(CIRModel(0.5, 0.05, 0.01, -0.01), InvalidInput);
}

TEST(ShortRateModels, HullWhiteConstruction)
{
    HullWhiteModel m(0.1, 0.02, 0.05, 0.005); // theta = 0.005
    EXPECT_DOUBLE_EQ(m.r0(), 0.05);
    EXPECT_DOUBLE_EQ(m.mean_reversion(), 0.1);
    EXPECT_DOUBLE_EQ(m.volatility(), 0.02);
    EXPECT_DOUBLE_EQ(m.theta(), 0.005);
    EXPECT_DOUBLE_EQ(m.long_term_rate(), 0.005 / 0.1); // theta/a
    EXPECT_EQ(m.model_name(), "HullWhiteModel");
}

// ═════════════════════════════════════════════════════════════════════════════
//  Vasicek ZCB pricing
// ═════════════════════════════════════════════════════════════════════════════

TEST(VasicekZCB, PriceAtZeroIsOne)
{
    VasicekModel m(0.5, 0.05, 0.01, 0.03);
    EXPECT_NEAR(m.zcb_price(0.0), 1.0, 1e-14);
}

TEST(VasicekZCB, ShortMaturity)
{
    // For very short maturity, P ≈ exp(-r0 * T)
    VasicekModel m(0.5, 0.05, 0.01, 0.03);
    const Real T = 0.001;
    const Real expected = std::exp(-0.03 * T);
    EXPECT_NEAR(m.zcb_price(T), expected, 1e-6);
}

TEST(VasicekZCB, TypicalPrice)
{
    // Vasicek with a=0.5, b=0.05, sigma=0.01, r0=0.03
    VasicekModel m(0.5, 0.05, 0.01, 0.03);
    const Real P = m.zcb_price(5.0);

    // P must be between 0 and 1
    EXPECT_GT(P, 0.0);
    EXPECT_LT(P, 1.0);

    // Cross-check: with low vol and r0 < b, bond is roughly exp(-average_rate * T)
    // Average rate ~ b + (r0-b)*e^{-aT/2} ≈ 0.05 + (0.03-0.05)*something
    // Just check it's reasonable
    EXPECT_NEAR(P, std::exp(-0.05 * 5.0), 0.05); // within 5% of exp(-b*T)
}

TEST(VasicekZCB, PtTMatchesP0T)
{
    VasicekModel m(0.5, 0.05, 0.01, 0.03);
    EXPECT_NEAR(m.zcb_price(0.0, 5.0, 0.03), m.zcb_price(5.0), 1e-14);
}

TEST(VasicekZCB, BHelperFunction)
{
    VasicekModel m(0.5, 0.05, 0.01, 0.03);
    // B(0) = 0
    EXPECT_NEAR(m.B(0.0), 0.0, 1e-14);
    // B(tau) = (1-exp(-a*tau))/a
    const Real tau = 2.0;
    const Real expected_B = (1.0 - std::exp(-0.5 * 2.0)) / 0.5;
    EXPECT_NEAR(m.B(tau), expected_B, 1e-12);
}

// ═════════════════════════════════════════════════════════════════════════════
//  CIR ZCB pricing
// ═════════════════════════════════════════════════════════════════════════════

TEST(CIRZCB, PriceAtZeroIsOne)
{
    CIRModel m(0.5, 0.05, 0.01, 0.04);
    EXPECT_NEAR(m.zcb_price(0.0), 1.0, 1e-14);
}

TEST(CIRZCB, GammaValue)
{
    CIRModel m(0.5, 0.05, 0.01, 0.04);
    const Real gamma = std::sqrt(0.5 * 0.5 + 2.0 * 0.01 * 0.01);
    EXPECT_NEAR(m.gamma(), gamma, 1e-12);
}

TEST(CIRZCB, TypicalPrice)
{
    CIRModel m(0.5, 0.05, 0.01, 0.04);
    const Real P = m.zcb_price(5.0);
    EXPECT_GT(P, 0.0);
    EXPECT_LT(P, 1.0);
}

TEST(CIRZCB, ABConsistency)
{
    CIRModel m(0.5, 0.05, 0.01, 0.04);
    // P(0,T) = A(T)*exp(-B(T)*r0)
    const Real T = 3.0;
    const Real P_direct = m.zcb_price(T);
    const Real P_manual = m.A(T) * std::exp(-m.B(T) * 0.04);
    EXPECT_NEAR(P_direct, P_manual, 1e-12);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Hull-White ZCB pricing
// ═════════════════════════════════════════════════════════════════════════════

TEST(HWZCB, EquivalentToVasicek)
{
    // HW with theta = a*b is equivalent to Vasicek
    const Real a = 0.5, b = 0.05, sigma = 0.01, r0 = 0.03;
    VasicekModel vas(a, b, sigma, r0);
    HullWhiteModel hw(a, sigma, r0, a * b);

    for (Real T : {0.5, 1.0, 2.0, 5.0, 10.0})
    {
        EXPECT_NEAR(hw.zcb_price(T), vas.zcb_price(T), 1e-12)
            << "Mismatch at T=" << T;
    }
}

// ═════════════════════════════════════════════════════════════════════════════
//  Vasicek bond option pricing
// ═════════════════════════════════════════════════════════════════════════════

TEST(VasicekBondOption, CallPutParity)
{
    VasicekModel m(0.3, 0.06, 0.015, 0.05);
    const Real T = 1.0, S = 5.0, K = 0.8;
    const Real call = m.bond_option_price(true, K, T, S);
    const Real put = m.bond_option_price(false, K, T, S);

    // Put-call parity: Call - Put = P(0,S) - K * P(0,T)
    const Real P0S = m.zcb_price(S);
    const Real P0T = m.zcb_price(T);
    EXPECT_NEAR(call - put, P0S - K * P0T, 1e-10);
}

TEST(VasicekBondOption, CallIsPositive)
{
    VasicekModel m(0.3, 0.06, 0.015, 0.05);
    const Real call = m.bond_option_price(true, 0.8, 1.0, 5.0);
    EXPECT_GT(call, 0.0);
}

TEST(VasicekBondOption, PutIsPositive)
{
    VasicekModel m(0.3, 0.06, 0.015, 0.05);
    const Real put = m.bond_option_price(false, 0.8, 1.0, 5.0);
    EXPECT_GT(put, 0.0);
}

TEST(VasicekBondOption, ATMOption)
{
    VasicekModel m(0.3, 0.06, 0.015, 0.05);
    const Real T = 1.0, S = 5.0;
    // The forward ATM strike: P(0,S)/P(0,T)
    const Real K_fwd = m.zcb_price(S) / m.zcb_price(T);
    const Real call = m.bond_option_price(true, K_fwd, T, S);
    const Real put = m.bond_option_price(false, K_fwd, T, S);
    // At ATM forward, call ≈ put
    EXPECT_NEAR(call, put, 1e-6);
}

TEST(VasicekBondOption, InvalidInputs)
{
    VasicekModel m(0.3, 0.06, 0.015, 0.05);
    EXPECT_THROW(m.bond_option_price(true, 0.8, 0.0, 5.0), InvalidInput);  // T_option = 0
    EXPECT_THROW(m.bond_option_price(true, 0.8, 5.0, 3.0), InvalidInput);  // S <= T
    EXPECT_THROW(m.bond_option_price(true, -0.1, 1.0, 5.0), InvalidInput); // K <= 0
}

// ═════════════════════════════════════════════════════════════════════════════
//  Hull-White bond option — same as Vasicek
// ═════════════════════════════════════════════════════════════════════════════

TEST(HWBondOption, MatchesVasicek)
{
    const Real a = 0.3, b = 0.06, sigma = 0.015, r0 = 0.05;
    VasicekModel vas(a, b, sigma, r0);
    HullWhiteModel hw(a, sigma, r0, a * b);

    const Real T = 1.0, S = 5.0, K = 0.8;
    EXPECT_NEAR(hw.bond_option_price(true, K, T, S),
                vas.bond_option_price(true, K, T, S), 1e-12);
    EXPECT_NEAR(hw.bond_option_price(false, K, T, S),
                vas.bond_option_price(false, K, T, S), 1e-12);
}

// ═════════════════════════════════════════════════════════════════════════════
//  CIR bond option — should throw (no analytic formula)
// ═════════════════════════════════════════════════════════════════════════════

TEST(CIRBondOption, ParityBoundsMonotonicityAndConvexityInTheStrike)
{
    // The closed form (#515): call - put = P(0,S) - K P(0,T), 0 <= call <=
    // P(0,S), and the call falls and is convex in K.
    const CIRModel m(0.5, 0.05, 0.05, 0.04);
    const Real T = 1.0, S = 5.0, P0T = m.zcb_price(T), P0S = m.zcb_price(S);
    const Real fwd = P0S / P0T;
    Real prev_call = P0S, prev_slope = -P0T;
    for (Real K = 0.7 * fwd; K <= 1.3 * fwd; K += 0.02 * fwd)
    {
        const Real call = m.bond_option_price(true, K, T, S);
        const Real put = m.bond_option_price(false, K, T, S);
        EXPECT_NEAR(call - put, P0S - K * P0T, 1e-15) << K;
        EXPECT_GE(call, 0.0);
        EXPECT_LE(call, P0S);
        EXPECT_LE(call, prev_call) << K;
        const Real slope = (call - prev_call) / (0.02 * fwd);
        if (K > 0.7 * fwd)
        {
            EXPECT_GE(slope, prev_slope - 1e-12) << K; // convex
            prev_slope = slope;
        }
        prev_call = call;
    }
}

// ═════════════════════════════════════════════════════════════════════════════
//  Euler step
// ═════════════════════════════════════════════════════════════════════════════

TEST(ShortRateModels, VasicekEulerStep)
{
    VasicekModel m(0.5, 0.05, 0.01, 0.03);
    const Real r = 0.04, dt = 0.01, dW = 0.005;
    const Real r_next = m.euler_step(r, 0.0, dt, dW);
    // r + a(b-r)*dt + sigma*dW = 0.04 + 0.5*(0.05-0.04)*0.01 + 0.01*0.005
    const Real expected = 0.04 + 0.5 * (0.05 - 0.04) * 0.01 + 0.01 * 0.005;
    EXPECT_NEAR(r_next, expected, 1e-14);
}

TEST(ShortRateModels, CIREulerStepNonNegative)
{
    CIRModel m(0.5, 0.05, 0.01, 0.04);
    // Large negative shock
    const Real r_next = m.euler_step(0.001, 0.0, 0.01, -10.0);
    EXPECT_GE(r_next, 0.0); // reflection keeps it non-negative
}

TEST(ShortRateModels, HullWhiteEulerStep)
{
    HullWhiteModel m(0.1, 0.02, 0.05, 0.005);
    const Real r = 0.05, dt = 0.01, dW = 0.003;
    const Real r_next = m.euler_step(r, 0.0, dt, dW);
    // r + (theta - a*r)*dt + sigma*dW
    const Real expected = 0.05 + (0.005 - 0.1 * 0.05) * 0.01 + 0.02 * 0.003;
    EXPECT_NEAR(r_next, expected, 1e-14);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Analytic engine — ZCB
// ═════════════════════════════════════════════════════════════════════════════

TEST(ShortRateAnalyticEngine, VasicekZCB)
{
    auto model = std::make_shared<VasicekModel>(0.5, 0.05, 0.01, 0.03);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    ZeroCouponBond bond(5.0, 100.0);
    auto res = price(bond, engine);

    EXPECT_NEAR(res.npv, 100.0 * model->zcb_price(5.0), 1e-10);
    EXPECT_TRUE(res.bond_analytics.macaulay_duration.has_value());
    EXPECT_NEAR(*res.bond_analytics.macaulay_duration, 5.0, 1e-12);
}

// Durations, convexity and DV01 (#822, #831): at the bond's own yield, the one
// that gives the model's price back, not at the short rate of today. Each flow
// is priced by the model as a zero coupon of its own.
TEST(ShortRateAnalyticEngine, BondAnalyticsAreAtTheBondsOwnYield)
{
    const std::shared_ptr<const IShortRateModel> models[] = {
        std::make_shared<VasicekModel>(0.5, 0.05, 0.01, 0.03), std::make_shared<CIRModel>(0.5, 0.05, 0.05, 0.04),
        std::make_shared<HullWhiteModel>(0.1, 0.01, 0.0, 0.004), std::make_shared<VasicekModel>(0.2, 0.005, 0.01, -0.01)};
    for (const auto &model : models)
        for (const Real T : {0.25, 0.5, 2.4, 5.0, 30.0})
            for (const int f : {1, 2, 4})
                for (const Real c : {0.0, 0.06, -0.01})
                    for (const Real notional : {100.0, -100.0})
                    {
                        PricingContext ctx{MarketView{}, PricingSettings{}, model};
                        ShortRateAnalyticEngine engine(ctx);
                        const auto flows = bond_yield_oracle::payments(T, c, f, notional);
                        const long double pv = bond_yield_oracle::price_on(flows, [&](Real t)
                                                                           { return price(ZeroCouponBond(t, 1.0), engine).npv; });
                        const auto check = [&](const PricingResult &res, const char *kind)
                        {
                            const std::string what = std::string(kind) + " " + model->model_name() + " T=" + std::to_string(T) +
                                                     " f=" + std::to_string(f) + " c=" + std::to_string(c);
                            const BondAnalytics &a = res.bond_analytics;
                            ASSERT_TRUE(a.macaulay_duration && a.modified_duration && a.convexity && a.dv01) << what;
                            EXPECT_NEAR(res.npv / static_cast<Real>(pv), 1.0, 1e-14) << what;
                            // the weighted times at the oracle's yield: rounding only, 3e-15 at most as measured
                            const auto w = bond_yield_oracle::weighted_times(flows, f, pv);
                            EXPECT_NEAR(*a.macaulay_duration / w.macaulay, 1.0, 1e-14) << what;
                            EXPECT_NEAR(*a.modified_duration / w.modified, 1.0, 1e-14) << what;
                            EXPECT_NEAR(*a.convexity / w.convexity, 1.0, 1e-14) << what;
                            EXPECT_NEAR(*a.dv01 / w.dv01, 1.0, 1e-14) << what;
                            EXPECT_NEAR(*a.dv01 / (*a.modified_duration * static_cast<Real>(pv) * 1e-4), 1.0, 1e-14) << what;
                            // five-point differences of the price in that yield: 3e-10 of truncation, a third on the convexity
                            const auto d = bond_yield_oracle::numbers(flows, f, pv);
                            EXPECT_NEAR(*a.macaulay_duration / d.macaulay, 1.0, 5e-10) << what;
                            EXPECT_NEAR(*a.modified_duration / d.modified, 1.0, 5e-10) << what;
                            EXPECT_NEAR(*a.convexity / d.convexity, 1.0, 2e-10) << what;
                            EXPECT_NEAR(*a.dv01 / d.dv01, 1.0, 5e-10) << what;
                        };
                        check(price(FixedRateBond(c, T, f, notional), engine), "fixed");
                        if (c == 0.0 && f == 1)
                            check(price(ZeroCouponBond(T, notional), engine), "zero coupon");
                    }
}

// A short rate that starts at its mean and does not move is a flat rate: the
// numbers of the flat-rate engine. The volatility has to be positive; at 1e-9
// its weight in ln P, sigma^2 T^3 / 6 at most, is under 5e-15 at 30 years, and
// what is measured is 1.1e-15. (CIR's closed form multiplies 2ab / sigma^2 by a
// difference, so it has no such limit in double precision.)
TEST(ShortRateAnalyticEngine, WithoutVolatilityAFlatRateGivesTheFlatEnginesNumbers)
{
    for (const Real r : {-0.01, 0.0, 0.05, 0.12})
        for (const char *type : {"vasicek", "hull_white"})
            for (const Real T : {0.25, 2.0, 30.0})
                for (const int f : {0, 1, 2, 4}) // 0: the zero coupon
                {
                    const std::string what = std::string(type) + " r=" + std::to_string(r) + " T=" + std::to_string(T) +
                                             " f=" + std::to_string(f);
                    const BondAnalytics moving =
                        f == 0 ? price_zcb_short_rate({type, 0.1, r, 1e-9, r, T, 100.0}).bond_analytics
                               : price_fixed_bond_short_rate({type, 0.1, r, 1e-9, r, T, 0.04, f, 100.0}).bond_analytics;
                    const PricingInput input = f == 0 ? PricingInput{ZeroCouponBondInput{T, r, 100.0, {}, {}}}
                                                      : PricingInput{FixedRateBondInput{T, r, 0.04, f, 100.0, {}, {}}};
                    const BondAnalytics flat =
                        default_registry()
                            .price({f == 0 ? InstrumentKind::ZeroCouponBond : InstrumentKind::FixedRateBond,
                                    ModelKind::FlatRate, EngineKind::Analytic, input})
                            .bond_analytics;
                    EXPECT_NEAR(*moving.macaulay_duration / *flat.macaulay_duration, 1.0, 1e-14) << what;
                    EXPECT_NEAR(*moving.modified_duration / *flat.modified_duration, 1.0, 1e-14) << what;
                    EXPECT_NEAR(*moving.convexity / *flat.convexity, 1.0, 1e-14) << what;
                    EXPECT_NEAR(*moving.dv01 / *flat.dv01, 1.0, 1e-14) << what;
                }
}

// Coupons so negative that the bond is worth less than nothing: two yields give
// that price back, or none, so there is no duration to report (#831). The price
// is right all the same: it is returned, and the diagnostics say what is missing.
TEST(ShortRateAnalyticEngine, ABondWithoutOneYieldKeepsItsPrice)
{
    const std::shared_ptr<const IShortRateModel> models[] = {
        std::make_shared<VasicekModel>(0.5, 0.05, 0.01, 0.03), std::make_shared<CIRModel>(0.5, 0.05, 0.05, 0.04),
        std::make_shared<HullWhiteModel>(0.5, 0.01, 0.03, 0.025)};
    for (const auto &model : models)
        for (const Real notional : {100.0, -100.0})
            for (const FixedRateBond &bond : {FixedRateBond(-0.02, 30.0, 2, notional), FixedRateBond(-0.4, 5.0, 1, notional)})
            {
                PricingContext ctx{MarketView{}, PricingSettings{}, model};
                ShortRateAnalyticEngine engine(ctx);
                const PricingResult res = price(bond, engine);
                const auto flows = bond_yield_oracle::payments(bond.maturity, bond.coupon_rate, bond.coupon_frequency, notional);
                const Real pv = static_cast<Real>(bond_yield_oracle::price_on(flows, [&](Real t)
                                                                              { return model->zcb_price(t); }));
                ASSERT_LT(pv / notional, 0.0);
                EXPECT_NEAR(res.npv / pv, 1.0, 1e-13) << model->model_name() << " " << bond.maturity;
                const BondAnalytics &a = res.bond_analytics;
                EXPECT_FALSE(a.macaulay_duration || a.modified_duration || a.convexity || a.dv01);
                EXPECT_NE(res.diagnostics.find("no duration, convexity or DV01"), std::string::npos) << res.diagnostics;
                EXPECT_NE(res.diagnostics.find("change sign 2 times"), std::string::npos) << res.diagnostics;
            }
}

TEST(ShortRateAnalyticEngine, BondContractEdges)
{
    PricingContext ctx{MarketView{}, PricingSettings{}, std::make_shared<VasicekModel>(0.5, 0.05, 0.01, 0.03)};
    ShortRateAnalyticEngine engine(ctx);
    // Not a contract: refused before anything is priced, as the flat engine does.
    for (const int f : {0, -1})
        try
        {
            price(FixedRateBond(0.04, 5.0, f, 100.0), engine);
            ADD_FAILURE() << "priced with a frequency of " << f;
        }
        catch (const InvalidInput &e)
        {
            EXPECT_STREQ(e.what(), "ShortRateAnalyticEngine: FixedRateBond coupon frequency must be >= 1");
        }
    // No notional: the bond's durations, and no money.
    const PricingResult none = price(FixedRateBond(0.04, 5.0, 2, 0.0), engine);
    const PricingResult one = price(FixedRateBond(0.04, 5.0, 2, 1.0), engine);
    EXPECT_EQ(none.npv, 0.0);
    EXPECT_EQ(*none.bond_analytics.dv01, 0.0);
    EXPECT_EQ(*none.bond_analytics.modified_duration, *one.bond_analytics.modified_duration);
}

TEST(ShortRateAnalyticEngine, CIRZCB)
{
    auto model = std::make_shared<CIRModel>(0.5, 0.05, 0.01, 0.04);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    ZeroCouponBond bond(3.0, 100.0);
    auto res = price(bond, engine);

    EXPECT_NEAR(res.npv, 100.0 * model->zcb_price(3.0), 1e-10);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Analytic engine — FixedRateBond
// ═════════════════════════════════════════════════════════════════════════════

TEST(ShortRateAnalyticEngine, FixedRateBond)
{
    auto model = std::make_shared<VasicekModel>(0.5, 0.05, 0.01, 0.03);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    FixedRateBond bond(0.04, 5.0, 2, 100.0); // 4% semi-annual
    auto res = price(bond, engine);

    // Manual calculation: sum of coupon PVs + principal PV
    const int n = 10; // 5 years * 2
    const Real dt = 0.5;
    const Real coupon = 100.0 * 0.04 * 0.5; // = 2.0
    Real expected = 0.0;
    for (int i = 1; i <= n; ++i)
        expected += coupon * model->zcb_price(dt * static_cast<Real>(i));
    expected += 100.0 * model->zcb_price(5.0);

    EXPECT_NEAR(res.npv, expected, 1e-8);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Analytic engine — BondOption
// ═════════════════════════════════════════════════════════════════════════════

TEST(ShortRateAnalyticEngine, VasicekBondOption)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    BondOption opt(1.0, 5.0, 0.8, true, 100.0);
    auto res = price(opt, engine);

    const Real expected = 100.0 * model->bond_option_price(true, 0.8, 1.0, 5.0);
    EXPECT_NEAR(res.npv, expected, 1e-10);
}

TEST(ShortRateAnalyticEngine, CIRBondOption)
{
    // The engine prices the model's closed form (#515; it threw before).
    auto model = std::make_shared<CIRModel>(0.5, 0.05, 0.01, 0.04);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    BondOption opt(1.0, 5.0, 0.8, true);
    const PricingResult res = price(opt, engine);
    EXPECT_NEAR(res.npv, opt.notional * model->bond_option_price(true, 0.8, 1.0, 5.0), 1e-15);
    EXPECT_GT(res.npv, 0.0);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Analytic engine — CapFloor
// ═════════════════════════════════════════════════════════════════════════════

TEST(ShortRateAnalyticEngine, VasicekCap)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    // Quarterly cap for 1 year — schedule starts at 0.25 (first reset)
    std::vector<Time> schedule = {0.25, 0.5, 0.75, 1.0, 1.25};
    CapFloor cap(schedule, 0.05, true, 100.0);
    auto res = price(cap, engine);

    EXPECT_GT(res.npv, 0.0);
}

TEST(ShortRateAnalyticEngine, CapFloorParity)
{
    // Cap - Floor = Swap
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};

    std::vector<Time> schedule = {0.5, 1.0, 1.5, 2.0, 2.5};
    const Real K = 0.05;
    const Real N = 100.0;

    ShortRateAnalyticEngine eng_cap(ctx);
    CapFloor cap(schedule, K, true, N);
    auto res_cap = price(cap, eng_cap);

    ShortRateAnalyticEngine eng_floor(ctx);
    CapFloor floor(schedule, K, false, N);
    auto res_floor = price(floor, eng_floor);

    // Cap - Floor = Σ_i N * delta_i * (forward_rate_i - K) * df_i
    // = N * [P(0,T_0) - P(0,T_n) - K * Σ delta_i * P(0,T_i)]
    Real swap_value = model->zcb_price(schedule.front()) - model->zcb_price(schedule.back());
    for (std::size_t i = 0; i < schedule.size() - 1; ++i)
    {
        const Real delta = schedule[i + 1] - schedule[i];
        swap_value -= K * delta * model->zcb_price(schedule[i + 1]);
    }
    swap_value *= N;

    EXPECT_NEAR(res_cap.npv - res_floor.npv, swap_value, 1e-6);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Monte Carlo as scripts (WP 26 P3): ShortRateSimModel, the hand-written
//  short-rate engine's dynamics, converges to the closed forms
// ═════════════════════════════════════════════════════════════════════════════

namespace
{
    const Date kValuation = Date::from_iso("2026-01-01");

    /// A date `years` whole 365-day years on (ACT/365F, the scripts' day count).
    std::string on(int years)
    {
        return (kValuation + 365 * years).to_iso();
    }

    SimulationMCResult short_rate_script(std::shared_ptr<const IShortRateModel> m, const std::string &script,
                                         int paths = 1 << 17, int seed = 42)
    {
        const ScriptedProduct<Real> product(script, ValuationContext{kValuation});
        ShortRateSimModel sim(std::move(m));
        PricingSettings s;
        s.mc_paths = paths;
        s.mc_seed = seed;
        return simulate<Real>(product, sim, s);
    }
} // namespace

// The zero-coupon bond: 100 paid at T, deflated by exp(∫r). The Euler and
// trapeze discretisation at 1/252 a year leaves a bias of a few 1e-5.
TEST(ShortRateScript, VasicekZCBConvergence)
{
    auto model = std::make_shared<VasicekModel>(0.5, 0.05, 0.01, 0.03);
    const auto res = short_rate_script(model, on(2) + "\n    pays 100\n");
    const Real analytic = 100.0 * model->zcb_price(2.0);
    EXPECT_NEAR(res.npv(), analytic, 4.0 * res.std_error() + 1e-4 * analytic);
    EXPECT_GT(res.std_error(), 0.0);
}

TEST(ShortRateScript, CIRZCBConvergence)
{
    auto model = std::make_shared<CIRModel>(0.5, 0.05, 0.01, 0.04);
    const auto res = short_rate_script(model, on(2) + "\n    pays 100\n");
    const Real analytic = 100.0 * model->zcb_price(2.0);
    // Exact since #605: no discretisation slack.
    EXPECT_NEAR(res.npv(), analytic, 4.0 * res.std_error());
}

// df() reads the model's closed-form bond P(t, S, r_t) at the event.
TEST(ShortRateScript, VasicekBondOptionConvergence)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    const auto res = short_rate_script(model, on(1) + "\n    pays 100 * max(df(" + on(5) + ") - 0.8, 0)\n", 1 << 18, 123);
    const Real analytic = 100.0 * model->bond_option_price(true, 0.8, 1.0, 5.0);
    EXPECT_NEAR(res.npv(), analytic, 4.0 * res.std_error() + 1e-3 * analytic);
}

TEST(ShortRateScript, VasicekFixedBondConvergence)
{
    auto model = std::make_shared<VasicekModel>(0.5, 0.05, 0.01, 0.03);
    PricingContext ctx_a{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine eng_a(ctx_a);
    FixedRateBond bond(0.04, 3.0, 1, 100.0);
    const auto res_a = price(bond, eng_a);
    const auto res = short_rate_script(
        model, on(1) + "\n    pays 4\n\n" + on(2) + "\n    pays 4\n\n" + on(3) + "\n    pays 104\n");
    EXPECT_NEAR(res.npv(), res_a.npv, 4.0 * res.std_error() + 1e-4 * res_a.npv);
}

TEST(ShortRateScript, TheModelRefusesWhatItCannotDo)
{
    ShortRateSimModel sim(std::make_shared<VasicekModel>(0.5, 0.05, 0.01, 0.03));
    EXPECT_FALSE(sim.monitors_barriers());
    const ScriptedProduct<Real> barrier(on(1) + "\n    pays survivalAbove(0.01)\n", ValuationContext{kValuation});
    EXPECT_THROW(sim.init(barrier.timeline(), barrier.defline()), InvalidInput);
    scripting::ScriptModelSpec spec;
    spec.model = "short_rate";
    spec.short_rate_type = "vasicek";
    EXPECT_THROW(scripting::make_script_model<aad::Number>(spec), std::invalid_argument);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Adapter functions
// ═════════════════════════════════════════════════════════════════════════════

TEST(ShortRateAdapter, ZCBVasicek)
{
    ShortRateZCBInput in;
    in.model_type = "vasicek";
    in.a = 0.5;
    in.b = 0.05;
    in.sigma = 0.01;
    in.r0 = 0.03;
    in.maturity = 5.0;
    in.notional = 100.0;

    auto res = price_zcb_short_rate(in);
    VasicekModel m(0.5, 0.05, 0.01, 0.03);
    EXPECT_NEAR(res.npv, 100.0 * m.zcb_price(5.0), 1e-10);
}

TEST(ShortRateAdapter, ZCBHullWhite)
{
    ShortRateZCBInput in;
    in.model_type = "hull_white";
    in.a = 0.5;
    in.b = 0.05;
    in.sigma = 0.01;
    in.r0 = 0.03;
    in.maturity = 5.0;
    in.notional = 100.0;

    auto res = price_zcb_short_rate(in);
    HullWhiteModel m(0.5, 0.01, 0.03, 0.5 * 0.05);
    EXPECT_NEAR(res.npv, 100.0 * m.zcb_price(5.0), 1e-10);
}

TEST(ShortRateAdapter, BondOptionAnalytic)
{
    ShortRateBondOptionInput in;
    in.model_type = "vasicek";
    in.a = 0.3;
    in.b = 0.06;
    in.sigma = 0.015;
    in.r0 = 0.05;
    in.option_maturity = 1.0;
    in.bond_maturity = 5.0;
    in.strike = 0.8;
    in.is_call = true;
    in.notional = 100.0;

    auto res = price_bond_option_short_rate_analytic(in);
    VasicekModel m(0.3, 0.06, 0.015, 0.05);
    EXPECT_NEAR(res.npv, 100.0 * m.bond_option_price(true, 0.8, 1.0, 5.0), 1e-10);
}

TEST(ShortRateAdapter, InvalidModelType)
{
    ShortRateZCBInput in;
    in.model_type = "unknown";
    in.a = 0.5;
    in.b = 0.05;
    in.sigma = 0.01;
    in.r0 = 0.03;
    in.maturity = 5.0;

    EXPECT_THROW(price_zcb_short_rate(in), InvalidInput);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Registry integration
// ═════════════════════════════════════════════════════════════════════════════

TEST(ShortRateRegistry, VasicekZCBRegistered)
{
    const auto &reg = default_registry();

    ShortRateZCBInput in;
    in.model_type = "vasicek";
    in.a = 0.5;
    in.b = 0.05;
    in.sigma = 0.01;
    in.r0 = 0.03;
    in.maturity = 5.0;
    in.notional = 100.0;

    PricingRequest req{InstrumentKind::ZeroCouponBond, ModelKind::Vasicek,
                       EngineKind::Analytic, in};
    auto res = reg.price(req);

    VasicekModel m(0.5, 0.05, 0.01, 0.03);
    EXPECT_NEAR(res.npv, 100.0 * m.zcb_price(5.0), 1e-10);
}

TEST(ShortRateRegistry, CapFloorAnalyticRegistered)
{
    const auto &reg = default_registry();

    ShortRateCapFloorInput in;
    in.model_type = "vasicek";
    in.a = 0.3;
    in.b = 0.06;
    in.sigma = 0.015;
    in.r0 = 0.05;
    in.schedule = {0.25, 0.5, 0.75, 1.0, 1.25};
    in.strike = 0.05;
    in.is_cap = true;
    in.notional = 100.0;

    PricingRequest req{InstrumentKind::CapFloor, ModelKind::Vasicek,
                       EngineKind::Analytic, in};
    auto res = reg.price(req);

    EXPECT_GT(res.npv, 0.0);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Instrument acceptance (visitor pattern)
// ═════════════════════════════════════════════════════════════════════════════

TEST(ShortRateInstruments, BondOptionAccept)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    BondOption opt(1.0, 5.0, 0.8, true);
    // accept should call visit(const BondOption&)
    opt.accept(engine);
    EXPECT_GT(engine.results().npv, 0.0);
}

TEST(ShortRateInstruments, CapFloorAccept)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    CapFloor cf({0.5, 1.0, 1.5}, 0.05, true);
    cf.accept(engine);
    EXPECT_GT(engine.results().npv, 0.0);
}

TEST(ShortRateInstruments, EquityUnsupported)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    VanillaOption opt(std::make_unique<PlainVanillaPayoff>(OptionType::Call, 100.0),
                      std::make_unique<EuropeanExercise>(1.0));
    EXPECT_THROW(opt.accept(engine), UnsupportedInstrument);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Monotonicity / sanity
// ═════════════════════════════════════════════════════════════════════════════

TEST(VasicekZCB, MonotonicInMaturity)
{
    VasicekModel m(0.5, 0.05, 0.01, 0.03);
    Real prev = 1.0;
    for (Real T : {0.5, 1.0, 2.0, 5.0, 10.0, 20.0})
    {
        const Real P = m.zcb_price(T);
        EXPECT_LT(P, prev) << "ZCB price should decrease with maturity";
        prev = P;
    }
}

TEST(CIRZCB, MonotonicInMaturity)
{
    CIRModel m(0.5, 0.05, 0.01, 0.04);
    Real prev = 1.0;
    for (Real T : {0.5, 1.0, 2.0, 5.0, 10.0, 20.0})
    {
        const Real P = m.zcb_price(T);
        EXPECT_LT(P, prev) << "ZCB price should decrease with maturity";
        prev = P;
    }
}

// ─────────────────────────────────────────────────────────────────────────
//  CIR below the Feller condition (#544)
// ─────────────────────────────────────────────────────────────────────────

// a = 0.1, b = 0.02, sigma = 0.1: 2ab = 0.004 < sigma^2 = 0.01, so k =
// 4ab / sigma^2 = 0.8 degrees of freedom. Zero-coupon bonds, bond options,
// caplets and caps price analytically and match the same closed forms
// evaluated in mpmath at 50 digits (2026-12-12; the Poisson mixture of
// regularized gammas summed past its mode to 1e-70), at the same double
// strikes. The bound is 1e-13 relative or 5e-16 absolute: an option is
// P(S) Q1 - K P(T) Q2 with Q1, Q2 distribution functions of order 1, each
// to ~eps, so a few eps on a notional of 1 is the formula's conditioning
// (2.9e-16 measured on the 1.01 call at T = 1, 1.4e-16 on the 5 % caplet).
TEST(CIRBelowFeller, ClosedFormsMatchAHighPrecisionReference)
{
    constexpr Real a = 0.1, b = 0.02, sigma = 0.1, r0 = 0.03;
    const CIRModel m(a, b, sigma, r0);
    ASSERT_FALSE(m.feller_satisfied());

    const std::pair<Real, Real> zcb[] = {{0.5, 0.9852389636897954215},
                                         {1.0, 0.97095970331536456458},
                                         {5.0, 0.87344084251526359402},
                                         {10.0, 0.78461994214890423881},
                                         {30.0, 0.56953289849022843662}};
    for (const auto &[T, want] : zcb)
    {
        ShortRateZCBInput in{"cir", a, b, sigma, r0, T};
        EXPECT_NEAR(price_zcb_short_rate(in).npv, want, 4e-16) << "T=" << T;
    }

    struct Option
    {
        Real T, S, moneyness;
        bool call;
        Real value;
    };
    const Option options[] = {
        {1, 2, 0.8, true, 0.18876965555811896536},
        {1, 2, 0.8, false, 1.7052858512856704545e-15},
        {1, 2, 1.0, true, 0.0057491634806377421202},
        {1, 2, 1.0, false, 0.0057491634806377611518},
        {1, 2, 1.01, true, 0.0017604934110553469621},
        {1, 2, 1.01, false, 0.011198976188961149101},
        {1, 5, 0.8, true, 0.1747096264213940984},
        {1, 5, 0.8, false, 0.000021457918341352378916},
        {1, 5, 1.0, true, 0.017922011510746953751},
        {1, 5, 1.0, false, 0.017922011510746919729},
        {1, 5, 1.01, true, 0.01346600883689677407},
        {1, 5, 1.01, false, 0.022200417262049359478},
        {5, 10, 0.8, true, 0.15970740364043818164},
        {5, 10, 0.8, false, 0.0027834152106574025927},
        {5, 10, 1.0, true, 0.029424459884804466636},
        {5, 10, 1.0, false, 0.029424459884804528286},
        {5, 10, 1.01, true, 0.024699570959251454278},
        {5, 10, 1.01, false, 0.032545770380740557963},
    };
    for (const Option &o : options)
    {
        ShortRateBondOptionInput in{};
        in.model_type = "cir";
        in.a = a;
        in.b = b;
        in.sigma = sigma;
        in.r0 = r0;
        in.option_maturity = o.T;
        in.bond_maturity = o.S;
        in.strike = o.moneyness * m.zcb_price(o.S) / m.zcb_price(o.T);
        in.is_call = o.call;
        const Real got = price_bond_option_short_rate_analytic(in).npv;
        EXPECT_NEAR(got, o.value, std::max(1e-13 * o.value, 5e-16))
            << "T=" << o.T << " S=" << o.S << " m=" << o.moneyness << (o.call ? " call" : " put");
    }

    // A caplet on [1, 1.5] and a cap with semiannual caplets from 0.5 to 5.
    const Real strikes[3] = {0.02, 0.03, 0.05};
    const Real caplets[3] = {0.0053744381213699975399, 0.0028001773453101117838, 0.00057153019095257829804};
    const Real caps[3] = {0.048561218123145552696, 0.029594676239742475074, 0.010609550254159904806};
    for (int i = 0; i < 3; ++i)
    {
        ShortRateCapletInput c{"cir", a, b, sigma, r0, 1.0, 1.5, strikes[i]};
        EXPECT_NEAR(price_caplet_short_rate_analytic(c).npv, caplets[i], std::max(1e-13 * caplets[i], 5e-16)) << strikes[i];
        ShortRateCapFloorInput cf{};
        cf.model_type = "cir";
        cf.a = a;
        cf.b = b;
        cf.sigma = sigma;
        cf.r0 = r0;
        for (int j = 1; j <= 10; ++j)
            cf.schedule.push_back(0.5 * j);
        cf.strike = strikes[i];
        EXPECT_NEAR(price_capfloor_short_rate_analytic(cf).npv, caps[i], std::max(1e-13 * caps[i], 5e-16)) << strikes[i];
    }
}
