// WP 34 lot 10: variance and volatility swaps against the literature.
//
// Published values:
// - Broadie and Jain 2008 ("The effect of jumps and discrete sampling on
//   volatility and variance swaps", IJTAF 11(8),
//   `broadie-jain-2008-effect-jumps-discrete-sampling`), Tables 2, 3, 5 and
//   6: fair variance and volatility strikes, monthly, weekly, daily and
//   continuous sampling, under Black-Scholes, Heston (SV), Merton (J) and
//   Bates (SVJ), with m = n - 1 in their eq. (1.1). Two decimals of a
//   percentage, text layer.
// - Demeterfi, Derman, Kamal and Zou 1999 ("More than you ever wanted to
//   know about volatility swaps", Goldman Sachs,
//   `demeterfi-derman-kamal-zou-1999-volatility-swaps`), Table 1 (the
//   replicating portfolio of a three-month variance swap under a skew) and
//   Table 2 (replicated fair variance under a skew linear in strike),
//   checked against the PDF's text layer.
// Every value is recomputed by tests/support/variance_swap_oracle.hpp, whose
// Heston strike is checked against Choi-Kwok 2023's closed form (`arxiv-
// 2301.02800`, eq. 49) (checked: both).
//
// Identities: Heston's discrete strike tends to the continuous one at order
// 1 / n; the log contract replicated by the library's Heston prices is
// Heston's expected integrated variance (DDKZ eq. 26); at rho = 0, ATM-forward
// implied vol <= fair volatility strike <= sqrt(fair variance strike).

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/pricers/adapters/equity_vanilla.hpp"
#include "quantModeling/pricers/adapters/equity_vol_swap.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/pricers/script_builders.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "support/lewis_fourier.hpp"
#include "support/variance_swap_oracle.hpp"

