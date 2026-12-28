#include "quantModeling/scripting/domain.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace quantModeling::scripting
{
    namespace
    {
        constexpr double kInf = std::numeric_limits<double>::infinity();

        /// 0 * inf is taken as 0 (a limit along the axis), otherwise ordinary.
        double mul(double x, double y)
        {
            if (x == 0.0 || y == 0.0)
                return 0.0;
            return x * y;
        }

        bool before(const Domain::Interval &a, const Domain::Interval &b)
        {
            return a.lo < b.lo || (a.lo == b.lo && a.hi < b.hi);
        }
    } // namespace

    bool Domain::Interval::is_singleton() const
    {
        return lo == hi && std::isfinite(lo);
    }

    bool Domain::Interval::contains(double v) const
    {
        return lo <= v && v <= hi;
    }

    // ── construction ─────────────────────────────────────────────────────────

    Domain Domain::singleton(double v)
    {
        Domain d;
        d.parts_.push_back({v, v});
        return d;
    }

    Domain Domain::closed(double lo, double hi)
    {
        Domain d;
        if (lo <= hi)
            d.parts_.push_back({lo, hi});
        return d;
    }

    Domain Domain::greater_than(double lo)
    {
        // strictly-open lower bound: nudge it up by one ULP so `(0, +inf)`
        // reads as all-positive (the endpoint is not attained).
        return closed(std::nextafter(lo, kInf), kInf);
    }

    Domain Domain::at_least(double lo)
    {
        return closed(lo, kInf);
    }

    Domain Domain::real_line()
    {
        return closed(-kInf, kInf);
    }

    Domain Domain::hull() const
    {
        // The parts are sorted and apart.
        return parts_.empty() ? Domain{} : closed(parts_.front().lo, parts_.back().hi);
    }

    // ── normalisation ────────────────────────────────────────────────────────

    void Domain::normalise()
    {
        // Sorted and apart already: the usual case, and a daily counter's
        // domain has thousands of values (issue #967).
        if (std::adjacent_find(parts_.begin(), parts_.end(),
                               [](const Interval &a, const Interval &b)
                               { return b.lo <= a.hi; }) == parts_.end())
            return;
        if (!std::is_sorted(parts_.begin(), parts_.end(), before))
            std::sort(parts_.begin(), parts_.end(), before);
        std::vector<Interval> merged;
        merged.push_back(parts_.front());
        for (std::size_t i = 1; i < parts_.size(); ++i)
        {
            Interval &last = merged.back();
            const Interval &cur = parts_[i];
            if (cur.lo <= last.hi) // overlap or touch -> fuse
                last.hi = std::max(last.hi, cur.hi);
            else
                merged.push_back(cur);
        }
        parts_ = std::move(merged);
    }

    void Domain::add_interval(Interval iv)
    {
        if (iv.lo <= iv.hi)
            parts_.push_back(iv);
    }

    // ── predicates ───────────────────────────────────────────────────────────

    bool Domain::is_discrete() const
    {
        if (parts_.empty())
            return false;
        for (const Interval &iv : parts_)
            if (!iv.is_singleton())
                return false;
        return true;
    }

    bool Domain::contains(double v) const
    {
        for (const Interval &iv : parts_)
            if (iv.contains(v))
                return true;
        return false;
    }

    bool Domain::all_positive() const
    {
        if (parts_.empty())
            return false;
        for (const Interval &iv : parts_)
            if (iv.lo <= 0.0)
                return false;
        return true;
    }

    bool Domain::all_negative() const
    {
        if (parts_.empty())
            return false;
        for (const Interval &iv : parts_)
            if (iv.hi >= 0.0)
                return false;
        return true;
    }

    bool Domain::all_non_negative() const
    {
        if (parts_.empty())
            return false;
        for (const Interval &iv : parts_)
            if (iv.lo < 0.0)
                return false;
        return true;
    }

    bool Domain::all_non_positive() const
    {
        if (parts_.empty())
            return false;
        for (const Interval &iv : parts_)
            if (iv.hi > 0.0)
                return false;
        return true;
    }

    // ── arithmetic ───────────────────────────────────────────────────────────

    Domain Domain::operator-() const
    {
        Domain d;
        d.parts_.reserve(parts_.size());
        for (auto iv = parts_.rbegin(); iv != parts_.rend(); ++iv) // stays sorted
            d.parts_.push_back({-iv->hi, -iv->lo});
        return d;
    }

    Domain Domain::operator+(const Domain &other) const
    {
        Domain d;
        for (const Interval &a : parts_)
            for (const Interval &b : other.parts_)
                d.add_interval({a.lo + b.lo, a.hi + b.hi});
        d.normalise();
        return d;
    }

    Domain Domain::operator-(const Domain &other) const
    {
        return *this + (-other);
    }

    Domain Domain::operator*(const Domain &other) const
    {
        Domain d;
        for (const Interval &a : parts_)
            for (const Interval &b : other.parts_)
            {
                const double c1 = mul(a.lo, b.lo);
                const double c2 = mul(a.lo, b.hi);
                const double c3 = mul(a.hi, b.lo);
                const double c4 = mul(a.hi, b.hi);
                d.add_interval({std::min({c1, c2, c3, c4}),
                                std::max({c1, c2, c3, c4})});
            }
        d.normalise();
        return d;
    }

    Domain Domain::operator/(const Domain &other) const
    {
        // Only the common, well-defined case: divide by a non-zero constant.
        if (other.parts_.size() == 1 && other.parts_.front().is_singleton() &&
            other.parts_.front().lo != 0.0)
            return *this * singleton(1.0 / other.parts_.front().lo);
        return real_line();
    }

    // ── free functions ───────────────────────────────────────────────────────

    Domain domain_union(const Domain &a, const Domain &b)
    {
        Domain d; // both are sorted: merged, not sorted again
        d.parts_.reserve(a.parts_.size() + b.parts_.size());
        std::merge(a.parts_.begin(), a.parts_.end(), b.parts_.begin(), b.parts_.end(), std::back_inserter(d.parts_),
                   before);
        d.normalise();
        return d;
    }

    Domain domain_min(const Domain &a, const Domain &b)
    {
        Domain d;
        for (const Domain::Interval &x : a.parts_)
            for (const Domain::Interval &y : b.parts_)
                d.add_interval(
                    {std::min(x.lo, y.lo), std::min(x.hi, y.hi)});
        d.normalise();
        return d;
    }

    Domain domain_max(const Domain &a, const Domain &b)
    {
        Domain d;
        for (const Domain::Interval &x : a.parts_)
            for (const Domain::Interval &y : b.parts_)
                d.add_interval(
                    {std::max(x.lo, y.lo), std::max(x.hi, y.hi)});
        d.normalise();
        return d;
    }

    Domain domain_abs(const Domain &a)
    {
        Domain d;
        for (const Domain::Interval &iv : a.parts_)
        {
            if (iv.lo >= 0.0)
                d.add_interval(iv);
            else if (iv.hi <= 0.0)
                d.add_interval({-iv.hi, -iv.lo});
            else
                d.add_interval({0.0, std::max(-iv.lo, iv.hi)});
        }
        d.normalise();
        return d;
    }

    Domain domain_exp(const Domain &a)
    {
        Domain d;
        for (const Domain::Interval &iv : a.parts_)
            d.add_interval({std::exp(iv.lo), std::exp(iv.hi)});
        d.normalise();
        return d;
    }

    Domain domain_log(const Domain &a)
    {
        if (!a.all_positive())
            return Domain::real_line();
        Domain d;
        for (const Domain::Interval &iv : a.parts_)
            d.add_interval({std::log(iv.lo), std::log(iv.hi)});
        d.normalise();
        return d;
    }

    Domain domain_sqrt(const Domain &a)
    {
        if (!a.all_non_negative())
            return Domain::real_line();
        Domain d;
        for (const Domain::Interval &iv : a.parts_)
            d.add_interval({std::sqrt(iv.lo), std::sqrt(iv.hi)});
        d.normalise();
        return d;
    }

} // namespace quantModeling::scripting
