// WP 34 lot 14: xVA against the literature.
//
// No paper prints an exposure or a CVA that the library could reproduce
// from stated inputs: Gregory's examples come from his spreadsheets and
// vendor simulations, Brigo-Masetti's tables from a LIBOR market model.
// The lot is therefore identities, each one a theorem of a paper holding two
// outputs of our own code equal, plus one soft check:
//
// - Brigo and Masetti 2005, eq. (5.5) (kbase
//   `brigo-masetti-2005-risk-neutral-pricing-counterparty`, section 5), and
//   Sorensen and Bollier 1994 (`sorensen-bollier-1994-pricing-swap-default-
//   risk`): with default independent of rates, the CVA of a swap is a strip
//   of swaptions, Q(τ ∈ (T_{i-1}, T_i]) × the swaption into the remaining
//   swap at T_i. Gregory 2020 §15.6.1 (`gregory-2020-xva-challenge`, Figure
//   15.24) plots the same identity on the profile itself: EE* at a coupon
//   date is the co-terminal payer swaption, ENE* minus the receiver, EFV*
//   the forward swap. His set-up (Hull-White, a = 0.01, σ = 1 %, notional
//   1,000, quarterly cash flows) is taken as stated; his curve is a figure,
//   so ours is an upward-sloping one of our own. The one-currency engine is
//   held to the closed-form Hull-White swaption.
// - The same for an FX forward on the two-currency engine: EE* is an FX
//   option on the delivery-date forward, whose variance comes from the
//   model's stated dynamics (Amin-Jarrow, Brigo-Mercurio §14.3), integrated
//   independently of the library (tests/support/xva_oracle.hpp).
// - Burgard and Kjaer 2011, eqs. (50) and (51) and section 5's limits
//   (`burgard-kjaer-2011-pde-funding`): with the risk-free value as close-out,
//   CVA + DVA + FCA is the Feynman-Kac integral U of their PDE; with s_F =
//   (1 - R_B) λ_B, DVA + FCA merge into one integral of the EFV; a sold
//   option carries no funding cost; s_F = 0 leaves the bilateral CVA. The
//   library's sums (Gregory's discrete formulas) converge to U at order one.
// - Piterbarg 2010, eq. (3.2) (`piterbarg-2010-funding-beyond-discounting`):
//   a trade discounted at r whose collateral earns r_C is worth
//   E[D V(T)] + ∫ E[D (r - r_C) C] du, exactly. With C the collateralised
//   value itself (eq. (3.6)) the sum is the value discounted at r_C: the
//   library's ColVA on that collateral gives V e^{-(r_C - r) T} back.
// - Gregory 2020, Table 21.4 (p. 624, text layer read): the signs of the
//   twelve xVA Greeks of a 10-year receiver swap. Gregory gives no curve,
//   volatility or spread, so only the signs are a check (soft).
//
// The SA-CCR worked examples (CRE99.20-97, the Basel Framework's copy of
// BCBS 279 Annex 4) are in testSaCcr.cpp, whose values this lot recomputed.

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/risk/xva.hpp"

#include "support/xva_oracle.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

namespace quantModeling
{
    namespace
    {
        namespace oracle = test_support::xva;

        constexpr Real kEps = 1e-10;

        std::size_t index_of(const std::vector<Time> &grid, Time t)
        {
            for (std::size_t i = 0; i < grid.size(); ++i)
                if (std::abs(grid[i] - t) < kEps)
                    return i;
            ADD_FAILURE() << "date " << t << " is not on the grid";
            return 0;
        }

        /// t_i = i T / n, i = 1..n.
        std::vector<Time> uniform_grid(Time T, int n)
        {
            std::vector<Time> times;
            for (int i = 1; i <= n; ++i)
                times.push_back(T * i / n);
            return times;
        }

