#include "quantModeling/market/discount_curve.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quantModeling
{

    DiscountCurve::DiscountCurve(Real flat_rate)
        : flat_rate_(flat_rate), use_flat_rate_(true)
    {
    }

    DiscountCurve::DiscountCurve(std::vector<Time> times, std::vector<Real> discount_factors,
                                 CurveExtrapolation extrapolation)
        : times_(std::move(times)), dfs_(std::move(discount_factors)), use_flat_rate_(false), extrapolation_(extrapolation)
    {
        validate_curve();
    }

    Real DiscountCurve::discount(Time t) const
    {
        if (t <= 0.0)
            return 1.0;

        if (use_flat_rate_ || times_.empty())
            return std::exp(-flat_rate_ * t);

        if (extrapolation_ == CurveExtrapolation::FlatForward)
        {
            if (t <= times_.front())
                return std::exp(std::log(dfs_.front()) * t / times_.front());
            if (t >= times_.back())
            {
                const std::size_t n = times_.size();
                const Real f = n == 1 ? -std::log(dfs_[0]) / times_[0]
                                      : -(std::log(dfs_[n - 1]) - std::log(dfs_[n - 2])) / (times_[n - 1] - times_[n - 2]);
                return dfs_.back() * std::exp(-f * (t - times_.back()));
            }
        }
        if (extrapolation_ == CurveExtrapolation::FlatZeroRate)
        {
            if (t <= times_.front())
                return std::exp(std::log(dfs_.front()) * t / times_.front());
            if (t >= times_.back())
                return std::exp(std::log(dfs_.back()) * t / times_.back());
        }
        if (t <= times_.front())
            return dfs_.front();
        if (t >= times_.back())
            return dfs_.back();

        const auto it = std::upper_bound(times_.begin(), times_.end(), t);
        const size_t idx = static_cast<size_t>(std::distance(times_.begin(), it));
        const Time t1 = times_[idx - 1];
        const Time t2 = times_[idx];
        const Real df1 = dfs_[idx - 1];
        const Real df2 = dfs_[idx];
        const Real w = (t - t1) / (t2 - t1);

        const Real log_df = (1.0 - w) * std::log(df1) + w * std::log(df2);
        return std::exp(log_df);
    }

    void DiscountCurve::log_discount_weights(Time t, std::vector<std::pair<std::size_t, Real>> &weights) const
    {
        weights.clear();
        if (t <= 0.0 || use_flat_rate_ || times_.empty())
            return;
        const std::size_t n = times_.size();
        if (extrapolation_ == CurveExtrapolation::FlatForward)
        {
            if (t <= times_.front())
            {
                weights.emplace_back(0, t / times_.front());
                return;
            }
            if (t >= times_.back())
            {
                if (n == 1)
                {
                    weights.emplace_back(0, t / times_[0]);
                    return;
                }
                // log DF_n + (t − t_n) (log DF_n − log DF_{n−1}) / (t_n − t_{n−1})
                const Real k = (t - times_[n - 1]) / (times_[n - 1] - times_[n - 2]);
                weights.emplace_back(n - 1, 1.0 + k);
                weights.emplace_back(n - 2, -k);
                return;
            }
        }
        if (extrapolation_ == CurveExtrapolation::FlatZeroRate)
        {
            if (t <= times_.front())
            {
                weights.emplace_back(0, t / times_.front());
                return;
            }
            if (t >= times_.back())
            {
                weights.emplace_back(n - 1, t / times_.back());
                return;
            }
        }
        if (t <= times_.front())
        {
            weights.emplace_back(0, 1.0);
            return;
        }
        if (t >= times_.back())
        {
            weights.emplace_back(n - 1, 1.0);
            return;
        }
        const auto it = std::upper_bound(times_.begin(), times_.end(), t);
        const std::size_t idx = static_cast<std::size_t>(std::distance(times_.begin(), it));
        const Real w = (t - times_[idx - 1]) / (times_[idx] - times_[idx - 1]);
        weights.emplace_back(idx - 1, 1.0 - w);
        weights.emplace_back(idx, w);
    }

    void DiscountCurve::validate_curve() const
    {
        if (times_.empty() || dfs_.empty() || times_.size() != dfs_.size())
            throw InvalidInput("DiscountCurve requires matching non-empty times and discount factors");

        Time prev = times_.front();
        if (!(prev > 0.0))
            throw InvalidInput("DiscountCurve times must be > 0");
        if (!(dfs_.front() > 0.0))
            throw InvalidInput("DiscountCurve discount factors must be > 0");

        for (size_t i = 1; i < times_.size(); ++i)
        {
            const Time t = times_[i];
            const Real df = dfs_[i];
            if (!(t > prev))
                throw InvalidInput("DiscountCurve times must be strictly increasing");
            if (!(df > 0.0))
                throw InvalidInput("DiscountCurve discount factors must be > 0");
            prev = t;
        }
    }

} // namespace quantModeling
