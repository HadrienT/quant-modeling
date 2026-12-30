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
        /// 2106.02263). The hedge (martingale_control) removes most of that
        /// noise: 400 000 paths then do no better than 55 000 at degree 6,
        /// and 35 000 lose 0.01 of premium on them, for the time 55 000 took
        /// without it (WP 16 §16).
        static constexpr int kVolDegree = 6;
        static constexpr int kVolPilotPaths = 35000;
        /// The same where nothing hedges the paths: martingale_control off, a
        /// knock-out, a model without deflated_spot_mean (SABR, rough Bergomi).
        static constexpr int kUnhedgedVolPilotPaths = 55000;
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
         * Hedge the pilot's paths, where the rule reads a stochastic
         * volatility (issue #782). M(t) = S(t) / (N(t) E[S(t) / N(t)]) is a
         * martingale, and so is e^{kappa t} (v(t) - theta) where the model
         * keeps the variance's mean (ISimulationModel::variance_reversion).
         * Their moves from a date to the next have mean zero given the state
         * at the first: regressed beside the basis, they take out of the
         * gain what they explain of it, and what they explain is taken out
         * of the path's value before the date before is regressed. The value
         * a date sees is then that of a position hedged until it is exercised
         * (Potters, Bouchaud & Sestovic, "Hedged Monte-Carlo", Physica A
         * 289, 2001, arXiv cond-mat/0008147), with a fraction of the noise.
         * The price stays the value of a rule on independent paths, hence a
         * lower bound: the hedge changes the rule only.
         */
        bool martingale_control = true;
        /// A hedge ratio is a polynomial of this degree in the state.
        static constexpr int kControlDegree = 2;
        /// The value's degree in the spot and the volatility on the paths no
        /// exercise is fitted on, which are hedged too.
        static constexpr int kHedgeDegree = 3;
        /// With the noise gone the polynomial itself is what misses the
        /// boundary: bent by the paths near the strike, where waiting is
        /// worth far more than exercising. The rule is fitted again on the
        /// box of the paths whose fitted gain is above minus this share of
        /// its root mean square, and exercises in that box only. What the
        /// rule loses against the 2D PDE's, daily put at the money: 0.10
        /// before the hedge, 0.05 with it, 0.03 with both; 0.1 loses the
        /// least of 0.03, 0.1, 0.3 and 1 in most cases (WP 16 §16).
        static constexpr double kBoundaryBand = 0.1;

        /// Pilot paths of one block of the backward induction. A constant, not
        /// a share of the threads: the blocks are where the regression's sums
        /// are cut, hence its bits (issue #782).
        static constexpr std::size_t kInductionBlock = 2048;

        /// The pilot keeps a row of all its paths per date: an automatic
        /// count is lowered to what this holds (512 MB: 35 000 paths over 370
        /// dates of a two-regressor rule on a stochastic volatility, 125 000
        /// over 250 dates of one regressor), and a rule left with fewer than
        /// kLeastPilotPaths is refused.
        static constexpr std::size_t kPilotBytes = std::size_t{512} << 20;
        static constexpr int kLeastPilotPaths = 4000;

        /// The bytes of one pilot path at one date: reached, exercised value,
        /// regressors, the hedge's two states.
        static constexpr std::size_t pilot_bytes(std::size_t regressors, bool hedged)
        {
            return sizeof(char) + sizeof(double) * (1 + regressors + (hedged ? 2 : 0));
        }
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
        const std::size_t n_events = product.timeline().size();
        // The deflated spot over its mean at every date, when the model keeps
        // it a martingale there, and the volatility: the state and the moves
        // the regressions hedge with (LsmSettings::martingale_control). A
        // knock-out conditions the step into its date, whose spot is then not
        // the model's (as in mc::choose_spot_controls).
        std::vector<SampleDef> defline = product.defline();
        std::vector<double> spot_mean(n_events, 0.0);
        bool control = settings.martingale_control && on_stochastic_vol && model.n_underlyings() == 1;
        for (const SampleDef &def : defline)
            for (const StepMonitor &m : def.monitors)
                control = control && m.kind != StepQuantity::KnockOut;
        const bool vol_everywhere = control;
        if (vol_everywhere)
            for (SampleDef &def : defline)
                def.inst_vol = true;
        model.init(product.timeline(), defline);
        const std::size_t dim = model.sim_dim();
        for (std::size_t e = 0; e < n_events && control; ++e)
            control = model.deflated_spot_mean(0, product.timeline()[e], spot_mean[e]) && spot_mean[e] > 0.0;
        double kappa = 0.0, theta = 0.0;
        const bool variance_control = control && model.variance_reversion(kappa, theta);
        const int least_paths = control             ? LsmSettings::kVolPilotPaths
                                : on_stochastic_vol ? LsmSettings::kUnhedgedVolPilotPaths
                                                    : 20000;
        const std::size_t held = LsmSettings::kPilotBytes /
                                 (std::max<std::size_t>(n_events, 1) *
                                  LsmSettings::pilot_bytes(product.exercise_regressors(), control));
        if (settings.pilot_paths <= 0 && held < static_cast<std::size_t>(LsmSettings::kLeastPilotPaths))
            throw InvalidInput("exercise(): " + std::to_string(n_events) +
                               " dates are too many to fit an exercise rule on: use fewer dates");
        const int n_pilot =
            settings.pilot_paths > 0
                ? settings.pilot_paths
                : static_cast<int>(std::min<std::size_t>(
                      held, static_cast<std::size_t>(std::min(200000, std::max(least_paths, pricing_paths / 4)))));
        report.pilot_paths = n_pilot;

        // What the pilot leaves, a row of all the paths per date (#782): the
        // value exercised there, the regressors, whether the path reached
        // it. Each path writes its own column, straight from its run: no
        // second copy to pack, and the order the induction reads. The large
        // arrays are left uninitialised: a date no path reaches costs
        // address space, not memory.
        const auto P = static_cast<std::size_t>(n_pilot);
        std::vector<double> never(P);
        std::vector<char> reached(n_events * P, 0);
        const std::unique_ptr<double[]> exercised_value(new double[n_events * P]);
        std::unique_ptr<double[]> regressor_value; // [(e P + p) n + i]
        // The regressors' count is the script's, known from the first path
        // that reached a date; every path's must be the same.
        std::size_t n = 0;
        // The hedge's two states, [e P + p]: the deflated spot over its mean,
        // the variance's square root (the volatility without variance_reversion).
        const std::unique_ptr<double[]> martingale(control ? new double[n_events * P] : nullptr);
        const std::unique_ptr<double[]> volatility(control ? new double[n_events * P] : nullptr);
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
                              clone->init(product.timeline(), defline);
                              m = clone.get();
                          }
                          Scenario<Real> path;
                          allocate_scenario(path, defline, m->n_underlyings());
                          std::vector<double> gauss(std::max<std::size_t>(dim, 1));
                          PhiloxGaussianSource source(~seed);
                          const auto state = product.make_pilot_state();
                          // A few paths at a time, then their values date by
                          // date: one path alone writes to every date's row.
                          constexpr std::size_t kTogether = 64;
                          std::vector<ExercisePilotPath> out(kTogether);
                          std::vector<double> moved(control ? n_events * kTogether : 0), vols(moved.size());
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
                                  {
                                      const Sample<Real> &at = path[e];
                                      moved[e * kTogether + b] = at.spots[0] / (at.numeraire * spot_mean[e]);
                                      vols[e * kTogether + b] =
                                          variance_control
                                              ? std::sqrt(m->variance_state_at(product.timeline()[e], at.spots[0], at.inst_vol))
                                              : at.inst_vol;
                                  }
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
                              {
                                  std::copy_n(moved.data() + e * kTogether, count, martingale.get() + e * P + from);
                                  std::copy_n(vols.data() + e * kTogether, count, volatility.get() + e * P + from);
                              }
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
        if (vol_everywhere) // the product's own samples again
            model.init(product.timeline(), product.defline());
        if (!regressor_value)
            return report; // no pilot path ever reached an exercise date
        report.regressors = n;

        const int degree = settings.degree > 0                           ? settings.degree
                           : on_stochastic_vol && report.regressors <= 2 ? LsmSettings::kVolDegree
                           : report.regressors <= 2                      ? 3
                                                                         : 2;
        report.degree = degree;

        const std::size_t n_controls = !control ? 0 : variance_control ? 2
                                                                       : 1;
        // The hedge's moves from date e to the next on path p, into column
        // `row` of `block`: nothing after the last date.
        const auto moves = [&](std::size_t e, std::size_t p, scripting::BlockedExerciseRegression::Block &block,
                               std::size_t row, double decay)
        {
            const std::size_t at = e * P + p;
            const bool last = e + 1 == n_events;
            block.controls[row] = last ? 0.0 : martingale[at + P] - martingale[at];
            if (variance_control)
            {
                const double v = volatility[at] * volatility[at], w = last ? 0.0 : volatility[at + P] * volatility[at + P];
                block.controls[block.stride + row] = last ? 0.0 : (w - theta) - (v - theta) * decay;
            }
        };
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
            // The paths no exercise is fitted on at a date, by the same
            // blocks: hedged on the spot and the volatility.
            std::vector<Regression::Block> others(control ? n_blocks : 0);
            std::vector<std::vector<std::uint32_t>> others_path(others.size());
            for (std::size_t b = 0; b < others.size(); ++b)
            {
                others[b].reset(2, members[b].path.size(), n_controls);
                others_path[b].resize(members[b].path.size());
            }
            std::vector<char> fitted(control ? paths : 0);
            std::vector<double> Y(paths);
            for (std::size_t k = 0; k < paths; ++k)
                Y[k] = never[offset + k * stride];
            // The rule fitted again on the paths near its boundary and beyond
            // (LsmSettings::kBoundaryBand), their targets hedged already unless
            // too few to be. Only at a date that some paths reach with nothing to
            // decide (`restrict`): the box is then one the rule carries. The
            // paths left out keep waiting: they join those the box excludes.
            const auto refit_near_boundary = [&](Regression &regression)
            {
                double squares = 0.0;
                std::size_t rows = 0;
                for (const Regression::Block &block : blocks)
                {
                    double sum = 0.0;
                    for (std::size_t row = 0; row < block.rows; ++row)
                        sum += block.gains[row] * block.gains[row];
                    squares += sum;
                    rows += block.rows;
                }
                const double least = -LsmSettings::kBoundaryBand * std::sqrt(squares / static_cast<double>(rows));
                std::vector<double> lo(n, kInf), hi(n, -kInf);
                for (const Regression::Block &block : blocks)
                    for (std::size_t row = 0; row < block.rows; ++row)
                        if ((policy.issuer ? -block.gains[row] : block.gains[row]) > least)
                            for (std::size_t i = 0; i < n; ++i)
                            {
                                const double x = block.regressors[i * block.stride + row];
                                lo[i] = std::min(lo[i], x);
                                hi[i] = std::max(hi[i], x);
                            }
                const auto inside = [&](const Regression::Block &block, std::size_t row)
                {
                    for (std::size_t i = 0; i < n; ++i)
                    {
                        const double x = block.regressors[i * block.stride + row];
                        if (x < lo[i] || x > hi[i])
                            return false;
                    }
                    return true;
                };
                std::size_t kept = 0;
                for (const Regression::Block &block : blocks)
                    for (std::size_t row = 0; row < block.rows; ++row)
                        kept += inside(block, row) ? 1 : 0;
                int d = degree;
                while (d > 0 && kept < LsmSettings::kVolRowsPerColumn * scripting::monomials(n, d).size())
                    --d;
                if (d == 0 || kept == rows)
                    return;
                regression = Regression(n, d);
                each_block(
                    [&](std::size_t b)
                    {
                        Regression::Block &block = blocks[b];
                        Members &mine = members[b];
                        std::size_t to = 0;
                        for (std::size_t row = 0; row < block.rows; ++row)
                        {
                            const bool keep = inside(block, row);
                            for (std::size_t i = 0; i < n; ++i)
                            {
                                double *x = block.regressors.data() + i * block.stride;
                                if (keep)
                                    x[to] = x[row];
                                else
                                {
                                    mine.out_lo[i] = std::min(mine.out_lo[i], x[row]);
                                    mine.out_hi[i] = std::max(mine.out_hi[i], x[row]);
                                }
                            }
                            if (!keep)
                                continue;
                            block.targets[to] = block.targets[row];
                            mine.path[to++] = mine.path[row];
                        }
                        block.rows = to;
                        regression.moments(block);
                    });
                regression.standardise(blocks);
                each_block([&](std::size_t b)
                           { regression.reduce(blocks[b]); });
                regression.solve(blocks);
                each_block([&](std::size_t b)
                           { regression.gains(blocks[b]); });
            };
            // Take the hedge's part out of the value of the paths of the block.
            const auto hedge = [&](const Regression::Block &block, const std::vector<std::uint32_t> &path, double sign)
            {
                for (std::size_t row = 0; row < block.rows; ++row)
                    Y[path[row]] += sign * block.explained[row];
            };
            // The hedge of the paths `fitted` leaves out at date e.
            const auto hedge_others = [&](std::size_t e, double decay)
            {
                each_block(
                    [&](std::size_t b)
                    {
                        Regression::Block &block = others[b];
                        block.rows = 0;
                        const std::size_t first = b * LsmSettings::kInductionBlock;
                        for (std::size_t k = first; k < first + others_path[b].size(); ++k)
                        {
                            if (fitted[k])
                                continue;
                            const std::size_t p = offset + k * stride, row = block.rows++;
                            others_path[b][row] = static_cast<std::uint32_t>(k);
                            block.targets[row] = Y[k];
                            block.regressors[row] = martingale[e * P + p];
                            block.regressors[block.stride + row] = volatility[e * P + p];
                            moves(e, p, block, row, decay);
                        }
                    });
                std::size_t rows = 0;
                for (const Regression::Block &block : others)
                    rows += block.rows;
                for (int d = LsmSettings::kHedgeDegree; d > 0; --d)
                {
                    Regression regression(2, d, n_controls, std::min(d, LsmSettings::kControlDegree));
                    if (rows < LsmSettings::kVolRowsPerColumn * regression.columns())
                        continue;
                    each_block([&](std::size_t b)
                               { regression.moments(others[b]); });
                    regression.standardise(others);
                    each_block([&](std::size_t b)
                               { regression.reduce(others[b]); });
                    regression.solve(others);
                    each_block(
                        [&](std::size_t b)
                        {
                            regression.gains(others[b]);
                            hedge(others[b], others_path[b], -1.0);
                        });
                    return;
                }
            };
            for (std::size_t e = n_events; e-- > 0;)
            {
                const double decay =
                    variance_control && e + 1 < n_events
                        ? std::exp(-kappa * (product.timeline()[e + 1] - product.timeline()[e]))
                        : 1.0;
                std::fill(fitted.begin(), fitted.end(), char{0});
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
                        {
                            fitted[k] = 1;
                            moves(e, p, block, row, decay);
                        }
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
                {
                    if (control && e + 1 < n_events)
                        hedge_others(e, decay);
                    continue;
                }
                // A date few paths reach in the money takes a lower degree.
                std::size_t columns = n_columns;
                for (int d = degree; on_stochastic_vol && d > 1 && in_money < LsmSettings::kVolRowsPerColumn * columns;)
                {
                    regression = regression_of(--d);
                    columns = regression.columns();
                }
                const bool restrict = in_money >= 2 * columns && in_money < count;
                if (control && !restrict && in_money < count)
                {
                    // Too few paths in the money to fit: no rule at this date.
                    // The others say nothing of exercising, and theirs is the
                    // target `never` - Y with only Y hedged: noise, on which a
                    // rule without a box would exercise out of the money.
                    std::fill(fitted.begin(), fitted.end(), char{0});
                    if (e + 1 < n_events)
                        hedge_others(e, decay);
                    if (dates)
                        dates->push_back({e, static_cast<int>(count), 0.0});
                    continue;
                }
                if (!restrict && in_money < count)
                    each_block([&](std::size_t b)
                               { gather(b, true); });
                regression.standardise(blocks);
                each_block([&](std::size_t b)
                           { regression.reduce(blocks[b]); });
                regression.solve(blocks);
                each_block([&](std::size_t b)
                           { regression.gains(blocks[b]); });
                if (control)
                {
                    // The hedge: these paths' by their own regression, unless
                    // they are too few for it, then the others'.
                    std::size_t rows = 0;
                    for (const Regression::Block &block : blocks)
                        rows += block.rows;
                    if (e + 1 < n_events && rows >= LsmSettings::kVolRowsPerColumn * columns)
                        each_block(
                            [&](std::size_t b)
                            {
                                // targets = exercised - Y
                                hedge(blocks[b], members[b].path, 1.0);
                                for (std::size_t row = 0; row < blocks[b].rows; ++row)
                                    blocks[b].targets[row] -= blocks[b].explained[row];
                            });
                    else
                        std::fill(fitted.begin(), fitted.end(), char{0});
                    if (e + 1 < n_events)
                        hedge_others(e, decay);
                    if (restrict)
                        refit_near_boundary(regression);
                }
                // The fitted paths the rule exercises take the value
                // exercised there. (Exercising changes nothing on the others.)
                each_block(
                    [&](std::size_t b)
                    {
                        const Regression::Block &block = blocks[b];
                        Members &mine = members[b];
                        mine.exercised = 0;
                        for (std::size_t row = 0; row < block.rows; ++row)
                            if (policy.issuer ? block.gains[row] < 0.0 : block.gains[row] > 0.0)
                            {
                                const std::size_t k = mine.path[row];
                                Y[k] = exercised_at[offset + k * stride];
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
