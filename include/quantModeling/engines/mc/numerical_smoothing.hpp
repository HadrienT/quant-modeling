#ifndef QM_ENGINES_MC_NUMERICAL_SMOOTHING_HPP
#define QM_ENGINES_MC_NUMERICAL_SMOOTHING_HPP

#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/smoothing_plan.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <span>
#include <vector>

/**
 * @file numerical_smoothing.hpp
 * @brief Numerical smoothing of a payoff with jumps, as the estimator of a
 *        multilevel level (Bayer, Ben Hammouda & Tempone, arxiv-2003.05708
 *        §2.2 and §3; issue #748, blueprint/wp/26-performance.md "§ #748").
 *
 * The path's Brownian motion is split along its terminal value (their eq.
 * 2.6): W(t) = t y / sqrt(T) + B(t), y = W(T) / sqrt(T) ~ N(0, 1) independent
 * of the bridge B. On the normalised draws, z = z_B + y d with
 * d_k = sqrt(dt_k / T): whatever made z (independent draws, Sobol points
 * through a Brownian bridge, the sums of a finer level's), y = d . z and
 * z_B = z - y d. Given B, the smoothed sample is the payoff integrated over y
 * (their eq. 2.10):
 *
 *  1. the roots in y of the levels where the payoff jumps or has a corner
 *     (SmoothingPlan), by Newton on the path and its tangent in y
 *     (ISimulationModel::log_spot_tangent) -- one root for all the dates of a
 *     barrier, that of max_d ln S_d - ln L_d -- safeguarded by a bracket,
 *     since their monotonicity and growth conditions (2.3, 2.4) hold for the
 *     continuous spot, not for every step of a discretised local vol;
 *  2. Gauss-Legendre in u = N(y) on each piece between two roots. They use a
 *     Laguerre rule in y (eq. 2.11); in u a constant piece is exact with one
 *     node and no piece is infinite. A piece whose first and last nodes pay
 *     the same is taken as constant -- below the strike a call costs two
 *     evaluations, not eight;
 *  3. the correction that keeps the estimator unbiased. The rule on a piece
 *     is the exact integral of q, the polynomial through its nodes' payoffs.
 *     The path's own y has not been used: it is a draw of the direction,
 *     independent of B, so P(y) - q(N(y)) has expectation, given B, exactly
 *     the integral less the rule. The sample is
 *
 *         sum of the rules + P(y) - q(N(y)),
 *
 *     the hard payoff of the path with q as its control variate. Its
 *     expectation given B is the integral of the hard payoff whatever the
 *     nodes, the Newton tolerance, or a root the search missed: what the
 *     paper's error II (eq. 3.4) leaves on the finest level is gone, for one
 *     path evaluation a sample. (#748 planned the 64-node rule less the
 *     8-node one on a fraction of the paths, which leaves the 64-node rule's
 *     error and the roots'.)
 *
 * On a level l >= 1 the fine and the coarse path have the same y and the same
 * B, each its own roots: the coupling of their eq. 3.1.
 */
namespace quantModeling
{

    /// The defline without the step monitors: the model then draws its plain
    /// steps, and fill_hard_monitors() gives the script the payoffs the
    /// monitors replace.
    inline std::vector<SampleDef> hard_defline(std::vector<SampleDef> defline)
    {
        for (SampleDef &d : defline)
            d.monitors.clear();
        return defline;
    }

    /// The monitors of an event read off its spot: a knock-out 0 at or past
    /// its level and 1 otherwise, a lastStep*() the payoff itself.
    template <class T>
    void fill_hard_monitors(const SampleDef &def, Sample<T> &smp)
    {
        smp.monitored.assign(def.monitors.size(), T(1.0));
        if (def.monitors.empty())
            return;
        const T S = smp.spots[0];
        mc::fill_last_step(def, smp, S, T(0.0));
        for (std::size_t m = 0; m < def.monitors.size(); ++m)
            if (def.monitors[m].kind == StepQuantity::KnockOut)
                smp.monitored[m] = (def.monitors[m].above ? S >= def.monitors[m].level : S <= def.monitors[m].level) ? T(0.0) : T(1.0);
    }

