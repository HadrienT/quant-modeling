#ifndef QM_SRC_ENGINES_ANALYTIC_LINEAR_LEGS_HPP
#define QM_SRC_ENGINES_ANALYTIC_LINEAR_LEGS_HPP

// The closed forms of swaps, swaptions, exchange options and CDS legs, written
// once on the number type: double for the pricers of swap.cpp and cds.cpp,
// aad::Number for the trade adjoints of risk/trade_risks.cpp. A curve is any
// callable or object giving ln P or P in T, so the formulas do not know how the
// curve is parametrised. Internal to src/.

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/instruments/credit/cds.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace quantModeling::linear_legs
{
    inline double cdf(double x)
    {
        return norm_cdf(x);
    }
    inline aad::Number cdf(const aad::Number &x)
    {
        return normal_cdf(x);
    }
    inline double pdf(double x)
    {
        return norm_pdf(x);
    }
    inline aad::Number pdf(const aad::Number &x)
    {
        return normal_dens(x);
    }
    inline double expm1_of(double x)
    {
        return std::expm1(x);
    }
    /// One node with the exact derivative e^x: exp(x) - 1 on the tape would
    /// lose the value's digits as x tends to 0.
    inline aad::Number expm1_of(const aad::Number &x)
    {
        return aad::Number::from_partials(std::expm1(x.value()), {&x}, {std::exp(x.value())});
    }

    /// Per unit notional, before the payer's sign.
    template <class T>
    struct SwapLegs
    {
        T annuity;  ///< Σ δ_i P_d(pay_i)
        T floating; ///< Σ (F_j + spread) τ_j P_d(pay_j)
    };

    /// `discount(t)` and `projection(t)` return discount factors in T.
    template <class T, class Discount, class Projection>
    SwapLegs<T> swap_legs(const InterestRateSwap &swap, const Discount &discount, const Projection &projection)
    {
        if (swap.fixed_leg.empty() || swap.floating_leg.empty())
            throw InvalidInput("value_swap: both legs need at least one coupon");
        SwapLegs<T> v{T(0.0), T(0.0)};
        for (const CouponPeriod &c : swap.fixed_leg)
            v.annuity += c.accrual * discount(c.payment);
        for (const CouponPeriod &c : swap.floating_leg)
        {
            if (!(c.accrual > 0.0) || !(c.end > c.start))
                throw InvalidInput("forward_rate: need end > start and a positive accrual");
            const T forward = (projection(c.start) / projection(c.end) - 1.0) / c.accrual;
            v.floating += (forward + swap.spread) * c.accrual * discount(c.payment);
        }
        return v;
    }

    /// Bachelier's price for a positive expiry and volatility.
    template <class T>
    T bachelier(bool payer, const T &forward, Real strike, Time expiry, const T &normal_vol, const T &annuity)
    {
        const Real w = payer ? 1.0 : -1.0;
        const T sd = normal_vol * std::sqrt(expiry);
        const T d = (forward - strike) / sd;
        return annuity * (w * (forward - strike) * cdf(T(w * d)) + sd * pdf(d));
    }

    /// The right to receive an asset worth `receive` against one worth `pay`,
    /// both today's values, the ratio lognormal with total deviation `sd`
    /// (Margrabe 1978): Black-Scholes and Garman-Kohlhagen are the cases
    /// where one or both assets are bonds.
    template <class T>
    T exchange_option(const T &receive, const T &pay, const T &sd)
    {
        using std::log;
        const T d1 = (log(receive / pay) + 0.5 * sd * sd) / sd;
        const T d2 = d1 - sd;
        return receive * cdf(d1) - pay * cdf(d2);
    }

    /// (1 - e^{-kΔ}) / k, stable as k → 0.
    template <class T>
    T survival_integral(const T &k, Time delta)
    {
        const T x = k * delta;
        if (std::fabs(to_double(x)) < 1e-6)
            return delta * (1.0 - 0.5 * x + x * x / 6.0);
        return -expm1_of(T(-x)) / k;
    }

    /// (1 - e^{-kΔ}(1 + kΔ)) / k² = ∫_0^Δ s e^{-ks} ds, stable as k → 0.
    /// With x = kΔ it is Δ² g(x), g(x) = (1 - e^{-x}(1 + x)) / x², whose
    /// numerator cancels as x → 0 (eps / x² relative, 8.7e-9 at x = 1e-4,
    /// #529). For |x| <= 1, g by its series sum_n (n + 1) / (n + 2)! (-x)^n:
    /// 22 terms leave 23 / 24! < 4e-23. Beyond, the numerator is at least
    /// 1 - 2/e = 0.26 and the closed form loses less than a digit.
    template <class T>
    T first_moment_integral(const T &k, Time delta)
    {
        using std::exp;
        const T x = k * delta;
        if (std::fabs(to_double(x)) <= 1.0)
        {
            constexpr int n_terms = 22;
            Real c[n_terms];
            Real factorial = 2.0; // (n + 2)! at n = 0
            for (int n = 0; n < n_terms; ++n)
            {
                c[n] = (n + 1) / factorial;
                factorial *= n + 3;
            }
            T g = T(0.0);
            for (int n = n_terms - 1; n >= 0; --n)
                g = g * -x + c[n];
            return delta * delta * g;
        }
        return (1.0 - exp(-x) * (1.0 + x)) / (k * k);
    }

    /// The legs of a CDS per unit notional, the protection for a unit loss.
    template <class T>
    struct CreditLegs
    {
        T coupons;            ///< Σ α_i DF(t_i) S(t_i)
        T accrued_on_default; ///< per unit of spread
        T protection;         ///< ∫ DF dP, before (1 - R)
        Real accrued = 0.0;   ///< at protection_start, undiscounted
    };

    /// `knots`, sorted and without repetition: every time where the hazard or
    /// the forward rate may change. `discount(t)`, `survival(t)` and
    /// `hazard(t)` in T.
    template <class T, class Discount, class Survival, class Hazard>
    CreditLegs<T> credit_legs(const CreditDefaultSwap &cds, const std::vector<Time> &knots, const Discount &discount,
                              const Survival &survival, const Hazard &hazard)
    {
        using std::log;
        CreditLegs<T> legs{T(0.0), T(0.0), T(0.0), 0.0};
        Time period_start = cds.accrual_start;
        for (std::size_t i = 0; i < cds.payment_times.size(); ++i)
        {
            const Time period_end = cds.period_end(i);
            const Real accrual = cds.accruals[i];
            legs.coupons += accrual * discount(cds.payment_times[i]) * survival(period_end);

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
                const T survival_a = survival(a);
                // Right limit at a: DiscountCurve is flat before its first
                // pillar (DF(0+) = DF(t_1), a deliberate convention), and the
                // legs follow the curve's own rule rather than a second one.
                const T df_a = discount(a > 0.0 ? a : std::nextafter(0.0, 1.0));
                const T lambda = hazard(0.5 * (a + b));
                const T f = -log(discount(b) / df_a) / delta;
                const T k = lambda + f;
                const T weight = survival_a * df_a * lambda;
                const T i0 = survival_integral(k, delta);
                const T i1 = first_moment_integral(k, delta);
                legs.protection += weight * i0;
                legs.accrued_on_default += accrual_rate * weight * ((a - period_start) * i0 + i1);
                a = b;
            }
            period_start = period_end;
        }
        return legs;
    }
} // namespace quantModeling::linear_legs

#endif // QM_SRC_ENGINES_ANALYTIC_LINEAR_LEGS_HPP
