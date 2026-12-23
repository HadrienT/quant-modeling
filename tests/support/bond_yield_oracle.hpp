#ifndef TESTS_SUPPORT_BOND_YIELD_ORACLE_HPP
#define TESTS_SUPPORT_BOND_YIELD_ORACLE_HPP

// A fixed-rate bond priced from its own yield, apart from the engines, in
// long double: the payments, the price at a yield y compounded f times a year
// (Hull 11e, section 4.10), the y that gives a price back (bisection), and the
// differences of that price in y that a modified duration, a convexity and a
// DV01 have to be (issue #831).

#include <algorithm>
#include <cmath>
#include <vector>

namespace bond_yield_oracle
{
    struct Payment
    {
        long double t, amount;
    };

    /// The contract as the library reads it: round(T f) equal periods, one at
    /// least, a coupon of rate x period at the end of each. f = 1 and a coupon
    /// of 0 for a zero coupon.
    inline std::vector<Payment> payments(double T, double coupon_rate, int f, double notional)
    {
        const int n = std::max(1, static_cast<int>(std::lround(T * f)));
        const long double dt = static_cast<long double>(T) / n;
        std::vector<Payment> out;
        for (int i = 1; i <= n; ++i)
            out.push_back({dt * i, notional * (coupon_rate * dt + (i == n ? 1.0L : 0.0L))});
        return out;
    }

    /// The price of each payment by `discount`, summed.
    template <class Discount>
    long double price_on(const std::vector<Payment> &flows, Discount &&discount)
    {
        long double out = 0.0L;
        for (const Payment &p : flows)
            out += p.amount * static_cast<long double>(discount(static_cast<double>(p.t)));
        return out;
    }

    inline long double price_at(const std::vector<Payment> &flows, int f, long double y)
    {
        long double out = 0.0L;
        for (const Payment &p : flows)
            out += p.amount * std::pow(1.0L + y / f, -f * p.t);
        return out;
    }

    /// The y of `price`, for a price that falls as y rises: bisection on the
    /// continuous rate, from -500 % to 2000 %, down to a long double's last bit.
    inline long double yield_of(const std::vector<Payment> &flows, int f, long double price)
    {
        long double low = -5.0L, high = 20.0L;
        for (int i = 0; i < 200; ++i)
        {
            const long double mid = 0.5L * (low + high);
            (price_at(flows, f, f * std::expm1(mid / f)) / price > 1.0L ? low : high) = mid;
        }
        return f * std::expm1(0.5L * (low + high) / f);
    }

    struct Numbers
    {
        double yield, macaulay, modified, convexity, dv01;
    };

    /// Five-point differences of price_at at the yield of `price`, step
    /// h = 0.01 / (T + 4): truncation at most (h (T + 4))^4 / 30 = 3e-10
    /// relative on the slopes, a third of it on the curvature; no rounding to
    /// speak of in long double.
    inline Numbers numbers(const std::vector<Payment> &flows, int f, long double price)
    {
        const long double y = yield_of(flows, f, price);
        const long double z = f * std::log1p(y / f);
        const long double h = 0.01L / (flows.back().t + 4.0L);
        const auto at_y = [&](long double x)
        { return price_at(flows, f, x); };
        const auto at_z = [&](long double x)
        { return price_at(flows, f, f * std::expm1(x / f)); };
        const auto slope = [h](auto &&p, long double x)
        { return (8.0L * (p(x + h) - p(x - h)) - (p(x + 2.0L * h) - p(x - 2.0L * h))) / (12.0L * h); };
        const long double curvature =
            (16.0L * (at_y(y + h) + at_y(y - h)) - (at_y(y + 2.0L * h) + at_y(y - 2.0L * h)) - 30.0L * at_y(y)) /
            (12.0L * h * h);
        const long double dy = slope(at_y, y);
        return {static_cast<double>(y), static_cast<double>(-slope(at_z, z) / price), static_cast<double>(-dy / price),
                static_cast<double>(curvature / price), static_cast<double>(-dy * 1e-4L)};
    }

    /// The same numbers from the weighted payment times at that yield
    /// (equations 4.8 and 4.13): no truncation, so a tighter reference than
    /// `numbers`, which in turn does not rest on these formulas.
    inline Numbers weighted_times(const std::vector<Payment> &flows, int f, long double price)
    {
        const long double y = yield_of(flows, f, price), growth = 1.0L + y / f;
        long double first = 0.0L, second = 0.0L;
        for (const Payment &p : flows)
        {
            const long double pv = p.amount * std::pow(growth, -f * p.t);
            first += p.t * pv;
            second += p.t * (p.t + 1.0L / f) * pv;
        }
        return {static_cast<double>(y), static_cast<double>(first / price), static_cast<double>(first / growth / price),
                static_cast<double>(second / growth / growth / price), static_cast<double>(first / growth * 1e-4L)};
    }

    /// Fisher-Weil: -d ln P / dh when every continuous zero rate moves by h,
    /// Σ t · amount · discount(t) / P. The Macaulay duration of a flat curve only.
    template <class Discount>
    double parallel_shift_duration(const std::vector<Payment> &flows, Discount &&discount)
    {
        long double value = 0.0L, first = 0.0L;
        for (const Payment &p : flows)
        {
            const long double pv = p.amount * static_cast<long double>(discount(static_cast<double>(p.t)));
            value += pv;
            first += p.t * pv;
        }
        return static_cast<double>(first / value);
    }
} // namespace bond_yield_oracle

#endif
