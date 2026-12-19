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
        /// (issue #691, WP 16 §16) learns a boundary in two variables, not
        /// one: a higher degree lowers the projection's error and calls for
        /// more pilot paths, or the regression's noise takes the gain back
        /// (Feng & Oosterlee 2014, arXiv 1412.3623, §3.3; for polynomials
        /// the paths needed grow exponentially in the degree, Glasserman &
        /// Yu 2004, as quoted by Zhou et al. 2021, arXiv 2106.02263).
        /// Measured by qm_lsm_vol_bench on SPY's put (WP 16 §16): at 20 000
        /// paths degree 4 gains nothing on 3, at 50 000 a little (premium 2.84
        /// against 2.81, 3.06 for the PDE). 100 000 would add 0.07 for 18
        /// CPU seconds of pilot instead of 9, on the two cores production
        /// has. The page's price and greeks runs share one fit.
        static constexpr int kVolDegree = 4;
        static constexpr int kVolPilotPaths = 50000;

        /// The disjoint parts of the pilot the rule is also fitted on, to
        /// measure what its own noise does to the greeks (issue #790).
        static constexpr std::size_t kErrorGroups = 8;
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
    /// of threads; the regression stays on the caller.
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

        // Each pilot path p: Philox on a stream the pricing never draws (the
        // seed's complement), at path p, into slot p.
        std::vector<ExercisePilotPath> pilot(static_cast<std::size_t>(n_pilot));
        const bool parallel = pool != nullptr && pool->num_threads() > 0 && ThreadPool::thread_num() == 0;
        const std::size_t chunk = parallel ? std::max<std::size_t>(256, pilot.size() / (8 * (pool->num_threads() + 1)))
                                           : pilot.size();
        run_in_chunks(parallel ? pool : nullptr, pilot.size(), std::max<std::size_t>(chunk, 1),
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
                          for (std::size_t p = first; p < last; ++p)
                          {
                              source.set_path(static_cast<std::uint64_t>(p));
                              for (std::size_t d = 0; d < dim; ++d)
                                  gauss[d] = source.next();
                              m->generate_path(std::span<const double>(gauss.data(), dim), path);
                              pilot[p] = product.exercise_pilot(path, *state);
                          }
                      });

        // The pilot packed by exercise date, path by path within a date
        // (#685): each date's members contiguous -- their path, the value
        // exercised there, the regressors -- instead of a walk through every
        // path's vectors at each pass of each date (5 million opportunities
        // on a daily American's 20,000 paths, 0.6 s of pointer chasing). A
        // path's opportunities are freed once packed. The same rule to the
        // bit.
        std::size_t n_events = 0, n_members = 0;
        for (const ExercisePilotPath &path : pilot)
            for (const auto &opp : path.opportunities)
            {
                n_events = std::max(n_events, opp.event + 1);
                ++n_members;
            }
        if (n_members == 0)
            return report; // no pilot path ever reached an exercise date
        // The regressors' count: a path's own is the same at every date
        // (exercise_pilot), and every path's must be the first one's that
        // reached a date.
        std::size_t n = 0;
        for (const ExercisePilotPath &path : pilot)
            if (!path.opportunities.empty())
            {
                n = path.n_regressors;
                break;
            }
        report.regressors = n;
        std::vector<std::size_t> begin(n_events + 1, 0);
        for (const ExercisePilotPath &path : pilot)
            for (const auto &opp : path.opportunities)
                ++begin[opp.event + 1];
        for (std::size_t e = 0; e < n_events; ++e)
            begin[e + 1] += begin[e];
        std::vector<std::size_t> fill(begin.begin(), begin.end() - 1);
        std::vector<std::uint32_t> member_path(n_members);
        std::vector<double> member_exercised(n_members), member_regressors(n_members * n), never(pilot.size());
        for (std::size_t p = 0; p < pilot.size(); ++p)
        {
            never[p] = pilot[p].never;
            const ExercisePilotPath &path = pilot[p];
            if (!path.opportunities.empty() && path.n_regressors != n)
                throw InvalidInput("exercise(): the number of regressors changed between two dates");
            for (std::size_t k = 0; k < path.opportunities.size(); ++k)
            {
                const auto &opp = path.opportunities[k];
                const std::size_t m = fill[opp.event]++;
                member_path[m] = static_cast<std::uint32_t>(p);
                member_exercised[m] = opp.exercised;
                std::copy_n(path.regressors_of(k), n, member_regressors.begin() + static_cast<std::ptrdiff_t>(m * n));
            }
            std::vector<ExercisePilotPath::Opportunity>().swap(pilot[p].opportunities);
            std::vector<double>().swap(pilot[p].regressors);
        }

        const int degree = settings.degree > 0                           ? settings.degree
                           : on_stochastic_vol && report.regressors <= 2 ? LsmSettings::kVolDegree
                           : report.regressors <= 2                      ? 3
                                                                         : 2;
        report.degree = degree;

        const std::size_t n_basis = scripting::monomials(report.regressors, degree).size();
        // The induction on one pilot path in `stride`, from `offset` on (1, 0:
        // all of them). `dates` takes the report of each date, when asked for.
        const auto induct = [&](std::size_t offset, std::size_t stride, std::vector<LsmReport::Date> *dates)
        {
            scripting::ExercisePolicy policy;
            policy.issuer = product.issuer_exercise();
            std::vector<double> Y = never;
            std::vector<char> changes;
            std::vector<std::size_t> members;
            std::vector<double> fit_rows, fit_gains;
            for (std::size_t e = n_events; e-- > 0;)
            {
                members.clear();
                for (std::size_t m = begin[e]; m < begin[e + 1]; ++m)
                    if (stride == 1 || member_path[m] % stride == offset)
                        members.push_back(m);
                const std::size_t count = members.size();
                if (count == 0)
                    continue;
                const auto path_of = [&](std::size_t m)
                { return member_path[members[m]]; };
                const auto exercised_at = [&](std::size_t m)
                { return member_exercised[members[m]]; };
                const auto regressors = [&](std::size_t m) -> const double *
                { return member_regressors.data() + members[m] * n; };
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
                changes.resize(count);
                std::size_t in_money = 0;
                for (std::size_t m = 0; m < count; ++m)
                {
                    const double ex = exercised_at(m), nv = never[path_of(m)];
                    changes[m] = std::abs(ex - nv) > 1e-12 * std::max({1.0, std::abs(ex), std::abs(nv)});
                    in_money += changes[m] ? 1 : 0;
                }
                const bool restrict = in_money >= 2 * n_basis && in_money < count;
                // The fitted rows packed row-major.
                fit_rows.clear();
                fit_gains.clear();
                for (std::size_t m = 0; m < count; ++m)
                    if (!restrict || changes[m])
                    {
                        fit_rows.insert(fit_rows.end(), regressors(m), regressors(m) + n);
                        fit_gains.push_back(exercised_at(m) - Y[path_of(m)]);
                    }
                scripting::ExerciseRegression reg =
                    scripting::fit_exercise_regression(fit_rows.data(), fit_gains.size(), n, fit_gains.data(), degree);
                if (restrict)
                {
                    // The box the rule may exercise in: the in-the-money paths'
                    // regressors, unbounded on a side where no other path lies.
                    reg.lo.assign(n, std::numeric_limits<double>::infinity());
                    reg.hi.assign(n, -std::numeric_limits<double>::infinity());
                    for (std::size_t row = 0; row < fit_gains.size(); ++row)
                        for (std::size_t i = 0; i < n; ++i)
                        {
                            reg.lo[i] = std::min(reg.lo[i], fit_rows[row * n + i]);
                            reg.hi[i] = std::max(reg.hi[i], fit_rows[row * n + i]);
                        }
                    std::vector<char> below(n, 0), above(n, 0);
                    for (std::size_t m = 0; m < count; ++m)
                        if (!changes[m])
                            for (std::size_t i = 0; i < n; ++i)
                            {
                                if (regressors(m)[i] < reg.lo[i])
                                    below[i] = 1;
                                if (regressors(m)[i] > reg.hi[i])
                                    above[i] = 1;
                            }
                    for (std::size_t i = 0; i < n; ++i)
                    {
                        if (!below[i])
                            reg.lo[i] = -std::numeric_limits<double>::infinity();
                        if (!above[i])
                            reg.hi[i] = std::numeric_limits<double>::infinity();
                    }
                }
                int exercised = 0;
                for (std::size_t m = 0; m < count; ++m)
                {
                    if (restrict && !changes[m])
                        continue; // calling or exercising changes nothing there
                    const double g = reg.gain(regressors(m), n);
                    if (policy.issuer ? g < 0.0 : g > 0.0)
                    {
                        Y[path_of(m)] = exercised_at(m);
                        ++exercised;
                    }
                }
                policy.by_event[e] = reg;
                if (dates)
                    dates->push_back(
                        {e, static_cast<int>(count), static_cast<double>(exercised) / static_cast<double>(count)});
            }
            return policy;
        };
        scripting::ExercisePolicy policy = induct(0, 1, &report.dates);
        if (group_rules)
        {
            group_rules->resize(LsmSettings::kErrorGroups);
            run_in_chunks(parallel ? pool : nullptr, group_rules->size(), 1,
                          [&](std::size_t first, std::size_t last)
                          {
                              for (std::size_t g = first; g < last; ++g)
                                  (*group_rules)[g] = induct(g, LsmSettings::kErrorGroups, nullptr);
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
