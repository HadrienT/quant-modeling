// Cash dividends in the 1D PDE (#566; blueprint/wp/33-pde.md §4.6, the
// cash-dividend lot): the spot drops by the amount D at the ex-date whatever
// its level, V(t-, S) = V(t+, max(S - D, 0)) (Haug, Haug & Lewis 2003;
// Vellekoop & Nieuwenhuis 2006).
//
// Oracles, exact in this model by one integral over the spot just before the
// ex-date (lognormal under Black-Scholes):
//   European: e^{-r t_d} E[ BS(S - D, T - t_d) ];
//   American call without a dividend yield: exercise is optimal only just
//   before an ex-date (Merton 1973), so with one dividend
//   e^{-r t_d} E[ max(S - K, BS_call(S - D, T - t_d)) ] (Roll 1977, Geske
//   1979, Whaley 1981 in the escrowed model; here the integral is exact).
#include <gtest/gtest.h>

#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/pricers/adapters/equity_pde_lv.hpp"
#include "quantModeling/pricers/inputs.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <functional>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr Real kS = 100.0, kR = 0.05, kVol = 0.25, kT = 1.0;

        Real N(Real x)
        {
            return 0.5 * std::erfc(-x / std::sqrt(2.0));
        }

        Real bs(bool call, Real S, Real K, Real tau, Real r, Real q, Real vol)
        {
            if (S <= 0.0)
                return call ? 0.0 : K * std::exp(-r * tau);
            const Real sd = vol * std::sqrt(tau);
            const Real F = S * std::exp((r - q) * tau), DF = std::exp(-r * tau);
            const Real d1 = std::log(F / K) / sd + 0.5 * sd;
            return call ? DF * (F * N(d1) - K * N(d1 - sd)) : DF * (K * N(sd - d1) - F * N(-d1));
        }

        /// e^{-r td} E[g(S_td)], S_td lognormal from kS, composite Simpson in
        /// the normal variable on [-12, 12], split at the given points (kinks).
        Real expect(const std::function<Real(Real)> &g, Real td, Real r, Real q, std::vector<Real> split_spots)
        {
            const Real m = std::log(kS) + (r - q - 0.5 * kVol * kVol) * td, s = kVol * std::sqrt(td);
            std::vector<Real> cuts = {-12.0};
            for (Real Sx : split_spots)
                if (Sx > 0.0)
                {
                    const Real z = (std::log(Sx) - m) / s;
                    if (z > -12.0 && z < 12.0)
                        cuts.push_back(z);
                }
            cuts.push_back(12.0);
            std::sort(cuts.begin(), cuts.end());
            Real sum = 0.0;
            for (std::size_t c = 0; c + 1 < cuts.size(); ++c)
            {
                const int n = 4000;
                const Real a = cuts[c], h = (cuts[c + 1] - a) / n;
                for (int i = 0; i <= n; ++i)
                {
                    const Real z = a + i * h;
                    const Real w = (i == 0 || i == n) ? 1.0 : (i % 2 ? 4.0 : 2.0);
                    sum += w * h / 3.0 * g(std::exp(m + s * z)) * std::exp(-0.5 * z * z) / std::sqrt(2.0 * M_PI);
                }
            }
            return std::exp(-r * td) * sum;
        }

        PdeLocalVolInput input(bool call, Real K, std::string exercise, std::vector<Time> td, std::vector<Real> D,
                               Real q = 0.0, int cells = 800, int steps = 400)
        {
            PdeLocalVolInput in;
            in.spot = kS;
            in.rate = kR;
            in.dividend = q;
            in.vol = kVol;
            in.is_call = call;
            in.strike = K;
            in.maturity = kT;
            in.exercise = std::move(exercise);
            in.space_steps = cells;
            in.time_steps = steps;
            in.compute_greeks = false;
            in.cash_dividend_times = std::move(td);
            in.cash_dividend_amounts = std::move(D);
            return in;
        }
    } // namespace

    TEST(CashDividendCurve, ForwardDropsByTheAmountAndIsExactBetweenPillars)
    {
        const Real mu = kR - 0.01;
        const ForwardCurve c = cash_dividend_forward_curve(kS, kR, 0.01, {0.25, 0.75}, {2.0, 2.5}, 1.0);
        const auto F = [&](Time t)
        {
            Real pv = 0.0;
            if (t > 0.25)
                pv += 2.0 * std::exp(-mu * 0.25);
            if (t > 0.75)
                pv += 2.5 * std::exp(-mu * 0.75);
            return std::exp(mu * t) * (kS - pv);
        };
        for (Time t : {0.1, 0.25, 0.5, 0.75, 0.9, 1.0, 3.0})
            EXPECT_NEAR(c.forward(t), F(t), 1e-12 * kS) << t;
        EXPECT_NEAR(c.forward(0.25) - c.forward(0.25 + kCashDividendGap), 2.0, 1e-6);
        EXPECT_NEAR(c.discount(0.7), std::exp(-kR * 0.7), 1e-15);
    }

    // The fixed-amount shift (#618): shifted_fixed_cash rebuilds the curve
    // at the shifted rate and yield with the same amounts, and
    // carry_sensitivity is its d ln F(t)/d mu, on and between the pillars,
    // inside a jump's gap and past the last pillar.
    TEST(CashDividendCurve, CarrySensitivityIsTheFixedAmountShift)
    {
        const std::vector<Time> td = {0.25, 0.75};
        const std::vector<Real> D = {2.0, 2.5};
        const ForwardCurve c = cash_dividend_forward_curve(kS, kR, 0.01, td, D, 1.0);
        const Real h = 1e-5;
        const ForwardCurve up = c.shifted_fixed_cash(h, 0.0), dn = c.shifted_fixed_cash(-h, 0.0);
        const ForwardCurve qup = c.shifted_fixed_cash(0.0, h), qdn = c.shifted_fixed_cash(0.0, -h);
        EXPECT_TRUE(c.has_cash_dividends());
        EXPECT_NEAR(up.forward(0.25) - up.forward(0.25 + kCashDividendGap), 2.0, 1e-6); // the amount held
        for (Time t : {0.1, 0.25, 0.25 + 0.5 * kCashDividendGap, 0.5, 0.75, 0.9, 1.0, 2.5, 4.0})
        {
            const Real fd = (up.log_forward(t) - dn.log_forward(t)) / (2.0 * h);
            const Real fq = (qup.log_forward(t) - qdn.log_forward(t)) / (2.0 * h);
            EXPECT_NEAR(c.carry_sensitivity(t), fd, 1e-8 * std::max(1.0, t)) << t;
            EXPECT_NEAR(c.carry_sensitivity(t), -fq, 1e-8 * std::max(1.0, t)) << t;
            EXPECT_NEAR(up.discount(t), std::exp(-(kR + h) * t), 1e-15) << t;
        }
        // Past the first ex-date it exceeds t: the amount's present value
        // falls as the carry rises.
        EXPECT_GT(c.carry_sensitivity(0.5), 0.5 + 1e-3);
        // Without cash dividends it is the parallel shift's t.
        const ForwardCurve flat = ForwardCurve::flat(kS, kR, 0.01);
        EXPECT_FALSE(flat.has_cash_dividends());
        EXPECT_EQ(flat.carry_sensitivity(0.7), 0.7);
    }

    // Europeans with one and two cash dividends against the exact integral.
    TEST(PDECashDividend, EuropeanMatchesTheExactIntegral)
    {
        const Real td = 0.5, D = 3.0;
        for (bool call : {true, false})
            for (Real K : {80.0, 100.0, 120.0})
            {
                const auto g = [&](Real S)
                { return bs(call, std::max(S - D, 0.0), K, kT - td, kR, 0.0, kVol); };
                const Real exact = expect(g, td, kR, 0.0, {D});
                const PricingResult pde = price_pde_local_vol(input(call, K, "european", {td}, {D}));
                // The reported bias is the error (#613): the price less it
                // within 2e-7 of the integral at 800 x 400 (measured 6.5e-8
                // at most), the raw error within a quarter of it (3.8e-5 at
                // the money: second order, no longer cancelled by the jump's
                // linear interpolation, which kept it under 3e-5 before).
                const Real bias = *pde.discretisation_bias;
                EXPECT_NEAR(pde.npv - bias, exact, 2e-7) << (call ? "call " : "put ") << K;
                EXPECT_LT(std::abs(pde.npv - exact), 1.25 * std::abs(bias)) << (call ? "call " : "put ") << K;
                EXPECT_LT(std::abs(pde.npv - exact), 5e-5) << (call ? "call " : "put ") << K;
            }
    }

    // Put-call parity holds on the grid: C - P = DF(T) (F(T) - K).
    TEST(PDECashDividend, EuropeanPutCallParity)
    {
        const std::vector<Time> td = {0.2, 0.45, 0.7, 0.95};
        const std::vector<Real> D = {1.0, 1.0, 1.2, 1.2};
        const ForwardCurve c = cash_dividend_forward_curve(kS, kR, 0.01, td, D, kT);
        for (Real K : {85.0, 100.0, 115.0})
        {
            const Real C = price_pde_local_vol(input(true, K, "european", td, D, 0.01)).npv;
            const Real P = price_pde_local_vol(input(false, K, "european", td, D, 0.01)).npv;
            EXPECT_NEAR(C - P, c.discount(kT) * (c.forward(kT) - K), 1e-10) << K;
        }
    }

    // The short call's risk: an American call is exercised just before the
    // ex-date. Exact without a dividend yield by one integral.
    TEST(PDECashDividend, AmericanCallMatchesTheExerciseBeforeTheExDate)
    {
        const Real td = 0.5, D = 4.0;
        for (Real K : {80.0, 95.0, 100.0, 110.0})
        {
            const auto cont = [&](Real S)
            { return bs(true, std::max(S - D, 0.0), K, kT - td, kR, 0.0, kVol); };
            // The exercise boundary S*: S - K = continuation value.
            Real lo = K, hi = 10.0 * K;
            for (int i = 0; i < 200; ++i)
            {
                const Real mid = 0.5 * (lo + hi);
                (mid - K > cont(mid) ? hi : lo) = mid;
            }
            const auto g = [&](Real S)
            { return std::max(S - K, cont(S)); };
            const Real exact = expect(g, td, kR, 0.0, {D, lo});
            const Real european = expect(cont, td, kR, 0.0, {D});
            const PricingResult pde = price_pde_local_vol(input(true, K, "american", {td}, {D}));
            const Real bias = *pde.discretisation_bias;
            EXPECT_GT(exact - european, 0.02) << K;          // the early exercise is worth something here
            EXPECT_NEAR(pde.npv - bias, exact, 1.5e-6) << K; // measured 6.8e-7 at most
            EXPECT_LT(std::abs(pde.npv - exact), 1.25 * std::abs(bias)) << K;
            EXPECT_LT(std::abs(pde.npv - exact), 5e-5) << K;
        }
    }

    // #613: the error at 200 to 800 cells against 3200 (time steps half the
    // cells, as the book valuation's 800 x 400), on American calls and puts
    // with one to four cash dividends: second order in log-log (the
    // American put's own 1.75 included: measured 2.02 to 2.05 on the calls,
    // 1.68 to 1.79 on the puts), and the reported discretisation_bias
    // within a factor 1.4 of the error at 400 and 800 cells (measured 0.86
    // to 1.20). With the jump's linear interpolation and the floor's kink
    // left on the nodes the bias was 2.3 to 4.5 times the error at 400 cells
    // with three and four dividends, and the error changed sign between
    // grids on some puts.
    TEST(PDECashDividend, SecondOrderAndTheBiasIsTheError)
    {
        const std::vector<std::vector<Time>> schedules = {{0.5}, {0.25, 0.5, 0.75}, {0.2, 0.4, 0.6, 0.8}};
        for (bool call : {true, false})
            for (Real K : {90.0, 110.0})
                for (const auto &td : schedules)
                {
                    const std::vector<Real> D(td.size(), 2.0);
                    const auto run = [&](int cells)
                    { return price_pde_local_vol(input(call, K, "american", td, D, 0.0, cells, cells / 2)); };
                    const Real ref = run(3200).npv;
                    const std::string name = std::string(call ? "call " : "put ") + std::to_string(int(K)) + ", " +
                                             std::to_string(td.size()) + " dividends";
                    // Least squares slope of ln |error| against ln h.
                    Real sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
                    int m = 0;
                    for (int cells : {200, 400, 800})
                    {
                        const PricingResult r = run(cells);
                        const Real err = r.npv - ref;
                        const Real lx = -std::log(Real(cells)), ly = std::log(std::abs(err));
                        sx += lx, sy += ly, sxx += lx * lx, sxy += lx * ly, ++m;
                        if (cells >= 400)
                        {
                            const Real ratio = *r.discretisation_bias / err;
                            EXPECT_GT(ratio, 1.0 / 1.4) << name << " at " << cells;
                            EXPECT_LT(ratio, 1.4) << name << " at " << cells;
                        }
                    }
                    const Real order = (m * sxy - sx * sy) / (m * sxx - sx * sx);
                    EXPECT_GT(order, call ? 1.95 : 1.6) << name;
                    EXPECT_LT(order, 2.15) << name;
                }
    }

    // Rho and dividend rho hold the cash amounts fixed (#618): the PDE's
    // adjoint against the exact integral's central differences in r and q,
    // D unchanged: within 6.2e-6 relative at 800 x 400. Scaling the amount
    // with the curve instead (the forwards' parallel shift, the definition
    // before #618) is 1.3 % to 1.8 % off on both.
    TEST(PDECashDividend, RhoHoldsTheCashAmountFixed)
    {
        const Real td = 0.5, D = 3.0;
        for (bool call : {true, false})
            for (Real K : {90.0, 100.0, 110.0})
            {
                const auto exact = [&](Real r, Real q)
                {
                    const auto g = [&](Real S)
                    { return bs(call, std::max(S - D, 0.0), K, kT - td, r, q, kVol); };
                    return expect(g, td, r, q, {D});
                };
                const Real h = 1e-4;
                const Real rho = (exact(kR + h, 0.0) - exact(kR - h, 0.0)) / (2.0 * h);
                const Real div = (exact(kR, h) - exact(kR, -h)) / (2.0 * h);
                PdeLocalVolInput in = input(call, K, "european", {td}, {D});
                in.compute_greeks = true;
                in.risk_report = true;
                const PricingResult pde = price_pde_local_vol(in);
                ASSERT_TRUE(pde.risks.has_value());
                const std::string name = std::string(call ? "call " : "put ") + std::to_string(int(K));
                EXPECT_NEAR(*pde.greeks.rho, rho, 2e-5 * std::abs(rho)) << name;
                EXPECT_NEAR(pde.risks->values[0], rho, 2e-5 * std::abs(rho)) << name;
                EXPECT_NEAR(pde.risks->values[1], div, 2e-5 * std::abs(div)) << name;
            }
    }

    TEST(PDECashDividend, AmericanBoundsAndMonotoneInTheAmount)
    {
        for (bool call : {true, false})
        {
            Real prev = call ? 1e300 : -1e300;
            for (Real D : {0.0, 1.0, 2.0, 4.0})
            {
                const Real am = price_pde_local_vol(input(call, 100.0, "american", {0.5}, {D}, 0.0, 400, 200)).npv;
                const Real eu = price_pde_local_vol(input(call, 100.0, "european", {0.5}, {D}, 0.0, 400, 200)).npv;
                EXPECT_GE(am, eu - 1e-9) << D;
                if (call)
                {
                    EXPECT_LT(am, prev) << D; // a larger dividend lowers a call
                }
                else
                {
                    EXPECT_GT(am, prev) << D;
                }
                prev = am;
            }
        }
    }

    // A zero dividend is no dividend: the same as the flat curve, up to the
    // cubic interpolation of the identity's image (a third of a second of
    // carry) and the extra cut in the time grid: 1.8e-8 measured (the bound
    // was 2e-5 with the linear interpolation before #613).
    TEST(PDECashDividend, ZeroAmountIsTheFlatCurve)
    {
        PdeLocalVolInput flat = input(false, 100.0, "american", {}, {});
        const Real a = price_pde_local_vol(flat).npv;
        const Real b = price_pde_local_vol(input(false, 100.0, "american", {0.5}, {0.0})).npv;
        EXPECT_NEAR(a, b, 1e-7);
    }

    TEST(PDECashDividend, RejectsWhatItCannotPrice)
    {
        PdeLocalVolInput in = input(true, 100.0, "european", {0.5}, {1.0});
        in.lower_barrier = 80.0;
        EXPECT_THROW(price_pde_local_vol(in), InvalidInput);
        in = input(true, 100.0, "european", {0.5}, {1.0});
        in.surface.K_grid = {50.0, 150.0};
        in.surface.T_grid = {0.5, 1.0};
        in.surface.sigma_loc_flat = {0.2, 0.2, 0.2, 0.2};
        EXPECT_THROW(price_pde_local_vol(in), InvalidInput);
        in = input(true, 100.0, "european", {0.5}, {1.0});
        in.forward_times = {1.0};
        in.forwards = {100.0};
        in.forward_dfs = {0.95};
        EXPECT_THROW(price_pde_local_vol(in), InvalidInput);
    }

} // namespace quantModeling
