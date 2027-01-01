#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/analytic/curve_closed_forms.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

// WP 32 F6: Black-Scholes closed forms on a ForwardCurve, against the Monte
// Carlo on the same curve, their pillar risks against bumps, and the control
// variates that read them (blueprint/wp/32-forward-curve.md).

namespace quantModeling
{
    namespace
    {
        const double S0 = 100.0, kVol = 0.2, kDay = 1.0 / 365.0;

        /// The discrete geometric Asian under flat Black-Scholes, the scalar
        /// oracle: ln G is normal with mean ln S0 + (r - q - σ²/2) mean(t)
        /// and variance σ²/n² Σ_ij min(t_i, t_j) (Kemna & Vorst 1990).
        double geometric_asian_bs(double spot, double rate, double dividend, double vol, double strike, bool is_call,
                                  const std::vector<double> &times)
        {
            const double n = static_cast<double>(times.size());
            double mean_t = 0.0, sum_min = 0.0;
            for (double ti : times)
                mean_t += ti / n;
            for (double ti : times)
                for (double tj : times)
                    sum_min += std::min(ti, tj);
            const double mu = std::log(spot) + (rate - dividend - 0.5 * vol * vol) * mean_t;
            const double var = vol * vol * sum_min / (n * n);
            const double sd = std::sqrt(var);
            const double forward = std::exp(mu + 0.5 * var);
            const double df = std::exp(-rate * times.back());
            auto N = [](double x)
            { return 0.5 * std::erfc(-x / std::sqrt(2.0)); };
            if (!(sd > 0.0))
                return df * std::max(is_call ? forward - strike : strike - forward, 0.0);
            const double d1 = (mu - std::log(strike) + var) / sd;
            const double d2 = d1 - sd;
            return is_call ? df * (forward * N(d1) - strike * N(d2)) : df * (strike * N(-d2) - forward * N(-d1));
        }

        // testForwardCurveModels.cpp's SPX-like curve: a rate from 4.4 % to
        // 5.1 %, a 1.2 % yield, a cash dividend of 1.5 on day 91 as two
        // pillars a second apart.
        ForwardCurve market_curve()
        {
            const double tau = 91.0 * kDay, gap = kDay / 86400.0;
            const std::vector<Time> T{2.0 / 12, tau, tau + gap, 0.5, 1.0, 2.0};
            const std::vector<Real> r{0.044, 0.045, 0.045, 0.047, 0.050, 0.051};
            std::vector<Real> F, DF;
            for (std::size_t i = 0; i < T.size(); ++i)
            {
                const double fwd = S0 * std::exp((r[i] - 0.012) * T[i]);
                F.push_back(T[i] > tau ? fwd - 1.5 * std::exp((r[i] - 0.012) * (T[i] - tau)) : fwd);
                DF.push_back(std::exp(-r[i] * T[i]));
            }
            return ForwardCurve::from_pillars(S0, T, F, DF);
        }

        // One pillar bumped: its zero rate by h (DF and F together, as the
        // scalar rate), or its dividend yield by h (F alone).
        ForwardCurve bumped(const ForwardCurve &c, std::size_t j, bool rate, double h)
        {
            std::vector<Time> T = c.pillar_times();
            std::vector<Real> F, DF = c.discount_curve().pillar_discount_factors();
            for (const Real y : c.pillar_log_forwards())
                F.push_back(c.spot() * std::exp(y));
            if (rate)
            {
                DF[j] *= std::exp(-h * T[j]);
                F[j] *= std::exp(h * T[j]);
            }
            else
                F[j] *= std::exp(-h * T[j]);
            return ForwardCurve::from_pillars(c.spot(), T, F, DF);
        }

        using Pricer = std::function<CurveClosedForm(const ForwardCurve &)>;

        // Fixings on both sides of the dividend, one past the last pillar.
        const std::vector<Time> kFixings{30 * kDay, 61 * kDay, 91 * kDay, 92 * kDay, 146 * kDay, 800 * kDay};

        std::vector<std::pair<std::string, Pricer>> pricers()
        {
            const std::vector<Time> early(kFixings.begin(), kFixings.begin() + 5);
            return {
                {"call 0.4y", [](const ForwardCurve &c)
                 { return black_scholes_vanilla(c, kVol, 101.0, 0.4, true); }},
                {"put 2.5y", [](const ForwardCurve &c)
                 { return black_scholes_vanilla(c, kVol, 95.0, 2.5, false); }},
                {"digital 0.3y",
                 [](const ForwardCurve &c)
                 { return black_scholes_digital(c, kVol, 99.0, 0.3, true, 10.0); }},
                {"forward 1.5y", [](const ForwardCurve &c)
                 { return equity_forward(c, 98.0, 1.5); }},
                {"geometric Asian",
                 [](const ForwardCurve &c)
                 { return geometric_asian(c, kVol, 100.0, true, kFixings, 2.3); }},
                {"arithmetic Asian",
                 [early](const ForwardCurve &c)
                 { return arithmetic_asian_levy(c, kVol, 100.0, false, early, 0.45); }},
            };
        }

