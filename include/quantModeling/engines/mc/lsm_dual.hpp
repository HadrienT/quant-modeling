#ifndef QM_ENGINES_MC_LSM_DUAL_HPP
#define QM_ENGINES_MC_LSM_DUAL_HPP

#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{

    struct LsmDualSettings
    {
        /// Outer paths of the dual estimator (> 0).
        int outer_paths = 2000;
        /// Sub-simulations per exercise date reached on an outer path, in
        /// antithetic pairs (rounded up to an even number, >= 2).
        int inner_paths = 500;
        /// Leave out of the maximum the dates where exercising is worth
        /// exactly never exercising (see lsm_dual_bound). Off only to
        /// measure what it brings.
        bool skip_unchanged = true;
        /// Control variates in the sub-simulations (issue #638; see
        /// lsm_dual_bound): the squares of the sub-path's fresh Brownian
        /// increments, of mean exactly 0 for any model, their coefficients
        /// cross-fitted on the two halves of the antithetic pairs. On by
        /// default (maintainer, 2026-12-16): the worst gap on the 20 puts of
        /// qm_lsm_dual_bench drops from 0.096 to 0.019 for 1.7 % more time.
        /// Off keeps the plain mean, to the bit.
        bool inner_control = true;
    };

    /// The two bounds of an early-exercise script under its fitted rule, on
    /// the same outer paths, in the script's deflated currency (the price's
    /// units for a numeraire of 1 today).
    struct LsmDualBound
    {
        /// The rule's own value on the outer paths (the primal bound: below
        /// the true value for the holder's exercise(), above it for the
        /// issuer's call()).
        double primal = 0.0;
        double primal_std_error = 0.0;
        /// The dual bound (Andersen & Broadie 2004): above the true value for
        /// the holder, below it for the issuer -- of the Bermudan the script
        /// writes, not of a continuous-exercise American.
        double dual = 0.0;
        double dual_std_error = 0.0;
        /// The duality gap, E[max_k (Z_k - M_k)] (min for the issuer): dual
        /// minus the rule's value, path by path without the rule's own
        /// payoff noise -- so far tighter than dual_std_error. Andersen &
        /// Broadie's upper bound is a lower-bound estimate plus this gap,
        /// their errors in quadrature (price_by_script does so with its
        /// price).
        double gap = 0.0;
        double gap_std_error = 0.0;
        /// The gap path by path (outer path p's max_k (Z_k - M_k)), whose
        /// mean is `gap`. Two bounds of the same product, model and seed run
        /// on the same outer paths (and the same sub-path draws), so the
        /// difference of their gaps can be measured path by path, with the
        /// standard error of the paired differences rather than the two
        /// errors in quadrature (#733).
        std::vector<double> path_gaps;
        bool issuer = false;
        int outer_paths = 0;
        int inner_paths = 0;
        /// Sub-simulated paths in all (outer paths x dates reached x inner).
        std::uint64_t sub_paths = 0;
        double seconds = 0.0;

        std::string note() const
        {
            return std::string("dual bound (Andersen-Broadie, ") + std::to_string(outer_paths) + " outer x " +
                   std::to_string(inner_paths) + " inner paths): " + (issuer ? "lower " : "upper ") +
                   std::to_string(dual) + " +- " + std::to_string(dual_std_error) + ", gap " + std::to_string(gap) +
                   " +- " + std::to_string(gap_std_error) + ", " + std::to_string(seconds) + " s";
        }
    };

    namespace lsm_dual_detail
    {
        /// The gaussians of the model's drawing steps that end on or before
        /// `t`: the prefix a sub-simulation from `t` shares with its outer
        /// path (BrownianLayout: blocks of `stride` draws in time order).
        inline std::size_t shared_draws(const BrownianLayout &layout, Time t)
        {
            std::size_t blocks = 0;
            while (blocks < layout.times.size() && layout.times[blocks] <= t + 0.5 * TIMELINE_EPS)
                ++blocks;
            return blocks * layout.stride;
        }

        /// The control variates of a sub-simulation branching at block
        /// `first` (the first drawing step it draws afresh) and stopped by
        /// the rule after `stop` steps (those drawn by the event it
        /// exercised at; all of them if it never did): for each of the
        /// model's first `factors` (at most 3), the Hermite martingales of
        /// W_j, the sum of sqrt(dt_b) g_{b,j} over the fresh steps b, at the
        /// stopping time -- W, W^2 - t and W^3 - 3 t W, t the time since the
        /// branching. The draws are iid N(0, 1) whatever the model does with
        /// them, and the stopping step is decided on the draws up to it
        /// (bounded): by optional stopping each control has mean exactly 0
        /// given the outer path, for any model and any script.
        struct InnerControls
        {
            static constexpr std::size_t kDegrees = 3;
            std::size_t factors = 0, stride = 0, first = 0;
            std::vector<double> sqrt_dt; // per block from `first`
            std::vector<double> t_end;   // time since the branching at the end of each block from `first`

            std::size_t size() const { return factors * kDegrees; }

            void set(const BrownianLayout &layout, std::size_t first_block)
            {
                sqrt_dt.clear();
                t_end.clear();
                factors = std::min<std::size_t>(layout.factors, 3);
                stride = layout.stride;
                first = first_block;
                const std::size_t nb = layout.times.size();
                if (first >= nb)
                {
                    factors = 0;
                    return;
                }
                const double t_start = first == 0 ? 0.0 : layout.times[first - 1];
                for (std::size_t b = first; b < nb; ++b)
                {
                    sqrt_dt.push_back(std::sqrt(layout.times[b] - (b == 0 ? 0.0 : layout.times[b - 1])));
                    t_end.push_back(layout.times[b] - t_start);
                }
            }

            std::vector<double> walk; // W_j at the end of each block from `first`, factor-major

            /// W_j along the draws `g` (the whole path's): once per
            /// antithetic pair, the other sub-path's being its negative.
            void walk_along(const std::vector<double> &g)
            {
                const std::size_t m = sqrt_dt.size();
                walk.resize(factors * m);
                for (std::size_t j = 0; j < factors; ++j)
                {
                    double w = 0.0;
                    for (std::size_t i = 0; i < m; ++i)
                    {
                        w += sqrt_dt[i] * g[(first + i) * stride + j];
                        walk[j * m + i] = w;
                    }
                }
            }

            /// Adds the controls of the last walk_along's draws times `sign`
            /// (+1, or -1 for the antithetic sub-path), stopped after `stop`
            /// steps, to `x` (factor-major).
            void add(double sign, std::size_t stop, double *x) const
            {
                if (factors == 0 || stop <= first)
                    return; // stopped before any fresh draw: all 0
                const std::size_t m = sqrt_dt.size();
                const std::size_t i = std::min(stop - 1 - first, m - 1);
                const double t = t_end[i];
                for (std::size_t j = 0; j < factors; ++j)
                {
                    const double w = sign * walk[j * m + i];
                    x[j * kDegrees + 0] += w;
                    x[j * kDegrees + 1] += w * w - t;
                    x[j * kDegrees + 2] += w * (w * w - 3.0 * t);
                }
            }
        };

        /// The least-squares coefficients of y on the controls x (of known
        /// mean 0) over the pairs i with i % 2 == parity: the covariance
        /// equations, a constant fitted alongside; 0 where they are
        /// singular.
        inline void control_coefficients(const std::vector<double> &y, const std::vector<double> &x, std::size_t q,
                                         int parity, std::vector<double> &beta)
        {
            beta.assign(q, 0.0);
            std::size_t n = 0;
            std::vector<double> my(1, 0.0), mx(q, 0.0);
            for (std::size_t i = static_cast<std::size_t>(parity); i < y.size(); i += 2, ++n)
            {
                my[0] += y[i];
                for (std::size_t a = 0; a < q; ++a)
                    mx[a] += x[i * q + a];
            }
            if (n < q + 2)
                return;
            my[0] /= static_cast<double>(n);
            for (double &v : mx)
                v /= static_cast<double>(n);
            std::vector<double> A(q * q, 0.0), b(q, 0.0);
            for (std::size_t i = static_cast<std::size_t>(parity); i < y.size(); i += 2)
                for (std::size_t a = 0; a < q; ++a)
                {
                    const double xa = x[i * q + a] - mx[a];
                    b[a] += xa * (y[i] - my[0]);
                    for (std::size_t c = 0; c <= a; ++c)
                        A[a * q + c] += xa * (x[i * q + c] - mx[c]);
                }
            // Cholesky, A = L L^T (lower triangle kept).
            for (std::size_t a = 0; a < q; ++a)
            {
                for (std::size_t c = 0; c <= a; ++c)
                {
                    double v = A[a * q + c];
                    for (std::size_t e = 0; e < c; ++e)
                        v -= A[a * q + e] * A[c * q + e];
                    if (a == c)
                    {
                        if (!(v > 1e-12 * (1.0 + std::abs(A[a * q + a]))))
                            return; // singular: no control
                        A[a * q + a] = std::sqrt(v);
                    }
                    else
                        A[a * q + c] = v / A[c * q + c];
                }
            }
            for (std::size_t a = 0; a < q; ++a)
            {
                double v = b[a];
                for (std::size_t e = 0; e < a; ++e)
                    v -= A[a * q + e] * beta[e];
                beta[a] = v / A[a * q + a];
            }
            for (std::size_t a = q; a-- > 0;)
            {
                double v = beta[a];
                for (std::size_t e = a + 1; e < q; ++e)
                    v -= A[e * q + a] * beta[e];
                beta[a] = v / A[a * q + a];
            }
        }
    } // namespace lsm_dual_detail

    /**
     * @brief The dual bound of an early-exercise script under the rule
     *        fit_exercise_policy set on it (Andersen & Broadie 2004;
     *        Glasserman 2003 §8.7; Hull 11e §27.8; Guo, Langrené & Wu 2023,
     *        arXiv 2302.12439 §2.2). Opt-in: issue #488.
     *
     * Rogers / Haugh-Kogan duality: for any martingale M with M_0 = 0,
     * V_0 <= E[max_k (H_k - M_k)], H_k = E_k[Z_k] the value, given the path
     * so far, of exercising at the k-th date the path reaches, Z_k the
     * script's value exercised there (and never exercising, the last
     * "date"). The martingale is the rule's (Glasserman (8.69)): with L_k
     * the value at date k of the rule started there -- H_k where the rule
     * exercises, the continuation value C_k = E_k[L_{k+1}] elsewhere -- the
     * increments M_{k+1} - M_k = L_{k+1} - C_k, that is
     *
     *   M_k = L_k + sum_{j<k, rule exercises at j} (H_j - C_j) - L_0.
     *
     * C_k is estimated by `inner_paths` sub-simulations branching off the
     * outer path at date k (the gaussians of its steps up to t_k kept, the
     * others drawn afresh, in antithetic pairs), run under the rule from the
     * next date on. H_k is Z_k when the first pair of sub-paths pays exactly
     * Z_k too (exercising pays on the past: an American's intrinsic value),
     * else their mean of the value exercised at k: a script whose exercise
     * keeps a later flow (the American put out of the money keeps its
     * maturity payoff) would otherwise put the future in the maximum, a
     * valid but far looser bound (measured: a gap of 0.8 instead of 0.05).
     * Per outer path the gap is max_k (H_k - L_k - paid_k) >= 0 (0 at the
     * rule's own date) and the dual L_first + gap; Andersen & Broadie's
     * upper bound is the price plus the mean gap. The noise of the inner
     * estimates biases the gap up (the maximum picks it): the bound stays
     * valid, and tightens as inner_paths grows. The issuer's call() takes min
     * for max: the gap is <= 0 and the dual a lower bound.
     *
     * Where the rule does not exercise and exercising is worth exactly never
     * exercising (on the outer path and the first pair of sub-paths), the
     * date leaves the maximum and its sub-simulations stop
     * (LsmDualSettings::skip_unchanged): stopping there is never better than
     * never stopping, so an optimal rule need not (Broadie & Cao 2008's
     * sub-optimality check, written for any script).
     *
     * Control variates (LsmDualSettings::inner_control, issue #638). The
     * gap is mostly the inner noise the maximum picks up at the continuation
     * dates near the boundary, and the antithetic pairs cancel only the part
     * of a sub-path's value odd in its draws. Each sub-path reports the event
     * where the rule exercised on it (ScriptedProduct::dual_continuation's
     * `stopped`), and the controls are the Hermite martingales W, W^2 - t
     * and W^3 - 3 t W of the sub-path's fresh draws (dt-weighted, per model
     * factor, at most 3) at that stopping step, t the time since the
     * branching (lsm_dual_detail::InnerControls). The draws are iid N(0, 1)
     * whatever the model makes of them and the stopping step is decided on
     * the draws up to it, so by optional stopping each control has mean
     * exactly 0 given the outer path: generic over models and scripts, no
     * product knowledge needed (a European put's value would be a better
     * control for a put, but no script exposes one). The coefficients are
     * fitted by least squares on the pairs' means, cross-fitted: the even
     * pairs take those fitted on the odd ones and the reverse, so each
     * half's controlled mean is exactly unbiased for C_k given the outer
     * path (a coefficient fitted on the same sub-paths would bias C_k by
     * O(1/n), in no known direction), and the bound stays valid by the same
     * Jensen argument as the plain mean. Measured on the 20 Longstaff-
     * Schwartz puts (qm_lsm_dual_bench, 1000 x 500 paths, 8 threads): the
     * gap falls from 0.007-0.096 to 0.003-0.019, on the same sub-paths, in
     * 224 s for the 20 rows against 221 s, and the bound still brackets the
     * exact Bermudan on every row. They need enough pairs to fit their 3 a
     * factor coefficients (no gain measured on Heston at 100 sub-paths).
     * H_k, where exercising does not pay on the past, keeps its plain mean.
     *
     * Everything is in the script's values (all its flows, deflated), so a
     * script paying before or after its exercise dates is covered: the flows
     * before a date are common to every branch. A date not reached by an
     * outer path (exercise() behind an if) is not a stopping date there.
     *
     * Cost: outer x (dates reached) x inner runs of the script's remainder,
     * quadratic in the number of dates. Each outer path, its draws (Philox,
     * a stream apart from the pilot's and the pricing's) and its
     * sub-simulations are its own, so the bound has the same bits on any
     * number of threads.
     *
     * @throws InvalidInput when the model does not lay its draws out in time
     *         (BrownianLayout empty): a sub-simulation could not keep the
     *         path's past.
     */
    inline LsmDualBound lsm_dual_bound(const ScriptedProduct<Real> &product, ISimulationModel<Real> &model,
                                       const LsmDualSettings &settings, std::uint64_t seed,
                                       ThreadPool *pool = nullptr)
    {
        if (settings.outer_paths <= 0)
            throw InvalidInput("dual bound: outer_paths must be positive");
        const auto t0 = std::chrono::steady_clock::now();
        const int n_inner = std::max(2, settings.inner_paths + (settings.inner_paths % 2));
        const std::size_t n_outer = static_cast<std::size_t>(settings.outer_paths);
        model.init(product.timeline(), product.defline());
        const std::size_t dim = model.sim_dim();
        const BrownianLayout layout = model.brownian_layout();
        if (!layout.covers(dim))
            throw InvalidInput("dual bound: the model does not lay its draws out by time step, so a "
                               "sub-simulation cannot branch off a path");
        const scripting::ExercisePolicy &policy = product.exercise_policy();
        const double sign = policy.issuer ? -1.0 : 1.0;
        const TimeLine &timeline = product.timeline();
        const std::uint64_t outer_seed = seed + 0x9E3779B97F4A7C15ull;
        const std::uint64_t inner_seed = seed ^ 0xD1B54A32D192ED03ull;

        std::vector<double> primal(n_outer), dual(n_outer), gap(n_outer);
        std::vector<std::uint64_t> subs(n_outer, 0);
        const bool parallel = pool != nullptr && pool->num_threads() > 0 && ThreadPool::thread_num() == 0;
        const std::size_t chunk = parallel ? std::max<std::size_t>(1, n_outer / (8 * (pool->num_threads() + 1))) : n_outer;
        run_in_chunks(
            parallel ? pool : nullptr, n_outer, std::max<std::size_t>(chunk, 1),
            [&](std::size_t first_path, std::size_t last_path)
            {
                std::unique_ptr<ISimulationModel<Real>> clone;
                ISimulationModel<Real> *m = &model;
                if (parallel)
                {
                    clone = model.clone();
                    clone->init(product.timeline(), product.defline());
                    m = clone.get();
                }
                Scenario<Real> outer, inner;
                allocate_scenario(outer, product.defline(), m->n_underlyings());
                allocate_scenario(inner, product.defline(), m->n_underlyings());
                std::vector<double> gauss(std::max<std::size_t>(dim, 1)), plus(gauss.size()), minus(gauss.size());
                const auto state = product.make_dual_state();
                PhiloxGaussianSource outer_source(outer_seed), inner_source(inner_seed);
                std::vector<double> C, H;
                std::vector<char> exercise, skip;
                lsm_dual_detail::InnerControls controls;
                // The drawing steps each event's sample depends on.
                std::vector<std::size_t> event_block(timeline.size());
                for (std::size_t i = 0; i < timeline.size(); ++i)
                    event_block[i] = lsm_dual_detail::shared_draws(layout, timeline[i]) / layout.stride;
                std::vector<double> pair_y, pair_x, beta_even, beta_odd;
                for (std::size_t p = first_path; p < last_path; ++p)
                {
                    outer_source.set_path(static_cast<std::uint64_t>(p));
                    for (std::size_t d = 0; d < dim; ++d)
                        gauss[d] = outer_source.next();
                    m->generate_path(std::span<const double>(gauss.data(), dim), outer);
                    const ExercisePilotPath path = product.dual_outer(outer, *state);
                    const std::size_t n = path.opportunities.size();
                    C.assign(n, 0.0);
                    H.assign(n, 0.0);
                    exercise.assign(n, 0);
                    skip.assign(n, 0);
                    std::uint64_t runs = 0;
                    for (std::size_t k = 0; k < n; ++k)
                    {
                        const auto &opp = path.opportunities[k];
                        exercise[k] = policy.decide(opp.event, path.regressors_of(k), path.n_regressors) ? 1 : 0;
                        // The sub-paths keep the outer path's draws up to
                        // this date; one stream per (outer path, date).
                        const std::size_t shared = lsm_dual_detail::shared_draws(layout, timeline[opp.event]);
                        std::copy_n(gauss.begin(), shared, plus.begin());
                        std::copy_n(gauss.begin(), shared, minus.begin());
                        inner_source.set_path((static_cast<std::uint64_t>(p) << 20) | static_cast<std::uint64_t>(k));
                        const double Z = opp.exercised;
                        // Exercising here changes nothing (an American put
                        // out of the money: the right is given up, nothing
                        // paid, the maturity flow kept): where the rule does
                        // not exercise, and on the outer path and the first
                        // pair of sub-paths exercising is worth exactly
                        // never exercising, the date is not one a better
                        // rule would stop at -- it leaves the maximum, and
                        // its sub-simulations are not run (Broadie & Cao
                        // 2008's sub-optimality check, for any script).
                        bool unchanged = settings.skip_unchanged && !exercise[k] && Z == path.never;
                        // H_k, what exercising is worth given the path so
                        // far: Z_k itself when the first pair of sub-paths
                        // pays it too (exercise pays on the past, as an
                        // American's intrinsic value), the sub-simulations'
                        // mean when it depends on what follows.
                        bool adapted = true;
                        double sum = 0.0, sum_ex = 0.0;
                        int done = 0;
                        std::size_t q = 0; // the controls per sub-path, 0 when off
                        if (settings.inner_control)
                        {
                            controls.set(layout, shared / layout.stride);
                            q = controls.size();
                            pair_y.clear();
                            pair_x.clear();
                        }
                        for (int i = 0; i < n_inner; i += 2)
                        {
                            for (std::size_t d = shared; d < dim; ++d)
                            {
                                plus[d] = inner_source.next();
                                minus[d] = -plus[d];
                            }
                            double pair_sum = 0.0;
                            if (q > 0)
                            {
                                pair_x.resize(pair_x.size() + q, 0.0);
                                controls.walk_along(plus);
                            }
                            for (const std::vector<double> *g : {&plus, &minus})
                            {
                                m->generate_path(std::span<const double>(g->data(), dim), inner);
                                if (i == 0)
                                    for (std::size_t a = 0; a < inner[opp.event].spots.size(); ++a)
                                        if (inner[opp.event].spots[a] != outer[opp.event].spots[a])
                                            throw InvalidInput("dual bound: a sub-simulation does not keep its "
                                                               "outer path's past (the model's draw layout is not "
                                                               "in time)");
                                if (i == 0 || !adapted)
                                {
                                    const double e = product.dual_exercised(inner, opp.event, *state);
                                    sum_ex += e;
                                    if (i == 0 && e != Z)
                                        adapted = false;
                                    if (i == 0 && unchanged)
                                        unchanged = e == product.dual_never(inner, opp.event, *state);
                                }
                                std::size_t stopped = 0;
                                const double c =
                                    product.dual_continuation(inner, opp.event + 1, *state, q > 0 ? &stopped : nullptr);
                                if (q > 0)
                                    controls.add(g == &plus ? 1.0 : -1.0, stopped < event_block.size() ? event_block[stopped] : layout.times.size(),
                                                 pair_x.data() + pair_x.size() - q);
                                sum += c;
                                pair_sum += c;
                                ++done;
                            }
                            if (q > 0)
                            {
                                pair_y.push_back(0.5 * pair_sum);
                                for (std::size_t a = pair_x.size() - q; a < pair_x.size(); ++a)
                                    pair_x[a] *= 0.5;
                            }
                            if (i == 0 && unchanged)
                                break;
                        }
                        runs += static_cast<std::uint64_t>(done);
                        skip[k] = unchanged ? 1 : 0;
                        C[k] = sum / static_cast<double>(done);
                        if (q > 0 && !unchanged)
                        {
                            // Cross-fitted: each half of the pairs takes the
                            // coefficients fitted on the other, independent
                            // of it, so each half's controlled mean is
                            // unbiased for C_k given the outer path, and so
                            // is their pooled mean.
                            lsm_dual_detail::control_coefficients(pair_y, pair_x, q, 0, beta_even);
                            lsm_dual_detail::control_coefficients(pair_y, pair_x, q, 1, beta_odd);
                            double total = 0.0;
                            for (std::size_t i = 0; i < pair_y.size(); ++i)
                            {
                                const std::vector<double> &beta = i % 2 == 0 ? beta_odd : beta_even;
                                double v = pair_y[i];
                                for (std::size_t a = 0; a < q; ++a)
                                    v -= beta[a] * pair_x[i * q + a];
                                total += v;
                            }
                            C[k] = total / static_cast<double>(pair_y.size());
                        }
                        H[k] = adapted ? Z : sum_ex / static_cast<double>(done);
                    }
                    subs[p] = runs;
                    // The rule's value on the path, and the dual estimator.
                    double value = path.never;
                    for (std::size_t k = 0; k < n; ++k)
                        if (exercise[k])
                        {
                            value = path.opportunities[k].exercised;
                            break;
                        }
                    primal[p] = value;
                    // L at the first date kept (the rule's value from the
                    // start, in expectation), never exercised if none is.
                    const auto L = [&](std::size_t k)
                    { return exercise[k] ? H[k] : C[k]; };
                    double first = path.never;
                    for (std::size_t k = 0; k < n; ++k)
                        if (!skip[k])
                        {
                            first = L(k);
                            break;
                        }
                    double paid = 0.0; // sum of H_j - C_j where the rule exercises
                    double best = -std::numeric_limits<double>::infinity();
                    for (std::size_t k = 0; k < n; ++k)
                    {
                        if (skip[k])
                            continue;
                        best = std::max(best, sign * (H[k] - (L(k) + paid)));
                        if (exercise[k])
                            paid += H[k] - C[k];
                    }
                    best = std::max(best, -sign * paid); // never exercising: Z - M = -paid
                    dual[p] = first + sign * best;
                    gap[p] = sign * best;
                }
            });

        const auto stats = [](const std::vector<double> &x, double &mean, double &se)
        {
            double s = 0.0;
            for (double v : x)
                s += v;
            mean = s / static_cast<double>(x.size());
            double q = 0.0;
            for (double v : x)
                q += (v - mean) * (v - mean);
            se = x.size() > 1 ? std::sqrt(q / static_cast<double>(x.size() - 1) / static_cast<double>(x.size())) : 0.0;
        };
        LsmDualBound out;
        out.issuer = policy.issuer;
        out.outer_paths = settings.outer_paths;
        out.inner_paths = n_inner;
        stats(primal, out.primal, out.primal_std_error);
        stats(dual, out.dual, out.dual_std_error);
        stats(gap, out.gap, out.gap_std_error);
        out.path_gaps = std::move(gap);
        for (std::uint64_t s : subs)
            out.sub_paths += s;
        out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return out;
    }

} // namespace quantModeling

#endif // QM_ENGINES_MC_LSM_DUAL_HPP