        /// An upward-sloping single curve, as Gregory's Figure 15.21.
        DiscountCurve upward_curve()
        {
            const std::vector<Time> pillars{0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0, 15.0};
            const std::vector<Real> zeros{0.020, 0.022, 0.025, 0.028, 0.032, 0.035, 0.038, 0.040};
            std::vector<Real> dfs;
            for (std::size_t k = 0; k < pillars.size(); ++k)
                dfs.push_back(std::exp(-zeros[k] * pillars[k]));
            return DiscountCurve(pillars, dfs, CurveExtrapolation::FlatForward);
        }

        Real par_rate(const HullWhiteCurveModel &m, Time tenor, int fixed_frequency, int float_frequency)
        {
            const MultiCurve curves{m.discount(), m.projection()};
            return value_swap(make_swap(0.0, tenor, 0.0, fixed_frequency, float_frequency), curves).par_rate;
        }

        ExposureStatistics simulate(HullWhiteExposureEngine &engine, std::size_t paths)
        {
            ExposureSimulationSettings settings;
            settings.paths = paths;
            settings.seed = 20261210;
            return exposure_statistics(engine.simulate(settings));
        }

        /// A bought equity forward under Black-Scholes with flat r and q:
        /// EE*(u) = e^{-rT} Black(F, K, σ² u), ENE*(u) = -e^{-rT} Black put.
        struct EquityForward
        {
            Real spot = 100.0, strike = 95.0, rate = 0.03, dividend = 0.01, vol = 0.25;
            Time maturity = 5.0;
            long double forward() const { return spot * std::exp((rate - dividend) * maturity); }
            long double discount() const { return std::exp(-rate * maturity); }
            long double ee(long double u) const
            {
                return discount() * oracle::black_call(forward(), strike, vol * vol * u);
            }
            long double ene(long double u) const
            {
                return -discount() * oracle::black_put(forward(), strike, vol * vol * u);
            }
            Real value() const { return static_cast<Real>(discount() * (forward() - strike)); }
        };

        ExposureProfile profile_on(const std::vector<Time> &times,
                                   const std::function<long double(long double)> &ee,
                                   const std::function<long double(long double)> &ene)
        {
            ExposureProfile p;
            p.times = times;
            for (const Time t : times)
            {
                p.discounted_ee.push_back(static_cast<Real>(ee(t)));
                p.discounted_ene.push_back(static_cast<Real>(ene(t)));
            }
            return p;
        }

        /**
         * A sum f(n) on n steps is I + c1/n + c2/n² + ... (c1 from the first
         * default, weighted by the other party's survival at the start of a
         * period; the exposure itself, a trapezoid, starts at c2):
         * Richardson on n, 2n, 4n removes c1, then c2. Returns the twice
         * extrapolated value, whose residual is the n^-3 term, and asserts
         * that the once extrapolated residuals fall by four, i.e. that what
         * the first extrapolation leaves is second order.
         */
        Real richardson(const std::function<Real(int)> &f, int n, Real reference)
        {
            const Real f1 = f(n), f2 = f(2 * n), f4 = f(4 * n);
            const Real r1 = 2.0 * f2 - f1, r2 = 2.0 * f4 - f2;
            EXPECT_NEAR((r1 - reference) / (r2 - reference), 4.0, 0.1) << "n=" << n;
            return (4.0 * r2 - r1) / 3.0;
        }

        /// CVA + DVA + FCA of the library on a profile: Burgard-Kjaer's U.
        Real library_u(const ExposureProfile &p, const oracle::BurgardKjaerParties &parties)
        {
            const CreditCurve bank(parties.lambda_b), counterparty(parties.lambda_c);
            return cva_bilateral(p, counterparty, bank, 1.0 - parties.recovery_c) +
                   dva(p, counterparty, bank, 1.0 - parties.recovery_b) +
                   fca(p, counterparty, bank, parties.funding_spread);
        }
    } // namespace

    // ── Brigo-Masetti 2005 and Gregory §15.6.1: a swap is a strip of swaptions ─

