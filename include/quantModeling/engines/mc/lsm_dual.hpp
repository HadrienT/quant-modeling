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
                        exercise[k] = policy.decide(opp.event, opp.regressors) ? 1 : 0;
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
                        for (int i = 0; i < n_inner; i += 2)
                        {
                            for (std::size_t d = shared; d < dim; ++d)
                            {
                                plus[d] = inner_source.next();
                                minus[d] = -plus[d];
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
                                sum += product.dual_continuation(inner, opp.event + 1, *state);
                                ++done;
                            }
                            if (i == 0 && unchanged)
                                break;
                        }
                        runs += static_cast<std::uint64_t>(done);
                        skip[k] = unchanged ? 1 : 0;
                        C[k] = sum / static_cast<double>(done);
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
        for (std::uint64_t s : subs)
            out.sub_paths += s;
        out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return out;
    }

} // namespace quantModeling

#endif // QM_ENGINES_MC_LSM_DUAL_HPP
