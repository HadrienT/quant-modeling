#include "quantModeling/engines/analytic/cds.hpp"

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

        /// (1 - e^{-kΔ}) / k, stable as k → 0.
        Real survival_integral(Real k, Time delta)
        {
            const Real x = k * delta;
            if (std::fabs(x) < 1e-6)
                return delta * (1.0 - 0.5 * x + x * x / 6.0);
            return -std::expm1(-x) / k;
        }

        /// (1 - e^{-kΔ}(1 + kΔ)) / k² = ∫_0^Δ s e^{-ks} ds, stable as k → 0.
        /// With x = kΔ it is Δ² g(x), g(x) = (1 - e^{-x}(1 + x)) / x², whose
        /// numerator cancels as x → 0 (eps / x² relative, 8.7e-9 at x = 1e-4,
        /// #529). For |x| <= 1, g by its series sum_n (n + 1) / (n + 2)! (-x)^n:
        /// 22 terms leave 23 / 24! < 4e-23. Beyond, the numerator is at least
        /// 1 - 2/e = 0.26 and the closed form loses less than a digit.
        Real first_moment_integral(Real k, Time delta)
        {
            const Real x = k * delta;
            if (std::fabs(x) <= 1.0)
            {
                constexpr int n_terms = 22;
                Real c[n_terms];
                Real factorial = 2.0; // (n + 2)! at n = 0
                for (int n = 0; n < n_terms; ++n)
                {
                    c[n] = (n + 1) / factorial;
                    factorial *= n + 3;
                }
                Real g = 0.0;
                for (int n = n_terms - 1; n >= 0; --n)
                    g = g * -x + c[n];
                return delta * delta * g;
            }
            return (1.0 - std::exp(-x) * (1.0 + x)) / (k * k);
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

        CdsLegs legs;
        Real protection = 0.0;
        Time period_start = cds.accrual_start;
        for (std::size_t i = 0; i < cds.payment_times.size(); ++i)
        {
            const Time period_end = cds.period_end(i);
            const Real accrual = cds.accruals[i];
            legs.risky_annuity += accrual * discount.discount(cds.payment_times[i]) * credit.survival(period_end);

            // Default in (a, b] costs the premium accrued since period_start,
            // accrual · (τ - period_start) / (period_end - period_start), and
            // is covered from protection_start on. In a seasoned first period
            // (period_start < protection_start) that includes the premium
            // already accrued, paid at default instead of with the coupon
            // (O'Kane 2008, section 6.5.1).
            const Real accrual_rate = accrual / (period_end - period_start);
            Time a = std::max(period_start, cds.protection_start);
            if (period_start < cds.protection_start)
                legs.accrued = accrual_rate * (cds.protection_start - period_start);
            auto next = std::upper_bound(knots.begin(), knots.end(), a);
            while (a < period_end)
            {
                const Time b = (next != knots.end() && *next < period_end) ? *next++ : period_end;
                const Time delta = b - a;
                const Real survival_a = credit.survival(a);
                // Right limit at a: DiscountCurve is flat before its first
                // pillar (DF(0+) = DF(t_1), a deliberate convention), and the
                // legs follow the curve's own rule rather than a second one.
                const Real df_a = discount.discount(a > 0.0 ? a : std::nextafter(0.0, 1.0));
                const Real lambda = credit.hazard(0.5 * (a + b));
                const Real f = -std::log(discount.discount(b) / df_a) / delta;
                const Real k = lambda + f;
                const Real weight = survival_a * df_a * lambda;
                const Real i0 = survival_integral(k, delta);
                protection += weight * i0;
                legs.accrued_on_default +=
                    accrual_rate * weight * ((a - period_start) * i0 + first_moment_integral(k, delta));
                a = b;
            }
            period_start = period_end;
        }
        legs.risky_annuity += legs.accrued_on_default;
        legs.protection = (1.0 - recovery) * protection;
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
