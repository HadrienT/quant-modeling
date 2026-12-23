#include "quantModeling/engines/analytic/bonds.hpp"

#include "quantModeling/engines/analytic/bond_yield.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/models/rates/flat_rate.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace quantModeling
{

    void FlatRateBondAnalyticEngine::visit(const ZeroCouponBond &bond)
    {
        validate(bond);
        const auto &m = require_model<IFlatRateModel>("FlatRateBondAnalyticEngine");

        const Real T = bond.maturity;
        const Real df = m.discount_curve().discount(T);

        PricingResult out;
        out.npv = bond.notional * df;
        out.diagnostics = "Flat-rate analytic zero coupon bond";
        // to its yield compounded once a year, whatever the curve
        out.bond_analytics = bond_analytics_at_own_yield({{T, 1.0}}, df, 1, bond.notional);

        res_ = out;
    }

    void FlatRateBondAnalyticEngine::visit(const FixedRateBond &bond)
    {
        validate(bond);
        const auto &m = require_model<IFlatRateModel>("FlatRateBondAnalyticEngine");

        const Real T = bond.maturity;
        const int freq = bond.coupon_frequency;
        const int n = std::max(1, static_cast<int>(std::round(T * static_cast<Real>(freq))));
        const Real dt = T / static_cast<Real>(n);
        const Real coupon = bond.notional * bond.coupon_rate * dt;

        auto discount = [&](Real t)
        {
            return m.discount_curve().discount(t);
        };

        Real pv_coupons = 0.0;
        Real unit_price = discount(T); // per unit of notional
        std::vector<BondFlow> flows;

        for (int i = 1; i <= n; ++i)
        {
            const Real t = dt * static_cast<Real>(i);
            const Real df = discount(t);
            pv_coupons += coupon * df;
            unit_price += bond.coupon_rate * dt * df;
            flows.push_back({t, bond.coupon_rate * dt});
        }
        flows.back().amount += 1.0; // the principal

        const Real pv_principal = bond.notional * discount(T);

        PricingResult out;
        out.npv = pv_coupons + pv_principal;
        out.diagnostics = "Flat-rate analytic fixed-rate bond";
        // to its yield compounded as often as it pays, whatever the curve
        out.bond_analytics = bond_analytics_at_own_yield(flows, unit_price, freq, bond.notional);

        res_ = out;
    }

    void FlatRateBondAnalyticEngine::validate(const ZeroCouponBond &bond)
    {
        if (!(bond.maturity > 0.0))
            throw InvalidInput("ZeroCouponBond maturity must be > 0");
        if (!(bond.notional != 0.0))
            throw InvalidInput("ZeroCouponBond notional must be non-zero");
    }

    void FlatRateBondAnalyticEngine::validate(const FixedRateBond &bond)
    {
        if (!(bond.maturity > 0.0))
            throw InvalidInput("FixedRateBond maturity must be > 0");
        if (!(bond.notional != 0.0))
            throw InvalidInput("FixedRateBond notional must be non-zero");
        if (!(bond.coupon_rate >= 0.0))
            throw InvalidInput("FixedRateBond coupon rate must be >= 0");
        if (bond.coupon_frequency < 1)
            throw InvalidInput("FixedRateBond coupon frequency must be >= 1");
    }

} // namespace quantModeling
