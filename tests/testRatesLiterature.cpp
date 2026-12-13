// WP 34 lot 11: rates and rate hybrids against the literature.
//
// Published values, each recomputed by tests/support/short_rate_oracle.hpp
// and by a 40-digit mpmath script (CIR: the non-central chi-square CDF and,
// apart, the integration of the payoff against the T-forward density of r):
// - Fusai and Roncoroni 2008 (`fusai-roncoroni-2008-implementing-models-
//   quantitative-finance`), Table 6.25: options on a 5 % coupon bond under
//   CIR, adaptive quadrature column, eight digits (checked: both). Table 5.16
//   (options on zero-coupon bonds) holds a PDE, a Monte Carlo and Sankaran's
//   approximation, none exact: their errors are measured below.
// - Hull and White 1990 (`hull-white-1990-pricing-interest-rate-
//   derivative`), Tables 1 and 2, CIR rows: calls on a 5-year 10 % bond and
//   caps, two decimals (checked: both, page images 586-587).
// - Rabinovitch 1989 (`rabinovitch-1989-pricing-stock-bond-options`),
//   Table 1: Black-Scholes and stochastic-rate (Vasicek) calls, two decimals
//   (checked: both, page 454 and its text layer).
// - Hull and White 1996 (`hull-white-1996-using-hull-white-interest`),
//   Exhibit 10: the analytic value of a 3-year put on a 9-year zero-coupon
//   bond on the DM curve of Exhibit 3 (checked: both).
// - von Sydow et al. 2019 (`von-sydow-et-al-2019-benchopslv-article`),
//   Table A7: Heston-Hull-White calls (the caption says Heston; the values
//   are problem 3's), from the article's text layer (checked: both).
//
// Identities: Henrard 2009 Theorem 2 = the library's Hull-White swaption;
// Henrard's corrector approximation within its stated band; a one-period
// swaption = a caplet; cap - floor = the forward swap; Hull-White fitted to a
// Vasicek curve is Vasicek; the Ho-Lee limit a -> 0; sigma -> 0 gives
// intrinsic forward values; Black-Scholes under Hull-White rates = Black on
// the forward (Rabinovitch, Merton).

#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/analytic/short_rate.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/rates/bond_option.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/rates/cir.hpp"
#include "quantModeling/models/rates/hull_white.hpp"
#include "quantModeling/models/rates/hull_white_curve.hpp"
#include "quantModeling/models/rates/vasicek.hpp"
#include "quantModeling/models/rates/vasicek_sim_model.hpp"
#include "quantModeling/pricers/adapters/rates_short_rate.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/inputs.hpp"
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/pricers/script_route.hpp"