        // simulate_script under Black-Scholes on the curve.
        SimulationMCResult simulate_on(const ForwardCurve &c, ScriptedProduct<Real> &product, int paths = 400000)
        {
            scripting::ScriptModelSpec s;
            s.model = "black_scholes";
            s.spot = S0;
            s.vol = kVol;
            s.max_dt = 1.0 / 52.0;
            s.forward_curve = c;
            auto model = scripting::make_script_model<Real>(s);
            PricingSettings settings;
            settings.mc_paths = paths;
            return simulate_script(product, *model, settings);
        }

        const ValuationContext kCtx{Date::from_iso("2026-06-01")};
        double t_of(const char *iso)
        {
            return kCtx.t(Date::from_iso(iso));
        }
    } // namespace

    // A flat curve gives the scalar closed forms.
    TEST(CurveClosedForms, FlatCurveIsTheScalarFormula)
    {
        const double r = 0.045, q = 0.012, T = 1.3, K = 103.0;
        const ForwardCurve flat = ForwardCurve::flat(S0, r, q);
        const double F = S0 * std::exp((r - q) * T), DF = std::exp(-r * T);
        EXPECT_NEAR(black_scholes_vanilla(flat, kVol, K, T, true).price, black76_call_price(F, K, T, kVol, DF), 1e-12);
        EXPECT_NEAR(black_scholes_vanilla(flat, kVol, K, T, false).price,
                    black76_call_price(F, K, T, kVol, DF) - DF * (F - K), 1e-12);
        EXPECT_NEAR(geometric_asian(flat, kVol, K, true, kFixings, kFixings.back()).price,
                    geometric_asian_bs(S0, r, q, kVol, K, true, kFixings), 1e-12);
        // Call-put parity of the digitals: their sum is the zero coupon.
        EXPECT_NEAR(black_scholes_digital(flat, kVol, K, T, true, 1.0).price +
                        black_scholes_digital(flat, kVol, K, T, false, 1.0).price,
                    DF, 1e-14);
        EXPECT_TRUE(curve_pillar_risks(flat, black_scholes_vanilla(flat, kVol, K, T, true).sensitivity).empty());
    }

    // The closed forms on the curve are the Monte Carlo's on the curve; the
    // flat fit at the payment date misses those that read earlier dates.
    TEST(CurveClosedForms, ClosedFormsMatchTheMonteCarloOnTheCurve)
    {
        const ForwardCurve c = market_curve();
        const char *dates[] = {"2026-07-01", "2026-08-01", "2026-08-31", "2026-09-01", "2026-10-25"};
        std::vector<Time> t;
        for (const char *d : dates)
            t.push_back(t_of(d));
        const std::string n = std::to_string(t.size());
        auto asian = [&](bool geometric)
        {
            std::string s;
            for (std::size_t i = 0; i < t.size(); ++i)
            {
                s += (i == 0 ? "" : "\n") + std::string(dates[i]) + "\n";
                s += i == 0 ? "    acc = spot()\n    lacc = log(spot())\n"
                            : "    acc = acc + spot()\n    lacc = lacc + log(spot())\n";
            }
            return s + (geometric ? "    pays max(exp(lacc / " + n + ") - 100, 0)\n"
                                  : "    pays max(100 - acc / " + n + ", 0)\n");
        };
        struct Case
        {
            std::string script;
            double closed;
            double approx; // the closed form's own error (Levy's moment matching)
        };
        const Time T = t.back();
        const std::vector<Case> cases{
            {"2026-10-25\n    pays max(spot() - 101, 0)\n", black_scholes_vanilla(c, kVol, 101.0, T, true).price, 0},
            {"2026-10-25\n    if spot() < 99 then\n        pays 10\n    endIf\n", black_scholes_digital(c, kVol, 99.0, T, false, 10.0).price,
             0},
            {asian(true), geometric_asian(c, kVol, 100.0, true, t, T).price, 0},
            {asian(false), arithmetic_asian_levy(c, kVol, 100.0, false, t, T).price, 0.01},
        };
        for (const Case &k : cases)
        {
            ScriptedProduct<Real> product(k.script, kCtx);
            const SimulationMCResult r = simulate_on(c, product);
            EXPECT_NEAR(r.values[0], k.closed, 4.0 * r.std_errors[0] + k.approx) << k.script;
        }
        // The geometric Asian on the flat fit at T reads the wrong forwards
        // at its fixings before the dividend.
        const double r_T = -std::log(c.discount(T)) / T, q_T = r_T - std::log(c.forward(T) / S0) / T;
        EXPECT_GT(std::abs(geometric_asian_bs(S0, r_T, q_T, kVol, 100.0, true, t) -
                           geometric_asian(c, kVol, 100.0, true, t, T).price),
                  0.05);
    }