#include <cmath>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using test_support::HestonSV;
        using test_support::LogJumps;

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

        // Broadie-Jain 2008, Table 2 (r = 3.19 %, T = 1, no dividends).
        constexpr double kR = 0.0319;
        constexpr double kSigmaBS = 0.1326;
        const HestonSV kSV{0.1011 * 0.1011, 6.21, 0.019, 0.31, -0.70};
        constexpr double kSigmaJ = 0.1139;
        const LogJumps kJumpsJ{0.11, -0.14, 0.15};
        const HestonSV kSVJ{0.0994 * 0.0994, 3.99, 0.014, 0.27, -0.79};
        const LogJumps kJumpsSVJPrinted{0.11, -0.12, 0.15};
        /// The SVJ jump mean that reproduces the paper's SVJ values (see
        /// ReproducesBroadieJainSvj): fitted to its continuous strike 13.261 %.
        const LogJumps kJumpsSVJ{0.11, -0.1389, 0.15};
        const int kSampling[3] = {12, 52, 252};

        std::vector<double> equal_times(int n, double T)
        {
            std::vector<double> t;
            for (int i = 1; i <= n; ++i)
                t.push_back(T * i / n);
            return t;
        }
        /// Broadie-Jain's AF / m with AF = n / T and m = n - 1.
        double bj_scale(int n, double T)
        {
            return n / (T * (n - 1));
        }
        double pct(double variance)
        {
            return 100.0 * std::sqrt(variance);
        }

        /// One unit in the last of Broadie-Jain's two decimals: the paper
        /// rounds some values and truncates others (13.4093 prints 13.41,
        /// 13.2953 prints 13.29).
        constexpr double kTwoDecimals = 0.01;

        double bs_price(double S, double K, double T, double r, double vol, bool call)
        {
            VanillaBSInput in{};
            in.spot = S;
            in.strike = K;
            in.maturity = T;
            in.rate = r;
            in.dividend = 0.0;
            in.vol = vol;
            in.is_call = call;
            return price_equity_vanilla_bs(in, EngineKind::Analytic).npv;
        }

        /// DDKZ Appendix A: piecewise-linear weights matching
        /// f(S) = (2 / T) ((S - S*) / S* - ln(S / S*)), in variance points
        /// (x 1e4), on calls from S* up and puts from S* down; the last strike
        /// of each side takes its weight from the next grid point.
        struct Replication
        {
            std::vector<double> strikes, weights;
            std::vector<bool> calls;
        };
        Replication ddkz_weights(double T, double s_star, double lo, double hi, double step)
        {
            const auto f = [&](double S)
            { return 2.0 / T * ((S - s_star) / s_star - std::log(S / s_star)) * 1e4; };
            Replication out;
            for (const int side : {+1, -1})
            {
                const double end = side > 0 ? hi : lo;
                double sum = 0.0;
                for (double K = s_star; side * (K - end) <= 1e-9; K += side * step)
                {
                    const double next = K + side * step;
                    const double w = side * (f(next) - f(K)) / (next - K) - sum;
                    sum += w;
                    out.strikes.push_back(K);
                    out.weights.push_back(w);
                    out.calls.push_back(side > 0);
                }
            }
            return out;
        }
        /// DDKZ eq. 27 with S* = S0 = 100: the replicated fair variance, in
        /// variance points.
        double ddkz_fair_variance(double T, double r, const Replication &rep, const std::function<double(double)> &vol)
        {
            double portfolio = 0.0;
            for (std::size_t i = 0; i < rep.strikes.size(); ++i)
                portfolio += rep.weights[i] * bs_price(100.0, rep.strikes[i], T, r, vol(rep.strikes[i]), rep.calls[i]);
            return 2.0 / T * (r * T - (std::exp(r * T) - 1.0)) * 1e4 + std::exp(r * T) * portfolio;
        }

        /// The script route's dates: hours (8760 a year), the maturity exact.
        struct Schedule
        {
            std::vector<int> ticks;
            std::vector<double> times;
        };
        Schedule schedule_of(double T, const std::vector<double> &wanted)
        {
            std::set<int> ticks;
            for (const double t : wanted)
                ticks.insert(std::max(1, ticks_for(t)));
            Schedule s;
            const double year_per_tick = T / ticks_for(T);
            for (const int d : ticks)
            {
                s.ticks.push_back(d);
                s.times.push_back(d * year_per_tick);
            }
            return s;
        }
        /// The library's default schedule: floor(252 T) evenly spaced dates.
        Schedule default_schedule(double T)
        {
            const int n = std::max(1, static_cast<int>(252.0 * T));
            return schedule_of(T, equal_times(n, T));
        }
    } // namespace

    // ── the oracle against the literature ─────────────────────────────────

    TEST(VolDerivativesOracle, HestonMomentsAreChoiKwok)
    {
        // Two routes to the discrete Heston strike: our moments of v, and
        // Choi-Kwok's eq. (49) as printed, with a dividend in the second set.
        struct Set
        {
            HestonSV p;
            double T, r, q;
        };
        const Set sets[] = {{kSV, 1.0, kR, 0.0}, {{0.09, 1.5, 0.04, 0.9, -0.3}, 2.0, 0.05, 0.02}};
        for (const Set &s : sets)
            for (const int n : {1, 12, 52, 252})
            {
                const double ours = test_support::heston_sum_squared_returns(s.p, equal_times(n, s.T), s.r, s.q) / s.T;
                const double ck = test_support::heston_discrete_strike_choi_kwok(s.p, s.T, n, s.r, s.q);
                EXPECT_NEAR(ours, ck, 1e-14 * ck) << "n=" << n;
            }
    }

    TEST(VolDerivativesOracle, VolatilityStrikeQuadratureConverges)
    {
        // A deterministic V gives sqrt(V); doubling the Gauss-Legendre nodes
        // moves no volatility strike.
        EXPECT_NEAR(test_support::expected_sqrt([](double s)
                                                { return -0.0175 * s; }),
                    std::sqrt(0.0175), 1e-14);
        const auto monthly = equal_times(12, 1.0);
        const auto check = [](const std::function<double(int)> &strike, const std::string &id)
        { EXPECT_NEAR(strike(48), strike(96), 1e-13) << id; };
        check(
            [&](int nodes)
            {
                return test_support::expected_sqrt(
                    [&](double s)
                    {
                        return test_support::heston_integrated_variance_log_laplace(kSV, 1.0, s) +
                               test_support::jump_square_log_laplace(kJumpsSVJ, 1.0, s);
                    },
                    nodes);
            },
            "bates continuous");
        check(
            [&](int nodes)
            {
                return test_support::expected_sqrt(
                    [&](double s)
                    {
                        double total = 0.0;
                        for (int i = 0; i < 12; ++i)
                            total += test_support::gaussian_square_log_laplace(
                                (kR - 0.5 * kSigmaBS * kSigmaBS) / 12.0, kSigmaBS / std::sqrt(12.0), s * 12.0 / 11.0);
                        return total;
                    },
                    nodes);
            },
            "bs monthly");
    }

    TEST(VolDerivativesOracle, ReproducesBroadieJainTable5)
    {
        // Table 5: sqrt of the fair variance strike and the fair volatility
        // strike, in %, m = n - 1. Columns BS, SV and J; SVJ apart below.
        struct Row
        {
            std::string id;
            double published, ours;
        };
        std::vector<Row> rows;
        const char *freq[3] = {"monthly", "weekly", "daily"};
        for (int i = 0; i < 3; ++i)
        {
            const int n = kSampling[i];
            const auto t = equal_times(n, 1.0);
            const double sc = bj_scale(n, 1.0);
            const double bs_var[3] = {13.86, 13.33, 13.27}, sv_var[3] = {13.92, 13.41, 13.29},
                         j_var[3] = {13.87, 13.39, 13.29}, bs_vol[3] = {13.54, 13.33, 13.28},
                         j_vol[3] = {12.80, 12.56, 12.50};
            rows.push_back({std::string("bs_var_") + freq[i], bs_var[i],
                            pct(sc * test_support::bs_sum_squared_returns(kSigmaBS, t, kR, 0.0))});
            rows.push_back({std::string("sv_var_") + freq[i], sv_var[i],
                            pct(sc * test_support::heston_sum_squared_returns(kSV, t, kR, 0.0))});
            rows.push_back({std::string("j_var_") + freq[i], j_var[i],
                            pct(sc * test_support::bs_sum_squared_returns(kSigmaJ, t, kR, 0.0, kJumpsJ))});
            rows.push_back({std::string("bs_vol_") + freq[i], bs_vol[i],
                            100.0 * test_support::bs_discrete_volatility_strike(kSigmaBS, t, kR, 0.0, sc)});
            rows.push_back({std::string("j_vol_") + freq[i], j_vol[i],
                            100.0 * test_support::bs_discrete_volatility_strike(kSigmaJ, t, kR, 0.0, sc, kJumpsJ)});
        }
        rows.push_back({"bs_var_continuous", 13.26, 100.0 * kSigmaBS});
        rows.push_back({"sv_var_continuous", 13.26, pct(test_support::continuous_variance_strike(kSV, 1.0))});
        rows.push_back({"j_var_continuous", 13.26,
                        pct(kSigmaJ * kSigmaJ + kJumpsJ.lambda * (kJumpsJ.a * kJumpsJ.a + kJumpsJ.b * kJumpsJ.b))});
        rows.push_back({"sv_vol_continuous", 13.09, 100.0 * test_support::heston_continuous_volatility_strike(kSV, 1.0)});
        rows.push_back({"j_vol_continuous", 12.48,
                        100.0 * test_support::merton_continuous_volatility_strike(kSigmaJ, 1.0, kJumpsJ)});

        // Misprints, each recomputed two ways (closed form here, and the
        // Laplace route or a Monte Carlo in the prototype): BS weekly and
        // daily variance strikes print 13.33 and 13.27 for 13.393 and 13.287
        // (the weekly one is the volatility strike's value); the BS monthly
        // volatility strike prints 13.54 for 13.582; J weekly prints 13.39
        // for 13.402 (13.395 if sigma_J were the 11.382 % that makes J's
        // continuous strike 13.261 %, the printed 11.39 % gives 13.268 %), and
        // J monthly volatility prints 12.80 for 12.831. The BS daily
        // volatility strike, 13.28, would exceed sqrt(K_var) = 13.27, against
        // Jensen and the paper's own statement.
        const std::set<std::string> misprints{"bs_var_weekly", "bs_var_daily", "bs_vol_monthly", "j_var_weekly",
                                              "j_vol_monthly"};
        const std::map<std::string, double> pinned{{"bs_var_weekly", 13.3933}, {"bs_var_daily", 13.2872}, {"bs_vol_monthly", 13.5815}, {"j_var_weekly", 13.4015}, {"j_vol_monthly", 12.8314}};
        for (const Row &row : rows)
        {
            if (misprints.count(row.id))
            {
                EXPECT_NEAR(row.ours, pinned.at(row.id), 5e-5) << row.id;
                EXPECT_GT(std::abs(row.ours - row.published), kTwoDecimals) << row.id;
                continue;
            }
            record_margin("bj_table5_" + row.id, row.ours, row.published, kTwoDecimals);
            EXPECT_NEAR(row.ours, row.published, kTwoDecimals) << row.id;
        }
    }

    TEST(VolDerivativesOracle, ReproducesBroadieJainSvj)
    {
        // Table 2's SVJ jump mean a = -0.12 does not give the SVJ values: the
        // continuous strike is then 13.056 %, not the 13.261 % every model was
        // set to. a = -0.1389 (close to J's -0.14) gives it, and then, without
        // further fitting, the continuous volatility strike 12.222 % (Table
        // 3), the one-month VIX 12.11 % (eq. 6.4) and Table 6's continuous
        // strikes at 1 month, 6 months and 30 years.
        EXPECT_NEAR(pct(test_support::continuous_variance_strike(kSVJ, 1.0, kJumpsSVJPrinted)), 13.0559, 1e-4);
        EXPECT_NEAR(pct(test_support::continuous_variance_strike(kSVJ, 1.0, kJumpsSVJ)), 13.261, 1e-3);
        EXPECT_NEAR(100.0 * test_support::heston_continuous_volatility_strike(kSVJ, 1.0, kJumpsSVJ), 12.222,
                    kTwoDecimals);
        // VIX^2 = theta + (v0 - theta)(1 - e^{-kappa tau}) / (kappa tau) +
        // 2 lambda (m - a), tau = 30 / 365 (eq. 6.1).
        const double tau = 30.0 / 365.0;
        const double m = std::exp(kJumpsSVJ.a + 0.5 * kJumpsSVJ.b * kJumpsSVJ.b) - 1.0;
        const double vix2 = kSVJ.theta + (kSVJ.v0 - kSVJ.theta) * (1.0 - std::exp(-kSVJ.kappa * tau)) / (kSVJ.kappa * tau) +
                            2.0 * kJumpsSVJ.lambda * (m - kJumpsSVJ.a);
        EXPECT_NEAR(pct(vix2), 12.11, kTwoDecimals);
        const double maturities[4] = {1.0 / 12.0, 0.5, 1.0, 30.0}, table6[4] = {12.29, 12.97, 13.26, 13.63};
        for (int i = 0; i < 4; ++i)
            EXPECT_NEAR(pct(test_support::continuous_variance_strike(kSVJ, maturities[i], kJumpsSVJ)), table6[i],
                        kTwoDecimals)
                << maturities[i];
        // The discrete SVJ strikes still miss: Table 5 and the text give
        // (14.06 %)^2 monthly, Table 3's own analytic column 13.891 and its
        // simulation 13.854; the oracle gives 13.909 (a Monte Carlo of the
        // model, 400,000 paths, 13.902 +- 0.11 in the prototype).
        const double ours = pct(bj_scale(12, 1.0) *
                                test_support::heston_sum_squared_returns(kSVJ, equal_times(12, 1.0), kR, 0.0, kJumpsSVJ));
        EXPECT_NEAR(ours, 13.909, 1e-3);
        EXPECT_GT(14.06 - ours, 0.1);
    }

    TEST(VolDerivativesOracle, ReproducesDemeterfiDermanKamalZouTable1)
    {
        // Three months, S0 = S* = 100, r = 5 %, puts 50 to 100 and calls 100
        // to 145 five points apart, vol 20 % at 100 and one point more every
        // five points down. The table's weights and option values are those
        // of T = 90 / 365, not the T = 0.25 its text states (at 0.25 the ATM
        // put weighs 20.69, not 20.98).
        const double T = 90.0 / 365.0, r = 0.05;
        const Replication rep = ddkz_weights(T, 100.0, 50.0, 145.0, 5.0);
        const auto vol = [](double K)
        { return (20.0 + (100.0 - K) / 5.0) / 100.0; };
        struct Line
        {
            double K;
            bool call;
            double weight, value;
        };
        const Line lines[] = {{50, false, 163.04, 0.000002}, {95, false, 45.00, 1.6747}, {100, false, 20.98, 3.3537}, {100, true, 19.63, 4.5790}, {105, true, 36.83, 2.2581}, {135, true, 22.27, 0.000006}};
        for (const Line &l : lines)
            for (std::size_t i = 0; i < rep.strikes.size(); ++i)
                if (rep.strikes[i] == l.K && rep.calls[i] == l.call)
                {
                    EXPECT_NEAR(rep.weights[i], l.weight, 0.005) << l.K;
                    EXPECT_NEAR(bs_price(100.0, l.K, T, r, vol(l.K), l.call), l.value, 5e-5) << l.K;
                }
        double portfolio = 0.0;
        for (std::size_t i = 0; i < rep.strikes.size(); ++i)
            portfolio += rep.weights[i] * bs_price(100.0, rep.strikes[i], T, r, vol(rep.strikes[i]), rep.calls[i]);
        record_margin("ddkz_table1_total_cost", portfolio, 419.8671, 5e-5);
        EXPECT_NEAR(portfolio, 419.8671, 5e-5);
        const double fair = ddkz_fair_variance(T, r, rep, vol);
        EXPECT_NEAR(std::sqrt(fair), 20.467, 5e-4);
        EXPECT_NEAR(ddkz_weights(0.25, 100.0, 50.0, 145.0, 5.0).weights[0], 19.36, 0.005); // the 0.25 reading
    }

    TEST(VolDerivativesOracle, ReproducesDemeterfiDermanKamalZouTable2OnlyWithoutSkew)
    {
        // Sigma(K) = 30 % - b (K - F) / F, strikes 10 to 200 one point apart.
        // Without skew the replication gives the table's "exact" 30.01 (3
        // months) and 29.97 (1 year). With skew it does not: the table prints
        // 30.01, 30.22, 30.65 (3 months) and 30.05, 30.82, 32.33 (1 year) for
        // b = 0.1, 0.2, 0.3, where the same replication gives 30.12, 30.45,
        // 30.99 and 30.42, 31.58, 33.45. Those land on the table's own
        // approximation Sigma0^2 (1 + 3 T b^2) at 3 months (30.11, 30.44,
        // 30.99), which the text says agrees "excellently" with the exact
        // value: the exact column with skew is wrong.
        const double r = 0.05;
        const double published[2][4] = {{30.01, 30.01, 30.22, 30.65}, {29.97, 30.05, 30.82, 32.33}};
        const double ours_expected[2][4] = {{30.012, 30.122, 30.445, 30.985}, {29.966, 30.421, 31.575, 33.453}};
        const double maturities[2] = {0.25, 1.0}, slopes[4] = {0.0, 0.1, 0.2, 0.3};
        for (int m = 0; m < 2; ++m)
        {
            const double T = maturities[m], F = 100.0 * std::exp(r * T);
            const Replication rep = ddkz_weights(T, 100.0, 10.0, 200.0, 1.0);
            for (int b = 0; b < 4; ++b)
            {
                const double slope = slopes[b];
                const double ours =
                    std::sqrt(ddkz_fair_variance(T, r, rep, [&](double K)
                                                 { return 0.30 - slope * (K - F) / F; }));
                EXPECT_NEAR(ours, ours_expected[m][b], 1e-3) << T << " " << slope;
                if (slope == 0.0)
                    EXPECT_NEAR(ours, published[m][b], 5e-3) << T;
                else
                    EXPECT_GT(ours - published[m][b], 0.1) << T << " " << slope;
            }
        }
    }

    // ── identities ─────────────────────────────────────────────────────────

    TEST(VolDerivativesIdentities, DiscreteStrikeTendsToContinuousAtOrderOneOverN)
    {
        // Broadie-Jain Prop. 4.2: n (K(n) - K_c) converges.
        const double Kc = test_support::continuous_variance_strike(kSV, 1.0);
        const auto scaled_gap = [&](int n)
        { return n * (test_support::heston_sum_squared_returns(kSV, equal_times(n, 1.0), kR, 0.0) - Kc); };
        const double g1 = scaled_gap(252), g2 = scaled_gap(504), g3 = scaled_gap(1008);
        EXPECT_LT(std::abs(g3 - g2), 0.55 * std::abs(g2 - g1)); // the next term is O(1 / n)
        EXPECT_GT(std::abs(g3), 1e-5);
    }

    TEST(VolDerivativesIdentities, LogContractReplicatedByHestonPricesIsTheExpectedVariance)
    {
        // DDKZ eq. 26 with S* = F: K_var = (2 e^{rT} / T) (int_0^F P / K^2 +
        // int_F^inf C / K^2), the puts and calls priced by the library's COS
        // on a wide range; the answer is (1 / T) E[int v]. Integrated in
        // x = ln(K / F).
        HestonCOSSettings cos;
        cos.n_terms = 2048;
        cos.truncation_L = 30.0;
        for (const double T : {0.25, 1.0, 3.0})
        {
            const double S = 100.0, q = 0.01, F = S * std::exp((kR - q) * T), df = std::exp(-kR * T);
            const HestonParams p{kSV.v0, kSV.kappa, kSV.theta, kSV.xi, kSV.rho};
            const auto integrand = [&](double x, bool call)
            {
                const double K = F * std::exp(x);
                return heston_cos_price(F, K, T, df, p, call, cos) / K; // dK / K^2 = dx / K
            };
            double puts = 0.0, calls = 0.0;
            for (double lo = -3.0; lo < 0.0; lo += 0.25)
                puts += test_support::gauss_kronrod([&](double x)
                                                    { return integrand(x, false); }, lo, lo + 0.25);
            for (double lo = 0.0; lo < 3.0; lo += 0.25)
                calls += test_support::gauss_kronrod([&](double x)
                                                     { return integrand(x, true); }, lo, lo + 0.25);
            const double replicated = 2.0 / (T * df) * (puts + calls);
            const double exact = test_support::continuous_variance_strike(kSV, T);
            record_margin("ddkz_replication_heston_T" + std::to_string(T), replicated, exact, 1e-8 * exact);
            EXPECT_NEAR(replicated, exact, 1e-8 * exact) << T;
        }
    }

    TEST(VolDerivativesIdentities, AtmImpliedVolBelowVolStrikeBelowSqrtVarianceStrike)
    {
        // At rho = 0 the call is E[Black(sqrt(V))] (Hull-White mixing) and
        // Black's ATM-forward price is concave in the vol, so sigma_ATMF <=
        // E[sqrt(V)] <= sqrt(E[V]) (DDKZ section on volatility swaps;
        // Carr-Lee 2009).
        HestonCOSSettings cos;
        cos.n_terms = 2048;
        cos.truncation_L = 30.0;
        for (const double xi : {0.31, 0.8})
            for (const double T : {0.25, 1.0})
            {
                const HestonSV sv{kSV.v0, kSV.kappa, kSV.theta, xi, 0.0};
                const HestonParams p{sv.v0, sv.kappa, sv.theta, sv.xi, 0.0};
                const double F = 100.0 * std::exp(kR * T), df = std::exp(-kR * T);
                const double atm = black76_implied_vol(heston_cos_price(F, F, T, df, p, true, cos), F, F, T, df);
                const double vol_strike = test_support::heston_continuous_volatility_strike(sv, T);
                const double var_strike = test_support::continuous_variance_strike(sv, T);
                EXPECT_LT(atm, vol_strike) << xi << " " << T;
                EXPECT_LT(vol_strike, std::sqrt(var_strike)) << xi << " " << T;
            }
    }

    // ── the engines ────────────────────────────────────────────────────────

    TEST(VolDerivativesEngines, BlackScholesVarianceSwapMonteCarloOnItsSchedule)
    {
        // The registry's variance swap pays N ((1 / T) sum ln-return^2 - K)
        // on its schedule; its fair strike there is sum (sigma^2 dt + mu^2
        // dt^2) / T. Daily (the default), monthly, and with a dividend.
        struct Case
        {
            double T, r, q, vol;
            std::vector<double> dates;
        };
        const Case cases[] = {{1.0, kR, 0.0, kSigmaBS, {}},
                              {1.0, 0.05, 0.0, 0.3, equal_times(12, 1.0)},
                              {0.5, 0.08, 0.03, 0.6, equal_times(6, 0.5)}};
        int seed = 11;
        for (const Case &c : cases)
        {
            VarianceSwapBSInput in{};
            in.spot = 100.0;
            in.rate = c.r;
            in.dividend = c.q;
            in.vol = c.vol;
            in.maturity = c.T;
            in.strike_var = c.vol * c.vol;
            in.notional = 100.0;
            in.observation_dates = c.dates;
            in.seed = seed++;
            const Schedule s = c.dates.empty() ? default_schedule(c.T) : schedule_of(c.T, c.dates);
            const double fair = test_support::bs_sum_squared_returns(c.vol, s.times, c.r, c.q) / c.T;
            const double exact = in.notional * std::exp(-c.r * c.T) * (fair - in.strike_var);
            const auto mc = price_variance_swap_bs_mc(in);
            const std::string id = "bs_varswap_mc_n" + std::to_string(s.times.size());
            record_margin(id, mc.npv, exact, 3.0 * mc.mc_std_error, mc.mc_std_error);
            EXPECT_NEAR(mc.npv, exact, 3.0 * mc.mc_std_error) << id;
        }
    }

    TEST(VolDerivativesEngines, BlackScholesVarianceSwapAnalyticPricesTheSchedule)
    {
        // Without dates the Analytic engine prices sigma^2, the continuous
        // strike; on a schedule it prices the exact discrete strike, mu^2 / 12
        // above sigma^2 on a monthly one with sigma = 60 % and r - q = 5 %
        // (mu = r - q - sigma^2 / 2), which the Monte Carlo prices. Until #504
        // it ignored the dates. An uneven schedule checks the sum over dt_i^2.
        VarianceSwapBSInput in{};
        in.spot = 100.0;
        in.rate = 0.08;
        in.dividend = 0.03;
        in.vol = 0.6;
        in.maturity = 1.0;
        in.strike_var = 0.36;
        in.notional = 100.0;
        const double df = std::exp(-0.08);
        EXPECT_NEAR(price_variance_swap_bs_analytic(in).npv, 0.0, 1e-12);

        in.observation_dates = equal_times(12, 1.0);
        const double monthly = 100.0 * df * std::pow(0.05 - 0.18, 2) / 12.0;
        EXPECT_NEAR(price_variance_swap_bs_analytic(in).npv, monthly, 1e-12);
        EXPECT_NEAR(in.notional * df * (test_support::bs_sum_squared_returns(0.6, in.observation_dates, 0.08, 0.03) - 0.36),
                    monthly, 1e-10);

        in.observation_dates = {0.75, 0.1, 0.4, 1.0, 0.4}; // unsorted, one repeated: dates 0.1, 0.4, 0.75, 1
        const double uneven =
            in.notional * df * (test_support::bs_sum_squared_returns(0.6, {0.1, 0.4, 0.75, 1.0}, 0.08, 0.03) - 0.36);
        EXPECT_NEAR(price_variance_swap_bs_analytic(in).npv, uneven, 1e-12);

        in.observation_dates = {0.5, 1.5};
        EXPECT_THROW(price_variance_swap_bs_analytic(in), InvalidInput);
        in.observation_dates = {0.0, 0.5};
        EXPECT_THROW(price_variance_swap_bs_analytic(in), InvalidInput);
    }

    TEST(VolDerivativesEngines, BlackScholesVolatilitySwapMonteCarloAgainstLaplace)
    {
        // E[sqrt((1 / T) sum ln-return^2)] exactly by the Laplace transform of
        // a sum of squared normals.
        struct Case
        {
            double T, r, q, vol;
            std::vector<double> dates;
        };
        const Case cases[] = {{1.0, kR, 0.0, kSigmaBS, {}}, {1.0, 0.05, 0.0, 0.3, equal_times(12, 1.0)}};
        int seed = 21;
        for (const Case &c : cases)
        {
            VolatilitySwapBSInput in{};
            in.spot = 100.0;
            in.rate = c.r;
            in.dividend = c.q;
            in.vol = c.vol;
            in.maturity = c.T;
            in.strike_vol = c.vol;
            in.notional = 100.0;
            in.observation_dates = c.dates;
            in.seed = seed++;
            const Schedule s = c.dates.empty() ? default_schedule(c.T) : schedule_of(c.T, c.dates);
            const double fair = test_support::bs_discrete_volatility_strike(c.vol, s.times, c.r, c.q, 1.0 / c.T);
            const double exact = in.notional * std::exp(-c.r * c.T) * (fair - in.strike_vol);
            const auto mc = price_volatility_swap_bs_mc(in);
            const std::string id = "bs_volswap_mc_n" + std::to_string(s.times.size());
            record_margin(id, mc.npv, exact, 3.0 * mc.mc_std_error, mc.mc_std_error);
            EXPECT_NEAR(mc.npv, exact, 3.0 * mc.mc_std_error) << id;
        }
    }

    namespace
    {
        /// e^{-rT} E[(1 / T) sum ln-return^2] on `s` by the scripted Monte
        /// Carlo (Heston, QE, as the site), on the GPU when present.
        PricingResult scripted_heston_variance(const HestonSV &p, const Schedule &s, double T, double steps_per_year,
                                               int paths, int seed)
        {
            scripting::ScriptModelSpec m;
            m.model = "heston";
            m.spot = 100.0;
            m.rate = kR;
            m.dividend = 0.0;
            m.heston = HestonParams{p.v0, p.kappa, p.theta, p.xi, p.rho};
            m.max_dt = 1.0 / steps_per_year;
            m.variance_scheme = mc::VarianceScheme::QE;
            ScriptRoute route;
            route.valuation = script_builders::valuation();
            route.maturity = T;
            route.model = m;
            const int pay = ticks_for(T);
            route.script = [&](const scripting::ScriptModelSpec &spec, int shift)
            {
                return script_builders::realised_swap(false, spec.spot, 0.0, 1.0, T, s.ticks,
                                                      std::max(s.ticks.back(), pay + shift));
            };
            PricingSettings settings;
            settings.mc_paths = paths;
            settings.mc_seed = seed;
            settings.mc_device = ComputeDevice::Auto;
            return price_by_script(route, settings, false);
        }
    } // namespace

    TEST(VolDerivativesEngines, HestonVarianceSwapScriptedOnBroadieJain)
    {
        // Broadie-Jain's SV parameters, the library's m = n convention,
        // monthly, weekly and daily, daily time steps: within 3 standard
        // errors of the exact discrete strike (CPU and GPU agree to 1e-15).
        for (const int n : kSampling)
        {
            const Schedule s = schedule_of(1.0, equal_times(n, 1.0));
            const auto mc = scripted_heston_variance(kSV, s, 1.0, 252.0, 200000, 31 + n);
            const double exact = std::exp(-kR) * test_support::heston_sum_squared_returns(kSV, s.times, kR, 0.0);
            const std::string id = "heston_varswap_script_n" + std::to_string(n);
            record_margin(id, mc.npv, exact, 3.0 * mc.mc_std_error, mc.mc_std_error);
            EXPECT_NEAR(mc.npv, exact, 3.0 * mc.mc_std_error) << id;
        }
    }

    TEST(VolDerivativesEngines, HestonQeTimeStepBiasOnAMonthlyVarianceSwap)
    {
        // QE's step bias on E[realised variance], monthly schedule, 4 million
        // paths (standard error 2.5e-7 to 5e-7), measured on two seeds
        // 2026-12-10: -1.03e-5 at 16 steps a year, -4.6e-6 to -4.9e-6 at 32,
        // -1.3e-6 to -1.4e-6 at 64 (the site's: 8e-5 relative, 4e-5 on the
        // volatility strike), -2e-7 to -3.4e-7 at 252. It halves with the
        // step (first order) and is below 3 standard errors at 252 (#505).
        const Schedule s = schedule_of(1.0, equal_times(12, 1.0));
        const double exact = std::exp(-kR) * test_support::heston_sum_squared_returns(kSV, s.times, kR, 0.0);
        double previous = 1.0;
        for (const double steps : {16.0, 32.0, 64.0})
        {
            const auto mc = scripted_heston_variance(kSV, s, 1.0, steps, 4000000, 7);
            const double bias = exact - mc.npv;
            record_margin("heston_qe_bias_steps" + std::to_string(int(steps)), mc.npv, exact, 3.0 * mc.mc_std_error,
                          mc.mc_std_error);
            EXPECT_GT(bias, 2.0 * mc.mc_std_error) << steps; // low, measurably
            EXPECT_LT(bias, previous) << steps;
            previous = bias;
        }
        const auto fine = scripted_heston_variance(kSV, s, 1.0, 252.0, 4000000, 7);
        record_margin("heston_qe_bias_steps252", fine.npv, exact, 3.0 * fine.mc_std_error, fine.mc_std_error);
        EXPECT_NEAR(fine.npv, exact, 3.0 * fine.mc_std_error);
    }
} // namespace quantModeling
