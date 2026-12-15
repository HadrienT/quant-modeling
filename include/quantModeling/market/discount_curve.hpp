#ifndef MARKET_DISCOUNT_CURVE_HPP
#define MARKET_DISCOUNT_CURVE_HPP

#include "quantModeling/core/types.hpp"

#include <cstddef>
#include <utility>
#include <vector>

namespace quantModeling
{

    /// What discount() does outside the pillars.
    enum class CurveExtrapolation
    {
        /// Discount factor held flat: DF(t) = DF(t_1) before the first
        /// pillar, DF(t_n) past the last (a zero forward rate there). The
        /// historical behaviour, kept for the curves built with it.
        FlatDiscountFactor,
        /// Forward rate held flat: log-linear from (0, 1) to the first
        /// pillar, the last segment's forward past the last one. What a
        /// projection curve needs, whose forwards before its first pillar
        /// must not vanish (blueprint/wp/21-rates.md §1).
        FlatForward,
        /// Zero rate held flat: log-linear from (0, 1) to the first pillar,
        /// the last pillar's zero rate -ln DF(t_n) / t_n past the last one.
        /// What an implied carry curve needs (issue 635): q(T) = the last
        /// observed carry beyond the last option expiry.
        FlatZeroRate
    };

    class DiscountCurve
    {
      public:
        explicit DiscountCurve(Real flat_rate);
        DiscountCurve(std::vector<Time> times, std::vector<Real> discount_factors,
                      CurveExtrapolation extrapolation = CurveExtrapolation::FlatDiscountFactor);

        Real discount(Time t) const;

        /// log discount(t) as a linear combination of the pillars' log
        /// discount factors: Σ weight · log DF(t_index), interpolation and
        /// extrapolation included (empty for t ≤ 0 or a flat-rate curve).
        /// What a differentiable copy of the curve needs (the Hull-White
        /// hybrid's curve adjoints).
        void log_discount_weights(Time t, std::vector<std::pair<std::size_t, Real>> &weights) const;

        /// The pillars between which discount() interpolates log-linearly
        /// (empty for a flat-rate curve) — where the forward rate may jump.
        const std::vector<Time> &pillar_times() const { return times_; }
        const std::vector<Real> &pillar_discount_factors() const { return dfs_; }
        CurveExtrapolation extrapolation() const { return extrapolation_; }

      private:
        std::vector<Time> times_;
        std::vector<Real> dfs_;
        Real flat_rate_ = 0.0;
        bool use_flat_rate_ = true;
        CurveExtrapolation extrapolation_ = CurveExtrapolation::FlatDiscountFactor;

        void validate_curve() const;
    };

} // namespace quantModeling

#endif