    TEST(XvaLiterature, SwapExposureAtACouponDateIsTheCoterminalSwaption)
    {
        // Gregory §15.6.1: Hull-White a = 0.01, σ = 1 %, notional 1,000,
        // quarterly cash flows; a 10-year payer swap struck at par.
        const HullWhiteCurveModel m(0.01, 0.01, upward_curve());
        const Time T = 10.0;
        const Real K = par_rate(m, T, 4, 4);
        const InterestRateSwap swap = make_swap(0.0, T, K, 4, 4, 1000.0, true);
        HullWhiteExposureEngine engine(m);
        engine.add(swap);
        const ExposureStatistics s = simulate(engine, 20000);
        EXPECT_NEAR(s.value_today, 0.0, 1e-9);

        // Just after the coupon of T_j, the swap left is the forward swap
        // from T_j to T: what the bank loses if the counterparty defaults
        // then is the payer swaption into it, and what it gains if it
        // defaults itself is the receiver swaption.
        Real worst_ee = 0.0, worst_ene = 0.0;
        for (int j = 1; j < 40; ++j)
        {
            const Time t = 0.25 * j;
            const std::size_t i = index_of(s.times, t);
            const Real payer = hull_white_european_swaption(
                Swaption{make_swap(t, T - t, K, 4, 4, 1000.0, true), t}, m);
            const Real receiver = hull_white_european_swaption(
                Swaption{make_swap(t, T - t, K, 4, 4, 1000.0, false), t}, m);
            worst_ee = std::max(worst_ee, std::abs(s.discounted_ee[i] - payer) / s.discounted_ee_error[i]);
            worst_ene =
                std::max(worst_ene, std::abs(s.discounted_ene[i] + receiver) / s.discounted_ene_error[i]);
            // Payer minus receiver is the forward swap: EFV* in closed form.
            EXPECT_NEAR(s.discounted_efv[i], payer - receiver, 4.0 * s.discounted_efv_error[i] + 1e-9)
                << "t=" << t;
        }
        EXPECT_LT(worst_ee, 4.0);
        EXPECT_LT(worst_ene, 4.0);
    }

    TEST(XvaLiterature, CvaOfASwapIsBrigoMasettisSwaptionStrip)
    {
        // Brigo-Masetti eq. (5.5), default postponed to the next payment
        // date: CVA = -LGD Σ_i Q(τ ∈ (T_{i-1}, T_i]) Swaption(T_i; T_i, T_b),
        // which is the library's CVA sum on the coupon dates.
        const HullWhiteCurveModel m(0.01, 0.01, upward_curve());
        const Time T = 10.0;
        const Real K = par_rate(m, T, 4, 4);
        HullWhiteExposureEngine engine(m);
        engine.add(make_swap(0.0, T, K, 4, 4, 1000.0, true));
        const ExposureStatistics s = simulate(engine, 20000);

        const CreditCurve counterparty(0.025), bank(0.012);
        const Real lgd_c = 0.6, lgd_b = 0.6;
        ExposureProfile simulated;
        Real strip_cva = 0.0, strip_dva = 0.0, cva_error = 0.0, dva_error = 0.0;
        for (int j = 1; j <= 40; ++j)
        {
            const Time t = 0.25 * j, previous = t - 0.25;
            const std::size_t i = index_of(s.times, t);
            simulated.times.push_back(t);
            simulated.discounted_ee.push_back(s.discounted_ee[i]);
            simulated.discounted_ene.push_back(s.discounted_ene[i]);
            if (j == 40)
                continue; // nothing is left after the last coupon
            const Real pd_c = counterparty.survival(previous) - counterparty.survival(t);
            const Real pd_b = bank.survival(previous) - bank.survival(t);
            strip_cva -= lgd_c * pd_c *
                         hull_white_european_swaption(Swaption{make_swap(t, T - t, K, 4, 4, 1000.0, true), t}, m);
            // DVA: the mirror image, the counterparty surviving to T_{i-1}.
            strip_dva += lgd_b * counterparty.survival(previous) * pd_b *
                         hull_white_european_swaption(Swaption{make_swap(t, T - t, K, 4, 4, 1000.0, false), t},
                                                      m);
            // The errors of the dates are correlated: add them up.
            cva_error += lgd_c * pd_c * s.discounted_ee_error[i];
            dva_error += lgd_b * counterparty.survival(previous) * pd_b * s.discounted_ene_error[i];
        }
        EXPECT_NEAR(cva_unilateral(simulated, counterparty, lgd_c), strip_cva, 3.0 * cva_error);
        EXPECT_NEAR(dva(simulated, counterparty, bank, lgd_b), strip_dva, 3.0 * dva_error);
        EXPECT_LT(cva_error, 0.02 * std::abs(strip_cva)); // the check has teeth
    }

