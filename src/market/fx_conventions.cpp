#include "quantModeling/market/fx_conventions.hpp"

#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace quantModeling
{
    namespace
    {
        void check_market(const FxMarket &m, Real vol)
        {
            if (!(m.spot > 0.0))
                throw InvalidInput("FX conventions: spot must be > 0");
            if (!(m.maturity > 0.0))
                throw InvalidInput("FX conventions: maturity must be > 0");
            if (!(vol > 0.0))
                throw InvalidInput("FX conventions: vol must be > 0");
        }

        /// Bisection for an increasing g on [lo, hi] with g(lo) <= 0 <= g(hi),
        /// down to adjacent doubles.
        template <class G>
        Real bisect_increasing(G &&g, Real lo, Real hi)
        {
            for (int i = 0; i < 400; ++i)
            {
                const Real mid = 0.5 * (lo + hi);
                if (!(mid > lo && mid < hi))
                    break;
                if (g(mid) < 0.0)
                    lo = mid;
                else
                    hi = mid;
            }
            return 0.5 * (lo + hi);
        }

        /// d- = (ln(f / K) - s^2 / 2) / s  <=>  K = f e^{-s d - s^2 / 2}.
        Real strike_of_d_minus(Real f, Real s, Real d)
        {
            return f * std::exp(-s * d - 0.5 * s * s);
        }

        /// The d- of the premium-adjusted call delta's maximum: the root of
        /// n(d) = s N(d) (d/dd [e^{-s d} N(d)] = 0). n / N falls from +inf
        /// to 0, so the root is unique; the delta rises on its left (strikes
        /// right of the maximum) and falls on its right.
        Real d_minus_at_pa_call_max(Real s)
        {
            return bisect_increasing([s](Real d)
                                     { return s * norm_cdf(d) - norm_pdf(d); },
                                     -37.0, 37.0);
        }
    } // namespace

    Real FxMarket::df_domestic() const
    {
        return std::exp(-rate_domestic * maturity);
    }
    Real FxMarket::df_foreign() const
    {
        return std::exp(-rate_foreign * maturity);
    }
    Real FxMarket::forward() const
    {
        return spot * df_foreign() / df_domestic();
    }

    bool is_premium_adjusted(FxDeltaType type) noexcept
    {
        return type == FxDeltaType::SpotPremiumAdjusted || type == FxDeltaType::ForwardPremiumAdjusted;
    }

    bool is_spot_delta(FxDeltaType type) noexcept
    {
        return type == FxDeltaType::SpotPips || type == FxDeltaType::SpotPremiumAdjusted;
    }

    Real fx_vanilla_price(const FxMarket &m, Real strike, Real vol, bool is_call)
    {
        check_market(m, vol);
        if (!(strike > 0.0))
            throw InvalidInput("fx_vanilla_price: strike must be > 0");
        const Real f = m.forward(), s = vol * std::sqrt(m.maturity);
        const Real dp = std::log(f / strike) / s + 0.5 * s, dm = dp - s;
        const Real phi = is_call ? 1.0 : -1.0;
        return phi * m.df_domestic() * (f * norm_cdf(phi * dp) - strike * norm_cdf(phi * dm));
    }

    Real fx_delta(const FxMarket &m, FxDeltaType type, Real strike, Real vol, bool is_call)
    {
        check_market(m, vol);
        if (!(strike > 0.0))
            throw InvalidInput("fx_delta: strike must be > 0");
        const Real f = m.forward(), s = vol * std::sqrt(m.maturity);
        const Real dp = std::log(f / strike) / s + 0.5 * s, dm = dp - s;
        const Real phi = is_call ? 1.0 : -1.0;
        const Real forward_delta =
            is_premium_adjusted(type) ? phi * strike / f * norm_cdf(phi * dm) : phi * norm_cdf(phi * dp);
        return is_spot_delta(type) ? m.df_foreign() * forward_delta : forward_delta;
    }

    Real fx_premium_adjusted_call_max_strike(const FxMarket &m, Real vol)
    {
        check_market(m, vol);
        const Real s = vol * std::sqrt(m.maturity);
        return strike_of_d_minus(m.forward(), s, d_minus_at_pa_call_max(s));
    }

    Real fx_strike_from_delta(const FxMarket &m, FxDeltaType type, Real delta, Real vol, bool is_call)
    {
        check_market(m, vol);
        const Real f = m.forward(), s = vol * std::sqrt(m.maturity);
        // Every delta type is the forward one times e^{-r_f tau} or 1.
        const Real fd = is_spot_delta(type) ? delta / m.df_foreign() : delta;

        if (!is_premium_adjusted(type))
        {
            // phi N(phi d+) = fd  =>  d+ = phi N^-1(phi fd); K = f e^{s^2 / 2 - s d+}.
            const Real p = is_call ? fd : -fd;
            if (!(p > 0.0 && p < 1.0))
                throw InvalidInput("fx_strike_from_delta: a pips " + std::string(is_call ? "call" : "put") +
                                   " delta must be in " + (is_call ? "(0, " : "(-") +
                                   (is_spot_delta(type) ? "e^{-r_f tau})" : "1)") + (is_call ? "" : ", 0)"));
            const Real dp = is_call ? inverse_normal_cdf(p) : -inverse_normal_cdf(p);
            return f * std::exp(0.5 * s * s - s * dp);
        }

        // Premium-adjusted, in d = d-: the forward delta is
        // phi e^{-s d - s^2 / 2} N(phi d).
        const auto pa = [&](Real d)
        {
            const Real k_over_f = std::exp(-s * d - 0.5 * s * s);
            return is_call ? k_over_f * norm_cdf(d) : -k_over_f * norm_cdf(-d);
        };
        if (is_call)
        {
            if (!(fd > 0.0))
                throw InvalidInput("fx_strike_from_delta: a call delta must be > 0");
            const Real d_max = d_minus_at_pa_call_max(s);
            if (fd > pa(d_max))
                throw InvalidInput("fx_strike_from_delta: the premium-adjusted call delta " + std::to_string(delta) +
                                   " is above its maximum at this vol; no strike has it");
            // Increasing on (-inf, d_max]: strikes right of the maximum.
            Real lo = d_max - 1.0;
            while (pa(lo) > fd && lo > -60.0)
                lo -= 1.0;
            return strike_of_d_minus(f, s, bisect_increasing([&](Real d)
                                                             { return pa(d) - fd; }, lo, d_max));
        }
        if (!(fd < 0.0))
            throw InvalidInput("fx_strike_from_delta: a put delta must be < 0");
        // The put's delta rises from -inf (d -> -inf, K -> inf) to 0.
        Real lo = -1.0, hi = 1.0;
        while (pa(lo) > fd && lo > -60.0)
            lo -= 1.0;
        while (pa(hi) < fd && hi < 60.0)
            hi += 1.0;
        return strike_of_d_minus(f, s, bisect_increasing([&](Real d)
                                                         { return pa(d) - fd; }, lo, hi));
    }

    Real fx_atm_strike(const FxMarket &m, FxAtmConvention atm, FxDeltaType type, Real atm_vol)
    {
        check_market(m, atm_vol);
        const Real f = m.forward();
        if (atm == FxAtmConvention::Forward)
            return f;
        // The straddle's delta vanishes where N(d+) = N(-d+) with pips
        // deltas (d+ = 0), where N(d-) = N(-d-) with premium-adjusted ones
        // (d- = 0): Clark 2011 section 3.5.3.
        const Real var = atm_vol * atm_vol * m.maturity;
        return atm == FxAtmConvention::DeltaNeutral && is_premium_adjusted(type) ? f * std::exp(-0.5 * var) : f * std::exp(0.5 * var);
    }

    Real fx_smile_strike_from_delta(const FxMarket &m, FxDeltaType type, Real delta,
                                    const std::function<Real(Real)> &vol, bool is_call)
    {
        Real k = fx_strike_from_delta(m, type, delta, vol(m.forward()), is_call);
        for (int i = 0; i < 1000; ++i)
        {
            const Real next = fx_strike_from_delta(m, type, delta, vol(k), is_call);
            if (std::abs(next - k) <= 4e-16 * k)
                return next;
            k = next;
        }
        throw InvalidInput("fx_smile_strike_from_delta: the fixed point did not converge (smile too steep)");
    }

    FxMarketStrangle fx_market_strangle(const FxMarket &m, const FxSmileQuote &q)
    {
        FxMarketStrangle ms{};
        ms.vol = q.atm_vol + q.broker_strangle;
        if (!(ms.vol > 0.0))
            throw InvalidInput("fx_market_strangle: atm_vol + broker_strangle must be > 0");
        ms.call_strike = fx_strike_from_delta(m, q.delta_type, q.delta, ms.vol, true);
        ms.put_strike = fx_strike_from_delta(m, q.delta_type, -q.delta, ms.vol, false);
        ms.price = fx_vanilla_price(m, ms.call_strike, ms.vol, true) + fx_vanilla_price(m, ms.put_strike, ms.vol, false);
        return ms;
    }

    namespace
    {
        /// The report of any smile at the quote's points.
        FxSmileReport smile_report(const FxMarket &m, const FxSmileQuote &q, const std::function<Real(Real)> &vol)
        {
            FxSmileReport r;
            r.atm_strike = fx_atm_strike(m, q.atm, q.delta_type, q.atm_vol);
            r.call_strike = fx_smile_strike_from_delta(m, q.delta_type, q.delta, vol, true);
            r.put_strike = fx_smile_strike_from_delta(m, q.delta_type, -q.delta, vol, false);
            r.call_vol = vol(r.call_strike);
            r.put_vol = vol(r.put_strike);
            r.smile_strangle = 0.5 * (r.call_vol + r.put_vol) - q.atm_vol;
            r.market_strangle = fx_market_strangle(m, q);
            const FxMarketStrangle &ms = r.market_strangle;
            r.market_strangle_smile_price = fx_vanilla_price(m, ms.call_strike, vol(ms.call_strike), true) +
                                            fx_vanilla_price(m, ms.put_strike, vol(ms.put_strike), false);
            // Vega of the strangle at its vol, to put the price error in vol units.
            const Real sq = std::sqrt(m.maturity), f = m.forward();
            Real vega = 0.0;
            for (Real k : {ms.call_strike, ms.put_strike})
                vega += m.df_domestic() * f * norm_pdf(std::log(f / k) / (ms.vol * sq) + 0.5 * ms.vol * sq) * sq;
            r.max_residual = std::max({std::abs(vol(r.atm_strike) - q.atm_vol),
                                       std::abs(r.call_vol - r.put_vol - q.risk_reversal),
                                       std::abs(r.market_strangle_smile_price - ms.price) / vega});
            return r;
        }
    } // namespace

    // ── Simplified parabolic smile (Reiswich-Wystup 2012, section 3) ──────────

    FxParabolicSmile::FxParabolicSmile(const FxMarket &m, const FxSmileQuote &q, Real smile_strangle)
        : m_(m), q_(q), sigma_s_(smile_strangle)
    {
        if (!(q.delta > 0.0 && q.delta < 0.5))
            throw InvalidInput("FxParabolicSmile: delta must be in (0, 0.5)");
        const Real k_atm = fx_atm_strike(m, q.atm, q.delta_type, q.atm_vol);
        delta_atm_ = fx_delta(m, q.delta_type, k_atm, q.atm_vol, true);
        // The put of delta -delta has the smile vol atm - RR / 2 + sigma_s
        // (Clark (3.16) with the risk reversal); a is the call-put delta gap
        // at its strike: e^{-r_f tau} or 1 for pips, (e^{-r_f tau}) K / f
        // premium-adjusted.
        const Real put_vol = q.atm_vol - 0.5 * q.risk_reversal + smile_strangle;
        const Real k_put = fx_strike_from_delta(m, q.delta_type, -q.delta, put_vol, false);
        a_ = fx_delta(m, q.delta_type, k_put, put_vol, true) - fx_delta(m, q.delta_type, k_put, put_vol, false);
        // sigma(delta) = atm + RR / 2 + sigma_s, sigma(a - delta) = atm - RR / 2 + sigma_s:
        // two linear equations in c1, c2.
        const Real x1 = q.delta - delta_atm_, x2 = a_ - q.delta - delta_atm_;
        const Real y1 = 0.5 * q.risk_reversal + smile_strangle, y2 = smile_strangle - 0.5 * q.risk_reversal;
        const Real det = x1 * x2 * (x2 - x1);
        if (det == 0.0)
            throw InvalidInput("FxParabolicSmile: degenerate deltas (the ATM delta equals a quoted one)");
        c1_ = (y1 * x2 * x2 - y2 * x1 * x1) / det;
        c2_ = (x1 * y2 - x2 * y1) / det;
    }

    Real FxParabolicSmile::vol_at_call_delta(Real call_delta) const
    {
        const Real x = call_delta - delta_atm_;
        return q_.atm_vol + c1_ * x + c2_ * x * x;
    }

    Real FxParabolicSmile::vol(Real strike) const
    {
        const auto h = [&](Real s)
        { return s - vol_at_call_delta(fx_delta(m_, q_.delta_type, strike, s, true)); };
        Real lo = 1e-6, hi = 5.0;
        if (!(h(lo) < 0.0 && h(hi) > 0.0))
            throw InvalidInput("FxParabolicSmile: no positive volatility at strike " + std::to_string(strike));
        return bisect_increasing(h, lo, hi);
    }

    FxParabolicCalibration calibrate_fx_parabolic_smile(const FxMarket &m, const FxSmileQuote &q)
    {
        const FxMarketStrangle ms = fx_market_strangle(m, q);
        int evaluations = 0;
        const auto err = [&](Real sigma_s)
        {
            ++evaluations;
            const FxParabolicSmile sm(m, q, sigma_s);
            return fx_vanilla_price(m, ms.call_strike, sm.vol(ms.call_strike), true) +
                   fx_vanilla_price(m, ms.put_strike, sm.vol(ms.put_strike), false) - ms.price;
        };
        // More convexity, a dearer strangle: err increases in sigma_s.
        Real lo = q.broker_strangle - 0.005, hi = q.broker_strangle + 0.005;
        for (int i = 0; i < 40 && err(lo) > 0.0; ++i)
            lo -= 0.005;
        for (int i = 0; i < 40 && err(hi) < 0.0; ++i)
            hi += 0.005;
        if (!(err(lo) <= 0.0 && err(hi) >= 0.0))
            throw InvalidInput("calibrate_fx_parabolic_smile: no smile strangle matches the market strangle");
        const Real sigma_s = bisect_increasing(err, lo, hi);
        FxParabolicCalibration out{FxParabolicSmile(m, q, sigma_s), {}};
        out.report = smile_report(m, q, [&](Real k)
                                  { return out.smile.vol(k); });
        out.report.iterations = evaluations;
        return out;
    }

    // ── SABR smile (Clark 2011, sections 3.7 and 3.10.1) ─────────────────────

    FxSabrCalibration calibrate_fx_sabr_smile(const FxMarket &m, const FxSmileQuote &q)
    {
        const Real f = m.forward(), T = m.maturity;
        const Real k_atm = fx_atm_strike(m, q.atm, q.delta_type, q.atm_vol);
        const FxMarketStrangle ms = fx_market_strangle(m, q);
        const Real sq = std::sqrt(T);
        Real vega = 0.0;
        for (Real k : {ms.call_strike, ms.put_strike})
            vega += m.df_domestic() * f * norm_pdf(std::log(f / k) / (ms.vol * sq) + 0.5 * ms.vol * sq) * sq;

        using V3 = std::array<Real, 3>;
        const auto params = [](const V3 &x)
        { return SABRParams{x[0], 1.0, x[1], x[2]}; };
        const auto residuals = [&](const V3 &x)
        {
            const SABRParams p = params(x);
            const auto vol = [&](Real k)
            { return sabr_implied_vol(f, k, T, p); };
            const Real kc = fx_smile_strike_from_delta(m, q.delta_type, q.delta, vol, true);
            const Real kp = fx_smile_strike_from_delta(m, q.delta_type, -q.delta, vol, false);
            const Real v_ms = fx_vanilla_price(m, ms.call_strike, vol(ms.call_strike), true) +
                              fx_vanilla_price(m, ms.put_strike, vol(ms.put_strike), false);
            return V3{vol(k_atm) - q.atm_vol, (v_ms - ms.price) / vega, vol(kc) - vol(kp) - q.risk_reversal};
        };
        const auto norm = [](const V3 &r)
        { return std::max({std::abs(r[0]), std::abs(r[1]), std::abs(r[2])}); };
        const auto admissible = [](const V3 &x)
        { return x[0] > 0.0 && x[1] > -0.9999 && x[1] < 0.9999 && x[2] > 0.0; };

        V3 x{q.atm_vol, q.risk_reversal >= 0.0 ? 0.1 : -0.1, 0.5};
        V3 r = residuals(x);
        int it = 0;
        for (; it < 100 && norm(r) > 1e-14; ++it)
        {
            // Jacobian by central differences.
            Real J[3][3];
            for (int j = 0; j < 3; ++j)
            {
                const Real h = 1e-6 * std::max(1e-2, std::abs(x[j]));
                V3 up = x, dn = x;
                up[j] += h;
                dn[j] -= h;
                const V3 ru = residuals(up), rd = residuals(dn);
                for (int i = 0; i < 3; ++i)
                    J[i][j] = (ru[i] - rd[i]) / (2.0 * h);
            }
            // Solve J dx = -r by Cramer's rule.
            const auto det3 = [](const Real A[3][3])
            {
                return A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) -
                       A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) +
                       A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
            };
            const Real D = det3(J);
            if (D == 0.0 || !std::isfinite(D))
                break;
            V3 dx{};
            for (int j = 0; j < 3; ++j)
            {
                Real A[3][3];
                for (int i = 0; i < 3; ++i)
                    for (int k = 0; k < 3; ++k)
                        A[i][k] = k == j ? -r[i] : J[i][k];
                dx[j] = det3(A) / D;
            }
            // Backtracking: stay admissible and decrease the residual.
            Real step = 1.0;
            bool moved = false;
            for (int b = 0; b < 40; ++b, step *= 0.5)
            {
                const V3 xn{x[0] + step * dx[0], x[1] + step * dx[1], x[2] + step * dx[2]};
                if (!admissible(xn))
                    continue;
                V3 rn;
                try
                {
                    rn = residuals(xn);
                }
                catch (const InvalidInput &)
                {
                    continue;
                }
                if (norm(rn) < norm(r))
                {
                    x = xn;
                    r = rn;
                    moved = true;
                    break;
                }
            }
            if (!moved)
                break;
        }
        if (!(norm(r) < 1e-10))
            throw InvalidInput("calibrate_fx_sabr_smile: no SABR (beta = 1) smile meets the quotes (residual " +
                               std::to_string(norm(r)) + ")");
        FxSabrCalibration out{params(x), {}};
        out.report = smile_report(m, q, [&](Real k)
                                  { return sabr_implied_vol(f, k, T, out.params); });
        out.report.iterations = it;
        return out;
    }

} // namespace quantModeling
