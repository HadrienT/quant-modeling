#include "quantModeling/engines/analytic/cds.hpp"

#include "linear_legs.hpp"
#include "quantModeling/models/credit/intensity.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{
    namespace
    {
        void validate(const CreditDefaultSwap &cds)
        {
            if (cds.payment_times.empty() || cds.payment_times.size() != cds.accruals.size())
                throw InvalidInput("CDS: payment_times and accruals must match and be non-empty");
            if (!cds.period_ends.empty() && cds.period_ends.size() != cds.payment_times.size())
                throw InvalidInput("CDS: period_ends must be empty or match payment_times");
            if (!(cds.protection_start >= 0.0))
                throw InvalidInput("CDS: protection_start must be >= 0 (the curves' origin)");
            if (!(cds.accrual_start <= cds.protection_start))
                throw InvalidInput("CDS: the first period cannot start after protection_start");
            Time previous_payment = 0.0;
            Time previous_end = cds.protection_start;
            for (std::size_t i = 0; i < cds.payment_times.size(); ++i)
            {
                if (!(cds.payment_times[i] > previous_payment))
                    throw InvalidInput("CDS: payment times must be > 0 and strictly increasing");
                if (!(cds.period_end(i) > previous_end))
                    throw InvalidInput("CDS: period ends must be strictly increasing and after protection_start");
                if (!(cds.accruals[i] > 0.0))
                    throw InvalidInput("CDS: accruals must be > 0");
                previous_payment = cds.payment_times[i];
                previous_end = cds.period_end(i);
            }
        }
    } // namespace

    CreditDefaultSwap make_cds(Time maturity, Real spread, int frequency, Real notional,
                               bool protection_buyer)
    {
        if (!(maturity > 0.0))
            throw InvalidInput("make_cds: maturity must be > 0");
        if (frequency < 1)
            throw InvalidInput("make_cds: frequency must be >= 1");
        // Roll back from maturity, as a CDS schedule does: any short period
        // is the first one. A remainder under a day is absorbed, not kept as
        // a sliver of a period.
        const Time period = 1.0 / static_cast<Real>(frequency);
        std::vector<Time> times;
        for (Time t = maturity; t > 1.0 / 365.0; t -= period)
            times.push_back(t);
        std::reverse(times.begin(), times.end());

        CreditDefaultSwap cds;
        cds.spread = spread;
        cds.notional = notional;
        cds.protection_buyer = protection_buyer;
        cds.payment_times = times;
        Time previous = 0.0;
        for (const Time t : times)
        {
            cds.accruals.push_back(t - previous);
            previous = t;
        }
        return cds;
    }

    CdsLegs cds_legs(const CreditDefaultSwap &cds, const DiscountCurve &discount,
                     const CreditCurve &credit, Real recovery)
    {
        validate(cds);
        if (!(recovery >= 0.0 && recovery < 1.0))
            throw InvalidInput("cds_legs: recovery must be in [0, 1)");

        // Every point where λ or f may change: pieces between two of them
        // have both constant.
        std::vector<Time> knots = credit.times();
        knots.insert(knots.end(), discount.pillar_times().begin(), discount.pillar_times().end());
        std::sort(knots.begin(), knots.end());
        knots.erase(std::unique(knots.begin(), knots.end()), knots.end());

        const auto l = linear_legs::credit_legs<Real>(
            cds, knots, [&](Time t)
            { return discount.discount(t); },
            [&](Time t)
            { return credit.survival(t); },
            [&](Time t)
            { return credit.hazard(t); });
        CdsLegs legs;
        legs.accrued = l.accrued;
        legs.accrued_on_default = l.accrued_on_default;
        legs.risky_annuity = l.coupons + l.accrued_on_default;
        legs.protection = (1.0 - recovery) * l.protection;
        return legs;
    }

    Real cds_npv(const CreditDefaultSwap &cds, const CdsLegs &legs)
    {
        const Real buyer = legs.protection - cds.spread * legs.risky_annuity;
        return cds.notional * (cds.protection_buyer ? buyer : -buyer);
    }

    DatedCdsValue value_dated_cds(const DatedCds &cds, const DiscountCurve &discount,
                                  const CreditCurve &credit, Real recovery, const DayCounter &curve_basis)
    {
        const CreditDefaultSwap axis = to_time_axis(cds, curve_basis);
        DatedCdsValue out;
        out.legs = cds_legs(axis, discount, credit, recovery);
        out.risky_annuity = out.legs.risky_annuity;
        const Real side = cds.protection_buyer ? 1.0 : -1.0;
        const Real settlement_df = discount.discount(curve_basis.year_fraction(cds.trade_date, cds.cash_settlement));
        const Real accrued = cds.accrued_fraction();
        const Real buyer_full = out.legs.protection - cds.coupon * out.legs.risky_annuity;
        const Real buyer_clean = buyer_full / settlement_df + cds.coupon * accrued;
        out.full_value = side * cds.notional * buyer_full;
        out.dirty = out.full_value / settlement_df;
        out.accrued = cds.notional * cds.coupon * accrued;
        out.clean = side * cds.notional * buyer_clean;
        out.points_upfront = buyer_clean;
        // buyer_clean(c) = protection / DF_s - c (annuity / DF_s - accrued).
        out.par_spread = out.legs.protection / (out.legs.risky_annuity - accrued * settlement_df);
        return out;
    }

    void CdsAnalyticEngine::visit(const CreditDefaultSwap &cds)
    {
        const auto &m = require_model<IIntensityModel>("CdsAnalyticEngine");
        const CdsLegs legs = cds_legs(cds, m.discount_curve(), m.credit_curve(), m.recovery());
        PricingResult out;
        out.npv = cds_npv(cds, legs);
        out.diagnostics = "Analytic CDS (ISDA standard model integrals), par spread " +
                          std::to_string(legs.par_spread() * 1e4) + "bp";
        res_ = out;
    }

} // namespace quantModeling
