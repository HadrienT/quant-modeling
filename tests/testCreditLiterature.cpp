// WP 34 lot 13: credit against the literature.
//
// Published values:
// - O'Kane 2008 (`o-kane-2008-modelling-single-name-multi`), section 7.8,
//   pp. 123-124 (PDF pages 135-136): a seasoned $10m short-protection CDS at
//   180 bp valued on 18 January 2008. The printed Libor discount factors and
//   survival probabilities at the 20 schedule dates are the inputs; the
//   outputs are the full mark-to-market -110 785, the accrued +32 000, the
//   clean mark-to-market -142 785, the risky PV01 4.2082 and the replication
//   spread 206.3 bp. Checked: both (the page image re-read digit by digit
//   against the kbase text, every row; recomputed by an independent Python
//   integration of the same table).
// - Merton 1974 (`merton-1974-pricing-corporate-debt-risk`), Table 1 p. 457:
//   the term premium R - r at maturities 2, 5, 10 and 25, sigma^2 in {0.03,
//   0.10, 0.20}, d in {0.2, 0.5, 1.0, 1.5, 3.0}: 60 values. The kbase did not
//   extract the table; read from the page image and recomputed from
//   Merton's eq. (14) (checked: both).
// - ISDA / Markit "Standard CDS Examples" (`isda-cds-standard-model-
//   examples`): the standard coupon schedule (Table 1), coupon amounts, the
//   first-coupon rule and the converter's riskless and risky days (checked:
//   both, the PDF's text layer and recomputation from the stated rules).
// - Markit 2012 "Numerical Fix" (`isda-cds-standard-model-numerical-fix-
//   2012`): its test case, a piece with lambda + f = -4.8e-11 (negative
//   forward rate), where the original ISDA accrual formula is noise.
//
// Paper findings, each settled by two independent computations:
// - Merton 1974 Table 1 rounds R - r *up* to the next basis point: 59 of
//   the 60 cells are ceil(100 (R - r) / 0.01) * 0.01 of eq. (14) exactly,
//   the 60th (tau = 2, sigma^2 = 0.03, d = 0.2) is 1e-9 % and printed 0.00.
//   Rounded to nearest, 25 cells would be off by one unit.
// - O'Kane's replication spread 206.3 bp is protection / RPV01 of the
//   *seasoned* contract (its full first coupon included), the spread that
//   zeroes this trade; the text calls it the breakeven of a new contract
//   with a short first stub, which is 215.4 bp on the same curves.
// - O'Kane's survival column is not the bootstrap of his printed CDS
//   quotes at R = 40 %: it implies a 3.38 % hazard over the first month,
//   where a 145 bp 6M quote gives 2.4 % (and his Figure 7.3 shows 2.74 %);
//   from 2Y on the column and the figure agree. The leg valuation, which
//   only needs the printed column, is unaffected.
//
// Identities: the credit triangle and the flat-hazard closed forms (O'Kane
// sections 3.9.3 and 3.10); O'Kane's coupon-accrued spread adjustment
// S^2 / (2 (1 - R) f) (section 6.5); bootstrap round trip curve -> spreads ->
// curve; Merton's risk structure (section IV: R - r depends on d and
// sigma^2 tau only, eqs. (23), (24) and (26), Figure 3); equity = Black-
// Scholes call and debt + put = riskless bond on the library's vanilla
// engine; Black-Cox survival and stock (eq. (7) and the images solution of
// eq. (6)) against the Reiner-Rubinstein barrier engine, and Black-Cox ->
// Merton as the covenant boundary vanishes.
//
// Library gaps pinned rather than hidden: #528 (no standard CDS
// conventions: dated IMM schedules, ACT/360 premium, step-in, seasoned
// contracts, upfront), #530 (no first-passage structural model).
// Not covered: Jarrow-Turnbull 1995's binomial example (recovery of
// Treasury on a BDT tree, which the library does not model), Leland 1994
// and Longstaff-Schwartz 1995 (no such models in the library).

