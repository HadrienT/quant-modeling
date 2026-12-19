// Grzelak & Oosterlee's two affine approximations of Heston-Hull-White,
// H1-HW (sqrt(v) replaced by its mean) and H2-HW (by a Gaussian process with
// its first two moments), against the Monte-Carlo model they approximate
// (models/hybrid/heston_hull_white_sim_model.hpp), issue #664.
//
//     build/qm_heston_hull_white_h2 [mode=all] [log2 paths=22] [threads=8] [surface file, mode site]
//
// mode: `mesh` (H2-HW's own convergence in its mesh), `cost` (time per
// characteristic-function evaluation and per calibration), `table41`
// (Grzelak-Oosterlee 2011 Table 4.1), `benchop` (BENCHOP-SLV problem 3 with
// the rates correlations), `spy` (SPY's Heston fit, the historical
// rho_{S,r}, rho_{v,r} in {-0.5, 0, 0.5}, xi in {0.5, 1}), `batch11` (the
// case the H1-HW test of #616 measured), or `all`; `site` (not in `all`)
// fits a dumped site surface by H1-HW and by the linear stand-in (#714).
// The lines also carry the linear stand-in's error (H1L, issue 714) and the
// exact route's (E, issue 769).
// `fit` times the calibration alone on a dumped surface.
//
// Each Monte-Carlo line prints the price and its standard error, then the
// implied-vol error of each approximation against the Monte Carlo in basis
// points, beside the Monte Carlo's own standard error in implied vol.

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_exact.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_h1.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/heston_calibration.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    const Date kToday = Date::from_iso("2024-06-03");
    int g_log2_paths = 22;
    unsigned g_threads = 8;

    double vasicek_zcb(double a, double b, double sigma, double r0, double T)
    {
        const double B = (1.0 - std::exp(-a * T)) / a;
        const double lnA = (b - sigma * sigma / (2.0 * a * a)) * (B - T) - sigma * sigma * B * B / (4.0 * a);
        return std::exp(lnA - B * r0);
    }

    /// One Heston-Hull-White market: the Heston parameters, the rates, the
    /// curve (zero-coupon prices on quarterly pillars) and the dividend yield.
    struct Case
    {
        std::string name;
        double spot = 100.0, dividend = 0.0;
        HestonParams heston;
        HullWhiteRatesForEquity rates;
        std::vector<double> curve_t, curve_df;

        double discount(double T) const
        {
            // log-linear between pillars (the cases' pillars include every maturity used)
            for (std::size_t i = 0; i < curve_t.size(); ++i)
                if (std::abs(curve_t[i] - T) < 1e-9)
                    return curve_df[i];
            std::fprintf(stderr, "no pillar at %g\n", T);
            std::exit(2);
        }
    };

    Case vasicek_case(std::string name, double a, double b, double sigma, double r0)
    {
        Case c;
        c.name = std::move(name);
        c.rates.mean_reversion = a;
        c.rates.sigma = sigma;
        for (int i = 1; i <= 80; ++i)
        {
            c.curve_t.push_back(0.25 * i);
            c.curve_df.push_back(vasicek_zcb(a, b, sigma, r0, 0.25 * i));
        }
        return c;
    }

    Case flat_case(std::string name, double rate)
    {
        Case c;
        c.name = std::move(name);
        for (int i = 1; i <= 80; ++i)
        {
            c.curve_t.push_back(0.25 * i);
            c.curve_df.push_back(std::exp(-rate * 0.25 * i));
        }
        return c;
    }

    scripting::ScriptModelSpec spec_of(const Case &c, double max_dt)
    {
        scripting::ScriptModelSpec s;
        s.model = "heston_hull_white";
        s.spot = c.spot;
        s.dividend = c.dividend;
        s.heston = c.heston;
        s.hw_mean_reversion = c.rates.mean_reversion;
        s.hw_sigma = c.rates.sigma;
        s.hw_rho = c.rates.rho_spot;
        s.hw_rho_variance = c.rates.rho_variance;
        s.curve_times = c.curve_t;
        s.curve_dfs = c.curve_df;
        s.max_dt = max_dt;
        return s;
    }

    struct McPrice
    {
        double price, se;
    };

    /// The out-of-the-money option (put below the forward, call above) by the Monte-Carlo model.
    McPrice mc_otm(const Case &c, double T, double K, bool call, double max_dt, unsigned long seed = 3)
    {
        const Date end = kToday + static_cast<int>(std::lround(T * 365.0));
        const std::string script = end.to_iso() + "\n    pays max(" +
                                   (call ? "spot() - " + std::to_string(K) : std::to_string(K) + " - spot()") +
                                   ", 0)\n";
        ScriptedProduct<Real> product(script, ValuationContext{kToday});
        auto model = scripting::make_script_model<Real>(spec_of(c, max_dt));
        PricingSettings s;
        s.mc_paths = 1 << g_log2_paths;
        s.mc_seed = seed;
        s.mc_control_variate = true;
        ThreadPool pool;
        pool.start(g_threads - 1);
        const auto r = simulate<Real>(product, *model, s, &pool);
        return {r.npv(), r.std_error()};
    }

    double years_of(double T)
    {
        // the script's maturity is a date: kToday + round(365 T) days
        return std::lround(T * 365.0) / 365.0;
    }

    struct Row
    {
        double K, mc, mc_se, iv_mc, iv_se_bp, h1_bp, h2_bp, h1, h2, hl_bp, e_bp;
    };

    /// MC, H1-HW and H2-HW on one maturity and a few strikes (K / F).
    std::vector<Row> compare(const Case &c, double T_in, const std::vector<double> &moneyness, double max_dt,
                             bool absolute_strikes = false)
    {
        const double T = years_of(T_in);
        const double P = c.discount(T_in);
        const double F = c.spot * std::exp(-c.dividend * T) / P;
        std::vector<double> strikes;
        for (double m : moneyness)
            strikes.push_back(absolute_strikes ? m : F * m);
        auto r1 = c.rates, r2 = c.rates;
        r1.approximation = HestonHullWhiteApproximation::H1;
        r2.approximation = HestonHullWhiteApproximation::H2;
        // A characteristic function has |phi(u)| <= 1: the first u where
        // H2-HW's exceeds it (its Gaussian stand-in for sqrt(v) is not a
        // distribution of the model, see heston_hull_white_h1.hpp).
        double u_star = -1.0;
        {
            const H2HWCharacteristicFunction phi2(c.heston, r2, T);
            for (double u = 0.25; u <= 400.0; u += 0.25)
                if (!(std::abs(phi2(u)) <= 1.0 + 1e-12))
                {
                    u_star = u;
                    break;
                }
        }
        std::printf("  %-34s T=%5.2f: H2-HW |phi(u)| > 1 from u = %s\n", c.name.c_str(), T,
                    u_star < 0 ? "never below 400" : std::to_string(u_star).c_str());
        const auto h1 = h1hw_cos_prices(F, strikes, T, P, c.heston, r1, true);
        const auto h2 = h2hw_cos_prices(F, strikes, T, P, c.heston, r2, true);
        const auto hl = h1linear_hw_cos_prices(F, strikes, T, P, c.heston, c.rates, true);
        const auto he = hhw_exact_cos_prices(F, strikes, T, P, c.heston, c.rates, true);
        std::vector<Row> rows;
        for (std::size_t k = 0; k < strikes.size(); ++k)
        {
            const double K = strikes[k];
            const bool call = K >= F;
            const McPrice m = mc_otm(c, T_in, K, call, max_dt);
            const double mc_call = call ? m.price : m.price + P * (F - K);
            const double iv = black76_implied_vol(mc_call, F, K, T, P);
            const double vega = black76_vega(F, K, T, iv, P);
            Row row{K,
                    mc_call,
                    m.se,
                    iv,
                    1e4 * m.se / vega,
                    1e4 * (black76_implied_vol(h1[k], F, K, T, P) - iv),
                    1e4 * (black76_implied_vol(h2[k], F, K, T, P) - iv),
                    h1[k],
                    h2[k],
                    1e4 * (black76_implied_vol(hl[k], F, K, T, P) - iv),
                    1e4 * (black76_implied_vol(he[k], F, K, T, P) - iv)};
            std::printf("  %-34s T=%5.2f K=%8.3f  MC %10.5f +- %.5f  iv %.4f (se %5.2f bp)  H1 %+7.2f bp  H2 %+7.2f bp"
                        "  H2-H1 %+7.2f bp  H1L %+7.2f bp  E %+7.2f bp\n",
                        c.name.c_str(), T, K, mc_call, m.se, iv, row.iv_se_bp, row.h1_bp, row.h2_bp,
                        row.h2_bp - row.h1_bp, row.hl_bp, row.e_bp);
            std::fflush(stdout);
            rows.push_back(row);
        }
        return rows;
    }

    void mesh()
    {
        std::printf("== H2-HW mesh convergence (price at n intervals minus n = 4096, relative)\n");
        struct M
        {
            const char *name;
            HestonParams h;
            HullWhiteRatesForEquity r;
            double T, F, P;
        };
        const double P3 = vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0);
        const M ms[] = {
            {"BENCHOP 3, rho_sr -0.5, rho_vr 0.5", {0.04, 0.5, 0.04, 1.0, -0.9}, {0.08, 0.09, -0.5, 0.5}, 10.0, 100.0 / P3, P3},
            {"Table 4.1, rho_xr 0.8", {0.06, 1.2, 0.06, 0.5, -0.3}, {1.2, 0.05, 0.8, 0.0}, 10.0, 100.0 / vasicek_zcb(1.2, 0.04, 0.05, 0.04, 10.0), vasicek_zcb(1.2, 0.04, 0.05, 0.04, 10.0)},
            {"SPY xi 1, rho_vr 0.5, T 1", {0.0485, 3.31, 0.0374, 1.0, -0.65}, {0.03, 0.01, 0.278, 0.5}, 1.0, 100.0 * std::exp(0.028), std::exp(-0.04)},
        };
        for (const M &m : ms)
        {
            std::vector<double> K{0.5 * m.F, m.F, 2.0 * m.F};
            auto price = [&](std::size_t n)
            {
                const H2HWCharacteristicFunction phi(m.h, m.r, m.T, n);
                return cos_prices([&phi](Real u)
                                  { return phi(u); }, m.F, K, m.P, true);
            };
            const auto ref = price(4096);
            std::printf("  %s\n", m.name);
            for (std::size_t n : {16, 32, 64, 128, 256, 512})
            {
                const auto p = price(n);
                std::printf("    n=%4zu", n);
                for (std::size_t k = 0; k < K.size(); ++k)
                    std::printf("  K/F=%.1f %+.2e", K[k] / m.F, (p[k] - ref[k]) / ref[k]);
                std::printf("\n");
            }
        }
    }

    template <class F>
    double seconds_per_call(F &&f, int reps)
    {
        double best = 1e30;
        for (int trial = 0; trial < 5; ++trial)
        {
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < reps; ++i)
                f(i);
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / reps;
            best = std::min(best, s);
        }
        return best;
    }

    void cost()
    {
        std::printf("== cost (min of 5 trials, one thread)\n");
        const HestonParams h{0.0485, 3.31, 0.0374, 1.0, -0.65};
        HullWhiteRatesForEquity r{0.03, 0.01, 0.278, 0.5, HestonHullWhiteApproximation::H1};
        volatile double sink = 0.0;
        for (const double T : {0.25, 2.0, 10.0})
        {
            const double t_heston = seconds_per_call([&](int i)
                                                     { sink = sink + std::real(heston_log_return_characteristic_function(0.01 * i, T, h)); }, 20000);
            const H1HWCharacteristicFunction c1(h, r, T);
            const H2HWCharacteristicFunction c2(h, r, T);
            const H1LinearHWCharacteristicFunction cl(h, r, T);
            const std::vector<double> block{0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5, 4.0}; // one SIMD block of the solver
            const double te = seconds_per_call([&](int)
                                               { sink = sink + std::real(hhw_exact_characteristic_function(block, h, r, T)[0]); }, 20);
            std::printf("  T=%5.2f exact route: per u %.2f us\n", T, 1e6 * te / 8.0);
            const double tl = seconds_per_call([&](int i)
                                               { sink = sink + std::real(cl(0.01 * i)); }, 20000);
            const double sl = seconds_per_call([&](int)
                                               { sink = sink + std::real(H1LinearHWCharacteristicFunction(h, r, T)(1.0)); }, 200);
            std::printf("  T=%5.2f linear stand-in: per u %.3f us, set-up %.1f us\n", T, 1e6 * tl, 1e6 * sl);
            const double t1 = seconds_per_call([&](int i)
                                               { sink = sink + std::real(c1(0.01 * i)); }, 20000);
            const double t2 = seconds_per_call([&](int i)
                                               { sink = sink + std::real(c2(0.01 * i)); }, 5000);
            const double s1 = seconds_per_call([&](int)
                                               { sink = sink + std::real(H1HWCharacteristicFunction(h, r, T)(1.0)); }, 200);
            const double s2 = seconds_per_call([&](int)
                                               { sink = sink + std::real(H2HWCharacteristicFunction(h, r, T)(1.0)); }, 50);
            std::printf("  T=%5.2f per u: Heston %.3f us, H1-HW %.3f us, H2-HW %.3f us (x%.1f H1); set-up: H1 %.1f us, "
                        "H2 %.1f us\n",
                        T, 1e6 * t_heston, 1e6 * t1, 1e6 * t2, t2 / t1, 1e6 * s1, 1e6 * s2);
        }
        // A whole calibration: a surface of 6 maturities x 5 strikes made by
        // H2-HW, fitted back by each approximation. #616's coupling case
        // (kappa 1.5, v0 = theta, xi 0.5, sigma_r 3 %), where H2-HW's
        // function stays a characteristic function: on SPY's fit at T = 10
        // it does not (|phi(u)| > 1 from u = 40) and the surface has no prices.
        const double spot = 100.0, rate = 0.04, dividend = 0.01;
        const HestonParams truth{0.04, 1.5, 0.04, 0.5, -0.5};
        r = {0.05, 0.03, 0.3, 0.0, HestonHullWhiteApproximation::H1};
        for (const double rho_vr : {0.0, 0.5})
        {
            r.rho_variance = rho_vr;
            auto r2 = r, rl = r, re = r;
            re.approximation = HestonHullWhiteApproximation::Exact;
            r2.approximation = HestonHullWhiteApproximation::H2;
            rl.approximation = HestonHullWhiteApproximation::H1Linear;
            std::vector<HestonCalibrationQuote> quotes;
            double t_linear = 0.0, t_exact = 0.0;
            bool priced = true;
            double t_surface[2] = {0.0, 0.0};
            for (const double T : {0.25, 0.5, 1.0, 2.0, 5.0, 10.0})
            {
                const double P = std::exp(-rate * T), F = spot * std::exp((rate - dividend) * T);
                std::vector<double> strikes;
                for (const double m : {-0.3, -0.15, 0.0, 0.15, 0.3})
                    strikes.push_back(F * std::exp(m * std::sqrt(T)));
                t_surface[0] += seconds_per_call([&](int)
                                                 { sink = sink + h1hw_cos_prices(F, strikes, T, P, truth, r, true)[0]; }, 20);
                t_linear += seconds_per_call([&](int)
                                             { sink = sink + h1linear_hw_cos_prices(F, strikes, T, P, truth, rl, true)[0]; }, 20);
                t_exact += seconds_per_call([&](int)
                                            { sink = sink + hhw_exact_cos_prices(F, strikes, T, P, truth, rl, true)[0]; }, 5);
                t_surface[1] += seconds_per_call([&](int)
                                                 { sink = sink + h2hw_cos_prices(F, strikes, T, P, truth, r2, true)[0]; }, 20);
                const auto calls = h2hw_cos_prices(F, strikes, T, P, truth, r2, true);
                for (std::size_t k = 0; k < strikes.size(); ++k)
                {
                    const double iv = black76_implied_vol(calls[k], F, strikes[k], T, P);
                    if (!(iv > 0.0))
                    {
                        std::printf("  rho_vr %+.1f: H2-HW gives no implied vol at T %g K %g (price %.6g, intrinsic %.6g)\n",
                                    rho_vr, T, strikes[k], calls[k], P * std::max(0.0, F - strikes[k]));
                        priced = false;
                    }
                    quotes.push_back({strikes[k], T, iv, 1.0});
                }
            }
            std::printf("  rho_vr %+.1f: the 30-quote surface priced once: H1-HW %.2f ms, H2-HW %.2f ms (x%.1f)\n", rho_vr,
                        1e3 * t_surface[0], 1e3 * t_surface[1], t_surface[1] / t_surface[0]);
            std::printf("  rho_vr %+.1f: the same surface by the linear stand-in: %.2f ms (x%.1f H1-HW)\n", rho_vr,
                        1e3 * t_linear, t_linear / t_surface[0]);
            std::printf("  rho_vr %+.1f: the same surface by the exact route: %.2f ms (x%.1f linear)\n", rho_vr,
                        1e3 * t_exact, t_exact / t_linear);
            if (!priced)
                continue;
            for (const auto &rr : {r, rl, re, r2})
            {
                double best = 1e30;
                HestonCalibration fit;
                for (int trial = 0; trial < 3; ++trial)
                {
                    const auto t0 = std::chrono::steady_clock::now();
                    fit = calibrate_heston_hull_white(quotes, spot, rate, dividend, rr);
                    best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
                }
                std::printf("  calibration rho_vr %+.1f by %s: %.3f s (min of 3, %zu starts, %zu LM iterations of the "
                            "winner), iv rmse %.2f bp, xi %.4f rho %.4f theta %.5f\n",
                            rho_vr,
                            rr.approximation == HestonHullWhiteApproximation::H2         ? "H2-HW"
                            : rr.approximation == HestonHullWhiteApproximation::H1Linear ? "H1-HW linear"
                            : rr.approximation == HestonHullWhiteApproximation::Exact    ? "exact"
                                                                                         : "H1-HW",
                            best,
                            fit.n_starts, fit.report.iterations, 1e4 * fit.iv_rmse, fit.params.xi, fit.params.rho,
                            fit.params.theta);
            }
        }
    }

    void table41()
    {
        // Grzelak & Oosterlee 2011, Table 4.1: kappa 1.2, sigma-bar 0.06,
        // gamma 0.5, Hull-White theta 0.04, lambda 1.2, eta 0.05, rho_{x,sigma}
        // -0.3, S0 100, sigma0 = sigma-bar, r0 0.04, tau = 10, strikes 40 to 260.
        std::printf("== Grzelak-Oosterlee Table 4.1 (relative error in %% of the MC price; theirs in brackets)\n");
        Case c = vasicek_case("Table 4.1", 1.2, 0.04, 0.05, 0.04);
        c.heston = {0.06, 1.2, 0.06, 0.5, -0.3};
        const double printed[2][2][4] = {{{0.003, 0.005, 0.008, 0.012}, {0.003, 0.006, 0.009, 0.014}},
                                         {{-0.006, -0.010, -0.021, -0.047}, {0.001, 0.003, 0.006, 0.010}}};
        int i = 0;
        for (const double rho : {0.2, 0.8})
        {
            c.rates.rho_spot = rho;
            c.name = "Table 4.1, rho_xr " + std::to_string(rho).substr(0, 3);
            const auto rows = compare(c, 10.0, {40.0, 100.0, 160.0, 260.0}, 1.0 / 48, true);
            for (std::size_t k = 0; k < rows.size(); ++k)
                std::printf("    K=%3.0f  H1 %+.3f %% [%+.3f]  H2 %+.3f %% [%+.3f]  (MC se %.3f %%)  H2-H1 %+.3f %% "
                            "[%+.3f]\n",
                            rows[k].K, 100.0 * (rows[k].h1 - rows[k].mc) / rows[k].mc, printed[i][0][k],
                            100.0 * (rows[k].h2 - rows[k].mc) / rows[k].mc, printed[i][1][k],
                            100.0 * rows[k].mc_se / rows[k].mc, 100.0 * (rows[k].h2 - rows[k].h1) / rows[k].mc,
                            printed[i][1][k] - printed[i][0][k]);
            ++i;
        }
    }

    void benchop()
    {
        std::printf("== BENCHOP-SLV problem 3 with rates correlations (rho_{S,v} = -0.9 admits only these pairs)\n");
        Case c = vasicek_case("", 0.08, 0.10, 0.09, 0.10);
        c.heston = {0.04, 0.5, 0.04, 1.0, -0.9};
        for (const auto &[rsr, rvr] : std::vector<std::pair<double, double>>{{-0.5, 0.5}, {0.5, -0.5}})
        {
            c.rates.rho_spot = rsr;
            c.rates.rho_variance = rvr;
            char buf[96];
            std::snprintf(buf, sizeof buf, "P3 rho_sr %+.1f rho_vr %+.1f", rsr, rvr);
            c.name = buf;
            compare(c, 10.0, {0.6, 1.0, 1.6}, 1.0 / 48);
        }
    }

    void spy()
    {
        // SPY's Heston fit of 2026-11-18 (benchmarks/heston_qe_bias.cpp) with
        // rho_{S,v} -0.65 (SPY's -0.70 leaves the PSD interval at rho_{v,r} =
        // 0.5), the API's default Hull-White (a 0.03, sigma 1 %) and SPY's
        // historical rho_{S,r} (0.278 on 2026-12-15: weekly SPY log returns
        // against weekly DGS5 changes over two years).
        std::printf("== SPY-like, historical rho_{S,r} = 0.278\n");
        Case c = flat_case("", 0.04);
        c.dividend = 0.012;
        c.rates = {0.03, 0.01, 0.278, 0.0};
        for (const double xi : {0.5, 1.0})
            for (const double rvr : {-0.5, 0.0, 0.5})
                for (const double T : {2.0, 10.0})
                {
                    c.heston = {0.0485, 3.31, 0.0374, xi, -0.65};
                    c.rates.rho_variance = rvr;
                    char buf[96];
                    std::snprintf(buf, sizeof buf, "SPY xi %.1f rho_vr %+.1f", xi, rvr);
                    c.name = buf;
                    const double w = std::sqrt(0.04 * T);
                    compare(c, T, {std::exp(-1.5 * w), 1.0, std::exp(1.5 * w)}, 1.0 / 48);
                }
    }

    void batch11()
    {
        // testHestonHullWhite.cpp's H1HwApproximatesTheVarianceRatesCoupling
        // on a flat 4 % curve: rho_{S,r} 0.3, sigma_r 3 %, a 0.05, T = 10.
        std::printf("== #616's coupling case, sigma_r 3 %%, rho_sr 0.3\n");
        Case c = flat_case("", 0.04);
        c.dividend = 0.01;
        for (const double xi : {0.5, 1.0})
            for (const double rvr : {-0.5, 0.5})
            {
                c.heston = {0.04, 1.5, 0.04, xi, -0.5};
                c.rates = {0.05, 0.03, 0.3, rvr};
                char buf[96];
                std::snprintf(buf, sizeof buf, "#616 xi %.1f rho_vr %+.1f", xi, rvr);
                c.name = buf;
                compare(c, 10.0, {0.6, 1.0, 1.6}, 1.0 / 48);
            }
    }

    const char *name_of(HestonHullWhiteApproximation a)
    {
        return a == HestonHullWhiteApproximation::H1         ? "H1-HW"
               : a == HestonHullWhiteApproximation::H1Linear ? "linear"
                                                             : "exact";
    }

    double price_by(HestonHullWhiteApproximation a, double F, double K, double T, double P, const HestonParams &h,
                    const HullWhiteRatesForEquity &r)
    {
        return a == HestonHullWhiteApproximation::H1         ? h1hw_cos_prices(F, {K}, T, P, h, r, true)[0]
               : a == HestonHullWhiteApproximation::H1Linear ? h1linear_hw_cos_prices(F, {K}, T, P, h, r, true)[0]
                                                             : hhw_exact_cos_prices(F, {K}, T, P, h, r, true)[0];
    }

    /// The site's calibration on a dumped surface (issue 714): `path` holds
    /// "spot rate dividend rho_sr n_quotes n_curve", then n_quotes lines
    /// "strike ttm iv" (api/app/stochastic_vol.heston_targets, chain_iv +
    /// eSSVI), then the curve (unused: the calibration's flat convention is
    /// kept for the Monte Carlo too, so the fit and the MC price alike).
    void site(const std::string &path)
    {
        std::ifstream in(path);
        double spot, rate, dividend, rho_sr;
        std::size_t nq, nc;
        in >> spot >> rate >> dividend >> rho_sr >> nq >> nc;
        std::vector<HestonCalibrationQuote> quotes(nq);
        for (auto &q : quotes)
            in >> q.strike >> q.ttm >> q.implied_vol;
        std::printf("== site surface %s: spot %.2f rate %.4f dividend %.4f rho_sr %.4f, %zu quotes\n", path.c_str(), spot,
                    rate, dividend, rho_sr, nq);
        Case c = flat_case("site", rate);
        c.spot = spot;
        c.dividend = dividend;
        const unsigned seeds[4] = {11, 12, 13, 14};
        const int log2_saved = g_log2_paths;
        std::map<std::pair<int, double>, std::vector<double>> atm; // (approximation, rho_vr) -> per seed
        for (const double rho_vr : {0.0, -0.29})
            for (const auto approx : {HestonHullWhiteApproximation::H1, HestonHullWhiteApproximation::H1Linear,
                                      HestonHullWhiteApproximation::Exact})
            {
                HullWhiteRatesForEquity r{0.03, 0.01, rho_sr, rho_vr, approx};
                const auto t0 = std::chrono::steady_clock::now();
                const HestonCalibration fit = calibrate_heston_hull_white(quotes, spot, rate, dividend, r);
                const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                const char *name = name_of(approx);
                std::printf("  rho_vr %+.2f %-6s: %.3f s, %zu LM iterations, iv rmse %.2f bp worst %.2f bp; v0 %.5f kappa "
                            "%.4f theta %.5f xi %.4f rho %.4f feller %d\n",
                            rho_vr, name, secs, fit.report.iterations, 1e4 * fit.iv_rmse, 1e4 * fit.iv_worst,
                            fit.params.v0, fit.params.kappa, fit.params.theta, fit.params.xi, fit.params.rho,
                            int(fit.feller));
                c.heston = fit.params;
                c.rates = r;
                // The fitted model's Monte Carlo against the quotes it was fitted
                // to: ATM and the wings of the longest maturity, ATM at ~1y.
                double T_long = 0.0, T_one = 0.0;
                for (const auto &q : quotes)
                {
                    T_long = std::max(T_long, q.ttm);
                    if (std::abs(q.ttm - 1.0) < std::abs(T_one - 1.0))
                        T_one = q.ttm;
                }
                for (const auto &q : quotes)
                {
                    if (q.ttm != T_long && q.ttm != T_one)
                        continue;
                    const double T = years_of(q.ttm), P = std::exp(-rate * T);
                    const double F = spot * std::exp((rate - dividend) * T);
                    const bool call = q.strike >= F;
                    g_log2_paths = 20;
                    const McPrice m = mc_otm(c, T, q.strike, call, 1.0 / 48);
                    const double mc_call = call ? m.price : m.price + P * (F - q.strike);
                    const double iv = black76_implied_vol(mc_call, F, q.strike, T, P);
                    const double se = m.se / black76_vega(F, q.strike, T, iv, P);
                    const double model = black76_implied_vol(price_by(approx, F, q.strike, T, P, fit.params, r), F,
                                                             q.strike, T, P);
                    // #746 item 2's criterion: within one standard error + 1 bp.
                    const bool met = std::abs(model - iv) <= se + 1e-4;
                    std::printf("    T=%.3f K/F=%.3f: MC iv - market %+7.2f bp (MC se %.2f bp), approximation - MC %+7.2f "
                                "bp%s\n",
                                q.ttm, q.strike / F, 1e4 * (iv - q.implied_vol), 1e4 * se, 1e4 * (model - iv),
                                met ? "" : "  > se + 1 bp");
                }
                // 1y ATM call (K = spot), four seeds of 2^18 paths for paired moves.
                g_log2_paths = 18;
                for (const unsigned seed : seeds)
                    atm[{int(approx), rho_vr}].push_back(mc_otm(c, 1.0, spot, true, 1.0 / 48, seed).price);
            }
        g_log2_paths = log2_saved;
        for (const auto approx : {HestonHullWhiteApproximation::H1, HestonHullWhiteApproximation::H1Linear,
                                  HestonHullWhiteApproximation::Exact})
        {
            const auto &a = atm[{int(approx), 0.0}], &b = atm[{int(approx), -0.29}];
            double mean = 0.0, var = 0.0, base = 0.0;
            for (std::size_t i = 0; i < a.size(); ++i)
            {
                mean += (b[i] - a[i]) / a.size();
                base += a[i] / a.size();
            }
            for (std::size_t i = 0; i < a.size(); ++i)
                var += (b[i] - a[i] - mean) * (b[i] - a[i] - mean) / (a.size() - 1);
            std::printf("  1y ATM call, refit at rho_vr -0.29 minus 0, %s fits: %+.4f (paired se %.4f, %.1f se) on %.4f\n",
                        name_of(approx), mean,
                        std::sqrt(var / a.size()), mean / std::sqrt(var / a.size()), base);
        }
        const auto &h1 = atm[{int(HestonHullWhiteApproximation::H1), 0.0}],
                   &hl = atm[{int(HestonHullWhiteApproximation::H1Linear), 0.0}];
        double mean = 0.0, var = 0.0;
        for (std::size_t i = 0; i < h1.size(); ++i)
            mean += (hl[i] - h1[i]) / h1.size();
        for (std::size_t i = 0; i < h1.size(); ++i)
            var += (hl[i] - h1[i] - mean) * (hl[i] - h1[i] - mean) / (h1.size() - 1);
        std::printf("  1y ATM call at rho_vr 0, linear fit minus H1-HW fit: %+.4f (paired se %.4f)\n", mean,
                    std::sqrt(var / h1.size()));
    }

    /// The site's calibration alone on a dumped surface (issue 746 item 3):
    /// wall time (min of three) and the fitted parameters at rho_vr = 0 and
    /// -0.29, every route, on the threads the process may use (run
    /// under taskset -c 0,1 for the API container's two CPUs).
    void fit(const std::string &path)
    {
        std::ifstream in(path);
        double spot, rate, dividend, rho_sr;
        std::size_t nq, nc;
        in >> spot >> rate >> dividend >> rho_sr >> nq >> nc;
        std::vector<HestonCalibrationQuote> quotes(nq);
        for (auto &q : quotes)
            in >> q.strike >> q.ttm >> q.implied_vol;
        std::printf("== fit %s: %zu quotes, rho_sr %.4f\n", path.c_str(), nq, rho_sr);
        for (const double rho_vr : {0.0, -0.29})
            for (const auto approx : {HestonHullWhiteApproximation::H1, HestonHullWhiteApproximation::H1Linear,
                                      HestonHullWhiteApproximation::Exact})
            {
                const HullWhiteRatesForEquity r{0.03, 0.01, rho_sr, rho_vr, approx};
                double best = 1e300;
                HestonCalibration f;
                for (int rep = 0; rep < 3; ++rep)
                {
                    const auto t0 = std::chrono::steady_clock::now();
                    f = calibrate_heston_hull_white(quotes, spot, rate, dividend, r);
                    best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
                }
                std::printf("rho_vr %+.2f %-6s: %.3f s, %zu it, rmse %.4f bp; v0 %.6f kappa %.5f theta %.6f xi %.5f rho "
                            "%.5f\n",
                            rho_vr, name_of(approx), best,
                            f.report.iterations, 1e4 * f.iv_rmse, f.params.v0, f.params.kappa, f.params.theta,
                            f.params.xi, f.params.rho);
            }
    }
} // namespace

int main(int argc, char **argv)
{
    const std::string mode = argc > 1 ? argv[1] : "all";
    if (argc > 2)
        g_log2_paths = std::atoi(argv[2]);
    if (argc > 3)
        g_threads = static_cast<unsigned>(std::max(1, std::atoi(argv[3])));
    std::printf("paths 2^%d, threads %u\n", g_log2_paths, g_threads);
    if (mode == "mesh" || mode == "all")
        mesh();
    if (mode == "cost" || mode == "all")
        cost();
    if (mode == "table41" || mode == "all")
        table41();
    if (mode == "benchop" || mode == "all")
        benchop();
    if (mode == "spy" || mode == "all")
        spy();
    if (mode == "batch11" || mode == "all")
        batch11();
    if (mode == "site" && argc > 4)
        site(argv[4]);
    if (mode == "fit" && argc > 4)
        fit(argv[4]);
    return 0;
}
