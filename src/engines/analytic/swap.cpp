#include "quantModeling/engines/analytic/swap.hpp"

#include "linear_legs.hpp"
#include "quantModeling/engines/analytic/bachelier.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{

    Real forward_rate(const DiscountCurve &curve, Time start, Time end, Real accrual)
    {
        if (!(accrual > 0.0) || !(end > start))
            throw InvalidInput("forward_rate: need end > start and a positive accrual");
        return (curve.discount(start) / curve.discount(end) - 1.0) / accrual;
    }

    SwapValuation value_swap(const InterestRateSwap &swap, const MultiCurve &curves)
    {
        const auto legs = linear_legs::swap_legs<Real>(
            swap, [&](Time t)
            { return curves.discount.discount(t); },
            [&](Time t)
            { return curves.projection.discount(t); });
        SwapValuation v;
        v.annuity = legs.annuity;
        v.par_rate = legs.floating / v.annuity;
        v.fixed_leg = swap.fixed_rate * v.annuity * swap.notional;
        v.floating_leg = legs.floating * swap.notional;
        const Real payer_value = v.floating_leg - v.fixed_leg;
        v.npv = swap.payer ? payer_value : -payer_value;
        return v;
    }

    Real black_swaption(bool payer, Real forward, Real strike, Time expiry, Real vol, Real annuity,
                        Real shift)
    {
        const Real F = forward + shift, K = strike + shift;
        if (!(F > 0.0) || !(K > 0.0))
            throw InvalidInput("black_swaption: forward and strike must be above -shift");
        if (!(expiry > 0.0) || !(vol > 0.0))
        {
            const Real intrinsic = payer ? std::max(F - K, 0.0) : std::max(K - F, 0.0);
            return annuity * intrinsic;
        }
        const Real sd = vol * std::sqrt(expiry);
        const Real d1 = (std::log(F / K) + 0.5 * sd * sd) / sd;
        const Real d2 = d1 - sd;
        const Real call = F * norm_cdf(d1) - K * norm_cdf(d2);
        return annuity * (payer ? call : call - (F - K));
    }

    Real bachelier_swaption(bool payer, Real forward, Real strike, Time expiry, Real normal_vol,
                            Real annuity)
    {
        if (!(expiry > 0.0) || !(normal_vol > 0.0))
            return annuity * std::max((payer ? 1.0 : -1.0) * (forward - strike), 0.0);
        return linear_legs::bachelier<Real>(payer, forward, strike, expiry, normal_vol, annuity);
    }

    Real bachelier_vega(Real forward, Real strike, Time expiry, Real normal_vol, Real annuity)
    {
        return bachelier::vega(forward, strike, expiry, normal_vol, annuity);
    }

    Real bachelier_implied_vol(bool payer, Real price, Real forward, Real strike, Time expiry,
                               Real annuity)
    {
        return bachelier::implied_vol(payer, price, forward, strike, expiry, annuity);
    }

    Real sabr_swaption(bool payer, Real forward, Real strike, Time expiry, const SABRParams &params,
                       Real annuity, Real shift)
    {
        const Real vol = sabr_implied_vol(forward + shift, strike + shift, expiry, params);
        return black_swaption(payer, forward, strike, expiry, vol, annuity, shift);
    }

    SwaptionForward swaption_forward(const Swaption &swaption, const MultiCurve &curves)
    {
        if (swaption.swap.start() < swaption.expiry - 1e-10)
            throw InvalidInput("swaption: the underlying swap must start on or after the expiry");
        const SwapValuation v = value_swap(swaption.swap, curves);
        return {v.par_rate, v.annuity};
    }

    std::vector<BondCashflow> swap_as_bonds(const InterestRateSwap &swap, Time exercise,
                                            const MultiCurve &curves)
    {
        const InterestRateSwap tail = swap.tail_from(exercise);
        const Real side = swap.payer ? 1.0 : -1.0;
        const Real N = swap.notional;
        const DiscountCurve &d = curves.discount;
        const DiscountCurve &p = curves.projection;
        std::vector<BondCashflow> cfs;
        for (const CouponPeriod &c : tail.fixed_leg)
            cfs.push_back({c.payment, -side * N * swap.fixed_rate * c.accrual});
        for (const CouponPeriod &c : tail.floating_leg)
        {
            if (std::abs(c.payment - c.end) > 1e-10)
                throw InvalidInput("swap_as_bonds: floating coupons must pay on their period end");
            const Real beta = (p.discount(c.start) / p.discount(c.end)) / (d.discount(c.start) / d.discount(c.end));
            cfs.push_back({c.start, side * N * beta});
            cfs.push_back({c.end, -side * N * (1.0 - swap.spread * c.accrual)});
        }
        return cfs;
    }

} // namespace quantModeling