    // The risk to each pillar is the bumped pillar's, and the pillars sum
    // to the parallel rho and dividend risk, which the shifted curve gives.
    TEST(CurveClosedForms, PillarRisksMatchBumpsAndSumToTheParallelRisks)
    {
        const ForwardCurve c = market_curve();
        const std::size_t np = c.pillar_times().size();
        const double h = 1e-6;
        for (const auto &[name, price] : pricers())
        {
            const CurveClosedForm v = price(c);
            const std::vector<PillarRisk> risks = curve_pillar_risks(c, v.sensitivity);
            ASSERT_EQ(risks.size(), 2 * np) << name;
            double zero_sum = 0.0, div_sum = 0.0;
            for (std::size_t j = 0; j < np; ++j)
            {
                for (const bool rate : {true, false})
                {
                    const double fd =
                        (price(bumped(c, j, rate, h)).price - price(bumped(c, j, rate, -h)).price) / (2.0 * h);
                    const PillarRisk &p = risks[rate ? j : np + j];
                    EXPECT_NEAR(p.value, fd, 1e-6 * (1.0 + std::abs(fd))) << name << " " << p.label;
                    (rate ? zero_sum : div_sum) += p.value;
                }
            }
            const auto [rho, dq] = curve_parallel_risks(v.sensitivity);
            EXPECT_NEAR(zero_sum, rho, 1e-10 * (1.0 + std::abs(rho))) << name;
            EXPECT_NEAR(div_sum, dq, 1e-10 * (1.0 + std::abs(dq))) << name;
            const double rho_fd = (price(c.shifted(h, 0.0)).price - price(c.shifted(-h, 0.0)).price) / (2.0 * h);
            const double dq_fd = (price(c.shifted(0.0, h)).price - price(c.shifted(0.0, -h)).price) / (2.0 * h);
            EXPECT_NEAR(rho, rho_fd, 1e-6 * (1.0 + std::abs(rho))) << name;
            EXPECT_NEAR(dq, dq_fd, 1e-6 * (1.0 + std::abs(dq))) << name;
        }
        EXPECT_EQ(curve_pillar_risks(c, black_scholes_vanilla(c, kVol, 100.0, 0.4, true).sensitivity)[0].label,
                  "zero[0.1666666667]");
    }

    // controlPays on a curve: the engine's expectation of the control is the
    // curve's, so the controlled price stays on the closed form. The flat
    // fit at the payment's date would give the control at an earlier date
    // the wrong mean, and the price its bias.
    TEST(CurveClosedForms, ControlVariateMeanIsTheCurves)
    {
        const ForwardCurve c = market_curve();
        const Time t1 = t_of("2026-08-15"), t2 = t_of("2026-11-15");
        ScriptedProduct<Real> product(
            "2026-08-15\n    controlPays max(spot() - 100, 0) + 0.5 * spot() + 2\n\n"
            "2026-11-15\n    pays max(spot() - 101, 0)\n",
            kCtx);
        const std::optional<double> mean = product.black_scholes_control_mean({S0}, 0.0, {0.0}, {kVol}, &c);
        ASSERT_TRUE(mean);
        const double expected = black_scholes_vanilla(c, kVol, 100.0, t1, true).price +
                                0.5 * c.discount(t1) * c.forward(t1) + 2.0 * c.discount(t1);
        EXPECT_NEAR(*mean, expected, 1e-12);
        product.set_control_mean(mean);
        const SimulationMCResult r = simulate_on(c, product, 100000);
        const double closed = black_scholes_vanilla(c, kVol, 101.0, t2, true).price;
        EXPECT_NEAR(r.values[0], closed, 4.0 * r.std_errors[0]) << r.diagnostics;

        // The flat (r, q) fitted at t2, which the binding passed before F6.
        const double r2 = -std::log(c.discount(t2)) / t2, q2 = r2 - std::log(c.forward(t2) / S0) / t2;
        const double stale = *product.black_scholes_control_mean({S0}, r2, {q2}, {kVol});
        EXPECT_GT(std::abs(stale - expected), 10.0 * r.std_errors[0]);
        // ... and with it, the controlled price leaves the closed form.
        product.set_control_mean(stale);
        const SimulationMCResult biased = simulate_on(c, product, 100000);
        EXPECT_GT(std::abs(biased.values[0] - closed), 8.0 * biased.std_errors[0]) << biased.diagnostics;
        // Several assets on one curve have no closed form here.
        EXPECT_FALSE(product.black_scholes_control_mean({S0, S0}, 0.0, {0.0, 0.0}, {kVol, kVol}, &c));
    }