    /// What the smoothed samples of one path grid cost.
    struct SmoothingWork
    {
        long long samples = 0;
        long long paths = 0;    ///< whole paths priced (quadrature nodes, correction)
        long long tangents = 0; ///< paths with their tangent (root searches)
        double path_steps = 0.0, tangent_steps = 0.0;

        double steps() const { return path_steps + tangent_steps; }
        double evaluations() const
        {
            return samples > 0 ? static_cast<double>(paths + tangents) / static_cast<double>(samples) : 0.0;
        }
    };

    class PathSmoother
    {
      public:
        /// |y| beyond: a Gaussian mass below 2e-33.
        static constexpr double kMaxY = 12.0;
        /// A Newton step shorter than this ends the search. The convergence
        /// is quadratic, so the root is then known to ~1e-12; what is left
        /// costs variance, not bias (the correction).
        static constexpr double kTolerance = 1e-6;

        /// `defline`: the product's own; `model`: initialised on
        /// hard_defline(defline). Both outlive the smoother.
        PathSmoother(const std::vector<SampleDef> &defline, const ISimulationModel<Real> &model,
                     const SmoothingPlan &plan)
            : defline_(defline), model_(model), plan_(plan), dim_(model.sim_dim()), nodes_(plan.constant_between_roots ? 1 : plan.nodes)
        {
            if (nodes_ < 1 || nodes_ > 64)
                throw InvalidInput("numerical smoothing: 1 to 64 quadrature nodes a piece");
            const BrownianLayout layout = model.brownian_layout();
            log_spot_.resize(defline.size());
            slope_.resize(defline.size());
            direction_.assign(dim_, 0.0);
            base_.assign(dim_, 0.0);
            draws_.assign(dim_, 0.0);
            if (!layout.covers(dim_) || layout.stride != 1 ||
                !model.log_spot_tangent(base_, direction_, log_spot_, slope_))
                throw InvalidInput("numerical smoothing needs a model with one Brownian draw a step and the "
                                   "tangent of its spot along it: local vol");
            Time prev = 0.0;
            for (std::size_t k = 0; k < dim_; ++k)
            {
                direction_[k] = std::sqrt((layout.times[k] - prev) / layout.times.back());
                prev = layout.times[k];
            }
            x_.resize(static_cast<std::size_t>(nodes_));
            w_.resize(x_.size());
            gauss_legendre_rule(nodes_, x_.data(), w_.data());
            bary_.assign(x_.size(), 1.0);
            for (std::size_t i = 0; i < x_.size(); ++i)
                for (std::size_t j = 0; j < x_.size(); ++j)
                    if (i != j)
                        bary_[i] /= x_[i] - x_[j];
            node_value_.resize(x_.size());
        }

        const SmoothingWork &work() const { return work_; }

        /// Path evaluations a sample before any is measured: the tangent
        /// path at y = 0, about four a root, the nodes, the correction.
        double expected_evaluations() const
        {
            std::size_t roots = plan_.thresholds.size();
            for (const KnockOutSet &s : plan_.knock_outs)
                roots += (s.above.empty() ? 0 : 1) + (s.below.empty() ? 0 : 1);
            return 2.0 + 4.0 * static_cast<double>(roots) + static_cast<double>(nodes_);
        }