    TEST(XvaLiterature, FxForwardExposureIsAnFxOptionOnTheDeliveryForward)
    {
        // Two Hull-White currencies and a lognormal spot, every correlation
        // away from zero (the model of testCrossCurrencyExposure).
        const oracle::HullWhiteRate usd{0.03, 0.010}, eur{0.05, 0.008};
        const Real fx_vol = 0.09, rho_df = 0.35, rho_dS = 0.25, rho_fS = -0.40;
        const CrossCurrencyHullWhiteModel m(HullWhiteCurveModel(usd.a, usd.sigma, DiscountCurve(0.04)),
                                            HullWhiteCurveModel(eur.a, eur.sigma, DiscountCurve(0.025)), 1.10,
                                            fx_vol, {rho_df, rho_dS, rho_fS});
        const Time T = 5.0;
        const auto variance = [&](Time t)
        { return oracle::fx_forward_variance(t, T, usd, eur, fx_vol, rho_df, rho_dS, rho_fS); };
        // The independent variance reproduces the model's Black volatility.
        EXPECT_NEAR(variance(T), m.fx_implied_volatility(T) * m.fx_implied_volatility(T) * T, 1e-13);

        const Real K = 1.12, N = 100.0;
        CrossCurrencyExposureEngine engine(m);
        engine.add(FXForward(K, T, N));
        ExposureSimulationSettings settings;
        settings.paths = 40000;
        settings.seed = 20261210;
        const ExposureStatistics s = exposure_statistics(engine.simulate(settings));

        const long double F = m.forward_fx(T), P = std::exp(-0.04L * T);
        const CreditCurve counterparty(0.02);
        Real worst = 0.0, strip = 0.0, error = 0.0;
        ExposureProfile simulated;
        for (std::size_t i = 0; i < s.times.size() && s.times[i] < T - kEps; ++i)
        {
            const Time t = s.times[i];
            const Real call = static_cast<Real>(N * P * oracle::black_call(F, K, variance(t)));
            const Real put = static_cast<Real>(N * P * oracle::black_put(F, K, variance(t)));
            worst = std::max(worst, std::abs(s.discounted_ee[i] - call) / s.discounted_ee_error[i]);
            worst = std::max(worst, std::abs(s.discounted_ene[i] + put) / s.discounted_ene_error[i]);
            simulated.times.push_back(t);
            simulated.discounted_ee.push_back(s.discounted_ee[i]);
            simulated.discounted_ene.push_back(s.discounted_ene[i]);
            const Real pd = counterparty.survival(i == 0 ? 0.0 : s.times[i - 1]) - counterparty.survival(t);
            strip -= 0.6 * pd * call;
            error += 0.6 * pd * s.discounted_ee_error[i];
        }
        EXPECT_LT(worst, 4.0);
        // Hence the CVA is a strip of FX options, the analogue of
        // Brigo-Masetti's swaptions.
        EXPECT_NEAR(cva_unilateral(simulated, counterparty, 0.6), strip, 3.0 * error);
    }

    // ── Burgard-Kjaer 2011: CVA + DVA + FCA is the PDE's adjustment ─────────