    TEST(CurveClosedForms, RefusesDegenerateInputs)
    {
        const ForwardCurve c = market_curve();
        EXPECT_THROW(black_scholes_vanilla(c, kVol, 100.0, 0.0, true), InvalidInput);
        EXPECT_THROW(geometric_asian(c, kVol, 100.0, true, {}, 1.0), InvalidInput);
        EXPECT_THROW(geometric_asian(c, kVol, 100.0, true, {0.5, 0.2}, 1.0), InvalidInput);
        EXPECT_THROW(arithmetic_asian_levy(c, kVol, 100.0, true, {0.5}, 0.2), InvalidInput);
    }

    // #380: a Heston European on the curve, the closed-form part of a
    // knock-in under Heston, and the derivatives the Price page sums with the
    // knock-out's Monte-Carlo risks.
    TEST(CurveClosedForms, HestonVanillaIsFangOosterleesValueOnAFlatCurve)
    {
        // Fang & Oosterlee (2008) section 5.2: S = K = 100, T = 1, r = q = 0,
        // kappa 1.5768, theta 0.0398, xi 0.5751, rho -0.5711, v0 0.0175;
        // their reference 5.785155434.
        const ForwardCurve c = ForwardCurve::flat(100.0, 0.0, 0.0);
        const HestonParams p{0.0175, 1.5768, 0.0398, 0.5751, -0.5711};
        EXPECT_NEAR(heston_vanilla(c, p, 100.0, 1.0, true).value.price, 5.785155434, 1e-9);
    }

    TEST(CurveClosedForms, HestonVanillaParityPillarsAndDerivatives)
    {
        const ForwardCurve c = market_curve();
        const HestonParams p{0.04, 1.2, 0.05, 0.6, -0.7};
        const double K = 95.0, T = 0.75;
        const HestonCurveClosedForm call = heston_vanilla(c, p, K, T, true, 3.0);
        const HestonCurveClosedForm put = heston_vanilla(c, p, K, T, false, 3.0);
        // parity on the curve: C - P = DF (F - K), units included
        EXPECT_NEAR(call.value.price - put.value.price, 3.0 * c.discount(T) * (c.forward(T) - K), 1e-9);
        // the parity's derivative in ln F is DF F, its second derivative too
        const double dfF = 3.0 * c.discount(T) * c.forward(T);
        EXPECT_NEAR(call.value.sensitivity.log_forward[0].second - put.value.sensitivity.log_forward[0].second, dfF,
                    1e-7 * dfF);
        EXPECT_NEAR(call.d2_log_forward - put.d2_log_forward, dfF, 1e-5 * dfF);
        for (int i = 0; i < 5; ++i)
            EXPECT_NEAR(call.d_params[i], put.d_params[i], 1e-7 * (1.0 + std::abs(put.d_params[i])));

        // each pillar's risk against a bump of that pillar, the price recomputed
        const auto pillars = curve_pillar_risks(c, put.value.sensitivity);
        const std::size_t nd = c.discount_curve().pillar_times().size();
        const double h = 1e-5;
        for (std::size_t k = 0; k < pillars.size(); ++k)
        {
            const bool rate = k < nd;
            const std::size_t j = rate ? k : k - nd;
            const double up = heston_vanilla(bumped(c, j, rate, h), p, K, T, false, 3.0).value.price;
            const double dn = heston_vanilla(bumped(c, j, rate, -h), p, K, T, false, 3.0).value.price;
            EXPECT_NEAR(pillars[k].value, (up - dn) / (2.0 * h), 1e-5 * (1.0 + std::abs(pillars[k].value)))
                << pillars[k].label;
        }

        // the parameters' derivatives against a central difference ten times
        // finer: the two steps agree to their truncation error, h^2 f''' / 6
        Real HestonParams::*const fields[5] = {&HestonParams::v0, &HestonParams::kappa, &HestonParams::theta,
                                               &HestonParams::xi, &HestonParams::rho};
        for (int i = 0; i < 5; ++i)
        {
            const double p0 = p.*fields[i], hh = i == 4 ? 1e-5 : 1e-5 * p0;
            HestonParams a = p, b = p;
            a.*fields[i] = p0 + hh;
            b.*fields[i] = p0 - hh;
            const double fine = (heston_vanilla(c, a, K, T, false, 3.0).value.price -
                                 heston_vanilla(c, b, K, T, false, 3.0).value.price) /
                                (2.0 * hh);
            EXPECT_NEAR(put.d_params[i], fine, 1e-5 * (1.0 + std::abs(fine))) << i;
        }
    }

