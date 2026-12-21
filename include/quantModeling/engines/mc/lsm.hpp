#ifndef QM_ENGINES_MC_LSM_HPP
#define QM_ENGINES_MC_LSM_HPP

#include "quantModeling/core/sample.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/scripting/exercise.hpp"
#include "quantModeling/utils/philox.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{

    struct LsmSettings
    {
        /// Paths of the pilot that fits the exercise rule; 0 picks
        /// max(20 000, a quarter of the pricing's paths), capped at 200 000;
        /// at least kVolPilotPaths for a rule on a stochastic volatility.
        int pilot_paths = 0;
        /// Total degree of the polynomial basis; 0 picks 3 for one or two
        /// regressors, 2 beyond; kVolDegree for a rule on two regressors
        /// under a stochastic volatility.
        int degree = 0;

        /// A rule that reads vol() where the volatility is a state of its own
        /// (issues #691 and #782, WP 16 §16) learns a boundary in two
        /// variables, not one: a higher degree lowers the projection's error
        /// and calls for more pilot paths, or the regression's noise takes
        /// the gain back (Feng & Oosterlee 2014, arXiv 1412.3623, §3.3; for
        /// polynomials the paths needed grow exponentially in the degree,
        /// Glasserman & Yu 2004, as quoted by Zhou et al. 2021, arXiv
        /// 2106.02263). Measured by qm_lsm_vol_bench on SPY's put, premium
        /// 3.04 (weekly) and 3.06 (daily) for the PDE: degree 4 on 50 000
        /// paths left 0.20 and 0.22 of it, degree 6 on 55 000 with the
        /// control (martingale_control) a third of that. On production's
        /// two cores the fit takes the time the 50 000 took before its
        /// regressions were cut in blocks.
        static constexpr int kVolDegree = 6;
        static constexpr int kVolPilotPaths = 55000;
        /// Such a rule's degree at a date is the largest whose least squares
        /// has this many in-the-money rows a column: far from the money the
        /// first dates have a few hundred, and a full basis fits their noise
        /// (put struck at 70 %, daily: premium 0.09 without it, 0.23 with it,
        /// 0.30 for the PDE; the same from 10 to 200 rows).
        static constexpr std::size_t kVolRowsPerColumn = 50;

        /// The disjoint parts of the pilot the rule is also fitted on, to
        /// measure what its own noise does to the greeks (issue #790).
        static constexpr std::size_t kErrorGroups = 8;

        /**
         * The deflated spot as a control variate of the regressions, where
         * the rule reads a stochastic volatility (issue #782; Rasmussen,
         * "Control Variates for Monte Carlo Valuation of American Options",
         * J. Comput. Finance 9(1), 2005). M(t) = S(t) / (N(t) E[S(t) / N(t)])
         * is a martingale, so M(tau) - M(e), tau where the path stops under
         * the rule of the later dates, has mean zero given the state at e
         * (optional sampling): regressed beside the basis, it takes out of
         * the gain what the spot's own moves explain, and the rule is fitted
         * as by several times more paths. The price stays the value of a
         * rule on independent paths, hence a lower bound.
         */
        bool martingale_control = true;
        /// The control's coefficient is a polynomial of this degree in the
        /// regressors (a delta moves with the state).
        static constexpr int kControlDegree = 2;

        /// Pilot paths of one block of the backward induction. A constant, not
        /// a share of the threads: the blocks are where the regression's sums
        /// are cut, hence its bits (issue #782).
        static constexpr std::size_t kInductionBlock = 2048;
    };

    struct LsmReport
    {
        int pilot_paths = 0;
        int degree = 0;
        std::size_t regressors = 0;
        /// Per exercise date (timeline index): pilot paths that reached it,
        /// and the fraction of those the fitted rule exercises there.
        struct Date
        {
            std::size_t event;
            int reached;
            double exercised;
        };
        std::vector<Date> dates;

        std::string note() const
        {
            return "LSMC exercise rule: " + std::to_string(dates.size()) + " dates, " +
                   std::to_string(pilot_paths) + " independent pilot paths, degree-" + std::to_string(degree) +
                   " polynomial in " + std::to_string(regressors) +
                   " regressor(s) (a lower bound: the rule is estimated)";
        }
    };

    /**
     * @brief Fit the exercise rule of a script with exercise() / call() by
     *        Longstaff-Schwartz regression, on a pilot independent of the
     *        pricing paths (blueprint/wp/16-scripting.md §14).
     *
     * 1. Pilot: `pilot_paths` paths of the model (Philox, a seed apart from
     *    the pricing's). On each, the script runs once without exercising and
     *    once per exercise date it reaches, exercised there
     *    (ScriptedProduct::exercise_pilot): the value of every branch.
     * 2. Backward induction over the exercise dates, last first: Y_p starts
     *    at the never-exercised value; at date e, regress the gain
     *    V_ex(e) − Y_p on the regressors of the paths that reached e, and on
     *    those the rule exercises (gain > 0 for the holder, < 0 for the
     *    issuer) set Y_p = V_ex(e).
     * 3. The rule is set on `product`; the pricing that follows (the generic
     *    engine, any sampler) applies it to fresh paths, so the price is a
     *    lower bound for the holder, free of the foresight bias of reusing
     *    the regression's own paths.
     *
     * The values carry everything the script pays on the path, before and
     * after the date: the flows before e are the same in every branch that
     * has not exercised yet, so they cancel in the gain.
     */
    /// `pool`: the pilot's paths on its threads (WP 26 §17), each path
    /// its own draws and slot, so the rule is the same bits on any number
    /// of threads; the induction's blocks too, cut the same whatever runs
    /// them.
    /// `group_rules`: also the rules fitted on kErrorGroups disjoint parts of
    /// the same pilot, for add_exercise_rule_error(); empty when no pilot path
    /// reached an exercise date.
    inline LsmReport fit_exercise_policy(ScriptedProduct<Real> &product, ISimulationModel<Real> &model,
                                         int pricing_paths, std::uint64_t seed, const LsmSettings &settings = {},
                                         ThreadPool *pool = nullptr,
                                         std::vector<scripting::ExercisePolicy> *group_rules = nullptr)
    {
        LsmReport report;
        if (group_rules)
            group_rules->clear();
        if (!product.has_exercise())
            return report;
        const bool on_stochastic_vol =
            model.stochastic_vol() && std::any_of(product.defline().begin(), product.defline().end(),
                                                  [](const SampleDef &def)
                                                  { return def.inst_vol; });
        const int n_pilot =
            settings.pilot_paths > 0
                ? settings.pilot_paths
                : std::min(200000, std::max(on_stochastic_vol ? LsmSettings::kVolPilotPaths : 20000, pricing_paths / 4));
        report.pilot_paths = n_pilot;

        model.init(product.timeline(), product.defline());
        const std::size_t dim = model.sim_dim();

        // What the pilot leaves, a row of all the paths per date (#782): the
        // value exercised there, the regressors, whether the path reached
        // it. Each path writes its own column, straight from its run: no
        // second copy to pack, and the order the induction reads. The large
        // arrays are left uninitialised: a date no path reaches costs
        // address space, not memory.
        const auto P = static_cast<std::size_t>(n_pilot);
        const std::size_t n_events = product.timeline().size();
        std::vector<double> never(P);
        std::vector<char> reached(n_events * P, 0);
        const std::unique_ptr<double[]> exercised_value(new double[n_events * P]);
        std::unique_ptr<double[]> regressor_value; // [(e P + p) n + i]
        // The regressors' count is the script's, known from the first path
        // that reached a date; every path's must be the same.
        std::size_t n = 0;
        // The deflated spot over its mean at every date, [e P + p], when the
        // model keeps it a martingale there: the regressions' control
        // (LsmSettings::martingale_control). A knock-out conditions the step
        // into its date, whose spot is then not the model's (as in
        // mc::choose_spot_controls).
        std::vector<double> spot_mean(n_events, 0.0);
        bool control = settings.martingale_control && on_stochastic_vol && model.n_underlyings() == 1;
        for (std::size_t e = 0; e < n_events && control; ++e)
        {
            control = model.deflated_spot_mean(0, product.timeline()[e], spot_mean[e]) && spot_mean[e] > 0.0;
            for (const StepMonitor &m : product.defline()[e].monitors)
                control = control && m.kind != StepQuantity::KnockOut;
        }
        const std::unique_ptr<double[]> martingale(control ? new double[n_events * P] : nullptr);
        std::once_flag sized;

        // Each pilot path p: Philox on a stream the pricing never draws (the
        // seed's complement), at path p, into column p.
        const bool parallel = pool != nullptr && pool->num_threads() > 0 && ThreadPool::thread_num() == 0;
        const std::size_t chunk = parallel ? std::max<std::size_t>(256, P / (8 * (pool->num_threads() + 1))) : P;
        run_in_chunks(parallel ? pool : nullptr, P, std::max<std::size_t>(chunk, 1),
                      [&](std::size_t first, std::size_t last)
                      {
                          std::unique_ptr<ISimulationModel<Real>> clone;
                          ISimulationModel<Real> *m = &model;
                          if (parallel)
                          {
                              clone = model.clone();
                              clone->init(product.timeline(), product.defline());
                              m = clone.get();
                          }
                          Scenario<Real> path;
                          allocate_scenario(path, product.defline(), m->n_underlyings());
                          std::vector<double> gauss(std::max<std::size_t>(dim, 1));
                          PhiloxGaussianSource source(~seed);
                          const auto state = product.make_pilot_state();
                          // A few paths at a time, then their values date by
                          // date: one path alone writes to every date's row.
                          constexpr std::size_t kTogether = 64;
                          std::vector<ExercisePilotPath> out(kTogether);
                          std::vector<double> moved(control ? n_events * kTogether : 0);
                          for (std::size_t from = first; from < last; from += kTogether)
                          {
                              const std::size_t count = std::min(kTogether, last - from);
                              std::size_t next[kTogether] = {};
                              for (std::size_t b = 0; b < count; ++b)
                              {
                                  source.set_path(static_cast<std::uint64_t>(from + b));
                                  for (std::size_t d = 0; d < dim; ++d)
                                      gauss[d] = source.next();
                                  m->generate_path(std::span<const double>(gauss.data(), dim), path);
                                  out[b] = product.exercise_pilot(path, *state);
                                  never[from + b] = out[b].never;
                                  for (std::size_t e = 0; control && e < n_events; ++e)
                                      moved[e * kTogether + b] = path[e].spots[0] / (path[e].numeraire * spot_mean[e]);
                                  if (out[b].opportunities.empty())
                                      continue;
                                  std::call_once(sized,
                                                 [&]
                                                 {
                                                     n = out[b].n_regressors;
                                                     regressor_value.reset(new double[n_events * P * n]);
                                                 });
                                  if (out[b].n_regressors != n)
                                      throw InvalidInput("exercise(): the number of regressors changed between two dates");
                              }
                              for (std::size_t e = 0; control && e < n_events; ++e)
                                  std::copy_n(moved.data() + e * kTogether, count, martingale.get() + e * P + from);
                              // A path's opportunities are in date order.
                              for (std::size_t e = 0; e < n_events; ++e)
                                  for (std::size_t b = 0; b < count; ++b)
                                  {
                                      const std::size_t k = next[b];
                                      if (k == out[b].opportunities.size() || out[b].opportunities[k].event != e)
                                          continue;
                                      ++next[b];
                                      const std::size_t at = e * P + from + b;
                                      reached[at] = 1;
                                      exercised_value[at] = out[b].opportunities[k].exercised;
                                      std::copy_n(out[b].regressors_of(k), n, regressor_value.get() + at * n);
                                  }
                          }
                      });
        if (!regressor_value)
            return report; // no pilot path ever reached an exercise date
        report.regressors = n;

        const int degree = settings.degree > 0                           ? settings.degree
                           : on_stochastic_vol && report.regressors <= 2 ? LsmSettings::kVolDegree
                           : report.regressors <= 2                      ? 3
                                                                         : 2;
        report.degree = degree;

        const std::size_t n_controls = control ? 1 : 0;
        // A date's least squares, empty.
        const auto regression_of = [&](int d)
        { return scripting::BlockedExerciseRegression(n, d, n_controls, std::min(d, LsmSettings::kControlDegree)); };
        const std::size_t n_columns = regression_of(degree).columns();
        const std::vector<std::vector<int>> terms = scripting::monomials(n, degree);
        // The induction on one pilot path in `stride`, from `offset` on (1, 0:
        // all of them), by blocks of kInductionBlock of those paths: the
        // regression is reduced block by block and folded in block order
        // (scripting::BlockedExerciseRegression), so the rule has the same
        // bits on any number of threads. `dates` takes the report of each
        // date, when asked for.
        const auto induct = [&](std::size_t offset, std::size_t stride, ThreadPool *workers,
                                std::vector<LsmReport::Date> *dates)
        {
            scripting::ExercisePolicy policy;
            policy.issuer = product.issuer_exercise();
            constexpr double kInf = std::numeric_limits<double>::infinity();
            const std::size_t paths = P > offset ? (P - offset + stride - 1) / stride : 0;
            const std::size_t n_blocks = (paths + LsmSettings::kInductionBlock - 1) / LsmSettings::kInductionBlock;
            const std::size_t threads = workers != nullptr ? workers->num_threads() + 1 : 1;
            const std::size_t task = std::max<std::size_t>(1, (n_blocks + threads - 1) / threads);
            const auto each_block = [&](const auto &run)
            {
                run_in_chunks(workers, n_blocks, task,
                              [&](std::size_t first, std::size_t last)
                              {
                                  for (std::size_t b = first; b < last; ++b)
                                      run(b);
                              });
            };
            // A block's share of the date: the fitted rows and whose they
            // are, and the range of the regressors of the rows left out.
            struct Members
            {
                std::vector<std::uint32_t> path;
                std::size_t reached = 0, in_money = 0, exercised = 0;
                std::vector<double> out_lo, out_hi;
            };
            using Regression = scripting::BlockedExerciseRegression;
            std::vector<Regression::Block> blocks(n_blocks);
            std::vector<Members> members(n_blocks);
            for (std::size_t b = 0; b < n_blocks; ++b)
            {
                const std::size_t size = std::min(LsmSettings::kInductionBlock, paths - b * LsmSettings::kInductionBlock);
                blocks[b].reset(n, size, n_controls);
                members[b].path.resize(size);
            }
            std::vector<double> Y(paths);
            for (std::size_t k = 0; k < paths; ++k)
                Y[k] = never[offset + k * stride];
            // The control where each path stops: the last date, until the rule
            // exercises it.
            std::vector<double> stopped(control ? paths : 0);
            for (std::size_t k = 0; k < stopped.size(); ++k)
                stopped[k] = martingale[(n_events - 1) * P + offset + k * stride];
            for (std::size_t e = n_events; e-- > 0;)
            {
                const char *here = reached.data() + e * P;
                const double *exercised_at = exercised_value.get() + e * P;
                const double *regressors = regressor_value.get() + e * P * n;
                Regression regression = regression_of(degree);
                // "In the money" (Longstaff & Schwartz), for any script:
                // exercising now changes the path's value. Where it does not,
                // the gain is never - Y, <= 0 for the holder (continuing under
                // the best rule is worth at least never exercising) and >= 0 for
                // the issuer (at most never calling): those paths do not
                // exercise, and fitting them only bends the polynomial where the
                // decision is made (issue #228 for the holder; for the issuer,
                // issue #639: fitted on every path, its rule left 0.08 to 0.33
                // on Longstaff & Schwartz's Bermudan puts). Too few such paths
                // for the basis: all of them.
                const auto gather = [&](std::size_t b, bool every_member)
                {
                    Regression::Block &block = blocks[b];
                    Members &mine = members[b];
                    mine.reached = mine.in_money = block.rows = 0;
                    mine.out_lo.assign(n, kInf);
                    mine.out_hi.assign(n, -kInf);
                    const std::size_t first = b * LsmSettings::kInductionBlock;
                    for (std::size_t k = first; k < first + mine.path.size(); ++k)
                    {
                        const std::size_t p = offset + k * stride;
                        if (!here[p])
                            continue;
                        ++mine.reached;
                        const double ex = exercised_at[p], nv = never[p];
                        const bool changes =
                            std::abs(ex - nv) > 1e-12 * std::max({1.0, std::abs(ex), std::abs(nv)});
                        mine.in_money += changes ? 1 : 0;
                        const double *x = regressors + p * n;
                        if (!changes && !every_member)
                        {
                            for (std::size_t i = 0; i < n; ++i)
                            {
                                mine.out_lo[i] = std::min(mine.out_lo[i], x[i]);
                                mine.out_hi[i] = std::max(mine.out_hi[i], x[i]);
                            }
                            continue;
                        }
                        const std::size_t row = block.rows++;
                        mine.path[row] = static_cast<std::uint32_t>(k);
                        block.targets[row] = ex - Y[k];
                        if (control)
                            block.controls[row] = stopped[k] - martingale[e * P + p];
                        for (std::size_t i = 0; i < n; ++i)
                            block.regressors[i * block.stride + row] = x[i];
                    }
                    regression.moments(block);
                };
                each_block([&](std::size_t b)
                           { gather(b, false); });
                std::size_t count = 0, in_money = 0;
                for (const Members &m : members)
                    count += m.reached, in_money += m.in_money;
                if (count == 0)
                    continue;
                // A date few paths reach in the money takes a lower degree.
                std::size_t columns = n_columns;
                for (int d = degree; on_stochastic_vol && d > 1 && in_money < LsmSettings::kVolRowsPerColumn * columns;)
                {
                    regression = regression_of(--d);
                    columns = regression.columns();
                }
                const bool restrict = in_money >= 2 * columns && in_money < count;
                if (!restrict && in_money < count)
                    each_block([&](std::size_t b)
                               { gather(b, true); });
                regression.standardise(blocks);
                each_block([&](std::size_t b)
                           { regression.reduce(blocks[b]); });
                regression.solve(blocks);
                // The fitted paths the rule exercises take the value
                // exercised there. (Exercising changes nothing on the others.)
                each_block(
                    [&](std::size_t b)
                    {
                        Regression::Block &block = blocks[b];
                        Members &mine = members[b];
                        regression.gains(block);
                        mine.exercised = 0;
                        for (std::size_t row = 0; row < block.rows; ++row)
                            if (policy.issuer ? block.gains[row] < 0.0 : block.gains[row] > 0.0)
                            {
                                const std::size_t k = mine.path[row];
                                Y[k] = exercised_at[offset + k * stride];
                                if (control)
                                    stopped[k] = martingale[e * P + offset + k * stride];
                                ++mine.exercised;
                            }
                    });
                scripting::ExerciseRegression reg = regression.regression();
                if (reg.degree < degree)
                {
                    // One set of monomials for every date, as the compiled
                    // scripts read them: the others weigh nothing.
                    reg.degree = degree;
                    reg.terms = terms;
                    reg.beta.resize(terms.size(), 0.0);
                }
                if (restrict)
                {
                    // The box the rule may exercise in: the in-the-money paths'
                    // regressors, unbounded on a side where no other path lies.
                    reg.lo.assign(n, kInf);
                    reg.hi.assign(n, -kInf);
                    for (std::size_t i = 0; i < n; ++i)
                    {
                        double out_lo = kInf, out_hi = -kInf;
                        for (std::size_t b = 0; b < n_blocks; ++b)
                        {
                            reg.lo[i] = std::min(reg.lo[i], blocks[b].lo[i]);
                            reg.hi[i] = std::max(reg.hi[i], blocks[b].hi[i]);
                            out_lo = std::min(out_lo, members[b].out_lo[i]);
                            out_hi = std::max(out_hi, members[b].out_hi[i]);
                        }
                        if (!(out_lo < reg.lo[i]))
                            reg.lo[i] = -kInf;
                        if (!(out_hi > reg.hi[i]))
                            reg.hi[i] = kInf;
                    }
                }
                if (dates)
                {
                    std::size_t exercised = 0;
                    for (const Members &m : members)
                        exercised += m.exercised;
                    dates->push_back(
                        {e, static_cast<int>(count), static_cast<double>(exercised) / static_cast<double>(count)});
                }
                policy.by_event[e] = std::move(reg);
            }
            return policy;
        };
        scripting::ExercisePolicy policy = induct(0, 1, parallel ? pool : nullptr, &report.dates);
        if (group_rules)
        {
            group_rules->resize(LsmSettings::kErrorGroups);
            run_in_chunks(parallel ? pool : nullptr, group_rules->size(), 1,
                          [&](std::size_t first, std::size_t last)
                          {
                              for (std::size_t g = first; g < last; ++g)
                                  (*group_rules)[g] = induct(g, LsmSettings::kErrorGroups, nullptr, nullptr);
                          });
        }
        std::reverse(report.dates.begin(), report.dates.end());
        product.set_exercise_policy(std::move(policy));
        return report;
    }

    /**
     * @brief Add the exercise rule's own noise to the errors of risks computed
     *        with the rule held fixed (issue #790, WP 16 §16).
     *
     * The price is flat around the best rule; a pathwise greek is not, and the
     * rule is itself estimated. `group_risks` holds the same risks under the
     * rules of G disjoint parts of the pilot, on common pricing paths. A rule
     * fitted on G times as many paths has a variance G times smaller, so the
     * rule's part is their sample variance over G (the method of random
     * groups); it is independent of the pricing's, and the two add.
     */
    inline void add_exercise_rule_error(std::vector<Real> &std_errors, const std::vector<std::vector<Real>> &group_risks)
    {
        const std::size_t G = group_risks.size();
        if (G < 2)
            throw InvalidInput("the exercise rule's error needs two groups or more");
        for (std::size_t k = 0; k < std_errors.size(); ++k)
        {
            double mean = 0.0, sum2 = 0.0;
            for (const std::vector<Real> &risks : group_risks)
                mean += risks.at(k) / static_cast<double>(G);
            for (const std::vector<Real> &risks : group_risks)
                sum2 += (risks[k] - mean) * (risks[k] - mean);
            std_errors[k] = std::sqrt(std_errors[k] * std_errors[k] + sum2 / static_cast<double>((G - 1) * G));
        }
    }

} // namespace quantModeling

#endif // QM_ENGINES_MC_LSM_HPP