    TEST(XvaLiterature, CvaPlusDvaPlusFcaConvergeToBurgardKjaerAtOrderOne)
    {
        // Eq. (50) on an off-market equity forward, whose EE* and ENE* are
        // Black prices: both parties risky, a funding spread.
        const EquityForward fwd;
        const oracle::BurgardKjaerParties parties{0.015, 0.4, 0.03, 0.35, 0.012};
        const auto ee = [&](long double u)
        { return fwd.ee(u); };
        const auto ene = [&](long double u)
        { return fwd.ene(u); };
        const Real U = oracle::burgard_kjaer_u(ee, ene, parties, fwd.maturity);
        // The reference does not move with its own grid.
        EXPECT_NEAR(oracle::burgard_kjaer_u(ee, ene, parties, fwd.maturity, 256), U, 1e-14 * std::abs(U));

        std::vector<Real> errors;
        for (const int n : {50, 100, 200, 400, 800})
            errors.push_back(library_u(profile_on(uniform_grid(fwd.maturity, n), ee, ene), parties) - U);
        // The exposure is a trapezoid, second order; the survival of the
        // other party at the start of a period is what stays first order: the
        // error halves with the step, from a value that is already small...
        for (std::size_t k = 1; k + 1 < errors.size(); ++k)
            EXPECT_NEAR(errors[k] / errors[k + 1], 2.0, 0.02) << "k=" << k;
        EXPECT_LT(std::abs(errors.front()), 5e-4 * std::abs(U));
        EXPECT_LT(std::abs(errors.back()), 3e-5 * std::abs(U));
        // ... and Richardson's extrapolation removes it, term by term.
        const auto sum = [&](int n)
        { return library_u(profile_on(uniform_grid(fwd.maturity, n), ee, ene), parties); };
        // From n = 400: at 200 the c2 left is 1e-7, no larger than the c3.
        EXPECT_NEAR(richardson(sum, 400, U), U, 1e-8 * std::abs(U));
    }

    TEST(XvaLiterature, BurgardKjaerFundingAtTheBondSpreadMergesDvaAndFca)
    {
        // Eq. (51): with s_F = (1 - R_B) λ_B the DVA and the FCA are one
        // integral of the EFV, which for a forward is its value today (a
        // martingale with no cash flow before T): DVA + FCA =
        // -(1 - R_B) λ_B V_0 ∫ e^{-(λ_B + λ_C) u} du.
        const EquityForward fwd;
        const Real lambda_b = 0.015, recovery_b = 0.4, lambda_c = 0.03;
        const Real s_f = (1.0 - recovery_b) * lambda_b;
        const CreditCurve bank(lambda_b), counterparty(lambda_c);
        const Real closed_form = static_cast<Real>(
            -s_f * fwd.value() * oracle::survival_integral(lambda_b + lambda_c, fwd.maturity));
        const auto merged = [&](int n)
        {
            const ExposureProfile p = profile_on(
                uniform_grid(fwd.maturity, n), [&](long double u)
                { return fwd.ee(u); },
                [&](long double u)
                { return fwd.ene(u); });
            return dva(p, counterparty, bank, 1.0 - recovery_b) + fca(p, counterparty, bank, s_f);
        };
        EXPECT_NEAR(merged(800), closed_form, 5e-4 * std::abs(closed_form));
        EXPECT_NEAR(richardson(merged, 200, closed_form), closed_form, 1e-8 * std::abs(closed_form));
    }