    TEST(CurveClosedForms, HestonVanillaTendsToBlackScholesWithoutVolOfVol)
    {
        // v0 = theta and xi -> 0: a deterministic variance theta, Black-Scholes
        // at sqrt(theta); the gap is of order xi (the variance's spread).
        const ForwardCurve c = market_curve();
        const double theta = 0.04;
        for (const double xi : {1e-3, 1e-4})
        {
            const HestonParams p{theta, 2.0, theta, xi, -0.5};
            const double h = heston_vanilla(c, p, 105.0, 1.0, true).value.price;
            const double bs = black_scholes_vanilla(c, std::sqrt(theta), 105.0, 1.0, true).price;
            EXPECT_NEAR(h, bs, 50.0 * xi * bs) << xi;
        }
    }

    // The next two tests come from issue 1072: mistakes planted in the closed
    // forms that every other test let through.

    TEST(CurveClosedForms, EquityForwardAtANegativeRate)
    {
        // Without dividends the forward contract is S - K P(0, T), and P > 1
        // at a negative rate: no discount factor is capped at 1.
        const double strike = 95.0;
        for (const double r : {-0.03, -0.005, 0.0, 0.03})
        {
            const std::vector<Time> T{0.5, 1.0, 2.0};
            std::vector<Real> F, DF;
            for (const Time t : T)
            {
                F.push_back(S0 * std::exp(r * t));
                DF.push_back(std::exp(-r * t));
            }
            const ForwardCurve c = ForwardCurve::from_pillars(S0, T, F, DF);
            for (const Time t : {0.5, 1.3, 2.0})
            {
                const double df = std::exp(-r * t);
                EXPECT_NEAR(equity_forward(c, strike, t).price, S0 - strike * df, 1e-12 * S0) << "r=" << r << " T=" << t;
                // A put at the same rate: parity holds with the same factor.
                const double call = black_scholes_vanilla(c, kVol, strike, t, true).price;
                const double put = black_scholes_vanilla(c, kVol, strike, t, false).price;
                EXPECT_NEAR(call - put, S0 - strike * df, 1e-12 * S0) << "r=" << r << " T=" << t;
            }
        }
    }

    TEST(CurveClosedForms, LevyAsianMatchesTheTwoMomentsAtAnyVol)
    {
        // Levy (1992): a lognormal of the average's first two moments, the
        // moments summed here over the pairs of fixings. One fixing on the
        // payment date is the vanilla, exactly. The Monte Carlo above runs at
        // 20 % over a few months, where a covariance cut at its first order in
        // vol^2 t cannot be told from the exponential.
        const ForwardCurve c = market_curve();
        const double strike = 100.0;
        const auto N = [](double x)
        { return 0.5 * std::erfc(-x / std::sqrt(2.0)); };
        for (const double vol : {0.1, 0.3, 0.6, 1.0})
            for (const bool is_call : {true, false})
            {
                EXPECT_NEAR(arithmetic_asian_levy(c, vol, strike, is_call, {2.0}, 2.0).price,
                            black_scholes_vanilla(c, vol, strike, 2.0, is_call).price, 1e-11)
                    << "vol=" << vol << " call=" << is_call;

                const std::vector<Time> t{0.4, 0.9, 1.5, 2.0};
                const double n = static_cast<double>(t.size());
                double m1 = 0.0, m2 = 0.0;
                for (const Time a : t)
                {
                    m1 += c.forward(a) / n;
                    for (const Time b : t)
                        m2 += c.forward(a) * c.forward(b) * std::exp(vol * vol * std::min(a, b)) / (n * n);
                }
                const double sd = std::sqrt(std::log(m2 / (m1 * m1)));
                const double d1 = std::log(m1 / strike) / sd + 0.5 * sd, w = is_call ? 1.0 : -1.0;
                const double expected = c.discount(2.0) * w * (m1 * N(w * d1) - strike * N(w * (d1 - sd)));
                EXPECT_NEAR(arithmetic_asian_levy(c, vol, strike, is_call, t, 2.0).price, expected, 1e-11)
                    << "vol=" << vol << " call=" << is_call;
            }
    }
} // namespace quantModeling