#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/analytic/barrier.hpp"
#include "quantModeling/engines/analytic/cds.hpp"
#include "quantModeling/market/calendars.hpp"
#include "quantModeling/market/conventions.hpp"
#include "quantModeling/market/credit_bootstrap.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/models/credit/merton_structural.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "support/credit_oracle.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace quantModeling
{
    namespace
    {
        namespace orc = test_support::credit;

        void record_margin(const std::string &id, double observed, double expected, double tolerance)
        {
            const double error = std::abs(observed - expected);
            std::cout << "[margin] " << id << std::setprecision(12) << " observed=" << observed
                      << " expected=" << expected << " error=" << error << " tolerance=" << tolerance
                      << " used=" << std::setprecision(3) << error / tolerance << "\n";
            ::testing::Test::RecordProperty(id + ".error", std::to_string(error));
            ::testing::Test::RecordProperty(id + ".tolerance", std::to_string(tolerance));
        }

        // ── O'Kane 2008, section 7.8 ─────────────────────────────────────────

        struct OKaneRow
        {
            int y;
            unsigned m, d;
            double df, survival;
        };

        /// The schedule dates (business-day adjusted), Libor discount factors
        /// and survival probabilities of O'Kane's table, p. 124.
        const std::vector<OKaneRow> &okane_rows()
        {
            static const std::vector<OKaneRow> rows = {
                {2008, 2, 15, 0.996449, 0.997409},
                {2008, 5, 15, 0.985213, 0.990054},
                {2008, 8, 15, 0.973973, 0.983247},
                {2008, 11, 17, 0.961504, 0.976340},
                {2009, 2, 16, 0.947857, 0.969701},
                {2009, 5, 15, 0.936601, 0.963323},
                {2009, 8, 17, 0.924726, 0.956556},
                {2009, 11, 16, 0.913373, 0.950051},
                {2010, 2, 15, 0.902181, 0.943590},
                {2010, 5, 17, 0.891177, 0.935912},
                {2010, 8, 16, 0.880308, 0.927585},
                {2010, 11, 15, 0.869570, 0.919332},
                {2011, 2, 15, 0.858799, 0.911063},
                {2011, 5, 16, 0.848282, 0.902223},
                {2011, 8, 15, 0.837779, 0.892895},
                {2011, 11, 15, 0.827293, 0.883562},
                {2012, 2, 15, 0.816938, 0.874327},
                {2012, 5, 15, 0.806934, 0.862391},
                {2012, 8, 15, 0.796834, 0.848531},
                {2012, 11, 15, 0.786860, 0.834893},
            };
            return rows;
        }

        /// The example's market and contract, on the library's objects. Time
        /// is ACT/365F from the valuation date; the legs do not depend on that
        /// choice (on each piece they only use lambda Delta and f Delta, which
        /// the printed values fix).
        struct OKaneExample
        {
            const Date valuation{2008, 1, 18};
            const Date previous_coupon{2007, 11, 15};
            std::vector<Time> times;
            std::vector<Real> accruals; ///< ACT/360 of each full period
            DiscountCurve discount{0.0};
            CreditCurve credit{0.0};

            OKaneExample()
            {
                const auto &act365 = Actual365Fixed::instance();
                const auto &act360 = Actual360::instance();
                std::vector<Real> dfs, hazards;
                Date start = previous_coupon;
                Real previous_survival = 1.0;
                Time previous_time = 0.0;
                for (const auto &row : okane_rows())
                {
                    const Date date(row.y, row.m, row.d);
                    const Time t = act365.year_fraction(valuation, date);
                    times.push_back(t);
                    accruals.push_back(act360.year_fraction(start, date));
                    dfs.push_back(row.df);
                    hazards.push_back(-std::log(row.survival / previous_survival) / (t - previous_time));
                    previous_survival = row.survival;
                    previous_time = t;
                    start = date;
                }
                discount = DiscountCurve(times, dfs, CurveExtrapolation::FlatForward);
                credit = CreditCurve(times, hazards);
            }

            /// Days accrued since the previous coupon, over 360.
            Real past_accrual() const { return Actual360::instance().year_fraction(previous_coupon, valuation); }

            /// The contract seen from today: a new CDS whose first period is
            /// the stub from today to 15 February 2008 (the library's CDS
            /// starts accruing at time 0).
            CreditDefaultSwap remaining(Real spread) const
            {
                CreditDefaultSwap cds;
                cds.spread = spread;
                cds.payment_times = times;
                cds.accruals = accruals;
                cds.accruals[0] -= past_accrual();
                cds.protection_buyer = false;
                return cds;
            }
        };

        constexpr Real kOKaneRecovery = 0.40;
        constexpr Real kOKaneNotional = 1e7;
        constexpr Real kOKaneSpread = 0.0180;

        /// The seasoned contract's risky PV01 (O'Kane section 6.5.1): the
        /// remaining contract plus the premium already accrued, which is paid
        /// at default if the name defaults before the next coupon and with
        /// that coupon otherwise.
        Real okane_full_rpv01(const OKaneExample &ex, const CdsLegs &remaining)
        {
            CreditDefaultSwap first = make_cds(ex.times[0], 0.0, 1);
            first.payment_times = {ex.times[0]};
            first.accruals = {ex.accruals[0]};
            const CdsLegs first_period = cds_legs(first, ex.discount, ex.credit, kOKaneRecovery);
            const Real paid_at_default = first_period.protection / (1.0 - kOKaneRecovery);
            const Real paid_at_coupon = ex.discount.discount(ex.times[0]) * ex.credit.survival(ex.times[0]);
            return remaining.risky_annuity + ex.past_accrual() * (paid_at_default + paid_at_coupon);
        }

        TEST(OKane2008, SeasonedCdsFromThePrintedCurves)
        {
            const OKaneExample ex;
            const CreditDefaultSwap cds = ex.remaining(kOKaneSpread);
            const CdsLegs legs = cds_legs(cds, ex.discount, ex.credit, kOKaneRecovery);
            const Real rpv01 = okane_full_rpv01(ex, legs);
            const Real full_mtm = kOKaneNotional * (kOKaneSpread * rpv01 - legs.protection);
            const Real accrued = kOKaneNotional * kOKaneSpread * ex.past_accrual();

            // 64 days of 180 bp on $10m: exact.
            EXPECT_NEAR(ex.past_accrual() * 360.0, 64.0, 1e-12);
            record_margin("okane2008_7_8_accrued", accrued, 32000.0, 1e-6);
            EXPECT_NEAR(accrued, 32000.0, 1e-6);

            // The library's exact risky PV01 is 4.208289. O'Kane's approximate
            // formula (section 6.6.1) on the same table gives 4.208244, which
            // prints 4.2082: the 8.9e-5 gap is 4.6e-5 of his approximation
            // (checked in the next test) and 4.4e-5 of rounding. Band: 5e-5
            // each.
            record_margin("okane2008_7_8_rpv01", rpv01, 4.2082, 1e-4);
            EXPECT_NEAR(rpv01, 4.2082, 1e-4);

            // Full MTM -110 816 against -110 785. With his RPV01 the printed
            // MTM implies a protection leg of 0.0868269 per unit; the library
            // integrates 0.0868308 on the printed curves (+3.9e-6, -$39), and
            // its exact RPV01 adds +$8. The protection leg is reproducible from
            // the table only to about 5e-5 relative ($43): the table fixes the
            // curves at the schedule dates, not between them, where the
            // reference's hazard steps at the IMM maturities of its quotes (and
            // its Figure 7.3 disagrees with the column before 2Y, see the
            // header). Band: $9 for the RPV01 approximation plus that.
            record_margin("okane2008_7_8_full_mtm", full_mtm, -110785.0, 52.0);
            EXPECT_NEAR(full_mtm, -110785.0, 52.0);
            record_margin("okane2008_7_8_clean_mtm", full_mtm - accrued, -142785.0, 52.0);
            EXPECT_NEAR(full_mtm - accrued, -142785.0, 52.0);

            // 206.3 bp is protection / RPV01 of this (seasoned) contract.
            const Real replication_bp = 1e4 * legs.protection / rpv01;
            record_margin("okane2008_7_8_replication_spread_bp", replication_bp, 206.3, 0.06);
            EXPECT_NEAR(replication_bp, 206.3, 0.06);
            // The breakeven of a new contract with the short first stub the
            // text describes is not 206.3 but 215.4 bp (paper finding).
            EXPECT_NEAR(1e4 * legs.par_spread(), 215.40, 0.01);
        }

        TEST(OKane2008, ExactRiskyPV01AgreesWithTheBooksApproximation)
        {
            // O'Kane section 6.6.1's approximate RPV01 of a seasoned trade, on
            // the printed table, with the ACT/360 accruals of the dates (the
            // printed five-decimal factors add 3e-5). He states its error is
            // O(1e-5); here it is 4.6e-5, and it is what he printed (4.208244).
            const OKaneExample ex;
            const auto &rows = okane_rows();
            const Real past = ex.past_accrual(), stub = ex.accruals[0] - past;
            const Real z1 = rows[0].df, q1 = rows[0].survival;
            Real approx = past * z1 * (1.0 - q1) + 0.5 * stub * z1 * (1.0 - q1) + ex.accruals[0] * z1 * q1;
            for (std::size_t i = 1; i < rows.size(); ++i)
                approx += 0.5 * ex.accruals[i] * rows[i].df * (rows[i - 1].survival + rows[i].survival);

            const CdsLegs legs = cds_legs(ex.remaining(kOKaneSpread), ex.discount, ex.credit, kOKaneRecovery);
            const Real exact = okane_full_rpv01(ex, legs);
            record_margin("okane2008_6_6_1_rpv01_approximation", exact, approx, 5e-5);
            EXPECT_NEAR(exact, approx, 5e-5);
            EXPECT_NEAR(approx, 4.2082, 5e-5); // the printed value
        }

        TEST(OKane2008, SurvivalColumnIsNotTheBootstrapOfThePrintedQuotes)
        {
            // Paper finding, kept as a test so that it is not lost: the first
            // printed survival probability implies a 3.38 % hazard, while a
            // 145 bp quote (both the 6M and the 1Y) at R = 40 % gives about
            // 145 bp / 0.6 = 2.4 % (credit triangle) and the library's
            // bootstrap on the printed discount curve agrees with it.
            const OKaneExample ex;
            const Real table_hazard = -std::log(okane_rows()[0].survival) / ex.times[0];
            EXPECT_NEAR(table_hazard, 0.03382, 1e-5);
            const Real six_month_imm = Actual365Fixed::instance().year_fraction(ex.valuation, Date(2008, 9, 20));
            const Real boot = flat_hazard_from_spread(six_month_imm, 0.0145, ex.discount, kOKaneRecovery);
            EXPECT_NEAR(boot, 0.0145 / 0.6, 1e-3);
            EXPECT_GT(table_hazard / boot, 1.35);
        }

        // ── Flat curves: the credit triangle and its corrections ─────────────

        TEST(CreditTriangle, ProtectionLegIsTheFlatClosedFormAtAnyRate)
        {
            // O'Kane section 3.9.3: with lambda and r constant the protection
            // leg is (1 - R) lambda / (lambda + r) (1 - e^{-(lambda + r) T}),
            // whatever the premium schedule.
            for (const Real r : {-0.005, 0.0, 0.03, 0.08})
                for (const Real lambda : {0.002, 0.02, 0.15})
                    for (const Time T : {0.5, 5.0, 30.0})
                    {
                        const CdsLegs legs = cds_legs(make_cds(T, 0.01, 4), DiscountCurve(r), CreditCurve(lambda), 0.4);
                        const Real expected = orc::flat_protection(lambda, r, 0.4, T);
                        EXPECT_NEAR(legs.protection, expected, 2e-15 * std::max(1.0, expected))
                            << "r=" << r << " lambda=" << lambda << " T=" << T;
                    }
        }

        TEST(CreditTriangle, AnnuityTendsToTheContinuousOneAtFirstOrder)
        {
            // Quarterly payments in arrears with accrued on default differ from
            // the continuously paid annuity by the discounting of each coupon
            // over its period: O(r Delta). Measured order in log-log.
            const Real lambda = 0.03, r = 0.05, T = 5.0;
            const Real continuous = orc::flat_continuous_annuity(lambda, r, T);
            std::vector<double> errors;
            for (const int f : {4, 8, 16, 32, 64})
                errors.push_back(std::abs(
                    cds_legs(make_cds(T, 0.01, f), DiscountCurve(r), CreditCurve(lambda), 0.4).risky_annuity -
                    continuous));
            for (std::size_t i = 1; i < errors.size(); ++i)
                EXPECT_NEAR(std::log2(errors[i - 1] / errors[i]), 1.0, 0.02) << i;
            // At r = 0 the premium leg with accrued on default is the integral
            // of the survival exactly, so the triangle holds to rounding.
            const CdsLegs at_zero = cds_legs(make_cds(T, 0.01, 4), DiscountCurve(0.0), CreditCurve(lambda), 0.4);
            EXPECT_NEAR(at_zero.par_spread(), lambda * 0.6, 1e-15);
        }

        TEST(CreditTriangle, CouponAccruedLowersTheSpreadByOKanesApproximation)
        {
            // O'Kane section 6.5: S(without accrued at default) - S(with)
            // ~ S^2 / (2 (1 - R) f) on a flat curve.
            const Real R = 0.4, r = 0.05, T = 5.0;
            for (const int f : {1, 2, 4})
                for (const Real lambda : {0.01, 0.05, 0.15})
                {
                    const CdsLegs legs = cds_legs(make_cds(T, 0.0, f), DiscountCurve(r), CreditCurve(lambda), R);
                    const Real with = legs.par_spread();
                    const Real without = legs.protection / (legs.risky_annuity - legs.accrued_on_default);
                    const Real approx = with * with / (2.0 * (1.0 - R) * f);
                    // The approximation drops terms of relative order lambda / f
                    // and r / f: allow 5 % of the adjustment plus that order.
                    EXPECT_NEAR(without - with, approx, (0.05 + (lambda + r) / f) * approx)
                        << "f=" << f << " lambda=" << lambda;
                }
        }

        // ── Bootstrap ────────────────────────────────────────────────────────

        TEST(CreditBootstrapLiterature, RoundTripCurveToSpreadsToCurve)
        {
            // O'Kane section 7.3: with one hazard per quoted maturity the
            // bootstrap inverts the par-spread map exactly.
            const std::vector<Time> pillars = {0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0};
            const std::vector<Real> hazards = {0.004, 0.006, 0.011, 0.018, 0.026, 0.024, 0.031};
            const CreditCurve truth(pillars, hazards);
            const DiscountCurve discount({0.5, 1.0, 2.0, 5.0, 10.0}, {0.981, 0.962, 0.921, 0.80, 0.63},
                                         CurveExtrapolation::FlatForward);
            for (const Real R : {0.0, 0.25, 0.4, 0.7})
            {
                std::vector<CdsQuote> quotes;
                for (const Time T : pillars)
                    quotes.push_back({T, cds_legs(make_cds(T, 0.0, 4), discount, truth, R).par_spread()});
                const CreditCurve back = bootstrap_credit_curve(quotes, discount, R, 4);
                ASSERT_EQ(back.hazards().size(), hazards.size());
                for (std::size_t i = 0; i < hazards.size(); ++i)
                    EXPECT_NEAR(back.hazards()[i], hazards[i], 1e-12) << "R=" << R << " i=" << i;
            }
        }

        // ── Markit 2012 numerical fix ────────────────────────────────────────

        /// One piece (t0, t1] with constant lambda and forward f, built as
        /// the second period of a two-payment CDS on curves with knots at t0
        /// and t1. Returns {protection / (1 - R), accrued on default} of that
        /// piece alone.
        std::pair<Real, Real> library_piece(Real t0, Real t1, Real s0, Real df0, Real lambda, Real f)
        {
            const CreditCurve credit({t0, t1}, {-std::log(s0) / t0, lambda});
            const DiscountCurve discount({t0, t1}, {df0, df0 * std::exp(-f * (t1 - t0))},
                                         CurveExtrapolation::FlatForward);
            CreditDefaultSwap both = make_cds(t1, 0.0, 1);
            both.payment_times = {t0, t1};
            both.accruals = {t0, t1 - t0};
            CreditDefaultSwap first = both;
            first.payment_times = {t0};
            first.accruals = {t0};
            const CdsLegs a = cds_legs(both, discount, credit, 0.0);
            const CdsLegs b = cds_legs(first, discount, credit, 0.0);
            return {a.protection - b.protection, a.accrued_on_default - b.accrued_on_default};
        }

        TEST(IsdaNumericalFix, AccruedOnDefaultAtTheMarkitTestCase)
        {
            // Markit 2012, "A Test Case": lambda + f = -4.8e-11, where the
            // original formula divides by lambda + f. The library integrates
            // the piece with a Taylor branch; compare with the long double
            // series of the oracle.
            const Real t0 = 0.0972602739726, t1 = 0.25616438356164;
            const Real s0 = 0.99853738025987, df0 = 0.98929526837792;
            const Real lambda = 0.00028429134225, f = -0.00028433979274;
            const auto [prot, aod] = library_piece(t0, t1, s0, df0, lambda, f);
            const long double k = static_cast<long double>(lambda) + f, delta = t1 - t0;
            const long double w = static_cast<long double>(s0) * df0 * lambda;
            const long double prot_ref = w * orc::piece_survival_integral(k, delta);
            const long double aod_ref = w * orc::piece_first_moment(k, delta); // accrual rate 1
            EXPECT_NEAR(prot, static_cast<double>(prot_ref), 1e-12 * static_cast<double>(prot_ref));
            EXPECT_NEAR(aod, static_cast<double>(aod_ref), 1e-12 * static_cast<double>(aod_ref));
        }

        TEST(IsdaNumericalFix, PieceIntegralsAreAccurateAcrossLambdaPlusF)
        {
            // Markit's criterion is that the value be smooth in the default
            // probability as lambda + f crosses zero. Sweep x = (lambda + f) Delta
            // over both signs and twelve decades, through the library's two
            // series thresholds (1e-6 and 1e-4), and compare each piece with
            // the long double series. The relative error a double evaluation
            // of the closed form leaves is eps / x^2 for the first moment.
            const Real t0 = 0.0972602739726, t1 = 0.25616438356164, delta = t1 - t0;
            const Real s0 = 0.99853738025987, df0 = 0.98929526837792, f = -0.00028433979274;
            Real worst_prot = 0.0, worst_aod = 0.0, worst_x = 0.0, worst_band = 0.0;
            for (const Real sign : {-1.0, 1.0})
                for (int e = -120; e <= -10; ++e)
                {
                    const Real x = sign * std::pow(10.0, e / 10.0);
                    const Real lambda = x / delta - f;
                    if (lambda <= 0.0)
                        continue;
                    const auto [prot, aod] = library_piece(t0, t1, s0, df0, lambda, f);
                    const long double k = static_cast<long double>(lambda) + f;
                    const long double w = static_cast<long double>(s0) * df0 * lambda;
                    const double prot_ref = static_cast<double>(w * orc::piece_survival_integral(k, delta));
                    const double aod_ref = static_cast<double>(w * orc::piece_first_moment(k, delta));
                    worst_prot = std::max(worst_prot, std::abs(prot / prot_ref - 1.0));
                    const Real rel = std::abs(aod / aod_ref - 1.0);
                    if (std::abs(x) > 0.9e-4)
                        worst_band = std::max(worst_band, rel);
                    else if (rel > worst_aod)
                        worst_aod = rel, worst_x = x;
                }
            std::cout << "[piece] worst protection rel. error " << worst_prot
                      << "; accrued on default: worst at |x| < 1e-4 " << worst_aod << " at x = " << worst_x
                      << ", worst inside " << worst_band << "\n";
            EXPECT_LT(worst_prot, 1e-13);
            EXPECT_LT(worst_aod, 1e-13);
            // Above the Taylor switch the closed form (1 - e^{-x}(1 + x)) / k^2
            // cancels: eps / x^2 relative, 8.7e-9 at x = 1.26e-4, 8e-13 at
            // x = 1.3e-2 (#529). Pinned so that
            // a fix is noticed: then require 1e-13 here too.
            EXPECT_LT(worst_band, 2e-8);
            EXPECT_GT(worst_band, 1e-10) << "#529 looks fixed: tighten this band to 1e-13";
        }

        // ── ISDA Standard CDS Examples: the standard coupon schedule ─────────

        struct StandardCoupon
        {
            Date accrual_start, accrual_end, payment;
            long days;
        };

        /// The rules of "Standard CDS Examples", items 1-3 and 5, written with
        /// the library's dates: unadjusted 20 Mar/Jun/Sep/Dec maturities;
        /// payment dates the same, adjusted Following on weekends; accrual
        /// from the previous payment date through the payment date - 1, the
        /// last period through the unadjusted maturity included; the first
        /// coupon the first payment date after T+1. The library has no such
        /// schedule (#528).
        std::vector<StandardCoupon> standard_cds_coupons(const Date &trade, const Date &maturity)
        {
            const Calendar &cal = NullCalendar::instance();
            auto quarter_dates = [&](int year0, int year1)
            {
                std::vector<Date> out;
                for (int y = year0; y <= year1; ++y)
                    for (const unsigned m : {3u, 6u, 9u, 12u})
                        out.push_back(Date(y, m, 20));
                return out;
            };
            const auto unadjusted = quarter_dates(trade.year() - 1, maturity.year());
            std::size_t first = 0;
            while (cal.adjust(unadjusted[first]) <= trade + 1)
                ++first;
            std::vector<StandardCoupon> coupons;
            for (std::size_t i = first; i < unadjusted.size() && unadjusted[i - 1] < maturity; ++i)
            {
                const bool last = unadjusted[i] == maturity;
                StandardCoupon c;
                c.accrual_start = cal.adjust(unadjusted[i - 1]);
                c.payment = cal.adjust(unadjusted[i]);
                c.accrual_end = last ? maturity : c.payment - 1;
                c.days = Actual360::instance().day_count(c.accrual_start, c.accrual_end) + 1;
                coupons.push_back(c);
                if (last)
                    break;
            }
            return coupons;
        }

        TEST(IsdaStandardCds, Table1ScheduleAndCoupons)
        {
            // Table 1: a 1y $36mm 100bp standard CDS traded in Feb09,
            // maturing Sat 20Mar10.
            const auto c = standard_cds_coupons(Date(2009, 2, 20), Date(2010, 3, 20));
            ASSERT_EQ(c.size(), 5u);
            const std::vector<Date> starts = {Date(2008, 12, 22), Date(2009, 3, 20), Date(2009, 6, 22),
                                              Date(2009, 9, 21), Date(2009, 12, 21)};
            const std::vector<Date> ends = {Date(2009, 3, 19), Date(2009, 6, 21), Date(2009, 9, 20),
                                            Date(2009, 12, 20), Date(2010, 3, 20)};
            const std::vector<Date> pays = {Date(2009, 3, 20), Date(2009, 6, 22), Date(2009, 9, 21),
                                            Date(2009, 12, 21), Date(2010, 3, 22)};
            const std::vector<long> days = {88, 94, 91, 91, 90};
            long total = 0;
            for (std::size_t i = 0; i < 5; ++i)
            {
                EXPECT_EQ(c[i].accrual_start, starts[i]) << i;
                EXPECT_EQ(c[i].accrual_end, ends[i]) << i;
                EXPECT_EQ(c[i].payment, pays[i]) << i;
                EXPECT_EQ(c[i].days, days[i]) << i;
                // (annual coupon / 360) x days on $36mm: $88k, $94k, ...
                EXPECT_NEAR(36e6 * 0.01 / 360.0 * static_cast<double>(c[i].days), 1000.0 * static_cast<double>(days[i]), 1e-6);
                total += c[i].days;
            }
            // Converter assumptions, example 1: 454 coupon days, of which 61
            // riskless (22Dec08 to T = 20Feb09 inclusive) and 393 risky.
            EXPECT_EQ(total, 454);
            const long riskless = (Date(2009, 2, 20) - starts[0]) + 1;
            EXPECT_EQ(riskless, 61);
            EXPECT_EQ(total - riskless, 393);
            // Item 3: 2 points upfront on $36mm, accrued 61/360 x 1% x $36mm.
            EXPECT_NEAR(0.02 * 36e6 - static_cast<double>(riskless) / 360.0 * 0.01 * 36e6, 659000.0, 1e-6);
        }

        TEST(IsdaStandardCds, FirstCouponRuleAndStandardAmounts)
        {
            // Item 5: the first coupon follows T+1.
            EXPECT_EQ(standard_cds_coupons(Date(2009, 2, 20), Date(2010, 3, 20)).front().payment, Date(2009, 3, 20));
            EXPECT_EQ(standard_cds_coupons(Date(2009, 3, 18), Date(2010, 3, 20)).front().payment, Date(2009, 3, 20));
            const auto c19 = standard_cds_coupons(Date(2009, 3, 19), Date(2010, 3, 20)).front();
            EXPECT_EQ(c19.payment, Date(2009, 6, 22));
            EXPECT_EQ(c19.days, 94);
            EXPECT_EQ(standard_cds_coupons(Date(2009, 6, 20), Date(2010, 6, 20)).front().payment, Date(2009, 6, 22));
            EXPECT_EQ(standard_cds_coupons(Date(2009, 6, 21), Date(2010, 6, 20)).front().payment, Date(2009, 9, 21));
            // Item 4a: every $10mm 100bp contract pays $26,111 on Mon 22Jun09,
            // and one maturing 20Jun09 pays its final $25,833 that day.
            const auto c = standard_cds_coupons(Date(2009, 4, 1), Date(2014, 3, 20)).front();
            EXPECT_EQ(c.payment, Date(2009, 6, 22));
            EXPECT_NEAR(1e7 * 0.01 * static_cast<double>(c.days) / 360.0, 26111.11, 0.01);
            const auto last = standard_cds_coupons(Date(2009, 4, 1), Date(2009, 6, 20)).back();
            EXPECT_EQ(last.payment, Date(2009, 6, 22));
            EXPECT_NEAR(1e7 * 0.01 * static_cast<double>(last.days) / 360.0, 25833.33, 0.01);
        }

        // ── Merton 1974 ──────────────────────────────────────────────────────

        struct MertonCell
        {
            double tau, sigma2, d, premium_pct;
        };

        /// Merton 1974 Table 1, p. 457, as printed (R - r in %).
        std::vector<MertonCell> merton_table1()
        {
            const double taus[] = {2, 5, 10, 25};
            const double printed[4][15] = {
                {0.00, 0.02, 5.13, 20.58, 54.94, 0.01, 0.82, 9.74, 23.03, 55.02, 0.12, 3.09, 14.27, 26.60, 55.82},
                {0.01, 0.16, 3.34, 8.84, 21.99, 0.12, 1.74, 6.47, 11.31, 22.59, 0.95, 4.23, 9.66, 14.24, 24.30},
                {0.01, 0.38, 2.44, 4.98, 11.07, 0.48, 2.12, 4.83, 7.12, 12.15, 1.88, 4.38, 7.36, 9.55, 14.08},
                {0.09, 0.60, 1.64, 2.57, 4.68, 1.07, 2.17, 3.39, 4.26, 6.01, 2.69, 4.06, 5.34, 6.19, 7.81}};
            std::vector<MertonCell> cells;
            for (int t = 0; t < 4; ++t)
            {
                int i = 0;
                for (const double s2 : {0.03, 0.10, 0.20})
                    for (const double d : {0.2, 0.5, 1.0, 1.5, 3.0})
                        cells.push_back({taus[t], s2, d, printed[t][i++]});
            }
            return cells;
        }

        /// The firm with quasi debt ratio d at rate r: V = 100, D = d V e^{r tau}.
        MertonFirm merton_firm(double sigma2, double d, double tau, double r = 0.05, double V = 100.0)
        {
            return MertonFirm{V, std::sqrt(sigma2), d * V * std::exp(r * tau), r};
        }

        TEST(Merton1974, Table1TermPremiaRoundedUp)
        {
            // Each printed value is R - r rounded up to the next basis point
            // (paper finding, see the header): the library's spread must lie
            // in (printed - 0.01 %, printed]. The one cell printed 0.00 is
            // 1e-9 %.
            int cells = 0;
            for (const auto &c : merton_table1())
            {
                const Real spread_pct = 100.0 * merton_firm(c.sigma2, c.d, c.tau).credit_spread(c.tau);
                const std::string id = "merton1974_t1_tau" + std::to_string(static_cast<int>(c.tau)) + "_s2_" +
                                       std::to_string(c.sigma2).substr(0, 4) + "_d" + std::to_string(c.d).substr(0, 3);
                if (c.premium_pct == 0.0)
                {
                    EXPECT_LT(spread_pct, 1e-6) << id;
                    continue;
                }
                record_margin(id, spread_pct, c.premium_pct - 0.005, 0.005);
                EXPECT_LE(spread_pct, c.premium_pct + 1e-9) << id;
                EXPECT_GT(spread_pct, c.premium_pct - 0.01 - 1e-9) << id;
                ++cells;
            }
            EXPECT_EQ(cells, 59);
        }

        TEST(Merton1974, LibrarySpreadIsMertonsEquation14)
        {
            // Two derivations of the same number: the library's -ln(B / D e^{-rT}) / T
            // from d1, d2 and the debt value, and Merton's -ln(N(h2) + N(h1)/d) / tau.
            for (const auto &c : merton_table1())
            {
                const Real lib = merton_firm(c.sigma2, c.d, c.tau).credit_spread(c.tau);
                const Real paper = orc::merton_term_premium(c.sigma2, c.d, c.tau);
                EXPECT_NEAR(lib, paper, 1e-13 + 1e-12 * paper) << c.tau << " " << c.sigma2 << " " << c.d;
            }
        }

        TEST(Merton1974, RiskStructureDependsOnlyOnDAndSigma2Tau)
        {
            // Section III: "For a given maturity, the risk premium is a function
            // of only two variables": the volatility and d. Change V and r with
            // d fixed; then also trade tau against sigma^2 with sigma^2 tau fixed
            // (P[d, T] of eq. (16), so tau (R - r) is fixed).
            for (const double d : {0.3, 1.0, 2.0})
            {
                const Real base = merton_firm(0.09, d, 4.0).credit_spread(4.0);
                EXPECT_NEAR(merton_firm(0.09, d, 4.0, 0.0, 250.0).credit_spread(4.0), base, 1e-14 + 1e-13 * base);
                EXPECT_NEAR(merton_firm(0.09, d, 4.0, 0.11, 7.0).credit_spread(4.0), base, 1e-14 + 1e-13 * base);
                EXPECT_NEAR(2.0 * merton_firm(0.18, d, 2.0).credit_spread(2.0), 4.0 * base, 1e-13 + 1e-12 * base);
            }
        }

        TEST(Merton1974, ComparativeStatics)
        {
            // Eqs. (23), (24): R - r rises with d and with sigma^2. Eq. (26): it
            // falls when r rises with V and B fixed (d = B e^{-r tau} / V falls).
            // Figure 3: for d >= 1 it falls with maturity; for d < 1 it is
            // humped (Table 1, d = 0.5, sigma^2 = 0.2: 3.09, 4.23, 4.38, 4.06).
            for (const double tau : {1.0, 5.0, 20.0})
                for (const double s2 : {0.03, 0.2})
                {
                    Real previous = 0.0;
                    for (const double d : {0.2, 0.5, 1.0, 1.5, 3.0})
                    {
                        const Real h = merton_firm(s2, d, tau).credit_spread(tau);
                        if (h < 1e-10) // below double resolution of ln P near 1
                            continue;
                        EXPECT_GT(h, previous);
                        EXPECT_GT(merton_firm(1.1 * s2, d, tau).credit_spread(tau), h);
                        const MertonFirm f = merton_firm(s2, d, tau);
                        EXPECT_LT((MertonFirm{f.asset_value, f.asset_vol, f.debt_face, f.rate + 0.01}.credit_spread(tau)), h);
                        previous = h;
                    }
                }
            for (const double d : {1.0, 1.5, 3.0})
            {
                Real previous = 1e9;
                for (const double tau : {0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 25.0})
                {
                    const Real h = merton_firm(0.1, d, tau).credit_spread(tau);
                    EXPECT_LT(h, previous) << d << " " << tau;
                    previous = h;
                }
            }
            auto h = [](double tau)
            { return merton_firm(0.2, 0.5, tau).credit_spread(tau); };
            EXPECT_LT(h(2.0), h(5.0));
            EXPECT_LT(h(5.0), h(10.0));
            EXPECT_GT(h(10.0), h(25.0));
        }

        Real bs_vanilla(bool call, Real S, Real K, Time T, Real r, Real vol)
        {
            VanillaBSInput in{S, K, T, r, 0.0, vol, call};
            return default_registry()
                .price({InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::Analytic,
                        PricingInput{in}})
                .npv;
        }

        TEST(Merton1974, EquityIsACallAndDebtPlusPutIsRiskless)
        {
            // Section II: equity is a call on the firm struck at the face; the
            // debt plus a put on the firm is the riskless bond. The options
            // come from the library's Black-Scholes engine, not from MertonFirm.
            for (const double s2 : {0.03, 0.2})
                for (const double d : {0.2, 1.0, 3.0})
                    for (const double tau : {0.5, 5.0})
                    {
                        const MertonFirm f = merton_firm(s2, d, tau);
                        const Real call = bs_vanilla(true, f.asset_value, f.debt_face, tau, f.rate, f.asset_vol);
                        const Real put = bs_vanilla(false, f.asset_value, f.debt_face, tau, f.rate, f.asset_vol);
                        EXPECT_NEAR(f.equity_value(tau), call, 1e-11);
                        EXPECT_NEAR(f.debt_value(tau) + put, f.debt_face * std::exp(-f.rate * tau), 1e-11);
                    }
        }

        // ── Black-Cox 1976 ───────────────────────────────────────────────────

        BarrierClosedFormTerms down_terms(BarrierType type, bool call, Real spot, Real strike, Real barrier,
                                          Real rebate, Time T, Real r, Real q, Real vol)
        {
            BarrierClosedFormTerms t;
            t.type = type;
            t.is_call = call;
            t.spot = spot;
            t.strike = strike;
            t.barrier = barrier;
            t.rebate = rebate;
            t.maturity = T;
            t.rate = r;
            t.dividend = q;
            t.vol = vol;
            return t;
        }

        TEST(BlackCox1976, StockIsTheReinerRubinsteinDownAndOutCall)
        {
            // Black-Cox eq. (6) with a = 0: the stock pays (V_T - P)^+ unless the
            // boundary C e^{-gamma (T - t)} was touched. In X = V e^{gamma (T - t)}
            // the boundary is flat at C and X has carry r - gamma, i.e. a
            // dividend yield gamma: the library's down-and-out call on X.
            const Real V = 100.0, P = 80.0, r = 0.05;
            for (const Real sigma : {0.15, 0.35})
                for (const Real gamma : {0.0, 0.02, r})
                    for (const Real C : {20.0, 50.0, 70.0})
                        for (const Time T : {0.5, 2.0, 10.0})
                        {
                            const orc::BlackCoxFirm firm{V, sigma, r, 0.0, C, gamma};
                            const Real X0 = V * std::exp(gamma * T);
                            if (C >= X0)
                                continue;
                            const Real expected = orc::black_cox_stock(firm, P, T);
                            const Real lib = reiner_rubinstein_barrier(
                                down_terms(BarrierType::DownAndOut, true, X0, P, C, 0.0, T, r, gamma, sigma));
                            EXPECT_NEAR(lib, expected, 1e-11 * V)
                                << "sigma=" << sigma << " gamma=" << gamma << " C=" << C << " T=" << T;
                        }
        }

        TEST(BlackCox1976, SurvivalIsTheNoTouchProbability)
        {
            // Eq. (7) at the boundary: Q(no reorganisation before T). The
            // library's knock-in rebate pays at T when never touched: a
            // down-and-in put struck near zero with rebate 1 is e^{-rT} Q.
            const Real V = 100.0, r = 0.04;
            for (const Real a : {0.0, 0.03})
                for (const Real gamma : {0.0, 0.04})
                    for (const Real C : {30.0, 60.0, 85.0})
                        for (const Time T : {0.25, 1.0, 5.0})
                        {
                            const Real sigma = 0.25;
                            const orc::BlackCoxFirm firm{V, sigma, r, a, C, gamma};
                            const Real X0 = V * std::exp(gamma * T);
                            const Real lib = reiner_rubinstein_barrier(down_terms(
                                                 BarrierType::DownAndIn, false, X0, 1e-12, C, 1.0, T, r, a + gamma, sigma)) *
                                             std::exp(r * T);
                            EXPECT_NEAR(lib, orc::black_cox_survival(firm, T), 1e-13)
                                << "a=" << a << " gamma=" << gamma << " C=" << C << " T=" << T;
                        }
        }

        TEST(BlackCox1976, VanishingCovenantGivesMertonAndACovenantRaisesTheDebt)
        {
            // As C -> 0 the stock is Merton's equity. With the boundary
            // rho P e^{-r (T - t)}, rho <= 1 (Black-Cox section III, gamma = r),
            // the bondholders take the firm when it is worth rho times the
            // riskless value of their claim: the debt V - S lies between
            // Merton's and the riskless bond, rises with rho, and is riskless
            // at rho = 1 (not touched means V_T > P). A flat boundary has no
            // such bound: taken over early, the firm can be worth more than
            // the discounted face.
            const Real V = 100.0, P = 90.0, r = 0.05, sigma = 0.3;
            for (const Time T : {1.0, 5.0})
            {
                const MertonFirm merton{V, sigma, P, r};
                const orc::BlackCoxFirm tiny{V, sigma, r, 0.0, 1e-6, 0.0};
                EXPECT_NEAR(orc::black_cox_stock(tiny, P, T), merton.equity_value(T), 1e-11);
                EXPECT_NEAR(reiner_rubinstein_barrier(
                                down_terms(BarrierType::DownAndOut, true, V, P, 1e-6, 0.0, T, r, 0.0, sigma)),
                            merton.equity_value(T), 1e-11);
                const Real riskless = P * std::exp(-r * T);
                Real previous = merton.debt_value(T);
                for (const Real rho : {0.2, 0.4, 0.6, 0.8, 0.95})
                {
                    const Real debt = V - orc::black_cox_stock({V, sigma, r, 0.0, rho * P, r}, P, T);
                    // Non-decreasing to rounding: at rho = 0.2 and T = 1 the
                    // boundary (about 17 for V = 100) is out of reach and the
                    // debt equals Merton's to 1e-14, either side by platform.
                    EXPECT_GE(debt, previous - 1e-12) << "rho=" << rho << " T=" << T;
                    EXPECT_LT(debt, riskless) << "rho=" << rho << " T=" << T;
                    previous = debt;
                }
                EXPECT_NEAR(V - orc::black_cox_stock({V, sigma, r, 0.0, P, r}, P, T), riskless, 1e-11);
                // Survival to T is below Merton's Q(V_T > C) at the same level.
                const orc::BlackCoxFirm bc{V, sigma, r, 0.0, 60.0, 0.0};
                EXPECT_LT(orc::black_cox_survival(bc, T),
                          1.0 - (MertonFirm{V, sigma, 60.0, r}.default_probability(T)));
            }
        }

    } // namespace
} // namespace quantModeling