    TEST(XvaLiterature, BurgardKjaerOptionBoughtAndSold)
    {
        // A European option's discounted value is a martingale: EE* = V_0
        // when bought, ENE* = -V_0 when sold.
        const Real v0 = 10.45, T = 3.0;
        const oracle::BurgardKjaerParties parties{0.015, 0.4, 0.03, 0.35, 0.012};
        const long double lambda = parties.lambda_b + parties.lambda_c;
        const std::vector<Time> grid = uniform_grid(T, 800);
        const auto constant = [](Real c)
        { return [c](long double)
          { return static_cast<long double>(c); }; };

        // Bought: U = -((1 - R_C) λ_C + s_F) V_0 ∫ e^{-λ u} du — a CVA and the
        // cost of funding the premium (their eq. (50) with V⁻ = 0).
        const Real bought = static_cast<Real>(
            -((1.0 - parties.recovery_c) * parties.lambda_c + parties.funding_spread) * v0 *
            oracle::survival_integral(lambda, T));
        const auto bought_sum = [&](int n)
        { return library_u(profile_on(uniform_grid(T, n), constant(v0), constant(0.0)), parties); };
        EXPECT_NEAR(richardson(bought_sum, 200, bought), bought, 1e-10 * std::abs(bought));

        // Sold: V⁺ = 0, so no CVA and no funding cost (section 5: the funding
        // spread multiplies V⁺); what is left is the DVA,
        // (1 - R_B) λ_B V_0 ∫ e^{-λ u} du.
        const ExposureProfile sold = profile_on(grid, constant(0.0), constant(-v0));
        const CreditCurve bank(parties.lambda_b), counterparty(parties.lambda_c);
        EXPECT_EQ(cva_bilateral(sold, counterparty, bank, 1.0 - parties.recovery_c), 0.0);
        EXPECT_EQ(fca(sold, counterparty, bank, parties.funding_spread), 0.0);
        const Real dva_sold = static_cast<Real>((1.0 - parties.recovery_b) * parties.lambda_b * v0 *
                                                oracle::survival_integral(lambda, T));
        const auto sold_sum = [&](int n)
        { return library_u(profile_on(uniform_grid(T, n), constant(0.0), constant(-v0)), parties); };
        EXPECT_NEAR(richardson(sold_sum, 200, dva_sold), dva_sold, 1e-12 * dva_sold);
    }

    TEST(XvaLiterature, BurgardKjaerLimits)
    {
        const EquityForward fwd;
        const std::vector<Time> grid = uniform_grid(fwd.maturity, 200);
        const ExposureProfile p = profile_on(
            grid, [&](long double u)
            { return fwd.ee(u); }, [&](long double u)
            { return fwd.ene(u); });
        // No default and no spread: V̂ = V, no adjustment at all.
        EXPECT_EQ(library_u(p, {0.0, 0.4, 0.0, 0.4, 0.0}), 0.0);
        // s_F = 0 (the derivative funds itself as collateral): U_0, the
        // bilateral CVA + DVA of Gregory, with no funding term.
        const oracle::BurgardKjaerParties unfunded{0.015, 0.4, 0.03, 0.35, 0.0};
        const CreditCurve bank(unfunded.lambda_b), counterparty(unfunded.lambda_c);
        EXPECT_EQ(library_u(p, unfunded), cva_bilateral(p, counterparty, bank, 0.65) + dva(p, counterparty, bank, 0.6));
        // A default-free bank: the bilateral CVA is the unilateral one.
        EXPECT_DOUBLE_EQ(cva_bilateral(p, counterparty, CreditCurve(0.0), 0.65), cva_unilateral(p, counterparty, 0.65));
    }

    // ── Piterbarg 2010: collateral at r_C ────────────────────────────────────

    TEST(XvaLiterature, ColvaOnTheCollateralisedValueIsPiterbargsDiscounting)
    {
        // Eq. (3.2) with r_F = r (the rate the library discounts at): V =
        // E[D V(T)] + ∫ E[D (r - r_C) C] du. With C the collateralised value
        // itself, C(u) = e^{-s (T-u)} V_r(u) for s = r_C - r constant, so
        // E[D(u) C(u)] = e^{-s (T-u)} V_0 for any European payoff (a forward,
        // an option), and V_0 + ColVA = V_0 e^{-s T}: eq. (3.6).
        const EquityForward fwd;
        const Real T = fwd.maturity;
        const CreditCurve none(0.0);
        for (const Real v0 : {fwd.value(), 10.45, -7.2})
            for (const Real s : {0.004, -0.003})
            {
                const auto colva_on = [&](int n)
                {
                    const std::vector<Time> grid = uniform_grid(T, n);
                    std::vector<Real> collateral;
                    for (const Time u : grid)
                        collateral.push_back(std::exp(-s * (T - u)) * v0);
                    return colva(grid, collateral, none, none, s);
                };
                const Real exact = v0 * std::expm1(-s * T);
                EXPECT_NEAR(colva_on(800), exact, 2e-3 * std::abs(exact)) << "v0=" << v0 << " s=" << s;
                EXPECT_NEAR(richardson(colva_on, 200, exact), exact, 1e-11 * std::abs(exact))
                    << "v0=" << v0 << " s=" << s;
            }
        // r_C = r: standard discounting, no adjustment.
        EXPECT_EQ(colva(uniform_grid(T, 10), std::vector<Real>(10, 5.0), none, none, 0.0), 0.0);
    }

