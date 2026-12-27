#include "quantModeling/engines/xva/exercise_dual.hpp"

#include "quantModeling/engines/mc/lsm_dual.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace quantModeling
{
    namespace
    {
        using lsm_dual_detail::control_coefficients;
        using lsm_dual_detail::InnerControls;

        /// The state from one right to the next: x' = decay x + drift + sd Z,
        /// and the deflator scale exp(G x) on the right's date.
        struct Step
        {
            Real decay = 1.0, drift = 0.0, sd = 0.0;
            Real scale = 1.0, G = 0.0;

            Real move(Real x, Real z) const { return decay * x + drift + sd * z; }
            Real deflator(Real x) const { return scale * std::exp(G * x); }
        };

        std::vector<Step> steps_between_rights(const ExerciseRule &rule, const xva::StateDynamics &pricing)
        {
            std::vector<Step> steps(rule.rights());
            std::size_t i = 0;
            for (std::size_t k = 0; k < steps.size(); ++k)
            {
                const std::size_t date = rule.right_date(k);
                if (date < i || date >= pricing.decay.size())
                    throw InvalidInput("dual bound: the rights must be on the grid and increasing");
                Real variance = 0.0;
                for (; i <= date; ++i)
                {
                    steps[k].decay *= pricing.decay[i];
                    steps[k].drift = pricing.decay[i] * steps[k].drift + pricing.drift[i];
                    variance = pricing.decay[i] * pricing.decay[i] * variance + pricing.sd[i] * pricing.sd[i];
                }
                steps[k].sd = std::sqrt(variance);
                steps[k].scale = pricing.weight_scale[date];
                steps[k].G = pricing.weight_G[date];
            }
            return steps;
        }

        /// The clock of the martingale x(t) / decay(0, t) less its mean, one
        /// drawing step per right, scaled to end at 1: what InnerControls
        /// reads as the times of a Brownian motion.
        BrownianLayout martingale_clock(const std::vector<Step> &steps)
        {
            BrownianLayout layout;
            layout.factors = layout.stride = 1;
            Real decay = 1.0, clock = 0.0;
            for (const Step &s : steps)
            {
                decay *= s.decay;
                clock += s.sd * s.sd / (decay * decay);
                layout.times.push_back(clock);
            }
            for (Time &t : layout.times)
                t /= clock;
            return layout;
        }

        /// What the rule pays from right `first` on, started from state x at
        /// the right before, in antithetic pairs with control variates.
        class Continuation
        {
          public:
            Continuation(const ExerciseRule &rule, const std::vector<Step> &steps, const BrownianLayout &clock)
                : rule_(rule), steps_(steps), clock_(clock), draws_(steps.size())
            {
            }

            /// `pairs` pairs drawn from `source`: their controlled values, in
            /// values(). Each half of the pairs takes the coefficients fitted
            /// on the other, so that their mean is unbiased.
            Real mean(std::size_t first, Real x, std::size_t pairs, PhiloxGaussianSource &source)
            {
                controls_.set(clock_, first);
                const std::size_t q = controls_.size();
                y_.assign(pairs, 0.0);
                x_.assign(pairs * q, 0.0);
                for (std::size_t i = 0; i < pairs; ++i)
                {
                    for (std::size_t k = first; k < steps_.size(); ++k)
                        draws_[k] = source.next();
                    controls_.walk_along(draws_);
                    double *at = x_.data() + i * q;
                    for (const Real sign : {1.0, -1.0})
                    {
                        std::size_t stop = steps_.size();
                        y_[i] += 0.5 * run(first, x, sign, stop);
                        controls_.add(sign, stop, at);
                    }
                    for (std::size_t a = 0; a < q; ++a)
                        at[a] *= 0.5;
                }
                control_coefficients(y_, x_, q, 0, even_);
                control_coefficients(y_, x_, q, 1, odd_);
                Real sum = 0.0;
                for (std::size_t i = 0; i < pairs; ++i)
                {
                    const std::vector<double> &beta = i % 2 == 0 ? odd_ : even_;
                    for (std::size_t a = 0; a < q; ++a)
                        y_[i] -= beta[a] * x_[i * q + a];
                    sum += y_[i];
                }
                return sum / static_cast<Real>(pairs);
            }

            const std::vector<double> &values() const { return y_; }

          private:
            /// One path's deflated payoff; `stop`: the steps drawn when it
            /// exercised, all of them if it never did.
            Real run(std::size_t first, Real x, Real sign, std::size_t &stop) const
            {
                for (std::size_t k = first; k < steps_.size(); ++k)
                {
                    x = steps_[k].move(x, sign * draws_[k]);
                    const Real value = rule_.right_value(k, x);
                    if (rule_.rule_exercises(k, value, x))
                    {
                        stop = k + 1;
                        return value * steps_[k].deflator(x);
                    }
                }
                return 0.0;
            }

            const ExerciseRule &rule_;
            const std::vector<Step> &steps_;
            const BrownianLayout &clock_;
            InnerControls controls_;
            std::vector<double> draws_, y_, x_, even_, odd_;
        };

        void mean_and_error(const std::vector<double> &v, Real &mean, Real &error)
        {
            const Real n = static_cast<Real>(v.size());
            mean = 0.0;
            for (const double x : v)
                mean += x;
            mean /= n;
            Real squares = 0.0;
            for (const double x : v)
                squares += (x - mean) * (x - mean);
            error = v.size() > 1 ? std::sqrt(squares / (n - 1.0) / n) : std::numeric_limits<Real>::infinity();
        }
    } // namespace

    ExerciseDualBound exercise_dual_bound(const ExerciseRule &rule, const xva::StateDynamics &pricing,
                                          std::uint64_t seed, const ExerciseDualSettings &settings, ThreadPool *pool)
    {
        if (settings.outer_paths <= 0 || settings.inner_paths <= 0 || settings.primal_paths <= 0)
            throw InvalidInput("dual bound: the numbers of paths must be positive");
        const std::size_t rights = rule.rights();
        if (rights == 0)
            throw InvalidInput("dual bound: the trade has no right to exercise");
        const std::vector<Step> steps = steps_between_rights(rule, pricing);
        const BrownianLayout clock = martingale_clock(steps);
        const std::size_t outer = static_cast<std::size_t>(settings.outer_paths);
        const std::size_t inner_pairs = (static_cast<std::size_t>(settings.inner_paths) + 1) / 2;
        const std::size_t primal_pairs = (static_cast<std::size_t>(settings.primal_paths) + 1) / 2;

        ExerciseDualBound out;
        out.outer_paths = settings.outer_paths;
        out.inner_paths = static_cast<int>(2 * inner_pairs);
        out.primal_paths = static_cast<int>(2 * primal_pairs);
        {
            // Streams apart from the simulation's (seed) and its pilot's
            // (~seed).
            PhiloxGaussianSource source(seed ^ 0x5851F42D4C957F2Dull);
            source.set_path(0);
            Continuation rule_value(rule, steps, clock);
            rule_value.mean(0, 0.0, primal_pairs, source);
            mean_and_error(rule_value.values(), out.lower, out.lower_std_error);
        }

        std::vector<double> gaps(outer);
        std::vector<std::uint64_t> subs(outer, 0);
        const std::size_t workers = pool != nullptr ? pool->num_threads() + 1 : 1;
        run_in_chunks(
            pool, outer, std::max<std::size_t>(1, outer / (8 * workers)),
            [&](std::size_t from, std::size_t to)
            {
                PhiloxGaussianSource path(seed + 0x9E3779B97F4A7C15ull), sub(seed ^ 0xD1B54A32D192ED03ull);
                Continuation continuation(rule, steps, clock);
                for (std::size_t p = from; p < to; ++p)
                {
                    path.set_path(p);
                    Real x = 0.0;
                    // sum over the rights exercised so far of H_j - C_j.
                    Real paid = 0.0;
                    Real worst = -std::numeric_limits<Real>::infinity();
                    for (std::size_t k = 0; k < rights; ++k)
                    {
                        x = steps[k].move(x, path.next());
                        const Real value = rule.right_value(k, x);
                        const bool exercised = rule.rule_exercises(k, value, x);
                        if (!exercised && !(value > 0.0))
                            continue;
                        if (exercised)
                            worst = std::max(worst, -paid); // L_k = H_k
                        Real C = 0.0;
                        if (k + 1 < rights)
                        {
                            sub.set_path((static_cast<std::uint64_t>(p) << 20) | static_cast<std::uint64_t>(k));
                            C = continuation.mean(k + 1, x, inner_pairs, sub);
                            subs[p] += 2 * inner_pairs;
                        }
                        const Real advantage = value * steps[k].deflator(x) - C;
                        if (exercised)
                            paid += advantage;
                        else
                            worst = std::max(worst, advantage - paid);
                    }
                    gaps[p] = std::max(worst, -paid); // never exercising
                }
            });
        mean_and_error(gaps, out.gap, out.gap_std_error);
        for (const std::uint64_t s : subs)
            out.sub_paths += s;
        out.upper = out.lower + out.gap;
        out.upper_std_error = std::hypot(out.lower_std_error, out.gap_std_error);
        return out;
    }

} // namespace quantModeling
