#ifndef QM_SRC_ENGINES_XVA_REGRESSION_ADJOINT_HPP
#define QM_SRC_ENGINES_XVA_REGRESSION_ADJOINT_HPP

// The derivatives of a value fitted by regression, for the adjoint runs of the
// exposure engines (blueprint/wp/23-xva.md §20, X8-A1). Internal to
// src/engines/xva.
//
// An option with early exercise is worth φ(x)·β on a path, and β depends on
// the market: holding it fixed would leave out the sensitivity of the value
// at a given state, most of the vega and a part of the delta. β solves
//
//     Σ_p φ(x_p) (Y_p − φ(x_p)·β) = 0
//
// over the pilot, Y_p what path p goes on to receive, so
//
//     dβ/dθ = H⁻¹ d/dθ Σ_p φ(x_p) (Y_p − φ(x_p)·β̂),   H = Σ_p φ φᵀ,
//
// β̂ held: one more pass over the pilot, its paths carried in a forward-mode
// number (utils/dual.hpp), eight inputs at a time. The rule is held as fitted
// (each pilot path exercises on the date it did, and stays in its bucket). An
// optimal rule makes the value stationary, so that costs nothing to first
// order; the rule of the paths the exposure is measured on is not held (a ramp,
// xva_risks.hpp).

