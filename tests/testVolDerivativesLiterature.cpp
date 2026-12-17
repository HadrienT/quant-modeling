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
#include "quantModeling/models/equity/merton_jump_diffusion_sim_model.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/pricers/adapters/equity_vanilla.hpp"
#include "quantModeling/pricers/adapters/equity_vol_swap.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "support/library_product.hpp"
#include "support/qe_variance_swap_oracle.hpp"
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

        /// A rendered variance or volatility swap of the library
        /// (tests/library_cases): its return dates (every event but the
        /// first, the start) and its annualisation 252 / n.
        struct TemplateSwap
        {
            library_test::RenderedCase c;
            std::vector<double> times;
            double scale;
            double T;
        };
        TemplateSwap template_swap(const std::string &id)
        {
            TemplateSwap t;
            t.c = library_test::rendered(id);
            t.times = library_test::event_times(t.c.script, t.c.valuation);
            t.times.erase(t.times.begin());
            t.scale = 252.0 / static_cast<double>(t.times.size());
            t.T = t.times.back();
            return t;
        }
        // The templates' default terms: variance notional 10,000, vega
        // notional 1,000 (per point, so 100,000 per unit of vol), strike 20 %.
        constexpr double kVarianceNotional = 10000.0, kVegaNotional = 100.0 * 1000.0, kVolStrike = 0.2;

        // ── the library's analytic engines (#506), through the registry ──
        // Each returns the fair strike: the price of a unit notional at a
        // zero strike, undiscounted. `scale` 0 is the library's 1 / T.

        double fair_strike(InstrumentKind instrument, ModelKind model, const PricingInput &in, double r, double T)
        {
            const PricingResult res = default_registry().price({instrument, model, EngineKind::Analytic, in});
            return res.npv / std::exp(-r * T);
        }

        double sv_engine(InstrumentKind instrument, const HestonSV &p, double T, const std::vector<double> &times,
                         double scale, double r = kR, double q = 0.0, const LogJumps &j = {})
        {
            RealisedVarianceHestonInput in{};
            in.spot = 100.0;
            in.rate = r;
            in.dividend = q;
            in.heston = HestonParams{p.v0, p.kappa, p.theta, p.xi, p.rho};
            in.jump_intensity = j.lambda;
            in.jump_mean = j.a;
            in.jump_vol = j.b;
            in.maturity = T;
            in.strike = 0.0;
            in.notional = 1.0;
            in.observation_dates = times;
            in.annualisation = scale;
            return fair_strike(instrument, j.lambda > 0.0 ? ModelKind::Bates : ModelKind::Heston, in, r, T);
        }

        double merton_engine(InstrumentKind instrument, double sigma, const LogJumps &j, double T,
                             const std::vector<double> &times, double scale, double r = kR, double q = 0.0)
        {
            RealisedVarianceMertonInput in{};
            in.spot = 100.0;
            in.rate = r;
            in.dividend = q;
            in.vol = sigma;
            in.jump_intensity = j.lambda;
            in.jump_mean = j.a;
            in.jump_vol = j.b;
            in.maturity = T;
            in.strike = 0.0;
            in.notional = 1.0;
            in.observation_dates = times;
            in.annualisation = scale;
            return fair_strike(instrument, ModelKind::MertonJumpDiffusion, in, r, T);
        }

        double bs_engine(InstrumentKind instrument, double sigma, double T, const std::vector<double> &times,
                         double scale, double r = kR, double q = 0.0)
        {
            if (instrument == InstrumentKind::VarianceSwap)
            {
                VarianceSwapBSInput in{};
                in.spot = 100.0;
                in.rate = r;
                in.dividend = q;
                in.vol = sigma;
                in.maturity = T;
                in.strike_var = 0.0;
                in.notional = 1.0;
                in.observation_dates = times;
                in.annualisation = scale;
                return fair_strike(instrument, ModelKind::BlackScholes, in, r, T);
            }
            VolatilitySwapBSInput in{};
            in.spot = 100.0;
            in.rate = r;
            in.dividend = q;
            in.vol = sigma;
            in.maturity = T;
            in.strike_vol = 0.0;
            in.notional = 1.0;
            in.observation_dates = times;
            in.annualisation = scale;
            return fair_strike(instrument, ModelKind::BlackScholes, in, r, T);
        }

        constexpr InstrumentKind kVar = InstrumentKind::VarianceSwap, kVol = InstrumentKind::VolatilitySwap;
        /// Engine against oracle: the variance strikes are both exact (two
        /// closed forms; a Gauss-Legendre quadrature of smooth exponentials
        /// for the oracle's Heston), the volatility strikes two independent
        /// quadratures of one transform.
        constexpr double kVarianceAgreement = 1e-13, kVolatilityAgreement = 1e-12;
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
                // the library's Heston engine (#506), a third route: the
                // moments of v in closed form
                const double engine = sv_engine(kVar, s.p, s.T, equal_times(n, s.T), 0.0, s.r, s.q);
                record_margin("heston_engine_vs_choi_kwok_n" + std::to_string(n), engine, ck, 1e-14 * ck);
                EXPECT_NEAR(engine, ck, 1e-14 * ck) << "n=" << n;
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

    TEST(VolDerivativesEngines, ReproducesBroadieJainTable5)
    {
        // Table 5: sqrt of the fair variance strike and the fair volatility
        // strike, in %, m = n - 1, priced by the library's analytic engines
        // (#506) and checked against the oracle. Columns BS, SV and J; SVJ
        // apart below.
        struct Row
        {
            std::string id;
            double published, ours, oracle;
            bool volatility;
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
            rows.push_back({std::string("bs_var_") + freq[i], bs_var[i], pct(bs_engine(kVar, kSigmaBS, 1.0, t, sc)),
                            pct(sc * test_support::bs_sum_squared_returns(kSigmaBS, t, kR, 0.0)), false});
            rows.push_back({std::string("sv_var_") + freq[i], sv_var[i], pct(sv_engine(kVar, kSV, 1.0, t, sc)),
                            pct(sc * test_support::heston_sum_squared_returns(kSV, t, kR, 0.0)), false});
            rows.push_back({std::string("j_var_") + freq[i], j_var[i],
                            pct(merton_engine(kVar, kSigmaJ, kJumpsJ, 1.0, t, sc)),
                            pct(sc * test_support::bs_sum_squared_returns(kSigmaJ, t, kR, 0.0, kJumpsJ)), false});
            rows.push_back({std::string("bs_vol_") + freq[i], bs_vol[i], 100.0 * bs_engine(kVol, kSigmaBS, 1.0, t, sc),
                            100.0 * test_support::bs_discrete_volatility_strike(kSigmaBS, t, kR, 0.0, sc), true});
            rows.push_back({std::string("j_vol_") + freq[i], j_vol[i],
                            100.0 * merton_engine(kVol, kSigmaJ, kJumpsJ, 1.0, t, sc),
                            100.0 * test_support::bs_discrete_volatility_strike(kSigmaJ, t, kR, 0.0, sc, kJumpsJ), true});
        }
        rows.push_back({"bs_var_continuous", 13.26, pct(bs_engine(kVar, kSigmaBS, 1.0, {}, 0.0)), 100.0 * kSigmaBS, false});
        rows.push_back({"sv_var_continuous", 13.26, pct(sv_engine(kVar, kSV, 1.0, {}, 0.0)),
                        pct(test_support::continuous_variance_strike(kSV, 1.0)), false});
        rows.push_back({"j_var_continuous", 13.26, pct(merton_engine(kVar, kSigmaJ, kJumpsJ, 1.0, {}, 0.0)),
                        pct(kSigmaJ * kSigmaJ + kJumpsJ.lambda * (kJumpsJ.a * kJumpsJ.a + kJumpsJ.b * kJumpsJ.b)), false});
        rows.push_back({"sv_vol_continuous", 13.09, 100.0 * sv_engine(kVol, kSV, 1.0, {}, 0.0),
                        100.0 * test_support::heston_continuous_volatility_strike(kSV, 1.0), true});
        rows.push_back({"j_vol_continuous", 12.48, 100.0 * merton_engine(kVol, kSigmaJ, kJumpsJ, 1.0, {}, 0.0),
                        100.0 * test_support::merton_continuous_volatility_strike(kSigmaJ, 1.0, kJumpsJ), true});
        for (const Row &row : rows)
        {
            const double tol = (row.volatility ? kVolatilityAgreement : kVarianceAgreement) * row.oracle;
            record_margin("bj_table5_engine_vs_oracle_" + row.id, row.ours, row.oracle, tol);
            EXPECT_NEAR(row.ours, row.oracle, tol) << row.id;
        }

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

    TEST(VolDerivativesEngines, ReproducesBroadieJainSvj)
    {
        // Table 2's SVJ jump mean a = -0.12 does not give the SVJ values: the
        // continuous strike is then 13.056 %, not the 13.261 % every model was
        // set to. a = -0.1389 (close to J's -0.14) gives it, and then, without
        // further fitting, the continuous volatility strike 12.222 % (Table
        // 3), the one-month VIX 12.11 % (eq. 6.4) and Table 6's continuous
        // strikes at 1 month, 6 months and 30 years. Each strike is the Bates
        // engine's (#506), checked against the oracle.
        const auto var_strike = [](double T, const LogJumps &j)
        {
            const double ours = sv_engine(kVar, kSVJ, T, {}, 0.0, kR, 0.0, j);
            const double oracle = test_support::continuous_variance_strike(kSVJ, T, j);
            EXPECT_NEAR(ours, oracle, kVarianceAgreement * oracle) << T;
            return ours;
        };
        EXPECT_NEAR(pct(var_strike(1.0, kJumpsSVJPrinted)), 13.0559, 1e-4);
        EXPECT_NEAR(pct(var_strike(1.0, kJumpsSVJ)), 13.261, 1e-3);
        const double vol_strike = sv_engine(kVol, kSVJ, 1.0, {}, 0.0, kR, 0.0, kJumpsSVJ);
        const double vol_oracle = test_support::heston_continuous_volatility_strike(kSVJ, 1.0, kJumpsSVJ);
        record_margin("bj_svj_vol_continuous_engine_vs_oracle", vol_strike, vol_oracle,
                      kVolatilityAgreement * vol_oracle);
        EXPECT_NEAR(vol_strike, vol_oracle, kVolatilityAgreement * vol_oracle);
        EXPECT_NEAR(100.0 * vol_strike, 12.222, kTwoDecimals);
        // VIX^2 = theta + (v0 - theta)(1 - e^{-kappa tau}) / (kappa tau) +
        // 2 lambda (m - a), tau = 30 / 365 (eq. 6.1).
        const double tau = 30.0 / 365.0;
        const double m = std::exp(kJumpsSVJ.a + 0.5 * kJumpsSVJ.b * kJumpsSVJ.b) - 1.0;
        const double vix2 = kSVJ.theta + (kSVJ.v0 - kSVJ.theta) * (1.0 - std::exp(-kSVJ.kappa * tau)) / (kSVJ.kappa * tau) +
                            2.0 * kJumpsSVJ.lambda * (m - kJumpsSVJ.a);
        EXPECT_NEAR(pct(vix2), 12.11, kTwoDecimals);
        const double maturities[4] = {1.0 / 12.0, 0.5, 1.0, 30.0}, table6[4] = {12.29, 12.97, 13.26, 13.63};
        for (int i = 0; i < 4; ++i)
            EXPECT_NEAR(pct(var_strike(maturities[i], kJumpsSVJ)), table6[i], kTwoDecimals) << maturities[i];
        // The discrete SVJ strikes still miss: Table 5 and the text give
        // (14.06 %)^2 monthly, Table 3's own analytic column 13.891 and its
        // simulation 13.854; the engine and the oracle give 13.909 (a Monte
        // Carlo of the model, 400,000 paths, 13.902 +- 0.11 in the prototype).
        const auto monthly = equal_times(12, 1.0);
        const double ours = sv_engine(kVar, kSVJ, 1.0, monthly, bj_scale(12, 1.0), kR, 0.0, kJumpsSVJ);
        const double oracle =
            bj_scale(12, 1.0) * test_support::heston_sum_squared_returns(kSVJ, monthly, kR, 0.0, kJumpsSVJ);
        EXPECT_NEAR(ours, oracle, kVarianceAgreement * oracle);
        EXPECT_NEAR(pct(ours), 13.909, 1e-3);
        EXPECT_GT(14.06 - pct(ours), 0.1);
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
        // The library's variance swap pays N (252 / n sum ln-return^2 - K^2)
        // on its dates; its expectation there is sum (sigma^2 dt + mu^2 dt^2).
        // Daily (the template's), monthly, and with a dividend.
        struct Case
        {
            const char *id;
            double r, q, vol;
        };
        const Case cases[] = {{"variance_swap_1d_1y", kR, 0.0, kSigmaBS},
                              {"variance_swap_1m_1y", 0.05, 0.0, 0.3},
                              {"variance_swap_1m_6m", 0.08, 0.03, 0.6}};
        int seed = 11;
        for (const Case &c : cases)
        {
            const TemplateSwap t = template_swap(c.id);
            const double fair = bs_engine(kVar, c.vol, t.T, t.times, t.scale, c.r, c.q);
            const double oracle = t.scale * test_support::bs_sum_squared_returns(c.vol, t.times, c.r, c.q);
            EXPECT_NEAR(fair, oracle, kVarianceAgreement * oracle) << c.id;
            const double exact = kVarianceNotional * std::exp(-c.r * t.T) * (fair - kVolStrike * kVolStrike);
            const auto mc = library_test::price(t.c, library_test::black_scholes(100.0, c.r, c.q, c.vol),
                                                library_test::paths(200000, seed++));
            const std::string id = std::string("bs_varswap_mc_") + c.id;
            const double v = library_test::npv(mc), se = library_test::std_error(mc);
            record_margin(id, v, exact, 3.0 * se, se);
            EXPECT_NEAR(v, exact, 3.0 * se) << id;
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
        // E[sqrt(252 / n sum ln-return^2)] exactly by the Laplace transform
        // of a sum of squared normals, on the library's volatility swap.
        struct Case
        {
            const char *id;
            double r, q, vol;
        };
        const Case cases[] = {{"volatility_swap_1d_1y", kR, 0.0, kSigmaBS}, {"volatility_swap_1m_1y", 0.05, 0.0, 0.3}};
        int seed = 21;
        for (const Case &c : cases)
        {
            const TemplateSwap t = template_swap(c.id);
            const double fair = bs_engine(kVol, c.vol, t.T, t.times, t.scale, c.r, c.q);
            const double oracle = test_support::bs_discrete_volatility_strike(c.vol, t.times, c.r, c.q, t.scale);
            EXPECT_NEAR(fair, oracle, kVolatilityAgreement * oracle) << c.id;
            const double exact = kVegaNotional * std::exp(-c.r * t.T) * (fair - kVolStrike);
            const auto mc = library_test::price(t.c, library_test::black_scholes(100.0, c.r, c.q, c.vol),
                                                library_test::paths(200000, seed++));
            const std::string id = std::string("bs_volswap_mc_") + c.id;
            const double v = library_test::npv(mc), se = library_test::std_error(mc);
            record_margin(id, v, exact, 3.0 * se, se);
            EXPECT_NEAR(v, exact, 3.0 * se) << id;
        }
    }

    namespace
    {
        /// The library's variance swap under Heston (QE, as the site), on the
        /// script route, on the GPU when present.
        PricingResult scripted_heston_variance(const HestonSV &p, const TemplateSwap &t, double steps_per_year,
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
            PricingSettings settings;
            settings.mc_paths = paths;
            settings.mc_seed = seed;
            settings.mc_device = ComputeDevice::Auto;
            return price_by_script(library_test::route(t.c, m), settings, false);
        }

        /// The Heston engine's price of the template, checked against the
        /// oracle's strike.
        double heston_variance_exact(const HestonSV &p, const TemplateSwap &t)
        {
            const double fair = sv_engine(kVar, p, t.T, t.times, t.scale);
            const double oracle = t.scale * test_support::heston_sum_squared_returns(p, t.times, kR, 0.0);
            EXPECT_NEAR(fair, oracle, kVarianceAgreement * oracle);
            return kVarianceNotional * std::exp(-kR * t.T) * (fair - kVolStrike * kVolStrike);
        }
    } // namespace

    TEST(VolDerivativesEngines, HestonVarianceSwapScriptedOnBroadieJain)
    {
        // Broadie-Jain's SV parameters, monthly, weekly and daily schedules,
        // in two parts (#733; three 200,000-path runs at daily steps took
        // 143 s of the CI's CPU until then):
        //
        // 1. QE at daily steps prices the exact discrete strike. The scheme's
        //    expectation comes without noise from the backward recursion of
        //    support/qe_variance_swap_oracle.hpp (Andersen 2008's QE-M step,
        //    `andersen-2008-heston-qe`, through the library's
        //    qe_variance_step, on the grid price_by_script prices: daily
        //    steps, halved). The test asked the Monte Carlo for this within 3
        //    of its standard errors at 200,000 paths, 0.972, 0.0799 and
        //    0.0133 on the three schedules (measured 2026-12-17): the same
        //    bound now holds without noise, and the scheme is low, as on the
        //    monthly ladder below. Measured: 0.0177, 0.00455 and 0.00054
        //    below the exact strike.
        // 2. The script route runs that scheme on each schedule: its Monte
        //    Carlo within 3 standard errors of the recursion at the same
        //    steps. The recursion holds at any step, so the monthly and
        //    weekly swaps step on their own dates (12 and 52 a year), where a
        //    path costs about 1 / 21 and 1 / 5 of a daily one; the daily swap
        //    needs daily steps, on 65,536 paths (16 Sobol batches of 4,096; the
        //    route rounds a batch up to a power of two, so 200,000 paths
        //    ran 262,144). Standard errors measured: 0.59 and 0.071 (below
        //    the daily-step runs' 0.97 and 0.080 at 200,000 paths), 0.043 on
        //    the daily one (0.037 at 131,072 paths for twice the time, 0.0133
        //    before: the price of the time;
        //    BlackScholesVarianceSwapMonteCarloOnItsSchedule holds that
        //    template at 200,000 paths against its exact value too).
        struct Row
        {
            const char *id;
            double se_200k; ///< the former runs' standard error, daily steps
            double engine_steps;
            int paths;
        };
        const test_support::QeOracleGrid coarse{200, 32, 24}, fine{400, 48, 32};
        for (const Row row : {Row{"variance_swap_1m_1y", 0.972, 12.0, 200000},
                              Row{"variance_swap_1w_1y", 0.0799, 52.0, 200000},
                              Row{"variance_swap_1d_1y", 0.0133, 252.0, 65536}})
        {
            const TemplateSwap t = template_swap(row.id);
            const double exact = heston_variance_exact(kSV, t);
            const double df = std::exp(-kR * t.T);
            auto scheme_npv = [&](double steps, const test_support::QeOracleGrid &grid)
            {
                // the grid price_by_script reads its price on: every step halved
                const TimeLine priced = refine_steps(add_monitoring_steps(t.times, 1.0 / steps), 2);
                const auto o = test_support::qe_sum_squared_returns(kSV, t.times, priced, kR, 0.0, grid);
                EXPECT_NEAR(o.surrogate_grid, o.surrogate_exact, 1e-12 * o.surrogate_exact) << row.id << " " << steps;
                return kVarianceNotional * df * (t.scale * o.qe - kVolStrike * kVolStrike);
            };
            const std::string name = std::string("heston_varswap_script_") + row.id;

            // 1. The scheme at daily steps against the exact strike.
            const double daily = scheme_npv(252.0, coarse);
            if (row.engine_steps == 12.0)
            {
                // The recursion's own convergence where the swap's variance is
                // largest: a finer V grid and more quadrature nodes move it by
                // 5e-11 (measured), far below the bias it measures.
                const double daily_fine = scheme_npv(252.0, fine);
                record_margin(name + "_oracle_grid", daily, daily_fine, 1e-12 * std::abs(daily_fine));
                EXPECT_NEAR(daily, daily_fine, 1e-12 * std::abs(daily_fine)) << row.id;
            }
            record_margin(name + "_qe_daily", daily, exact, 3.0 * row.se_200k);
            EXPECT_GT(exact - daily, 0.0) << row.id << ": QE low on E[realised variance]";
            EXPECT_LT(exact - daily, 3.0 * row.se_200k) << row.id;

            // 2. The script route's Monte Carlo against the recursion.
            const double scheme = row.engine_steps == 252.0 ? daily : scheme_npv(row.engine_steps, coarse);
            const auto mc = scripted_heston_variance(kSV, t, row.engine_steps, row.paths,
                                                     31 + static_cast<int>(t.times.size()));
            record_margin(name, mc.npv, scheme, 3.0 * mc.mc_std_error, mc.mc_std_error);
            EXPECT_NEAR(mc.npv, scheme, 3.0 * mc.mc_std_error) << name;
        }
    }

    // HestonVarianceSwapScriptedOnBroadieJain's daily row at the resolution it
    // had before #733: the script route's Monte Carlo at daily steps on
    // 200,000 paths (standard error 0.0133, against 0.043 at 65,536 paths on
    // CI), within 3 standard errors of the scheme's recursion. Label `long`:
    // not run by the CI, run by scripts/test_affected.py --pr (maintainer,
    // 2026-12-17).
    TEST(VolDerivativesEnginesLong, HestonDailyVarianceSwapScriptedAtFullResolution)
    {
        const TemplateSwap t = template_swap("variance_swap_1d_1y");
        const double df = std::exp(-kR * t.T);
        const TimeLine priced = refine_steps(add_monitoring_steps(t.times, 1.0 / 252.0), 2);
        const auto o =
            test_support::qe_sum_squared_returns(kSV, t.times, priced, kR, 0.0, test_support::QeOracleGrid{200, 32, 24});
        const double scheme = kVarianceNotional * df * (t.scale * o.qe - kVolStrike * kVolStrike);
        const auto mc = scripted_heston_variance(kSV, t, 252.0, 200000, 31 + static_cast<int>(t.times.size()));
        std::cout << "[varswap] daily, 200,000 paths: " << mc.npv << " +- " << mc.mc_std_error << ", scheme " << scheme
                  << "\n";
        EXPECT_NEAR(mc.npv, scheme, 3.0 * mc.mc_std_error);
        EXPECT_LT(mc.mc_std_error, 0.02); // the resolution this test keeps
    }

    TEST(VolDerivativesEngines, HestonQeTimeStepBiasOnAMonthlyVarianceSwap)
    {
        // QE's step bias on E[realised variance], monthly schedule (#505).
        // The scheme's own expectation comes without Monte Carlo noise from
        // the backward recursion of support/qe_variance_swap_oracle.hpp
        // (Andersen 2008's QE-M step, `andersen-2008-heston-qe`, through the
        // library's qe_variance_step, on the grid price_by_script prices),
        // so the whole ladder of steps costs a few seconds where four runs
        // of 4 million paths took 1023 to 1125 s on the CI's CPU (#726). A
        // Monte Carlo of the engine itself then checks the recursion within
        // its standard error, at the step where the bias is largest.
        //
        // Measured 2026-12-17 (exact - scheme, in the template's price; per
        // unit of the sum of squared returns, divide by 10,000 x 21 x the
        // discount factor, 2.034e5): 1.783 at 16 steps a year, 0.832 at 32,
        // 0.2335 at 64 (the site's: 8.6e-5 of the price), 0.0664 at 128,
        // 0.0177 at 252. The 4-million-path runs read 1.03e-5, 4.6e-6 to
        // 4.9e-6, 1.3e-6 to 1.4e-6 and 2e-7 to 3.4e-7 per unit (#505, on
        // the GPU tree then). The engine on the CPU today, 4 million paths:
        // 1.830 +- 0.059 and 1.789 +- 0.052 at 16 (seeds 7 and 8), 0.310 +-
        // 0.075 at 64 (seed 7), against the recursion's 1.783 and 0.2335. The bias falls by 2.1, 3.6, 3.5 and 3.8
        // from one step to the next: second order in the end (Var(ln S' |
        // V) is off by dt^3 a step, WP 34 § 10), not the first order the
        // Monte Carlo alone suggested.
        const TemplateSwap s = template_swap("variance_swap_1m_1y");
        const double exact = heston_variance_exact(kSV, s);
        const double df = std::exp(-kR * s.T);
        auto scheme_npv = [&](double steps, const test_support::QeOracleGrid &grid)
        {
            // price_by_script prices every step halved (its bias estimate,
            // WP 26 § 9.4): the grid its price is read on
            const TimeLine priced = refine_steps(add_monitoring_steps(s.times, 1.0 / steps), 2);
            const auto o = test_support::qe_sum_squared_returns(kSV, s.times, priced, kR, 0.0, grid);
            // The machinery on the affine surrogate: its closed form and the
            // grid agree to rounding (measured 1.7e-13 relative at 504 steps).
            EXPECT_NEAR(o.surrogate_grid, o.surrogate_exact, 1e-12 * o.surrogate_exact) << steps;
            return kVarianceNotional * df * (s.scale * o.qe - kVolStrike * kVolStrike);
        };
        // The recursion's own convergence, at the site's 64 steps: doubling
        // the V grid and adding quadrature nodes moves the price by 6e-14
        // relative (measured), so 1e-11 leaves every bias below exact to
        // 1e-7 of itself.
        const test_support::QeOracleGrid coarse{200, 32, 24}, fine{400, 48, 32};
        const double at64 = scheme_npv(64.0, coarse);
        const double at64_fine = scheme_npv(64.0, fine);
        record_margin("heston_qe_oracle_grid_steps64", at64, at64_fine, 1e-11 * std::abs(at64_fine));
        EXPECT_NEAR(at64, at64_fine, 1e-11 * std::abs(at64_fine));

        std::map<int, double> bias;
        double previous = 1e300;
        for (const int steps : {16, 32, 64, 128, 252})
        {
            const double scheme = steps == 64 ? at64 : scheme_npv(steps, coarse);
            bias[steps] = exact - scheme;
            record_margin("heston_qe_bias_steps" + std::to_string(steps), scheme, exact, std::abs(exact));
            EXPECT_GT(bias[steps], 0.0) << steps; // low
            EXPECT_LT(bias[steps], previous) << steps;
            previous = bias[steps];
        }
        // Faster than first order between 64 and 252: a first-order bias
        // would fall by 252 / 64 = 3.9, a second-order one by 15.5.
        EXPECT_GT(bias[64] / bias[252], 252.0 / 64.0) << "the bias falls no faster than the step";

        // The engine at 16 steps a year (the largest bias), seed 7: 600,000
        // paths put its standard error at 0.29 (Sobol), the bias 6 of them
        // away. About 8 s of the test's 12 (price_by_script runs the halved
        // and the unhalved grid).
        constexpr int kPaths = 600000;
        const auto mc = scripted_heston_variance(kSV, s, 16.0, kPaths, 7);
        const double scheme16 = exact - bias[16];
        record_margin("heston_qe_engine_vs_recursion_steps16", mc.npv, scheme16, 3.0 * mc.mc_std_error,
                      mc.mc_std_error);
        EXPECT_NEAR(mc.npv, scheme16, 3.0 * mc.mc_std_error) << "the engine against the recursion";
        EXPECT_GT(exact - mc.npv, 2.0 * mc.mc_std_error) << "the engine's own bias, measurably low";
        // Zero at 252: below 3 standard errors of the 4-million-path run
        // that pinned it, 0.052 at the least (measured above, seed 8; the
        // step barely moves it).
        constexpr double kSe4m = 0.052;
        record_margin("heston_qe_bias_steps252_vs_4m_paths", exact - bias[252], exact, 3.0 * kSe4m, kSe4m);
        EXPECT_LT(bias[252], 3.0 * kSe4m);
    }

    // ── the analytic engines off the paper's grid (#506) ───────────────────

    TEST(VolDerivativesEngines, AnalyticEnginesAgainstTheOracleWithADividendAndAnUnevenSchedule)
    {
        // Every model, a dividend, an uneven schedule, a Feller-breaking
        // Heston and the library's 1 / T: the engines against the oracle's
        // independent routes (its Gauss-Legendre moments of v, its Laplace
        // quadrature).
        const std::vector<double> uneven{0.05, 0.3, 0.31, 0.9, 1.4, 2.0};
        const HestonSV rough{0.09, 1.5, 0.04, 0.9, -0.3};
        const LogJumps jumps{0.8, -0.05, 0.2};
        const double r = 0.05, q = 0.02, T = 2.0, sc = 1.0 / T;
        struct Case
        {
            const char *id;
            double ours, oracle;
            bool volatility;
        };
        const Case cases[] = {
            {"heston_var_uneven", sv_engine(kVar, rough, T, uneven, 0.0, r, q),
             sc * test_support::heston_sum_squared_returns(rough, uneven, r, q), false},
            {"bates_var_uneven", sv_engine(kVar, rough, T, uneven, 0.0, r, q, jumps),
             sc * test_support::heston_sum_squared_returns(rough, uneven, r, q, jumps), false},
            {"merton_var_uneven", merton_engine(kVar, 0.3, jumps, T, uneven, 0.0, r, q),
             sc * test_support::bs_sum_squared_returns(0.3, uneven, r, q, jumps), false},
            {"bates_var_continuous", sv_engine(kVar, rough, T, {}, 0.0, r, q, jumps),
             test_support::continuous_variance_strike(rough, T, jumps), false},
            {"merton_vol_uneven", merton_engine(kVol, 0.3, jumps, T, uneven, 0.0, r, q),
             test_support::bs_discrete_volatility_strike(0.3, uneven, r, q, sc, jumps), true},
            {"bs_vol_uneven", bs_engine(kVol, 0.3, T, uneven, 0.0, r, q),
             test_support::bs_discrete_volatility_strike(0.3, uneven, r, q, sc), true},
            {"heston_vol_continuous", sv_engine(kVol, rough, T, {}, 0.0, r, q),
             test_support::heston_continuous_volatility_strike(rough, T), true},
            {"bates_vol_continuous", sv_engine(kVol, rough, T, {}, 0.0, r, q, jumps),
             test_support::heston_continuous_volatility_strike(rough, T, jumps), true},
            {"merton_vol_continuous", merton_engine(kVol, 0.3, jumps, T, {}, 0.0, r, q),
             test_support::merton_continuous_volatility_strike(0.3, T, jumps), true},
        };
        for (const Case &c : cases)
        {
            const double tol = (c.volatility ? kVolatilityAgreement : kVarianceAgreement) * c.oracle;
            record_margin(std::string("engine_vs_oracle_") + c.id, c.ours, c.oracle, tol);
            EXPECT_NEAR(c.ours, c.oracle, tol) << c.id;
        }
        // The Merton case at 40 digits (mpmath, the same transform):
        EXPECT_NEAR(merton_engine(kVol, 0.3, jumps, T, uneven, 0.0, r, q), 0.32820076070460213, 1e-14);
        // A volatility swap is below the root of the variance swap (Jensen),
        // and a flat Black-Scholes vol has the continuous strike sigma.
        EXPECT_LT(sv_engine(kVol, rough, T, {}, 0.0, r, q), std::sqrt(sv_engine(kVar, rough, T, {}, 0.0, r, q)));
        EXPECT_NEAR(bs_engine(kVol, 0.3, T, {}, 0.0, r, q), 0.3, 1e-14);
    }

    TEST(VolDerivativesEngines, AnalyticEnginesRefuseWhatTheyDoNotPrice)
    {
        // A discrete volatility swap under stochastic variance has no
        // transform here (Monte Carlo prices it); Heston has no jumps.
        EXPECT_THROW(sv_engine(kVol, kSV, 1.0, equal_times(12, 1.0), 0.0), UnsupportedInstrument);
        RealisedVarianceHestonInput in{};
        in.spot = 100.0;
        in.rate = kR;
        in.heston = HestonParams{kSV.v0, kSV.kappa, kSV.theta, kSV.xi, kSV.rho};
        in.jump_intensity = 0.1;
        in.maturity = 1.0;
        in.strike = 0.04;
        EXPECT_THROW(default_registry().price({kVar, ModelKind::Heston, EngineKind::Analytic, in}), InvalidInput);
        EXPECT_NO_THROW(default_registry().price({kVar, ModelKind::Bates, EngineKind::Analytic, in}));
        in.heston.xi = 0.0;
        EXPECT_THROW(default_registry().price({kVar, ModelKind::Bates, EngineKind::Analytic, in}), InvalidInput);
    }

    TEST(VolDerivativesEngines, MertonSwapsMonteCarloOnTheTemplatesAgainstTheEngine)
    {
        // The jump models on the Monte Carlo route: the library's variance
        // and volatility swap scripts under MertonJumpDiffusionSimModel (an
        // exact simulation on the event dates), against the Merton engine on
        // the template's schedule and 252 / n.
        const double sigma = 0.2, r = 0.03, q = 0.01;
        const LogJumps j{1.5, -0.08, 0.12};
        int seed = 41;
        for (const char *id : {"variance_swap_1m_1y", "volatility_swap_1m_1y"})
        {
            const TemplateSwap t = template_swap(id);
            const bool variance = std::string(id).rfind("variance", 0) == 0;
            const double fair = merton_engine(variance ? kVar : kVol, sigma, j, t.T, t.times, t.scale, r, q);
            const double oracle = variance
                                      ? t.scale * test_support::bs_sum_squared_returns(sigma, t.times, r, q, j)
                                      : test_support::bs_discrete_volatility_strike(sigma, t.times, r, q, t.scale, j);
            EXPECT_NEAR(fair, oracle, (variance ? kVarianceAgreement : kVolatilityAgreement) * oracle) << id;
            const double exact = std::exp(-r * t.T) * (variance ? kVarianceNotional * (fair - kVolStrike * kVolStrike)
                                                                : kVegaNotional * (fair - kVolStrike));
            const ValuationContext ctx{t.c.valuation};
            scripting::ScriptModelSpec spot;
            spot.spot = 100.0;
            const ScriptedProduct<Real> product(t.c.script, ctx, {}, library_test::fixed_today(t.c.valuation, spot));
            MertonJumpDiffusionSimModel<Real> model(100.0, r, q, sigma, j.lambda, j.a, j.b);
            const auto mc = simulate_script(product, model, library_test::paths(200000, seed++));
            const double v = library_test::npv(mc), se = library_test::std_error(mc);
            record_margin(std::string("merton_mc_") + id, v, exact, 3.0 * se, se);
            EXPECT_NEAR(v, exact, 3.0 * se) << id;
        }
    }
} // namespace quantModeling