#include <cstdio>
#include "quantModeling/scripting/script_model_factory.hpp"
#include "support/short_rate_oracle.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        namespace orc = test_support::rates;

        void record_margin(const std::string &id, double observed, double expected, double tolerance,
                           double std_error = 0.0)
        {
            const double error = std::abs(observed - expected);
            std::cout << "[margin] " << id << std::setprecision(12) << " observed=" << observed
                      << " expected=" << expected << " error=" << error << " tolerance=" << tolerance
                      << " used=" << std::setprecision(3) << error / tolerance;
            if (std_error > 0.0)
                std::cout << " mc_std_error=" << std_error << " z=" << (observed - expected) / std_error;
            std::cout << "\n";
            ::testing::Test::RecordProperty(id + ".error", std::to_string(error));
            ::testing::Test::RecordProperty(id + ".tolerance", std::to_string(tolerance));
        }

        // Fusai-Roncoroni 2008, Tables 5.16, 5.17 and 6.25: alpha = mu = sigma = 0.1;
        // r(0) = 0.05 (the book's call OptionCouponBond_CIR(..., 0.05, 0.1, 0.1, 0.1)).
        const orc::Cir kFR{0.1, 0.1, 0.1, 0.05};
        // Hull-White 1990, section 5: CIR with phi = 0.02, psi = 0.2, sigma = 0.06,
        // r(0) = 10 %, i.e. a = psi, b = phi / psi.
        const orc::Cir kHW90{0.2, 0.1, 0.06, 0.1};

        /// Cap of `life` years on 100, semiannual, cap rate compounded
        /// semiannually; the caplets reset at 0.5, 1, ..., life - 0.5.
        double cir_cap_random_caplets(const orc::Cir &m, int life, double Rx)
        {
            double total = 0.0;
            for (int k = 1; k < 2 * life; ++k)
            {
                const double f = 1.0 + 0.5 * Rx;
                total += 100.0 * f * m.zcb_put(0.5 * k, 0.5 * (k + 1), 1.0 / f);
            }
            return total;
        }

        /// What a double evaluation of the CIR closed form can be trusted to,
        /// on `notional`: 2e-14 of the price, plus the rounding of the two
        /// terms it is the difference of, 20 eps of their size and 4.5 eps
        /// more per unit of their exponent (a CDF tail e^{-E} is known to
        /// eps E), on the side whose terms are the smaller: the library prices
        /// that side directly and the other by parity (#543).
        double cir_option_tolerance(const orc::Cir &m, bool call, double T, double S, double X, double notional)
        {
            const double legs = std::min(m.zcb_option_legs(true, T, S, X), m.zcb_option_legs(false, T, S, X));
            const double price = call ? m.zcb_call(T, S, X) : m.zcb_put(T, S, X);
            const double rounding = legs > 0.0 ? (4.4e-15 + 1e-15 * std::abs(std::log(legs))) * legs : 0.0;
            return notional * (2e-14 * std::abs(price) + rounding);
        }

        /// The same bound summed over the caplets of cir_cap_random_caplets.
        double cir_cap_tolerance(const orc::Cir &m, int life, double Rx)
        {
            double total = 0.0;
            for (int k = 1; k < 2 * life; ++k)
            {
                const double f = 1.0 + 0.5 * Rx;
                total += cir_option_tolerance(m, false, 0.5 * k, 0.5 * (k + 1), 1.0 / f, 100.0 * f);
            }
            return total;
        }

        /// The same with the first period, fixed today, included.
        double cir_cap(const orc::Cir &m, int life, double Rx)
        {
            const double P = m.zcb(0.5), R0 = 2.0 * (1.0 / P - 1.0);
            return cir_cap_random_caplets(m, life, Rx) + 100.0 * std::max(R0 - Rx, 0.0) * 0.5 * P;
        }

        /// An upward-sloping curve (zero rates 3 % to 4.5 %), as testHybrid.
        DiscountCurve upward_curve()
        {
            std::vector<double> t{0.5, 1, 2, 3, 5, 7, 10, 15, 20, 25, 30}, df;
            for (double x : t)
                df.push_back(std::exp(-(0.03 + 0.0015 * std::min(x, 10.0)) * x));
            return DiscountCurve(t, df, CurveExtrapolation::FlatForward);
        }

        double black_receiver(double S, double K, double T, double vol, double annuity)
        {
            const double sd = vol * std::sqrt(T), d1 = (std::log(S / K) + 0.5 * sd * sd) / sd;
            return annuity * (K * orc::norm_cdf(-(d1 - sd)) - S * orc::norm_cdf(-d1));
        }
        double black_payer(double S, double K, double T, double vol, double annuity)
        {
            return black_receiver(S, K, T, vol, annuity) + annuity * (S - K);
        }
        double black_implied(bool payer, double price, double S, double K, double T, double annuity)
        {
            double lo = 1e-6, hi = 3.0;
            for (int i = 0; i < 200; ++i)
            {
                const double mid = 0.5 * (lo + hi);
                const double p = payer ? black_payer(S, K, T, mid, annuity) : black_receiver(S, K, T, mid, annuity);
                (p < price ? lo : hi) = mid;
            }
            return 0.5 * (lo + hi);
        }

        InterestRateSwap one_period_swap(double start, double end, double fixed_rate, bool payer)
        {
            InterestRateSwap s;
            s.fixed_leg = {CouponPeriod{start, end, end, end - start}};
            s.floating_leg = {CouponPeriod{start, end, end, end - start}};
            s.fixed_rate = fixed_rate;
            s.payer = payer;
            return s;
        }
    } // namespace

    // ── Published values ─────────────────────────────────────────────────────

    TEST(RatesLiterature, ReproducesFusaiRoncoroniCirCouponBondOptions)
    {
        // Table 6.25: call at T on a bond paying 5 at T + 1, T + 2, T + 3 and
        // 105 at T + 4, struck at the forward bond price (the printed strikes
        // agree with it to their six decimals). Adaptive quadrature column.
        const double strikes[5] = {95.703393, 94.825867, 94.129268, 93.576725, 93.138299};
        const double published[5] = {2.3386119, 2.9535513, 3.2220002, 3.3093217, 3.2898931};
        for (int T = 1; T <= 5; ++T)
        {
            const std::vector<double> times{T + 1.0, T + 2.0, T + 3.0, T + 4.0}, amounts{5, 5, 5, 105};
            double forward = 0.0;
            for (std::size_t i = 0; i < 4; ++i)
                forward += amounts[i] * kFR.zcb(times[i]) / kFR.zcb(T);
            EXPECT_NEAR(forward, strikes[T - 1], 5e-7) << "T=" << T;
            const double call = kFR.coupon_bond_option(true, T, times, amounts, strikes[T - 1]);
            record_margin("fr625_T" + std::to_string(T), call, published[T - 1], 6e-8);
            EXPECT_NEAR(call, published[T - 1], 6e-8) << "T=" << T;
        }
    }

    TEST(RatesLiterature, MeasuresFusaiRoncoroniZeroCouponTable)
    {
        // Table 5.16: options on zero-coupon bonds (notional 100) struck at the
        // forward to four decimals. None of its three columns is exact: the
        // PDE (500 x 1000) is off by up to 1.1e-3, Sankaran's approximation of
        // the chi-square CDF by up to 3.2e-2 (the book says it falls outside
        // the Monte Carlo interval), the Monte Carlo by up to 9e-3.
        struct Row
        {
            double T, S, K, pde, mc, sankaran;
        };
        const Row rows[] = {{0.25, 0.5, 98.7132, 0.106508, 0.10645, 0.106475}, {0.25, 5, 75.3712, 1.20600, 1.20440, 1.205606}, {1, 2, 94.5136, 0.731992, 0.73481, 0.734048}, {1, 5, 78.4225, 2.046608, 2.04619, 2.051997}, {5, 6, 93.5933, 1.0694595, 1.07078, 1.080315}, {5, 10, 71.027, 3.143115, 3.15348, 3.175804}};
        double pde_max = 0.0, sankaran_max = 0.0, mc_max = 0.0;
        for (const Row &r : rows)
        {
            const double exact = 100.0 * kFR.zcb_call(r.T, r.S, r.K / 100.0);
            // the put at the same rounded strike, by parity: a second check
            const double put = 100.0 * kFR.zcb_put(r.T, r.S, r.K / 100.0);
            EXPECT_NEAR(exact - put, 100.0 * kFR.zcb(r.S) - r.K * kFR.zcb(r.T), 1e-12);
            pde_max = std::max(pde_max, std::abs(r.pde - exact));
            sankaran_max = std::max(sankaran_max, std::abs(r.sankaran - exact));
            mc_max = std::max(mc_max, std::abs(r.mc - exact));
            std::cout << "[fr516] T=" << r.T << " S=" << r.S << std::setprecision(10) << " exact=" << exact
                      << " pde-exact=" << r.pde - exact << " sankaran-exact=" << r.sankaran - exact << "\n";
        }
        EXPECT_LT(pde_max, 1.2e-3);
        EXPECT_GT(sankaran_max, 3.0e-2);
        EXPECT_LT(mc_max, 1.0e-2);
    }

    TEST(RatesLiterature, ReproducesHullWhite1990CirBondOptions)
    {
        // Table 1, CIR rows: calls at T on a 5-year bond (face 100, coupon 10 %
        // a year paid semiannually), the coupons after T. 27 of 30 cells agree
        // to their two decimals; the three others sit 5.2e-3 to 5.7e-3 off,
        // all above the exact value, next to a rounding boundary (1.2348 for
        // 1.24, 2.2043 for 2.21, 0.5944 for 0.60): Hull and White's CIR values
        // run high by a few 1e-4, as their implied volatilities (in
        // parentheses) confirm.
        const double strikes[5] = {95.0, 97.5, 100.0, 102.5, 105.0};
        const double maturities[6] = {0.5, 1.0, 1.5, 2.0, 3.0, 4.0};
        const double published[6][5] = {{4.30, 2.32, 0.94, 0.25, 0.04}, {4.32, 2.54, 1.24, 0.46, 0.13}, {4.25, 2.59, 1.33, 0.55, 0.17}, {4.12, 2.52, 1.31, 0.54, 0.17}, {3.73, 2.21, 1.05, 0.36, 0.08}, {3.32, 1.77, 0.60, 0.08, 0.00}};
        const std::set<std::pair<int, int>> off{{1, 2}, {4, 1}, {5, 2}}; // (row, column)
        for (int i = 0; i < 6; ++i)
        {
            const double T = maturities[i];
            std::vector<double> times, amounts;
            for (int k = 1; k <= 10; ++k)
                if (0.5 * k > T + 1e-12)
                {
                    times.push_back(0.5 * k);
                    amounts.push_back(k == 10 ? 105.0 : 5.0);
                }
            for (int j = 0; j < 5; ++j)
            {
                const double call = kHW90.coupon_bond_option(true, T, times, amounts, strikes[j]);
                const double gap = published[i][j] - call;
                if (off.count({i, j}))
                {
                    EXPECT_GT(gap, 5.0e-3) << "T=" << T << " K=" << strikes[j];
                    EXPECT_LT(gap, 6.0e-3) << "T=" << T << " K=" << strikes[j];
                }
                else
                {
                    EXPECT_LE(std::abs(gap), 5.0e-3 + 1e-9) << "T=" << T << " K=" << strikes[j] << " exact=" << call;
                }
            }
        }
    }

    TEST(RatesLiterature, ReproducesHullWhite1990CirCaps)
    {
        // Table 2, CIR rows: caps on 100, semiannual, the first period fixed
        // today included. 23 of 25 cells agree to two decimals. The two
        // at-the-money cells of 4 and 5 years print 2.63 and 3.32 for 2.6230
        // and 3.3118; their own implied volatilities, 15.28 % and 14.65 %,
        // give 2.6251 and 3.3145 under Black, so the 3.32 contradicts the
        // table's own volatility column (the exact prices imply 15.27 % and
        // 14.64 %).
        const double rates[5] = {0.08, 0.09, 0.10, 0.11, 0.12};
        const double published[5][5] = {{2.09, 1.20, 0.41, 0.10, 0.03}, {4.03, 2.45, 1.13, 0.47, 0.19}, {5.82, 3.66, 1.89, 0.91, 0.43}, {7.44, 4.79, 2.63, 1.36, 0.69}, {8.92, 5.83, 3.32, 1.80, 0.95}};
        for (int L = 1; L <= 5; ++L)
            for (int j = 0; j < 5; ++j)
            {
                const double cap = cir_cap(kHW90, L, rates[j]);
                const double gap = published[L - 1][j] - cap;
                if (j == 2 && L >= 4)
                {
                    EXPECT_GT(gap, 6.5e-3) << "L=" << L;
                    EXPECT_LT(gap, 8.5e-3) << "L=" << L;
                }
                else
                {
                    EXPECT_LE(std::abs(gap), 5.0e-3 + 1e-9) << "L=" << L << " Rx=" << rates[j] << " exact=" << cap;
                }
            }
    }

    TEST(RatesLiterature, ReproducesRabinovitchStochasticRateCalls)
    {
        // Table 1 (tau = 1, E = 50, m = 0.10, lambda = 0.2): G = Black-Scholes
        // at r_F = -ln P / tau, H = eq. (8). P is Vasicek's bond with the
        // market price of risk, i.e. a long-run mean m + nu lambda / q under
        // the pricing measure. Rabinovitch defines rho as the correlation of
        // the stock with the short rate, but eq. (8) subtracts 2 rho sigma
        // delta (delta the bond's volatility): the table's rho is the
        // correlation with the bond, the opposite of the library's hw_rho.
        struct Row
        {
            double S, nu, q, sigma, rho, r, G, H;
        };
        const Row rows[] = {{35, .09, .1, .2, 1.0, .15, .63, .30}, {35, .05, .4, .2, 1.0, .10, .39, .25}, {35, .03, .1, .2, .8, .10, .38, .31}, {35, .03, .1, .2, -1.0, .15, .61, .74}, {35, .05, .4, .2, -1.0, .10, .39, .56}, {35, .07, .1, .2, -.8, .10, .40, .63}, {50, .09, .1, .1, 1.0, .01, 2.56, 1.83}, {50, .05, .1, .1, 1.0, .01, 2.48, 2.03}, {50, .07, .1, .1, -.8, .01, 2.52, 3.10}, {50, .09, .1, .1, -1.0, .01, 2.56, 3.44}, {60, .09, .1, .3, 1.0, .01, 13.46, 12.77}, {60, .01, .1, .1, .2, .01, 10.81, 10.81}, {60, .01, .1, .1, -1.0, .01, 10.81, 10.83}, {60, .09, .1, .2, -1.0, .01, 11.94, 12.57}};
        for (const Row &r : rows)
        {
            const double b = 0.10 + r.nu * 0.2 / r.q; // risk-neutral long-run mean
            const double P = orc::vasicek_zcb(r.q, b, r.nu, r.r, 1.0);
            const double G = orc::black_forward_call(r.S, 50.0, 0.0, P, 1.0, r.sigma * r.sigma);
            const double V = orc::hybrid_forward_variance(r.sigma, r.q, r.nu, -r.rho, 1.0);
            const double H = orc::black_forward_call(r.S, 50.0, 0.0, P, 1.0, V);
            EXPECT_NEAR(G, r.G, 5e-3 + 1e-9) << "S=" << r.S << " nu=" << r.nu << " rho=" << r.rho;
            // 1e-5 above the rounding half-width: the row (60, 0.01, -1.0) gives
            // H = 10.824995, 5e-6 short of the boundary its printed 10.83 needs.
            EXPECT_NEAR(H, r.H, 5e-3 + 1e-5) << "S=" << r.S << " nu=" << r.nu << " rho=" << r.rho;
            // Rabinovitch's A(tau) as printed: exp[k (B - tau) - (nu B / 2)^2 / q].
            const double B = (1.0 - std::exp(-r.q)) / r.q, k = 0.10 + r.nu * 0.2 / r.q - 0.5 * std::pow(r.nu / r.q, 2);
            EXPECT_NEAR(P, std::exp(k * (B - 1.0) - std::pow(r.nu * B / 2.0, 2) / r.q - r.r * B), 1e-15);
        }
    }

    TEST(RatesLiterature, ReproducesHullWhite1996AnalyticZeroCouponPut)
    {
        // Exhibit 10: a = 0.1, sigma = 0.01, a 3-year (3 x 365 days) put on a
        // 9-year (9 x 365 days) zero-coupon bond paying 100, strike 63, on the
        // DM curve of Exhibit 3 (zero rates interpolated linearly in days,
        // continuously compounded, ACT/365). Analytic value 1.8093.
        const double days[] = {3, 31, 62, 94, 185, 367, 731, 1096, 1461, 1826, 2194, 2558, 2922, 3287, 3653};
        const double zeros[] = {5.01772, 4.98284, 4.97234, 4.96157, 4.99058, 5.09389, 5.79733, 6.30595,
                                6.73464, 6.94816, 7.08807, 7.27527, 7.30852, 7.39790, 7.49015};
        const auto df = [&](double d)
        {
            for (int i = 0; i + 1 < 15; ++i)
                if (d <= days[i + 1])
                {
                    const double w = (d - days[i]) / (days[i + 1] - days[i]);
                    return std::exp(-(zeros[i] * (1 - w) + zeros[i + 1] * w) / 100.0 * d / 365.0);
                }
            return 0.0;
        };
        const double P3 = df(1095), P9 = df(3285);
        EXPECT_NEAR(P3, 0.827673, 5e-7); // Exhibit 5
        EXPECT_NEAR(P9, 0.513879, 5e-7);
        const double oracle = 100.0 * orc::gaussian_zcb_option(false, 0.63, P3, P9, orc::gaussian_bond_vol(0.1, 0.01, 3.0, 9.0));
        record_margin("hw96_ex10_oracle", oracle, 1.8093, 5e-5);
        EXPECT_NEAR(oracle, 1.8093, 5e-5);

        // The library: the Gaussian bond option, and a one-period payer
        // swaption (1 + 6c) (0.63 - P(3, 9))^+ on the curve-fitted model,
        // closed form and lattice.
        EXPECT_NEAR(100.0 * gaussian_bond_option_price(false, 0.63, 3.0, 9.0, P3, P9, 0.1, 0.01), oracle, 1e-12);
        const DiscountCurve curve({1.0, 3.0, 9.0, 10.0}, {df(365), P3, P9, df(3650)});
        const HullWhiteCurveModel model(0.1, 0.01, curve);
        const double c = (1.0 / 0.63 - 1.0) / 6.0;
        const Swaption swaption(one_period_swap(3.0, 9.0, c, true), 3.0);
        const double scale = 100.0 / (1.0 + 6.0 * c);
        EXPECT_NEAR(scale * hull_white_european_swaption(swaption, model), oracle, 1e-10);
        const BermudanSwaption bermudan(one_period_swap(3.0, 9.0, c, true), {3.0});
        // The lattice puts a breakpoint on the payoff's kink (#518): at its
        // default grid (401 points) it is 1.9e-5 high, against 1.8090 for Hull
        // and White's own 500-step tree, and converges at second order,
        // monotonically (4.8e-6 at 801 points, 1.2e-6 at 1601). Before #518
        // the kink fell between nodes: 2.9e-4, 2.3e-5, 9.8e-6.
        double previous = 0.0;
        for (int points : {401, 801, 1601})
        {
            HullWhiteLatticeSettings settings;
            settings.grid_points = points;
            const double lattice = scale * hull_white_bermudan_swaption(bermudan, model, settings);
            const double error = lattice - oracle;
            std::cout << "[hw96_lattice] points=" << points << std::setprecision(10) << " value=" << lattice
                      << " error=" << error << "\n";
            if (points == 401)
                EXPECT_LT(std::abs(error), 2.5e-5);
            else
            {
                EXPECT_GT(previous / error, 3.7) << "points=" << points;
                EXPECT_LT(previous / error, 4.3) << "points=" << points;
            }
            previous = error;
        }
    }

    TEST(RatesLiterature, ReproducesBenchopSlvHestonHullWhiteCalls)
    {
        // Problem 3 (T = 10, kappa = 0.5, eta = 0.04, sigma1 = 1, sigma2 =
        // 0.09, rho12 = -0.9, rho13 = rho23 = 0, a = 0.08, b = 0.10, V0 =
        // 0.04, R0 = 0.10), Table A7 (Fourier-Gauss-Laguerre, error ~1e-16).
        // With rho13 = rho23 = 0 the model is affine and its forward is a
        // Heston martingale times an independent log-normal. The library has
        // no Heston-Hull-White model (#519): the values check the oracle only.
        const double P = orc::vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0);
        const double published[3] = {35.437896876285350, 54.728065308229503, 75.397596834993621};
        const double spots[3] = {75, 100, 125};
        for (int i = 0; i < 3; ++i)
        {
            const orc::HestonHullWhiteOracle o{spots[i], 10.0, P, 0.04, 0.5, 0.04, 1.0, -0.9, 0.08, 0.09};
            const double call = o.call(100.0);
            record_margin("benchopslv_a7_S" + std::to_string(int(spots[i])), call, published[i], 1e-11);
            EXPECT_NEAR(call, published[i], 1e-11);
        }
    }

    // ── Engines ──────────────────────────────────────────────────────────────

    TEST(RatesEngines, CirAnalyticBondOptionsCapletsAndCapsMatchTheOracle)
    {
        // The registered (BondOption | Caplet | CapFloor, CIR, Analytic) price
        // the CIR 1985 closed form (#515; they threw before). Against the
        // oracle, which reproduces Fusai-Roncoroni and Hull-White 1990, on
        // Fusai-Roncoroni Table 5.16's six zero-coupon options (T = 0.25 is the
        // large non-centrality case), calls and puts, at the forward and 20 %
        // either side, and on Hull-White 1990 Table 2's caps. The oracle
        // evaluates the closed form in long double, puts from the
        // complementary CDFs, and is within 2.2e-15 of a 50-digit mpmath
        // evaluation on every price here (caplets included) but the put worth
        // 2e-206 (7e-14: its two terms cancel 5e3-fold) (#543). The bound is
        // therefore the library's own: 2e-14 of the price plus the double
        // rounding of the two terms the price is the difference of
        // (cir_option_tolerance), which is the formula's conditioning: an ATM
        // price of 1e-3 is the difference of two terms near 0.5, so 6e-13
        // relative is measured on the ATM call at T = 0.25. mpmath pins the
        // delicate cases below, the library's and the oracle's.
        const CIRModel m(kFR.a, kFR.b, kFR.sigma, kFR.r0);
        for (double T : {0.25, 1.0, 5.0, 30.0})
            EXPECT_NEAR(m.zcb_price(T), kFR.zcb(T), 2e-15 * kFR.zcb(T)) << "T=" << T;
        const double TS[6][2] = {{0.25, 0.5}, {0.25, 5.0}, {1.0, 2.0}, {1.0, 5.0}, {5.0, 6.0}, {5.0, 10.0}};
        for (const auto &ts : TS)
            for (const double moneyness : {0.8, 1.0, 1.2})
                for (const bool call : {true, false})
                {
                    const double T = ts[0], S = ts[1];
                    const double K = moneyness * kFR.zcb(S) / kFR.zcb(T);
                    ShortRateBondOptionInput in{};
                    in.model_type = "cir";
                    in.a = kFR.a;
                    in.b = kFR.b;
                    in.sigma = kFR.sigma;
                    in.r0 = kFR.r0;
                    in.option_maturity = T;
                    in.bond_maturity = S;
                    in.strike = K;
                    in.is_call = call;
                    in.notional = 100.0;
                    const double oracle = 100.0 * (call ? kFR.zcb_call(T, S, K) : kFR.zcb_put(T, S, K));
                    const double lib = price_bond_option_short_rate_analytic(in).npv;
                    // under 1e-30 (one put, 2e-204) absolutely
                    EXPECT_NEAR(lib, oracle, std::max(cir_option_tolerance(kFR, call, T, S, K, 100.0), 1e-30))
                        << "T=" << T << " S=" << S << " m=" << moneyness << (call ? " call" : " put");
                }
        // A strike above A(S - T): the bond can never be worth it.
        EXPECT_EQ(m.bond_option_price(true, 1.0, 1.0, 2.0), 0.0);
        // mpmath, 50 digits (2026-12-10), at the same double strikes.
        struct Pinned
        {
            double T, S, moneyness;
            bool call;
            double value; // on 100
        };
        const Pinned pinned[] = {
            {0.25, 0.5, 1.0, true, 0.10645228646363863559},
            {0.25, 0.5, 0.8, false, 0.0}, // 1.6983030198210745e-204, below
            {0.25, 5.0, 0.8, false, 3.4984247740862578655e-6},
            {1.0, 2.0, 0.8, false, 2.5701824716703533947e-11}, // at the strike from #543's zcb (2026-12-12)
            {1.0, 5.0, 0.8, false, 0.010302407828948455059},
            {5.0, 6.0, 0.8, false, 0.00039105595642654673449},
        };
        for (const Pinned &p : pinned)
        {
            const double K = p.moneyness * kFR.zcb(p.S) / kFR.zcb(p.T);
            const double lib = 100.0 * m.bond_option_price(p.call, K, p.T, p.S);
            EXPECT_NEAR(lib, p.value, std::max(1e-12 * p.value, 1e-200)) << "T=" << p.T << " S=" << p.S;
            const double oracle = 100.0 * (p.call ? kFR.zcb_call(p.T, p.S, K) : kFR.zcb_put(p.T, p.S, K));
            if (p.value > 0.0)
            {
                EXPECT_NEAR(oracle, p.value, 2e-15 * p.value) << "oracle T=" << p.T << " S=" << p.S;
            }
        }
        // The oracle's deepest tail, two terms of 4e-203 that cancel 5e3-fold
        // (mpmath 1.698303019821074518570e-204; the oracle is 7e-14 off).
        const double K_tail = 0.8 * kFR.zcb(0.5) / kFR.zcb(0.25);
        EXPECT_NEAR(100.0 * kFR.zcb_put(0.25, 0.5, K_tail), 1.6983030198210745e-204, 2e-13 * 1.6983030198210745e-204);

        const double rates[5] = {0.08, 0.09, 0.10, 0.11, 0.12};
        for (int L = 1; L <= 5; ++L)
            for (const double Rx : rates)
            {
                ShortRateCapFloorInput in{};
                in.model_type = "cir";
                in.a = kHW90.a;
                in.b = kHW90.b;
                in.sigma = kHW90.sigma;
                in.r0 = kHW90.r0;
                for (int k = 0; k <= 2 * L; ++k)
                    in.schedule.push_back(0.5 * k); // the first period, fixed today, is skipped
                in.strike = Rx;
                in.notional = 100.0;
                const double oracle = cir_cap_random_caplets(kHW90, L, Rx);
                // The one-caplet caps at 8 % and 9 % were 2.5e-13 off while A(tau)
                // went through pow (#594); in the log domain they meet the bound.
                EXPECT_NEAR(price_capfloor_short_rate_analytic(in).npv, oracle, cir_cap_tolerance(kHW90, L, Rx))
                    << "L=" << L << " Rx=" << Rx;
            }
        const double caps_mp[3][3] = {{1, 0.11, 0.1027569907145588882}, {1, 0.12, 0.026797493673507584438}, {2, 0.11, 0.46568767834635640744}};
        for (const auto &c : caps_mp)
        {
            ShortRateCapFloorInput in{};
            in.model_type = "cir";
            in.a = kHW90.a;
            in.b = kHW90.b;
            in.sigma = kHW90.sigma;
            in.r0 = kHW90.r0;
            for (int k = 0; k <= 2 * static_cast<int>(c[0]); ++k)
                in.schedule.push_back(0.5 * k);
            in.strike = c[1];
            in.notional = 100.0;
            EXPECT_NEAR(price_capfloor_short_rate_analytic(in).npv, c[2], 2e-12 * c[2]) << "L=" << c[0];
        }
    }

    TEST(RatesEngines, GaussianBondOptionsMatchJamshidian)
    {
        // Vasicek and constant-theta Hull-White: the analytic engine against
        // the oracle's Jamshidian formula, calls and puts, at the forward.
        const double a = 0.15, b = 0.045, sigma = 0.012, r0 = 0.03;
        const VasicekModel vas(a, b, sigma, r0);
        const HullWhiteModel hw(a, sigma, r0, a * b);
        for (double T : {0.5, 2.0, 5.0})
            for (double S : {T + 0.5, T + 5.0})
                for (bool call : {true, false})
                {
                    const double P0T = orc::vasicek_zcb(a, b, sigma, r0, T), P0S = orc::vasicek_zcb(a, b, sigma, r0, S);
                    const double K = P0S / P0T;
                    const double exact = orc::gaussian_zcb_option(call, K, P0T, P0S, orc::gaussian_bond_vol(a, sigma, T, S));
                    EXPECT_NEAR(vas.bond_option_price(call, K, T, S), exact, 1e-13) << T << " " << S;
                    EXPECT_NEAR(hw.bond_option_price(call, K, T, S), exact, 1e-13) << T << " " << S;
                }
    }

    TEST(RatesEngines, ShortRateMonteCarloCarriesAFirstOrderEulerBias)
    {
        // The short-rate Monte Carlo steps CIR by Euler with reflection at 0
        // and discounts by trapezes, at most 1/252 a year. Against the exact
        // price of Fusai-Roncoroni's T = 1, S = 2 call it is biased high at
        // first order in the step. Pinned: #605 (the Gaussian models step
        // exactly since #517, below).
        struct Case
        {
            std::string type;
            double a, b, sigma, r0, T, S, K, exact;
        };
        const Case cases[] = {
            {"cir", kFR.a, kFR.b, kFR.sigma, kFR.r0, 1.0, 2.0, 0.945136, 100.0 * kFR.zcb_call(1.0, 2.0, 0.945136)}};
        for (const Case &c : cases)
        {
            double gaps[3], ses[3];
            const int steps[3] = {63, 126, 252};
            for (int i = 0; i < 3; ++i)
            {
                ScriptRoute route;
                route.valuation = Date::from_iso("2026-01-01");
                route.maturity = c.T;
                route.model.model = "short_rate";
                route.model.short_rate_type = c.type;
                route.model.sr_a = c.a;
                route.model.sr_b = c.b;
                route.model.sr_sigma = c.sigma;
                route.model.sr_r0 = c.r0;
                route.model.max_dt = 1.0 / steps[i];
                route.name = "bond call";
                const int expiry = ticks_for(c.T), bond = ticks_for(c.S);
                // The model's test, not a product's: the call on the bond
                // written here (the library has no bond option, WP 36 lot 6).
                char k[32];
                std::snprintf(k, sizeof k, "%.17g", c.K);
                const std::string strike = k;
                const Date valuation = route.valuation;
                route.script = [strike, expiry, bond, valuation](const scripting::ScriptModelSpec &, int shift)
                {
                    return (valuation + expiry + shift).to_iso() + "\n    pays 100 * max(df(" +
                           (valuation + bond).to_iso() + ") - " + strike + ", 0)\n";
                };
                PricingSettings settings;
                settings.mc_paths = 1000000;
                settings.mc_seed = 7;
                settings.mc_device = ComputeDevice::Auto;
                const auto mc = price_by_script(route, settings, false);
                gaps[i] = mc.npv - c.exact;
                ses[i] = mc.mc_std_error;
                record_margin("euler_" + c.type + "_dt1/" + std::to_string(steps[i]), mc.npv, c.exact,
                              3.0 * mc.mc_std_error, mc.mc_std_error);
            }
            EXPECT_GT(gaps[2], 4.0 * ses[2]) << c.type;         // the default step: biased
            EXPECT_NEAR(gaps[0] / gaps[2], 4.0, 1.0) << c.type; // first order
            EXPECT_NEAR(gaps[0] / gaps[1], 2.0, 0.5) << c.type;
        }
    }

    TEST(RatesEngines, GaussianShortRateMonteCarloIsExact)
    {
        // Vasicek and Hull-White draw (r, its integral) exactly (#517), on the
        // event dates only: an at-the-money 2y-into-7y call within 3 standard
        // errors of the closed form at 1M paths, whatever max_dt. Euler was
        // 3.06e-4 high (z = 10.5) at 1/252.
        const double va = 0.15, vb = 0.045, vs = 0.012, vr = 0.03;
        const double vP2 = orc::vasicek_zcb(va, vb, vs, vr, 2.0), vP7 = orc::vasicek_zcb(va, vb, vs, vr, 7.0);
        const double K = vP7 / vP2;
        const double exact = 100.0 * orc::gaussian_zcb_option(true, K, vP2, vP7, orc::gaussian_bond_vol(va, vs, 2.0, 7.0));
        for (const std::string type : {"vasicek", "hull_white"})
            for (const double max_dt : {1.0 / 252.0, 1.0})
            {
                ScriptRoute route;
                route.valuation = Date::from_iso("2026-01-01");
                route.maturity = 2.0;
                route.model.model = "short_rate";
                route.model.short_rate_type = type;
                route.model.sr_a = va;
                route.model.sr_b = vb; // Hull-White: theta = a b
                route.model.sr_sigma = vs;
                route.model.sr_r0 = vr;
                route.model.max_dt = max_dt;
                route.name = "bond call";
                char k[32];
                std::snprintf(k, sizeof k, "%.17g", K);
                const std::string strike = k;
                const Date valuation = route.valuation;
                const int expiry = ticks_for(2.0), bond = ticks_for(7.0);
                route.script = [strike, expiry, bond, valuation](const scripting::ScriptModelSpec &, int shift)
                {
                    return (valuation + expiry + shift).to_iso() + "\n    pays 100 * max(df(" +
                           (valuation + bond).to_iso() + ") - " + strike + ", 0)\n";
                };
                PricingSettings settings;
                settings.mc_paths = 1000000;
                settings.mc_seed = 7;
                settings.mc_device = ComputeDevice::Auto;
                const auto mc = price_by_script(route, settings, false);
                const std::string id = type + (max_dt < 0.5 ? "_dt1/252" : "_dt1");
                record_margin("exact_" + id, mc.npv, exact, 3.0 * mc.mc_std_error, mc.mc_std_error);
                EXPECT_NEAR(mc.npv, exact, 3.0 * mc.mc_std_error) << id;
            }
    }

    TEST(RatesEngines, HullWhiteSwaptionMatchesHenrardTheorem2)
    {
        // Henrard 2009 Theorem 2 (one root kappa, exact under Hull-White)
        // against the library's region integration, payer and receiver, the
        // four swaption shapes of his section 4 and strikes 300 bp either side.
        const DiscountCurve curve = upward_curve();
        const auto P = [&](double t)
        { return curve.discount(t); };
        const double a = 0.02, eta = 0.01;
        const HullWhiteCurveModel model(a, eta, curve);
        const double shapes[4][2] = {{1, 10}, {5, 5}, {8, 2}, {2, 20}};
        double worst = 0.0;
        for (const auto &sh : shapes)
        {
            const double start = sh[0], tenor = sh[1];
            double annuity = 0.0;
            for (int i = 1; i <= int(tenor); ++i)
                annuity += P(start + i);
            const double fwd = (P(start) - P(start + tenor)) / annuity;
            for (double shift : {-0.03, -0.01, 0.0, 0.01, 0.03})
                for (bool payer : {true, false})
                {
                    const double K = fwd + shift;
                    if (K <= 0.0)
                        continue;
                    const auto cf = orc::receiver_cash_flows(start, tenor, K, 1);
                    const double henrard = orc::henrard_swaption(payer, cf, start, a, eta, P);
                    const Swaption sw(make_swap(start, tenor, K, 1, 4, 1.0, payer), start);
                    const double lib = hull_white_european_swaption(sw, model);
                    worst = std::max(worst, std::abs(lib - henrard));
                    EXPECT_NEAR(lib, henrard, 1e-12) << start << "x" << tenor << " K=" << K << " payer=" << payer;
                }
        }
        std::cout << "[henrard] worst |library - Theorem 2| = " << worst << "\n";
    }

    TEST(RatesIdentities, HenrardCorrectorStaysWithinItsStatedBand)
    {
        // Henrard 2009 section 4: the corrector approximation misses the exact
        // price by less than 0.025 % of Black volatility up to 300 bp from the
        // money, "except for the longest maturity and the most extreme
        // strikes" (2Y x 20Y at +-300 bp, left out here), and by far less than
        // the initial freeze. Mean reversion 0.02 as in his first example.
        const DiscountCurve curve = upward_curve();
        const auto P = [&](double t)
        { return curve.discount(t); };
        const double a = 0.02, eta = 0.01;
        const double shapes[4][2] = {{1, 10}, {5, 5}, {8, 2}, {2, 20}};
        double worst = 0.0;
        for (const auto &sh : shapes)
        {
            const double start = sh[0], tenor = sh[1];
            double annuity = 0.0;
            for (int i = 1; i <= int(tenor); ++i)
                annuity += P(start + i);
            const double fwd = (P(start) - P(start + tenor)) / annuity;
            for (double shift : {-0.03, -0.02, -0.01, 0.0, 0.01, 0.02, 0.03})
            {
                if (tenor == 20 && std::abs(shift) > 0.025)
                    continue;
                const double K = fwd + shift;
                const bool payer = shift >= 0.0; // the out-of-the-money side
                const auto cf = orc::receiver_cash_flows(start, tenor, K, 1);
                const double exact = orc::henrard_swaption(payer, cf, start, a, eta, P);
                const double approx = orc::henrard_corrector_swaption(payer, cf, start, a, eta, P);
                const double gap = std::abs(black_implied(payer, approx, fwd, K, start, annuity) -
                                            black_implied(payer, exact, fwd, K, start, annuity));
                worst = std::max(worst, gap);
                EXPECT_LT(gap, 2.5e-4) << start << "x" << tenor << " shift=" << shift;
            }
        }
        std::cout << "[henrard] worst corrector vol error = " << worst << "\n";
    }

    // ── Identities ───────────────────────────────────────────────────────────

    TEST(RatesIdentities, OnePeriodSwaptionIsACapletAndHullWhiteOnAVasicekCurveIsVasicek)
    {
        // A caplet on [T, T + d] at K is (1 + K d) puts on P(T, T + d) at
        // 1 / (1 + K d) (Hull-White 1990 section 5.2), and so is a payer
        // swaption on the one-period swap (Henrard Theorem 2 at n = 1). Hull-
        // White fitted to Vasicek's curve has Vasicek's bond volatilities, so
        // the curve-fitted swaption engine prices Vasicek's caplets.
        const double a = 0.1, b = 0.05, sigma = 0.015, r0 = 0.02;
        const VasicekModel vas(a, b, sigma, r0);
        std::vector<double> t, df;
        for (int k = 1; k <= 40; ++k)
        {
            t.push_back(0.25 * k);
            df.push_back(vas.zcb_price(0.25 * k));
        }
        const HullWhiteCurveModel hw(a, sigma, DiscountCurve(t, df));
        for (double T : {0.5, 2.0, 5.0})
            for (double d : {0.25, 0.5, 1.0})
                for (double K : {0.02, 0.04, 0.06})
                {
                    ShortRateCapletInput in{};
                    in.model_type = "vasicek";
                    in.a = a;
                    in.b = b;
                    in.sigma = sigma;
                    in.r0 = r0;
                    in.start = T;
                    in.end = T + d;
                    in.strike = K;
                    const double caplet = price_caplet_short_rate_analytic(in).npv;
                    const double puts = (1.0 + K * d) * orc::gaussian_zcb_option(false, 1.0 / (1.0 + K * d),
                                                                                 vas.zcb_price(T), vas.zcb_price(T + d),
                                                                                 orc::gaussian_bond_vol(a, sigma, T, T + d));
                    EXPECT_NEAR(caplet, puts, 1e-14);
                    const Swaption sw(one_period_swap(T, T + d, K, true), T);
                    EXPECT_NEAR(hull_white_european_swaption(sw, hw), caplet, 1e-12) << T << " " << d << " " << K;
                }
    }

    TEST(RatesIdentities, CapMinusFloorIsTheForwardSwap)
    {
        // Cap - floor = sum_i [P(T_i) - (1 + K d_i) P(T_{i+1})], the payer
        // swap on the same periods, for every model with bond options.
        const std::vector<double> schedule{0.5, 1.0, 1.5, 2.0, 3.0, 4.0, 5.0};
        for (const std::string type : {"vasicek", "hull_white"})
            for (double K : {0.02, 0.05})
            {
                ShortRateCapFloorInput in{};
                in.model_type = type;
                in.a = 0.12;
                in.b = 0.04;
                in.sigma = 0.01;
                in.r0 = 0.025;
                in.schedule = schedule;
                in.strike = K;
                in.is_cap = true;
                const double cap = price_capfloor_short_rate_analytic(in).npv;
                in.is_cap = false;
                const double floor = price_capfloor_short_rate_analytic(in).npv;
                const VasicekModel m(0.12, 0.04, 0.01, 0.025);
                double swap = 0.0;
                for (std::size_t i = 0; i + 1 < schedule.size(); ++i)
                    swap += m.zcb_price(schedule[i]) - (1.0 + K * (schedule[i + 1] - schedule[i])) * m.zcb_price(schedule[i + 1]);
                EXPECT_NEAR(cap - floor, swap, 1e-14) << type << " K=" << K;
            }
    }

    TEST(RatesIdentities, VasicekTendsToHoLeeAsTheMeanReversionVanishes)
    {
        // a -> 0 with the drift a (b - r) -> 0: P(0, T) -> exp(-r0 T + sigma^2
        // T^3 / 6) (Ho-Lee 1986; Brigo-Mercurio 2006 ch. 3), at order a. The
        // stable oracle shows the order; the library's ln A cancels two terms
        // of size sigma^2 T^2 / (4a), and loses digits as 1 / a.
        const double b = 0.05, sigma = 0.01, r0 = 0.03, T = 10.0;
        const double holee = orc::ho_lee_zcb(sigma, r0, T);
        double prev = 0.0;
        for (double a : {1e-3, 1e-4, 1e-5})
        {
            const double gap = std::abs(orc::vasicek_zcb(a, b, sigma, r0, T) - holee);
            if (prev > 0.0)
            {
                EXPECT_NEAR(prev / gap, 10.0, 0.1) << "a=" << a; // order one in a
            }
            prev = gap;
        }
        EXPECT_NEAR(orc::vasicek_zcb(0.0, b, sigma, r0, T), holee, 1e-16);
        // The library: every digit from a = 1e-2 down to 1e-12, where the
        // direct formula lost 1.5e-9 at 1e-4, 2.9e-4 at 1e-6 and was not finite
        // at 1e-8 (QuantLib's own test sits at a = 1.5e-8); #516. The
        // constant-theta HullWhiteModel (theta = a b) and VasicekSimModel
        // share the series.
        for (const double a : {1e-2, 1e-4, 1e-6, 1e-8, 1e-12})
        {
            const double exact = orc::vasicek_zcb(a, b, sigma, r0, T);
            EXPECT_NEAR(VasicekModel(a, b, sigma, r0).zcb_price(T), exact, 1e-15 * exact) << "a=" << a;
            EXPECT_NEAR(HullWhiteModel(a, sigma, r0, a * b).zcb_price(T), exact, 1e-15 * exact) << "a=" << a;
            EXPECT_NEAR(VasicekSimModel<double>(r0, a, b, sigma).zcb_price(T), exact, 1e-15 * exact) << "a=" << a;
        }
        // At a = 1e-12 the gap to Ho-Lee is the model's own, of order a b T^2.
        EXPECT_NEAR(VasicekModel(1e-12, b, sigma, r0).zcb_price(T), holee, 1e-11 * holee);
        // The bond option's sigma_p in expm1 form: exact against the oracle at
        // a = 1e-9, where 1 - exp(.) lost digits as 1 / (a T).
        {
            const double Topt = 3.0, S = 7.0, K = 0.8, a = 1e-9;
            const VasicekModel m(a, b, sigma, r0);
            const double sp = orc::gaussian_bond_vol(a, sigma, Topt, S);
            EXPECT_NEAR(sp, sigma * (S - Topt) * std::sqrt(Topt), 10.0 * a * S * sp); // Ho-Lee's, to order a
            const double ref = orc::gaussian_zcb_option(false, K, m.zcb_price(Topt), m.zcb_price(S), sp);
            EXPECT_NEAR(m.bond_option_price(false, K, Topt, S), ref, 1e-15);
        }
        // The curve-fitted model's bond option at its smallest a against Ho-Lee's
        // variance sigma^2 (S - T)^2 T.
        const DiscountCurve curve = upward_curve();
        const HullWhiteCurveModel hw(1e-6, sigma, curve);
        const double c = (1.0 / 0.8 - 1.0) / 4.0; // a put on P(3, 7) at 0.8
        const double put = hull_white_european_swaption(Swaption(one_period_swap(3.0, 7.0, c, true), 3.0), hw) / (1.0 + 4.0 * c);
        const double holee_put = orc::gaussian_zcb_option(false, 0.8, curve.discount(3.0), curve.discount(7.0), sigma * 4.0 * std::sqrt(3.0));
        EXPECT_NEAR(put, holee_put, 1e-7);
    }

    TEST(RatesIdentities, DeterministicRatesGiveIntrinsicForwardValues)
    {
        // sigma -> 0: a bond option is worth its intrinsic forward value
        // P(0, T) (P(0, S) / P(0, T) - K)^+ and a caplet max(F - K, 0) d P(0, T + d).
        const double a = 0.1, b = 0.05, r0 = 0.03, sigma = 1e-9;
        const VasicekModel m(a, b, sigma, r0);
        const double T = 2.0, S = 5.0;
        const double fwd = m.zcb_price(S) / m.zcb_price(T);
        for (double K : {fwd - 0.01, fwd + 0.01})
        {
            EXPECT_NEAR(m.bond_option_price(true, K, T, S), m.zcb_price(T) * std::max(fwd - K, 0.0), 1e-12);
            EXPECT_NEAR(m.bond_option_price(false, K, T, S), m.zcb_price(T) * std::max(K - fwd, 0.0), 1e-12);
        }
        const double d = 0.5, F = (m.zcb_price(T) / m.zcb_price(T + d) - 1.0) / d;
        for (double K : {F - 0.005, F + 0.005})
        {
            ShortRateCapletInput in{};
            in.model_type = "vasicek";
            in.a = a;
            in.b = b;
            in.sigma = sigma;
            in.r0 = r0;
            in.start = T;
            in.end = T + d;
            in.strike = K;
            EXPECT_NEAR(price_caplet_short_rate_analytic(in).npv, std::max(F - K, 0.0) * d * m.zcb_price(T + d), 1e-12);
        }
        // The CIR oracle too: sigma -> 0 makes r deterministic.
        const orc::Cir cir{0.3, 0.05, 1e-5, 0.03};
        const double cf = cir.zcb(S) / cir.zcb(T);
        EXPECT_NEAR(cir.zcb_call(T, S, cf - 0.01), cir.zcb(T) * 0.01, 1e-8); // O(sigma^2) convexity
        EXPECT_NEAR(cir.zcb_call(T, S, cf + 0.01), 0.0, 1e-12);
    }

    TEST(RatesIdentities, BlackScholesUnderHullWhiteRatesIsBlackOnTheForward)
    {
        // Merton 1973 / Rabinovitch 1989: the call is Black on S e^{-qT} / P(0,
        // T) with the variance of ln(S / P). The library's hybrid (exact
        // Gaussian steps) on all fourteen of Rabinovitch's rows, rho = +-1
        // included, on the Vasicek curve, with the library's rho = -his.
        struct Row
        {
            double S, nu, q, sigma, rho, r;
        };
        const Row rows[] = {{35, .09, .1, .2, 1.0, .15}, {35, .05, .4, .2, 1.0, .10}, {35, .03, .1, .2, .8, .10}, {35, .03, .1, .2, -1.0, .15}, {35, .05, .4, .2, -1.0, .10}, {35, .07, .1, .2, -.8, .10}, {50, .09, .1, .1, 1.0, .01}, {50, .05, .1, .1, 1.0, .01}, {50, .07, .1, .1, -.8, .01}, {50, .09, .1, .1, -1.0, .01}, {60, .09, .1, .3, 1.0, .01}, {60, .01, .1, .1, .2, .01}, {60, .01, .1, .1, -1.0, .01}, {60, .09, .1, .2, -1.0, .01}};
        const Date today = Date::from_iso("2024-06-03");
        const std::string call = (today + 365).to_iso() + "\n    pays max(spot() - 50, 0)\n";
        int seed = 31;
        for (const Row &r : rows)
        {
            const double b = 0.10 + r.nu * 0.2 / r.q;
            scripting::ScriptModelSpec s;
            s.model = "hull_white";
            s.spot = r.S;
            s.vol = r.sigma;
            s.hw_mean_reversion = r.q;
            s.hw_sigma = r.nu;
            s.hw_rho = -r.rho;
            s.curve_times = {0.5, 1.0, 2.0};
            s.curve_dfs = {orc::vasicek_zcb(r.q, b, r.nu, r.r, 0.5), orc::vasicek_zcb(r.q, b, r.nu, r.r, 1.0),
                           orc::vasicek_zcb(r.q, b, r.nu, r.r, 2.0)};
            ScriptedProduct<Real> product(call, ValuationContext{today});
            auto model = scripting::make_script_model<Real>(s);
            PricingSettings settings;
            settings.mc_paths = 400000;
            settings.mc_seed = seed++;
            const auto mc = simulate<Real>(product, *model, settings);
            const double exact = orc::black_forward_call(r.S, 50.0, 0.0, s.curve_dfs[1], 1.0,
                                                         orc::hybrid_forward_variance(r.sigma, r.q, r.nu, -r.rho, 1.0));
            const std::string id = "hybrid_rabinovitch_S" + std::to_string(int(r.S)) + "_rho" + std::to_string(r.rho);
            record_margin(id, mc.npv(), exact, 3.0 * mc.std_error(), mc.std_error());
            EXPECT_NEAR(mc.npv(), exact, 3.0 * mc.std_error()) << id;
        }
        // sigma_r -> 0: Black-Scholes at r = -ln P(0, T) / T.
        const double V0 = orc::hybrid_forward_variance(0.2, 0.1, 1e-9, 0.5, 2.0);
        EXPECT_NEAR(V0, 0.08, 1e-9); // the cross term is O(sigma_r)
    }

    TEST(RatesIdentities, HestonHullWhiteLimits)
    {
        // Grzelak-Oosterlee 2011: xi -> 0 with v0 = theta gives Black-Scholes
        // under Hull-White rates (here at rho_{S,r} = 0), sigma_r -> 0 gives
        // Heston on the forward.
        const double T = 3.0, P = std::exp(-0.03 * T);
        // The gap closes at order xi (rho != 0); xi below 1e-3 would make the
        // Lewis quadrature crawl.
        const double V = orc::hybrid_forward_variance(0.2, 0.1, 0.01, 0.0, T);
        const double bs = orc::black_forward_call(100.0, 110.0, 0.0, P, T, V);
        double gaps[2];
        const double xis[2] = {8e-3, 4e-3};
        for (int i = 0; i < 2; ++i)
            gaps[i] = orc::HestonHullWhiteOracle{100.0, T, P, 0.04, 1.5, 0.04, xis[i], -0.5, 0.1, 0.01}.call(110.0) - bs;
        std::cout << "[hhw] xi -> 0 gaps " << gaps[0] << " " << gaps[1] << "\n";
        EXPECT_LT(std::abs(gaps[1]), 5e-3);
        EXPECT_NEAR(gaps[0] / gaps[1], 2.0, 0.1);
        const orc::HestonHullWhiteOracle norates{100.0, T, P, 0.04, 1.5, 0.05, 0.6, -0.5, 0.1, 1e-9};
        const test_support::HestonLewisOracle heston{100.0, 0.03, 0.0, T, 0.04, 1.5, 0.05, 0.6, -0.5};
        EXPECT_NEAR(norates.call(110.0), heston.call(110.0), 1e-11);
    }
} // namespace quantModeling