#include "adjoint_support.hpp"

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/xva/xva_risks.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace quantModeling::xva_adjoint
{
    inline constexpr std::size_t kStates = 3;
    /// Of HeldRegression::memo. A bucket is below 64.
    inline constexpr std::uint8_t kExercised = 0x80, kBucket = 0x7F;

    /// The regressions of one trade, date by date, their coefficients in one
    /// row.
    struct FittedValue
    {
        std::size_t regressors = 1;
        std::vector<std::size_t> bucket_begin{0}; ///< per date, and the end
        std::vector<Real> edge;                   ///< per bucket, its upper edge
        std::vector<std::array<Real, kStates>> mean, scale;
        std::vector<std::size_t> term_begin{0}; ///< per bucket, and the end
        std::vector<std::array<int, kStates>> power;
        std::vector<Real> beta;

        bool fitted(std::size_t date) const { return bucket_begin[date] < bucket_begin[date + 1]; }
        std::size_t dates() const { return bucket_begin.size() - 1; }
        std::size_t terms(std::size_t bucket) const { return term_begin[bucket + 1] - term_begin[bucket]; }

        /// The next date's; a table of one regressor.
        void add(const BucketTable &t, int first, int count)
        {
            for (int b = first; b < first + count; ++b)
            {
                const std::size_t at = static_cast<std::size_t>(b);
                edge.push_back(t.edge[at]);
                mean.push_back({t.center[at], 0.0, 0.0});
                scale.push_back({t.scale[at], 1.0, 1.0});
                for (int j = t.term_first[at]; j < t.term_first[at] + t.terms[at]; ++j)
                {
                    power.push_back({t.power[static_cast<std::size_t>(j)], 0, 0});
                    beta.push_back(t.beta[static_cast<std::size_t>(j)]);
                }
                term_begin.push_back(beta.size());
            }
            bucket_begin.push_back(edge.size());
        }

        void add(const BucketedRegression &r)
        {
            for (std::size_t b = 0; b < r.buckets(); ++b)
            {
                const scripting::ExerciseRegression &c = r.bucket(b).coefficients();
                edge.push_back(b < r.edges().size() ? r.edges()[b] : 0.0);
                std::array<Real, kStates> m{}, s{1.0, 1.0, 1.0};
                std::copy(c.mean.begin(), c.mean.end(), m.begin());
                std::copy(c.scale.begin(), c.scale.end(), s.begin());
                mean.push_back(m);
                scale.push_back(s);
                for (std::size_t j = 0; j < c.beta.size(); ++j)
                {
                    std::array<int, kStates> e{};
                    std::copy(c.terms[j].begin(), c.terms[j].end(), e.begin());
                    power.push_back(e);
                    beta.push_back(c.beta[j]);
                }
                term_begin.push_back(beta.size());
            }
            bucket_begin.push_back(edge.size());
        }

        /// The bucket of a state, among all of the trade's.
        std::size_t bucket(std::size_t date, Real first) const
        {
            std::size_t b = bucket_begin[date];
            while (b + 1 < bucket_begin[date + 1] && !(first < edge[b]))
                ++b;
            return b;
        }

        /// The monomials at `x`; `out` has terms(bucket) of them.
        template <class T>
        void basis(std::size_t bucket, const T *x, T *out) const
        {
            std::array<T, kStates> z;
            for (std::size_t k = 0; k < regressors; ++k)
                z[k] = (x[k] - mean[bucket][k]) / scale[bucket][k];
            for (std::size_t j = term_begin[bucket]; j < term_begin[bucket + 1]; ++j)
            {
                T phi(1.0);
                for (std::size_t k = 0; k < regressors; ++k)
                    for (int d = 0; d < power[j][k]; ++d)
                        phi = phi * z[k];
                *out++ = phi;
            }
        }

        /// The polynomial at `x`, with coefficients of any number type.
        template <class T, class B>
        T value(std::size_t date, const T *x, const B *coefficients) const
        {
            if (!fitted(date))
                return T(0.0);
            const std::size_t b = bucket(date, value_of(x[0]));
            std::array<T, kStates> z;
            for (std::size_t k = 0; k < regressors; ++k)
                z[k] = (x[k] - mean[b][k]) / scale[b][k];
            T v(0.0);
            for (std::size_t j = term_begin[b]; j < term_begin[b + 1]; ++j)
            {
                // Its factors, the constant 1 left out: fewer nodes on a tape.
                const T *factor[2] = {nullptr, nullptr};
                T rest(1.0);
                int count = 0;
                for (std::size_t k = 0; k < regressors; ++k)
                    for (int d = 0; d < power[j][k]; ++d, ++count)
                    {
                        if (count < 2)
                            factor[count] = &z[k];
                        else
                            rest = count == 2 ? z[k] : T(rest * z[k]);
                    }
                if (count == 0)
                    v = v + coefficients[j];
                else if (count == 1)
                    v = v + coefficients[j] * *factor[0];
                else if (count == 2)
                    v = v + coefficients[j] * *factor[0] * *factor[1];
                else
                    v = v + coefficients[j] * *factor[0] * *factor[1] * rest;
            }
            return v;
        }
    };

    /// The pilot as one trade's fit read it, for a run on a bumped market that
    /// has to differ from the first by the market alone (xva_risks.hpp).
    struct HeldRegression
    {
        /// The fit of the first market.
        FittedValue fit;
        /// Per pilot path and date: the bucket, and kExercised.
        std::vector<std::uint8_t> memo;
        /// H⁻¹ (per bucket, one after the other) and the left-hand side above.
        std::vector<Real> inverse, score;
        /// Its value, and the pilot's mean payoff.
        Real today = 0.0, pilot_today = 0.0;
    };

    /// What one pilot path adds to the left-hand side, in T.
    template <class T>
    struct Score
    {
        std::vector<T> g; ///< one per coefficient
        T today{0.0};     ///< the deflated payoff of the rule
        explicit Score(std::size_t coefficients = 0)
            : g(coefficients, T(0.0)) {}
    };

    /// One fitted date of one path: the regressors `x`, the target, in the
    /// bucket the path was fitted in. `normal`: Σ φ φᵀ is wanted as well.
    template <class T>
    void add_to_score(const FittedValue &fit, std::size_t bucket, const T *x, const T &target, Score<T> &score,
                      std::vector<T> &phi, std::vector<Real> *normal, const std::vector<std::size_t> &normal_begin)
    {
        const std::size_t terms = fit.terms(bucket), first = fit.term_begin[bucket];
        phi.resize(terms);
        fit.basis(bucket, x, phi.data());
        T residual = target;
        for (std::size_t j = 0; j < terms; ++j)
            residual = residual - fit.beta[first + j] * phi[j];
        for (std::size_t j = 0; j < terms; ++j)
            score.g[first + j] += phi[j] * residual;
        if (normal != nullptr)
            for (std::size_t j = 0; j < terms; ++j)
                for (std::size_t k = 0; k <= j; ++k)
                    (*normal)[normal_begin[bucket] + j * terms + k] += value_of(phi[j]) * value_of(phi[k]);
    }

    /// The inverse of a symmetric positive matrix given by its lower triangle
    /// (n × n, in place). A direction the rows do not span — a regressor that
    /// does not move — gets a row and a column of zeros, as the pivoted QR of
    /// the fit gives it no coefficient.
    inline void invert_normal(Real *a, std::size_t n)
    {
        std::vector<Real> l(n * n, 0.0), inverse(n * n, 0.0);
        std::vector<bool> kept(n, true);
        for (std::size_t j = 0; j < n; ++j)
        {
            Real d = a[j * n + j];
            for (std::size_t k = 0; k < j; ++k)
                d -= l[j * n + k] * l[j * n + k];
            if (!(d > 1e-12 * a[j * n + j]))
            {
                kept[j] = false;
                continue;
            }
            l[j * n + j] = std::sqrt(d);
            for (std::size_t i = j + 1; i < n; ++i)
            {
                Real v = a[i * n + j];
                for (std::size_t k = 0; k < j; ++k)
                    v -= l[i * n + k] * l[j * n + k];
                l[i * n + j] = v / l[j * n + j];
            }
        }
        for (std::size_t c = 0; c < n; ++c)
        {
            if (!kept[c])
                continue;
            std::vector<Real> x(n, 0.0);
            for (std::size_t i = c; i < n; ++i)
            {
                if (!kept[i])
                    continue;
                Real v = i == c ? 1.0 : 0.0;
                for (std::size_t k = c; k < i; ++k)
                    v -= l[i * n + k] * x[k];
                x[i] = v / l[i * n + i];
            }
            for (std::size_t i = n; i-- > 0;)
            {
                if (!kept[i])
                {
                    x[i] = 0.0;
                    continue;
                }
                Real v = x[i];
                for (std::size_t k = i + 1; k < n; ++k)
                    v -= l[k * n + i] * x[k];
                x[i] = v / l[i * n + i];
            }
            for (std::size_t i = 0; i < n; ++i)
                inverse[i * n + c] = x[i];
        }
        std::copy(inverse.begin(), inverse.end(), a);
    }

    /// The fitted coefficients and today's value as functions of the inputs
    /// of the run: level + Σ_j slope_j (θ_j − θ_j⁰).
    struct RegressionSlopes
    {
        /// The inputs, as indices into Params::all().
        std::vector<std::size_t> inputs;
        std::vector<Real> beta, beta_slopes; ///< slopes at [coefficient × inputs + j]
        Real today = 0.0;
        std::vector<Real> today_slopes;

        /// The slopes of the same regressions in other inputs.
        void append(const RegressionSlopes &other)
        {
            const std::size_t mine = inputs.size(), more = other.inputs.size();
            inputs.insert(inputs.end(), other.inputs.begin(), other.inputs.end());
            today_slopes.insert(today_slopes.end(), other.today_slopes.begin(), other.today_slopes.end());
            std::vector<Real> joined;
            joined.reserve(beta.size() * inputs.size());
            for (std::size_t c = 0; !beta_slopes.empty() && c < beta.size(); ++c)
            {
                joined.insert(joined.end(), &beta_slopes[c * mine], &beta_slopes[c * mine] + mine);
                joined.insert(joined.end(), &other.beta_slopes[c * more], &other.beta_slopes[c * more] + more);
            }
            beta_slopes = std::move(joined);
        }

        /// In T. A run on doubles is at the level.
        template <class T>
        T linear(Real level, const Real *slope, const std::vector<const T *> &leaves) const
        {
            T v(level);
            if (slope == nullptr)
                return v;
            // Four inputs to a node of the tape.
            std::array<std::size_t, 4> at{};
            std::size_t held = 0;
            const auto term = [&](std::size_t j)
            { return slope[at[j]] * (*leaves[inputs[at[j]]] - value_of(*leaves[inputs[at[j]]])); };
            for (std::size_t j = 0; j < inputs.size(); ++j)
            {
                if (slope[j] == 0.0)
                    continue;
                at[held++] = j;
                if (held == 4)
                {
                    v = v + term(0) + term(1) + term(2) + term(3);
                    held = 0;
                }
            }
            for (std::size_t j = 0; j < held; ++j)
                v = v + term(j);
            return v;
        }
        /// The coefficients as inputs of their own, at their levels: on a tape
        /// one leaf each, whose adjoints chain() takes down to the inputs.
        /// Recording them as functions of the inputs takes six nodes each.
        template <class T>
        std::vector<T> coefficients() const { return {beta.begin(), beta.end()}; }
        /// Adds to `risks`, one row of inputs, what goes through coefficients
        /// whose adjoints are `adjoint(c)`.
        template <class Adjoint>
        void chain(const Adjoint &adjoint, Real *risks) const
        {
            if (beta_slopes.empty())
                return;
            for (std::size_t c = 0; c < beta.size(); ++c)
                if (const Real a = adjoint(c); a != 0.0)
                    for (std::size_t j = 0; j < inputs.size(); ++j)
                        risks[inputs[j]] += a * beta_slopes[c * inputs.size() + j];
        }
        template <class T>
        T value_today(const std::vector<const T *> &leaves) const
        {
            return linear<T>(today, today_slopes.empty() ? nullptr : today_slopes.data(), leaves);
        }
    };

    /**
     * The half-width of the ramp of an exercise date: `fraction` of a standard
     * deviation of the state on each side of the boundary, in units of
     * `gain`, what exercising is worth above waiting. The boundary is the sign
     * change nearest the mean, within five deviations; without one there is
     * nothing to smooth, and the width is 0.
     */
    template <class Gain>
    Real ramp_width(const Gain &gain, Real mean, Real sd, Real fraction)
    {
        if (!(sd > 0.0) || !(fraction > 0.0))
            return 0.0;
        constexpr int kSteps = 100; // a twentieth of a deviation each
        for (int j = 0; j < kSteps; ++j)
            for (const Real side : {1.0, -1.0})
            {
                Real from = mean + side * sd * 0.05 * j, to = from + side * sd * 0.05;
                const bool exercised = gain(from) > 0.0;
                if ((gain(to) > 0.0) == exercised)
                    continue;
                for (int step = 0; step < 40; ++step)
                {
                    const Real middle = 0.5 * (from + to);
                    ((gain(middle) > 0.0) == exercised ? from : to) = middle;
                }
                const Real boundary = 0.5 * (from + to), reach = fraction * sd;
                return 0.5 * std::abs(gain(boundary + reach) - gain(boundary - reach));
            }
        return 0.0;
    }

    /// The pilot is cut in this many blocks of paths, added up in order: the
    /// result does not depend on the threads.
    inline constexpr std::size_t kPilotBlocks = 16;

    template <class Run>
    void for_each_pilot_block(std::size_t paths, ThreadPool *pool, const Run &run)
    {
        std::vector<TaskHandle> handles;
        for (std::size_t b = 0; b < kPilotBlocks; ++b)
        {
            const std::size_t first = b * paths / kPilotBlocks, last = (b + 1) * paths / kPilotBlocks;
            if (pool == nullptr || pool->num_threads() == 0)
                run(b, first, last);
            else
                handles.push_back(pool->spawn_task(
                    [&run, b, first, last]
                    {
                        run(b, first, last);
                        return true;
                    }));
        }
        if (!handles.empty())
            pool->active_wait_all(handles);
    }

    /**
     * The slopes of one trade's regressions, from its pilot replayed.
     *
     * `Replay` is one path of the pilot in a number type T, held as it was
     * fitted: `replay(setup, workspace, path, memo, decide, score, normal,
     * normal_begin)` adds the path to the score; with `decide` it writes the
     * path's buckets and exercise to `memo`, from the values, and otherwise
     * reads them. `base` is the set-up on doubles, `tangents[c]` the one
     * whose directions are the inputs c × kDirections and after.
     *
     * With `held`, whose fit `fit` then is, the coefficients of the market of
     * `base` under it, instead of slopes.
     */
    template <class SetupReal, class SetupDirection, class Replay>
    RegressionSlopes regression_slopes(const FittedValue &fit, Real value_today, std::vector<std::size_t> inputs,
                                       std::size_t paths, const SetupReal &base,
                                       const std::vector<SetupDirection> &tangents, const Replay &replay,
                                       ThreadPool *pool, const HeldRegression *held, HeldRegression *keep)
    {
        const std::size_t C = fit.beta.size(), P = inputs.size(), n = fit.dates();
        std::vector<std::size_t> normal_begin{0};
        for (std::size_t b = 0; b < fit.edge.size(); ++b)
            normal_begin.push_back(normal_begin.back() + fit.terms(b) * fit.terms(b));

        struct Block
        {
            Score<Real> score;
            std::vector<Real> normal, slopes, today_slopes;
        };
        std::vector<Block> blocks(kPilotBlocks);
        if (keep != nullptr)
            keep->memo.assign(paths * n, 0);
        for_each_pilot_block(
            paths, pool,
            [&](std::size_t b, std::size_t first, std::size_t last)
            {
                Block &out = blocks[b];
                out.score = Score<Real>(C);
                if (held == nullptr)
                    out.normal.assign(normal_begin.back(), 0.0);
                std::vector<Score<Direction>> scores(tangents.size(), Score<Direction>(C));
                auto workspace = replay.template workspace<Real>();
                auto tangent_workspace = replay.template workspace<Direction>();
                std::vector<std::uint8_t> memo(n);
                for (std::size_t p = first; p < last; ++p)
                {
                    if (held != nullptr)
                        std::copy_n(held->memo.begin() + static_cast<std::ptrdiff_t>(p * n), n, memo.begin());
                    replay(base, workspace, p, memo.data(), held == nullptr, out.score,
                           held == nullptr ? &out.normal : nullptr, normal_begin);
                    if (keep != nullptr)
                        std::copy(memo.begin(), memo.end(), keep->memo.begin() + static_cast<std::ptrdiff_t>(p * n));
                    for (std::size_t c = 0; c < tangents.size(); ++c)
                        replay(tangents[c], tangent_workspace, p, memo.data(), false, scores[c], nullptr,
                               normal_begin);
                }
                if (tangents.empty())
                    return;
                out.slopes.resize(C * P);
                for (std::size_t j = 0; j < P; ++j)
                {
                    const Score<Direction> &s = scores[j / kDirections];
                    const std::size_t d = j % kDirections;
                    for (std::size_t c = 0; c < C; ++c)
                        out.slopes[c * P + j] = s.g[c].d[d];
                    out.today_slopes.push_back(s.today.d[d]);
                }
            });

        std::vector<Real> score(C, 0.0), normal(normal_begin.back(), 0.0), slopes(tangents.empty() ? 0 : C * P, 0.0);
        Real pilot_today = 0.0;
        RegressionSlopes out;
        out.inputs = std::move(inputs);
        if (!tangents.empty())
            out.today_slopes.assign(P, 0.0);
        const auto add = [](std::vector<Real> &to, const std::vector<Real> &from)
        {
            for (std::size_t j = 0; j < from.size(); ++j)
                to[j] += from[j];
        };
        for (const Block &b : blocks)
        {
            add(score, b.score.g);
            add(normal, b.normal);
            add(slopes, b.slopes);
            add(out.today_slopes, b.today_slopes);
            pilot_today += b.score.today;
        }
        const Real weight = 1.0 / static_cast<Real>(paths);
        pilot_today *= weight;
        for (Real &s : out.today_slopes)
            s *= weight;

        // Bucket by bucket: H⁻¹ times each right-hand side.
        const std::vector<Real> &inverse = held != nullptr ? held->inverse : normal;
        const auto solve = [&](const std::vector<Real> &rhs, std::size_t columns, std::vector<Real> &x)
        {
            x.assign(C * columns, 0.0);
            for (std::size_t b = 0; b < fit.edge.size(); ++b)
            {
                const std::size_t terms = fit.terms(b), at = fit.term_begin[b];
                for (std::size_t j = 0; j < terms; ++j)
                    for (std::size_t k = 0; k < terms; ++k)
                    {
                        const Real h = inverse[normal_begin[b] + j * terms + k];
                        for (std::size_t c = 0; c < columns; ++c)
                            x[(at + j) * columns + c] += h * rhs[(at + k) * columns + c];
                    }
            }
        };
        if (held != nullptr)
        {
            for (std::size_t c = 0; c < C; ++c)
                score[c] -= held->score[c];
            solve(score, 1, out.beta);
            for (std::size_t c = 0; c < C; ++c)
                out.beta[c] += fit.beta[c];
            out.today = held->today + pilot_today - held->pilot_today;
            return out;
        }
        for (std::size_t b = 0; b < fit.edge.size(); ++b)
            invert_normal(normal.data() + normal_begin[b], fit.terms(b));
        out.beta = fit.beta;
        out.today = value_today;
        if (!tangents.empty())
            solve(slopes, P, out.beta_slopes);
        if (keep != nullptr)
        {
            keep->fit = fit;
            keep->inverse = normal;
            keep->score = score;
            keep->today = value_today;
            keep->pilot_today = pilot_today;
        }
        return out;
    }
} // namespace quantModeling::xva_adjoint

namespace quantModeling
{
    struct HeldRegressions
    {
        std::vector<xva_adjoint::HeldRegression> trades;
    };
} // namespace quantModeling

#endif // QM_SRC_ENGINES_XVA_REGRESSION_ADJOINT_HPP