        /// The smoothed sample of the path drawn by `z` (time order);
        /// `payoff` prices a scenario, `path` is the caller's scratch.
        template <class Payoff>
        double operator()(std::span<const double> z, Scenario<Real> &path, Payoff &&payoff)
        {
            double y0 = 0.0;
            for (std::size_t k = 0; k < dim_; ++k)
                y0 += z[k] * direction_[k];
            for (std::size_t k = 0; k < dim_; ++k)
                base_[k] = z[k] - y0 * direction_[k];
            ++work_.samples;

            find_roots();

            const auto value_at = [&](std::span<const double> draws)
            {
                model_.generate_path(draws, path);
                ++work_.paths;
                work_.path_steps += static_cast<double>(dim_);
                for (std::size_t e = 0; e < defline_.size(); ++e)
                    fill_hard_monitors(defline_[e], path[e]);
                return payoff(static_cast<const Scenario<Real> &>(path));
            };

            double sum = 0.0, control = 0.0; // the rules, and q at the path's own y
            for (std::size_t i = 0; i + 1 < cuts_.size(); ++i)
            {
                const double a = cuts_[i], b = cuts_[i + 1];
                if (!(b > a) || b <= alive_lo_ || a >= alive_hi_)
                    continue; // empty, or knocked out: q = 0 there
                // In 1 - u on the upper half, for its tail's precision.
                const bool upper = a >= 0.0;
                const double ua = upper ? cdf(-b) : cdf(a), ub = upper ? cdf(-a) : cdf(b);
                const double half = 0.5 * (ub - ua), middle = 0.5 * (ua + ub);
                if (!(half > 0.0))
                    continue;
                const auto price_node = [&](std::size_t j)
                {
                    const double u = middle + half * x_[j];
                    const double y = upper ? -inverse_normal_cdf(u) : inverse_normal_cdf(u);
                    for (std::size_t k = 0; k < dim_; ++k)
                        draws_[k] = base_[k] + y * direction_[k];
                    node_value_[j] = value_at(draws_);
                };
                const std::size_t end = x_.size() - 1;
                price_node(0);
                if (end > 0)
                    price_node(end);
                if (node_value_[0] == node_value_[end])
                    std::fill(node_value_.begin(), node_value_.end(), node_value_[0]);
                else
                    for (std::size_t j = 1; j < end; ++j)
                        price_node(j);
                double piece = 0.0;
                for (std::size_t j = 0; j <= end; ++j)
                    piece += w_[j] * node_value_[j];
                sum += half * piece;
                if (y0 >= a && y0 < b)
                    control = interpolate(((upper ? cdf(-y0) : cdf(y0)) - middle) / half);
            }
            rule_ = sum;
            return sum + (value_at(z) - control);
        }

        /// The last sample's quadrature, before its correction (tests).
        double rule() const { return rule_; }

        /// The last sample's roots between -kMaxY and kMaxY, both included,
        /// in increasing order (tests).
        const std::vector<double> &cuts() const { return cuts_; }

      private:
        static double cdf(double x) { return 0.5 * std::erfc(-x * 0.70710678118654752440); }

        /// ln S and its tangent at events 0..last on the path at y.
        void tangent(double y, std::size_t last)
        {
            for (std::size_t k = 0; k < dim_; ++k)
                draws_[k] = base_[k] + y * direction_[k];
            model_.log_spot_tangent(draws_, direction_, {log_spot_.data(), last + 1}, {slope_.data(), last + 1});
            ++work_.tangents;
            work_.tangent_steps += static_cast<double>(dim_);
        }

        /// The root in [-kMaxY, kMaxY] of an increasing h(y, dh/dy), from
        /// `guess`; the end it stays short of when it has none.
        template <class H>
        static double root(H &&h, double guess)
        {
            double lo = -kMaxY, hi = kMaxY;
            bool lo_tried = false, hi_tried = false;
            double y = std::isfinite(guess) ? std::clamp(guess, lo, hi) : 0.0;
            for (int it = 0; it < 100; ++it)
            {
                double slope = 0.0;
                const double v = h(y, slope);
                if (v == 0.0)
                    return y;
                if (v < 0.0)
                {
                    if (y >= kMaxY)
                        return kMaxY;
                    lo = y, lo_tried = true;
                }
                else
                {
                    if (y <= -kMaxY)
                        return -kMaxY;
                    hi = y, hi_tried = true;
                }
                const double newton = slope > 0.0 ? y - v / slope : (v < 0.0 ? kMaxY : -kMaxY);
                if (newton > lo && newton < hi)
                {
                    if (std::fabs(newton - y) < kTolerance)
                        return newton;
                    y = newton;
                }
                // Out of the bracket: is there a root on that side at all?
                else if (newton >= hi && !hi_tried)
                    y = hi;
                else if (newton <= lo && !lo_tried)
                    y = lo;
                else
                    y = 0.5 * (lo + hi);
                if (hi - lo < 1e-12)
                    return 0.5 * (lo + hi);
            }
            return y;
        }