    // ── Gregory 2020, Table 21.4: the signs of the xVA Greeks ───────────────

    TEST(XvaLiterature, GregoryTable21_4SignsOfTheXvaGreeksOfAReceiverSwap)
    {
        // Gregory's table, for a 100 million receive-fixed 10-year swap:
        //          DV01     vega     CS01
        //   CVA   1,083   -3,848   -1,487
        //   DVA   1,271    1,640    2,252
        //   FCA     540   -2,022   -1,507
        //   FBA   1,400    1,750    2,328
        // Rates up: the receiver loses value, EE falls and ENE deepens, so
        // CVA and FCA shrink (in size) and DVA and FBA grow. Volatility and
        // the spread of whoever bears the term make every term larger. His
        // curve, volatility and spreads are not printed: the signs are the
        // check, not the numbers.
        const HullWhiteCurveModel m(0.03, 0.01, upward_curve());
        const Time T = 10.0;
        HullWhiteExposureEngine engine(m);
        engine.add(make_swap(0.0, T, par_rate(m, T, 2, 4), 2, 4, 1e8, false));
        XvaRiskInputs in;
        in.counterparty = CreditCurve(0.02);
        in.own = CreditCurve(0.01);
        in.lgd_counterparty = 0.6;
        in.lgd_own = 0.6;
        in.borrowing_spread = 0.006;
        in.lending_spread = 0.006;
        ExposureSimulationSettings settings;
        settings.paths = 4000;
        settings.seed = 20261210;
        const XvaRisks r = engine.xva_risks(settings, in);
        const auto of = [&](XvaOutput o, XvaRiskFactor factor)
        {
            Real sum = 0.0;
            for (std::size_t j = 0; j < r.factors.size(); ++j)
                if (r.factors[j] == factor)
                    sum += r.risks[r.index(o, j)];
            return sum;
        };
        // DV01: a parallel move of the curve is the sum of the pillar risks.
        for (const XvaOutput o : {XvaOutput::Cva, XvaOutput::Dva, XvaOutput::Fca, XvaOutput::Fba})
            EXPECT_GT(of(o, XvaRiskFactor::ZeroRate), 0.0) << static_cast<int>(o);
        // Vega: the Hull-White σ moves every implied volatility the same way.
        EXPECT_LT(of(XvaOutput::Cva, XvaRiskFactor::Sigma), 0.0);
        EXPECT_GT(of(XvaOutput::Dva, XvaRiskFactor::Sigma), 0.0);
        EXPECT_LT(of(XvaOutput::Fca, XvaRiskFactor::Sigma), 0.0);
        EXPECT_GT(of(XvaOutput::Fba, XvaRiskFactor::Sigma), 0.0);
        // CS01: the counterparty's spread for the CVA, the bank's own for the
        // DVA, its funding spreads for FCA and FBA (the funding curve is the
        // bank's credit).
        EXPECT_LT(of(XvaOutput::Cva, XvaRiskFactor::CounterpartyHazard), 0.0);
        EXPECT_GT(of(XvaOutput::Dva, XvaRiskFactor::OwnHazard), 0.0);
        EXPECT_LT(of(XvaOutput::Fca, XvaRiskFactor::BorrowingSpread), 0.0);
        EXPECT_GT(of(XvaOutput::Fba, XvaRiskFactor::LendingSpread), 0.0);
    }
} // namespace quantModeling