        /// The root of ln S(event) = ln level.
        double threshold_root(const SpotThreshold &t)
        {
            const double level = std::log(t.level);
            return root(
                [&](double y, double &slope)
                {
                    tangent(y, t.event);
                    slope = slope_[t.event];
                    return log_spot_[t.event] - level;
                },
                first_guess(t));
        }

        /// The y above (sign = 1) or below (-1) which a side's barriers
        /// knock out: sign * max_d sign (ln S_d - ln L_d) = 0. A maximum of
        /// increasing functions is increasing.
        double barrier_root(const std::vector<SpotThreshold> &side, double sign)
        {
            double guess = sign * kMaxY;
            for (const SpotThreshold &b : side)
                guess = sign * std::min(sign * guess, sign * first_guess(b));
            return root(
                [&](double y, double &slope)
                {
                    tangent(y, side.back().event);
                    double worst = -std::numeric_limits<double>::infinity();
                    for (const SpotThreshold &b : side)
                    {
                        const double v = sign * (log_spot_[b.event] - std::log(b.level));
                        if (v > worst)
                            worst = v, slope = slope_[b.event];
                    }
                    return sign * worst;
                },
                guess);
        }

        /// Newton's first step from y = 0, off the tangent path there.
        double first_guess(const SpotThreshold &t) const
        {
            return (std::log(t.level) - log0_[t.event]) / slope0_[t.event];
        }

        void find_roots()
        {
            tangent(0.0, defline_.size() - 1);
            log0_ = log_spot_, slope0_ = slope_;
            cuts_.assign({-kMaxY, kMaxY});
            alive_lo_ = -kMaxY, alive_hi_ = kMaxY;
            for (std::size_t s = 0; s < plan_.knock_outs.size(); ++s)
            {
                const KnockOutSet &set = plan_.knock_outs[s];
                const double hi = set.above.empty() ? kMaxY : barrier_root(set.above, 1.0);
                // Breached whatever y: nothing of this set is alive, nor of
                // the later ones, which contain it.
                const double lo = set.below.empty() || hi <= -kMaxY ? -kMaxY : barrier_root(set.below, -1.0);
                cuts_.push_back(lo), cuts_.push_back(hi);
                if (s == 0 && plan_.zero_once_knocked_out)
                    alive_lo_ = lo, alive_hi_ = hi;
                if (!(lo < hi))
                    break;
            }
            if (alive_lo_ < alive_hi_)
                for (const SpotThreshold &t : plan_.thresholds)
                    cuts_.push_back(threshold_root(t));
            std::sort(cuts_.begin(), cuts_.end());
        }

        /// The polynomial through the last piece's node values, at x in
        /// [-1, 1] (barycentric form).
        double interpolate(double x) const
        {
            double num = 0.0, den = 0.0;
            for (std::size_t j = 0; j < x_.size(); ++j)
            {
                if (x == x_[j])
                    return node_value_[j];
                const double c = bary_[j] / (x - x_[j]);
                num += c * node_value_[j];
                den += c;
            }
            return num / den;
        }

        const std::vector<SampleDef> &defline_;
        const ISimulationModel<Real> &model_;
        const SmoothingPlan &plan_;
        std::size_t dim_;
        int nodes_;
        std::vector<double> direction_; ///< d_k = sqrt(dt_k / T)
        std::vector<double> base_;      ///< the draws of the bridge, z - y d
        std::vector<double> draws_;
        std::vector<double> log_spot_, slope_, log0_, slope0_;
        std::vector<double> x_, w_, bary_, node_value_;
        std::vector<double> cuts_;
        double alive_lo_ = -kMaxY, alive_hi_ = kMaxY;
        double rule_ = 0.0;
        SmoothingWork work_;
    };

} // namespace quantModeling

#endif // QM_ENGINES_MC_NUMERICAL_SMOOTHING_HPP
