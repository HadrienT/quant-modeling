#include "quantModeling/engines/xva/script_future_value.hpp"

#include "script_sensitivities.hpp"

#include "quantModeling/engines/mc/lsm.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/hybrid/hull_white_equity_sim_model.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/stats.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <utility>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-10;
        constexpr std::size_t kNone = static_cast<std::size_t>(-1);

        std::size_t grid_index(const std::vector<Time> &grid, Time t)
        {
            // Script dates are calendar dates turned into year fractions: the
            // grid holds them to the timeline's own tolerance.
            const auto it = std::lower_bound(grid.begin(), grid.end(), t - kTimeEps);
            if (it == grid.end() || std::abs(*it - t) > kTimeEps)
                throw InvalidInput("exposure grid is missing the script's event date t=" +
                                   std::to_string(t));
            return static_cast<std::size_t>(it - grid.begin());
        }

        class ScriptFutureValue final : public FutureValue
        {
          public:
            ScriptFutureValue(std::string script, const ValuationContext &ctx,
                              const HullWhiteCurveModel &model, const ScriptExposureSettings &settings)
                : script_(std::move(script)), ctx_(ctx), model_(model), regression_(resolved(settings.regression)), state_last_(settings.bucket_on_variable), bond_controls_(settings.bond_controls), settings_(settings)
            {
                if (settings.regression.target != RegressionTarget::Realised)
                    throw InvalidInput("script future value: a script is regressed from its own cash flows only");
                if (settings.pricing_paths < 1000)
                    throw InvalidInput("script future value: at least 1000 pricing paths");
                ScriptedProduct<Real> product(script_, ctx_);
                events_ = product.timeline();
                defline_ = product.defline();
                variables_ = product.variable_names().size();
                if (events_.empty())
                    throw InvalidInput("script future value: the script has no event after the "
                                       "valuation date");
                if (variables_ + 1 > kMaxRegressors)
                    throw InvalidInput("script future value: the script has " +
                                       std::to_string(variables_) + " variables; the regression of "
                                                                    "its value takes at most " +
                                       std::to_string(kMaxRegressors - 1));
                for (const SampleDef &def : defline_)
                {
                    if (!def.forward_mats.empty())
                        throw InvalidInput("script future value: forward() is not available on the "
                                           "exposure engine, which simulates rates only");
                    if (def.inst_vol)
                        throw InvalidInput("script future value: vol() is not available on the "
                                           "exposure engine, which simulates rates only");
                }

                // The script's own pricing: an equity nobody reads next to
                // the same Hull-White rates. It fits the exercise rule and
                // gives today's value.
                HullWhiteEquitySimModel<Real> pricing(1.0, 0.0, 0.2, model_, 0.0);
                if (product.has_exercise())
                {
                    exercises_ = true;
                    fit_exercise_policy(product, pricing, settings.pricing_paths, settings.seed);
                    policy_ = product.exercise_policy();
                }
                PricingSettings s;
                s.mc_paths = settings.pricing_paths;
                s.mc_seed = static_cast<int>(settings.seed);
                const SimulationMCResult priced = simulate<Real>(product, pricing, s);
                today_ = priced.npv();
                today_error_ = priced.std_error();

                // spot() on a path of rates: found now, not in the middle of
                // a simulation.
                Scratch probe(*this);
                const std::vector<Real> flat(events_.size(), 0.0);
                fill(probe, flat.data(), /*state_is_per_event=*/true);
                probe.product.replay(probe.scenario, probe.cumulative);
                require_finite(probe.cumulative.back());
            }

            std::vector<Time> event_times() const override { return events_; }
            Time maturity() const override { return events_.back(); }
            Real value_today() const override { return today_; }
            Real value_today_error() const override { return today_error_; }

            void bind(const std::vector<Time> &grid) override
            {
                event_date_.clear();
                for (const Time t : events_)
                    event_date_.push_back(grid_index(grid, t));
                // The last event at or before each grid date.
                last_event_.assign(grid.size(), kNone);
                std::size_t e = 0;
                for (std::size_t i = 0; i < grid.size(); ++i)
                {
                    while (e < events_.size() && event_date_[e] <= i)
                        ++e;
                    last_event_[i] = e == 0 ? kNone : e - 1;
                }
                grid_ = grid;
                fits_.assign(grid.size(), Fit{});
                fitted_ = false;
            }

            bool needs_pilot() const override { return true; }

            /// The flows of every path by date and its variables after each
            /// event, kept for the whole fit; then one date's future flows
            /// and sample (the state, every variable and the target, in
            /// vectors that grow by doubling) and its regression.
            std::size_t fit_memory(std::size_t paths) const override
            {
                const std::size_t width = 1 + variables_;
                const std::size_t kept = fits_.size() + events_.size() * columns();
                const std::size_t controls =
                    bond_controls_ ? 2 * std::min(events_.size() + kCallPairs, kMaxControls / 3) : 0;
                const std::size_t sampled = sensitivities_ ? std::min(paths, settings_.sensitivity_paths) : 0;
                const std::size_t fitted = paths * (kept + 1 + 2 * (width + 2 + controls)) * sizeof(Real) +
                                           regression_memory(paths, width, regression_);
                if (!sensitivities_)
                    return fitted;
                // Today's have paths of their own.
                return std::max(fitted + sampled * sensitivities_->memory_per_path(),
                                settings_.sensitivity_paths * sensitivities_->memory_per_path());
            }

            void request_sensitivities(bool wanted) override
            {
                if (!wanted)
                    sensitivities_.reset();
                else if (!sensitivities_)
                    sensitivities_.emplace(script_, ctx_, model_, policy_, settings_.sensitivity_smoothing);
            }

            void fit(const PilotPaths &pilot) override
            {
                const std::size_t n = pilot.dates(), N = pilot.paths, E = events_.size();
                if (n != fits_.size())
                    throw InvalidInput("script future value: the pilot paths are not on the grid");

                // Every pilot path once: its cash flows by date, and its
                // state (its variables, whether it has exercised) after each event.
                std::vector<Real> flows(N * n, 0.0), variables(N * E * columns());
                Scratch scratch(*this);
                for (std::size_t p = 0; p < N; ++p)
                {
                    run(scratch, pilot.state_row(p));
                    for (std::size_t e = 0; e < E; ++e)
                        flows[p * n + event_date_[e]] +=
                            scratch.cumulative[e] - (e == 0 ? 0.0 : scratch.cumulative[e - 1]);
                    std::copy(scratch.variables.begin(), scratch.variables.end(),
                              variables.begin() + static_cast<std::ptrdiff_t>(p * E * columns()));
                }

                // What each variable is after each event: the same on every
                // path (it says nothing), a state taking a few values (a flag
                // set on exercise: a regime, which no polynomial follows), or
                // a number (a regressor).
                std::vector<std::vector<std::size_t>> flags(E), numbers(E);
                for (std::size_t e = 0; e < E; ++e)
                    for (std::size_t v = 0; v < columns(); ++v)
                    {
                        std::vector<Real> seen;
                        for (std::size_t p = 0; p < N && seen.size() <= kMaxStates; ++p)
                        {
                            const Real x = variables[(p * E + e) * columns() + v];
                            if (std::find(seen.begin(), seen.end(), x) == seen.end())
                                seen.push_back(x);
                        }
                        if (seen.size() > kMaxStates)
                            numbers[e].push_back(v);
                        else if (seen.size() > 1)
                            flags[e].push_back(v);
                    }

                if (sensitivities_)
                    run_sensitivities(pilot, flows, variables, flags);

                // Backward: future[p] = Σ_{j>i} flow_j deflator_j.
                std::vector<Real> future(N, 0.0);
                struct Points
                {
                    std::vector<Real> rows, targets, controls;
                    std::vector<std::size_t> paths;
                };
                std::vector<Real> key;
                // From this grid date on, only the last date still pays.
                std::size_t only_last = n - 1;
                while (only_last > 0 && (only_last == n - 1 || !pays_on(flows, n, only_last)))
                    --only_last;
                const std::vector<Real> slopes = bond_controls_ ? weight_slopes(pilot) : std::vector<Real>{};
                for (std::size_t i = n; i-- > 0;)
                {
                    Fit &f = fits_[i];
                    f = Fit{}; // an earlier pilot's, on the same grid
                    const std::size_t e = last_event_[i];
                    if (e != kNone)
                    {
                        f.flags = flags[e];
                        f.numbers = numbers[e];
                    }
                    // After the last event nothing is left to pay.
                    if (e == kNone || e + 1 < E)
                    {
                        const std::size_t width = 1 + f.numbers.size();
                        std::vector<Control> held =
                            bond_controls_ ? controls_at(pilot, slopes, i >= only_last, i, e == kNone ? 0 : e + 1, width)
                                           : std::vector<Control>{};
                        std::vector<std::pair<std::vector<Real>, Points>> by_regime;
                        for (std::size_t p = 0; p < N; ++p)
                        {
                            if (!pilot.fits(p, i))
                                continue;
                            const Real *vars =
                                e == kNone ? nullptr : variables.data() + (p * E + e) * columns();
                            key.clear();
                            for (const std::size_t v : f.flags)
                                key.push_back(vars[v]);
                            auto it = std::find_if(by_regime.begin(), by_regime.end(),
                                                   [&key](const auto &r)
                                                   { return r.first == key; });
                            if (it == by_regime.end())
                                it = by_regime.insert(by_regime.end(), {key, Points{}});
                            Points &sample = it->second;
                            const Real x = pilot.state_row(p)[i];
                            if (!state_last_)
                                sample.rows.push_back(x);
                            for (const std::size_t v : f.numbers)
                                sample.rows.push_back(vars[v]);
                            if (state_last_)
                                sample.rows.push_back(x);
                            const Real *deflator = pilot.deflator_row(p);
                            sample.targets.push_back(future[p] / deflator[i]);
                            sample.paths.push_back(p);
                        }
                        if (sensitivities_)
                            fit_sensitivities(pilot, i, variables);
                        for (auto &[regime, sample] : by_regime)
                        {
                            set_strikes(pilot, sample.paths, held);
                            sample.controls.reserve(2 * held.size() * sample.paths.size());
                            for (const std::size_t p : sample.paths)
                                for (const Control &control : held)
                                {
                                    const auto [c, square] =
                                        control.at(pilot.state_row(p)[i], pilot.state_row(p), pilot.deflator_row(p), i);
                                    sample.controls.push_back(c);
                                    sample.controls.push_back(square);
                                }
                            take_off_controls(sample.rows, width, sample.controls, held.size(), sample.targets);
                            f.values.emplace_back(regime, BucketedRegression::fit(sample.rows, width,
                                                                                  sample.targets,
                                                                                  regression_));
                        }
                    }
                    for (std::size_t p = 0; p < N; ++p)
                        future[p] += flows[p * n + i] * pilot.deflator_row(p)[i];
                }
                if (sensitivities_)
                    sensitivities_->clear();
                fitted_ = true;
            }

            struct Scratch final : Workspace
            {
                explicit Scratch(const ScriptFutureValue &owner)
                    : product(owner.script_, owner.ctx_)
                {
                    if (!owner.policy_.empty())
                        product.set_exercise_policy(owner.policy_);
                    allocate_scenario(scenario, owner.defline_, product.n_underlyings());
                    for (Sample<Real> &sample : scenario)
                    {
                        sample.initialize();
                        // Nothing here simulates an equity.
                        std::fill(sample.spots.begin(), sample.spots.end(),
                                  std::numeric_limits<Real>::quiet_NaN());
                    }
                }
                ScriptedProduct<Real> product;
                Scenario<Real> scenario;
                /// `variables`: a row of columns() values per event.
                std::vector<Real> cumulative, variables, named;
                std::vector<char> exercised;
            };

            std::unique_ptr<Workspace> make_workspace() const override
            {
                return std::make_unique<Scratch>(*this);
            }

            void evaluate_path(const Real *state, std::size_t dates, Real *values, Real *cashflows,
                               Workspace *workspace) const override
            {
                if (!fitted_)
                    throw InvalidInput("script future value: fit() must run before the simulation");
                Scratch &scratch = static_cast<Scratch &>(*workspace);
                run(scratch, state);
                if (cashflows != nullptr)
                    flows_of(scratch, dates, cashflows);
                Point at;
                for (std::size_t i = 0; i < dates; ++i)
                {
                    const Fit &f = fits_[i];
                    locate(scratch, i, state[i], at);
                    // A regime no pilot path was in: nothing to estimate it
                    // from, and it is worth nothing here.
                    values[i] = 0.0;
                    for (const auto &[regime, regression] : f.values)
                        if (std::equal(regime.begin(), regime.end(), at.key.begin()))
                        {
                            values[i] = regression(at.z.data());
                            break;
                        }
                }
            }

            // ── Sensitivities (#154 S1) ─────────────────────────────────

            bool sensitivities_on_path(const Workspace *workspace, std::size_t, std::size_t i, const Real *state,
                                       std::vector<BondExposure> &bonds, std::vector<VolExposure> &vols) const override
            {
                if (!sensitivities_ || !fitted_)
                    return false;
                Point at;
                locate(static_cast<const Scratch &>(*workspace), i, state[i], at);
                for (const auto &[regime, regressions] : fits_[i].sensitivities)
                    if (std::equal(regime.begin(), regime.end(), at.key.begin()))
                    {
                        std::array<Real, ScriptSensitivityPaths::kTargets> amounts;
                        for (std::size_t k = 0; k < amounts.size(); ++k)
                            amounts[k] = regressions[k].empty() ? 0.0 : regressions[k](at.z.data());
                        append(grid_[i], amounts, bonds, vols);
                        break;
                    }
                return true;
            }

            bool sensitivities(std::size_t i, const Real *state, std::vector<BondExposure> &bonds,
                               std::vector<VolExposure> &vols) const override
            {
                if (!sensitivities_ || !fitted_)
                    return false;
                // As one_date(): later events are not used.
                std::vector<Real> padded(fits_.size(), state[i]);
                std::copy(state, state + i + 1, padded.begin());
                Scratch scratch(*this);
                run(scratch, padded.data());
                return sensitivities_on_path(&scratch, 0, i, padded.data(), bonds, vols);
            }

            /// Averages over paths of their own, drawn from today's state.
            bool sensitivities_today(std::vector<BondExposure> &bonds, std::vector<VolExposure> &vols) const override
            {
                if (!sensitivities_today_)
                    sensitivities_today_ = averages_today();
                append(0.0, *sensitivities_today_, bonds, vols);
                return true;
            }

            void path_cashflows(const Real *state, std::size_t dates, Real *cashflows, Real *,
                                Workspace *workspace) const override
            {
                Scratch &scratch = static_cast<Scratch &>(*workspace);
                run(scratch, state);
                flows_of(scratch, dates, cashflows);
            }

            // One date at a time: a whole path each call. The engine does not
            // come this way (evaluate_path); a wrapper might.
            Real value(std::size_t i, const Real *state) const override
            {
                return one_date(i, state, false);
            }
            Real cashflow(std::size_t i, const Real *state) const override
            {
                return one_date(i, state, true);
            }

          private:
            /// A variable with at most this many values on the pilot paths is
            /// a state, not a number.
            static constexpr std::size_t kMaxStates = 4;
            /// Columns of controls the targets are regressed on, at most.
            static constexpr std::size_t kMaxControls = 48;
            /// The standard deviation, relative to itself, below which a
            /// discount factor is taken as known.
            static constexpr Real kLeastMove = 1e-6;
            /// Pairs of calls on the state at the last date of the grid.
            static constexpr std::size_t kCallPairs = 4;

            /// What the regression sees of a path's past: the script's
            /// variables and, for a script with exercise() or call(), whether
            /// the right has been used, a regime of its own (WP 23 §20, A5).
            std::size_t columns() const { return variables_ + (exercises_ ? 1 : 0); }

            struct Fit
            {
                /// The variables that make the regime at this date, and those
                /// that are regressors next to the model state.
                std::vector<std::size_t> flags, numbers;
                /// One regression per regime seen on the pilot paths, keyed
                /// by the values of the flags.
                std::vector<std::pair<std::vector<Real>, BucketedRegression>> values;
                /// The same for ScriptSensitivityPaths' targets.
                std::vector<std::pair<std::vector<Real>, std::vector<BucketedRegression>>> sensitivities;
            };

            /// Where a path is at a date: its regime and its regressors.
            struct Point
            {
                std::array<Real, kMaxRegressors> key{}, z{};
            };

            void locate(const Scratch &scratch, std::size_t i, Real x, Point &at) const
            {
                const Fit &f = fits_[i];
                const std::size_t e = last_event_[i];
                const Real *vars = e == kNone ? nullptr : scratch.variables.data() + e * columns();
                for (std::size_t k = 0; k < f.flags.size(); ++k)
                    at.key[k] = vars[f.flags[k]];
                at.z[state_last_ ? f.numbers.size() : 0] = x;
                for (std::size_t k = 0; k < f.numbers.size(); ++k)
                    at.z[k + (state_last_ ? 0 : 1)] = vars[f.numbers[k]];
            }

            using Amounts = std::array<Real, ScriptSensitivityPaths::kTargets>;

            /// The amounts by vertex, seen from t, as the engine reads them.
            void append(Time t, const Amounts &amounts, std::vector<BondExposure> &bonds,
                        std::vector<VolExposure> &vols) const
            {
                constexpr std::size_t V = ScriptSensitivityPaths::kVertices;
                for (std::size_t v = 0; v < V; ++v)
                {
                    const Time at = t + sensitivity_vertices_[v];
                    if (amounts[v] != 0.0)
                        bonds.push_back({at, amounts[v]});
                    if (amounts[V + v] != 0.0)
                        vols.push_back({at, amounts[V + v]});
                }
            }

            /// The adjoint pass on the first paths of the pilot.
            void run_sensitivities(const PilotPaths &pilot, const std::vector<Real> &flows,
                                   const std::vector<Real> &variables,
                                   const std::vector<std::vector<std::size_t>> &flags)
            {
                const std::size_t n = pilot.dates(), E = events_.size();
                const std::size_t N = std::min(pilot.paths, settings_.sensitivity_paths);
                std::vector<Real> state(N * E), weight(N * E), paid(N * E);
                for (std::size_t p = 0; p < N; ++p)
                    for (std::size_t e = 0; e < E; ++e)
                    {
                        const std::size_t date = event_date_[e];
                        state[p * E + e] = pilot.state_row(p)[date];
                        weight[p * E + e] = pilot.deflator_row(p)[date];
                        paid[p * E + e] = flows[p * n + date];
                    }
                std::vector<std::size_t> regimes(N * E);
                for (std::size_t e = 0; e < E; ++e)
                {
                    std::vector<std::vector<Real>> seen;
                    std::vector<Real> key;
                    for (std::size_t p = 0; p < N; ++p)
                    {
                        key.clear();
                        for (const std::size_t v : flags[e])
                            key.push_back(variables[(p * E + e) * columns() + v]);
                        const auto at = std::find(seen.begin(), seen.end(), key);
                        regimes[p * E + e] = static_cast<std::size_t>(at - seen.begin());
                        if (at == seen.end())
                            seen.push_back(key);
                    }
                }
                sensitivities_->run(N, std::move(state), weight, paid, pilot.times.back(), std::move(regimes));
            }

            void fit_sensitivities(const PilotPaths &pilot, std::size_t i, const std::vector<Real> &variables)
            {
                constexpr std::size_t K = ScriptSensitivityPaths::kTargets;
                const std::size_t N = std::min(pilot.paths, settings_.sensitivity_paths), E = events_.size();
                const std::size_t e = last_event_[i];
                Fit &f = fits_[i];
                std::vector<Real> state(N), weight(N);
                for (std::size_t p = 0; p < N; ++p)
                {
                    state[p] = pilot.state_row(p)[i];
                    weight[p] = pilot.deflator_row(p)[i];
                }
                std::vector<std::size_t> regime_of(N);
                std::vector<std::pair<std::vector<Real>, std::vector<std::size_t>>> by_regime;
                std::vector<Real> key;
                for (std::size_t p = 0; p < N; ++p)
                {
                    key.clear();
                    for (const std::size_t v : f.flags)
                        key.push_back(variables[(p * E + e) * columns() + v]);
                    auto it = std::find_if(by_regime.begin(), by_regime.end(), [&key](const auto &r)
                                           { return r.first == key; });
                    if (it == by_regime.end())
                        it = by_regime.insert(by_regime.end(), {key, {}});
                    regime_of[p] = static_cast<std::size_t>(it - by_regime.begin());
                    if (pilot.fits(p, i))
                        it->second.push_back(p);
                }
                const std::vector<Real> targets =
                    sensitivities_->targets(pilot.times[i], state, weight, std::move(regime_of));
                const std::size_t width = 1 + f.numbers.size();
                for (const auto &[regime, paths] : by_regime)
                {
                    if (paths.empty())
                        continue;
                    std::vector<Real> rows;
                    rows.reserve(paths.size() * width);
                    for (const std::size_t p : paths)
                    {
                        if (!state_last_)
                            rows.push_back(state[p]);
                        for (const std::size_t v : f.numbers)
                            rows.push_back(variables[(p * E + e) * columns() + v]);
                        if (state_last_)
                            rows.push_back(state[p]);
                    }
                    const BucketedRegressionDesign design(rows, width, paths.size(), regression_);
                    std::vector<BucketedRegression> regressions(K);
                    std::vector<Real> target(paths.size());
                    for (std::size_t k = 0; k < K; ++k)
                    {
                        bool any = false;
                        for (std::size_t q = 0; q < paths.size(); ++q)
                        {
                            target[q] = targets[paths[q] * K + k];
                            any = any || target[q] != 0.0;
                        }
                        // A vertex nothing falls on stays empty.
                        if (any)
                            regressions[k] = design.fit(target);
                    }
                    f.sensitivities.emplace_back(regime, std::move(regressions));
                }
            }

            Amounts averages_today() const
            {
                constexpr std::size_t K = ScriptSensitivityPaths::kTargets;
                const std::size_t N = settings_.sensitivity_paths, E = events_.size();
                const Time terminal = events_.back();
                std::vector<Real> state(N * E), weight(N * E), paid(N * E);
                PhiloxGaussianSource gaussian(settings_.seed);
                Scratch scratch(*this);
                std::vector<Real> z(E);
                for (std::size_t p = 0; p < N; ++p)
                {
                    // Antithetic pairs.
                    gaussian.set_path(p / 2);
                    std::generate(z.begin(), z.end(), [&gaussian]
                                  { return gaussian.next(); });
                    Real x = 0.0;
                    for (std::size_t e = 0; e < E; ++e)
                    {
                        const auto move = model_.transition(e == 0 ? 0.0 : events_[e - 1], events_[e], terminal);
                        x = move.decay * x + move.drift + std::sqrt(move.variance) * (p % 2 == 0 ? z[e] : -z[e]);
                        state[p * E + e] = x;
                        weight[p * E + e] = model_.discount().discount(terminal) / model_.zcb(events_[e], terminal, x);
                    }
                    run(scratch, state.data() + p * E, true);
                    for (std::size_t e = 0; e < E; ++e)
                        paid[p * E + e] = scratch.cumulative[e] - (e == 0 ? 0.0 : scratch.cumulative[e - 1]);
                }
                ScriptSensitivityPaths paths(script_, ctx_, model_, policy_, settings_.sensitivity_smoothing);
                paths.run(N, std::move(state), weight, paid, terminal);
                const std::vector<Real> targets =
                    paths.targets(0.0, std::vector<Real>(N, 0.0), std::vector<Real>(N, 1.0));
                Amounts mean{};
                for (std::size_t p = 0; p < N; ++p)
                    for (std::size_t k = 0; k < K; ++k)
                        mean[k] += targets[p * K + k] / static_cast<Real>(N);
                return mean;
            }

            /**
             * What a later grid date T says of a path, less what is expected
             * of it from an earlier date t in state x.
             *
             * Bond: the discount factor to T, expected to be P(t, T; x) =
             * scale exp(slope x), of variance P² spread. State: x(T) itself,
             * expected to be scale + slope x, of variance spread. Calls: two
             * payments max(x(T) − strike, 0), whose expectations are Bachelier's.
             */
            struct Control
            {
                enum class Of
                {
                    Bond,
                    State,
                    Calls
                };
                Of of;
                std::size_t date;
                Real scale, slope, spread;
                std::array<Real, 2> strikes{};

                /// The gap C and C² less its expectation, or the gaps of the
                /// two calls, on a path at grid date i.
                std::pair<Real, Real> at(Real x, const Real *state, const Real *deflator, std::size_t i) const
                {
                    if (of == Of::Calls)
                    {
                        const Real mean = scale + slope * x, sd = std::sqrt(spread);
                        const auto gap = [&](Real strike)
                        {
                            const Real d = (mean - strike) / sd;
                            return std::max(state[date] - strike, 0.0) - sd * (d * norm_cdf(d) + norm_pdf(d));
                        };
                        return {gap(strikes[0]), gap(strikes[1])};
                    }
                    if (of == Of::State)
                    {
                        const Real c = state[date] - (scale + slope * x);
                        return {c, c * c - spread};
                    }
                    const Real bond = scale * std::exp(slope * x), c = deflator[date] / deflator[i] - bond;
                    return {c, c * c - bond * bond * spread};
                }
            };

            /// The discount weight of the pilot is exp(a + G x) at each date:
            /// G at each event, from the two paths furthest apart among the
            /// first ones.
            std::vector<Real> weight_slopes(const PilotPaths &pilot) const
            {
                std::vector<Real> slopes;
                for (const std::size_t date : event_date_)
                {
                    std::size_t low = 0, high = 0;
                    for (std::size_t p = 1; p < std::min<std::size_t>(pilot.paths, 1000); ++p)
                    {
                        low = pilot.state_row(p)[date] < pilot.state_row(low)[date] ? p : low;
                        high = pilot.state_row(p)[date] > pilot.state_row(high)[date] ? p : high;
                    }
                    const Real gap = pilot.state_row(high)[date] - pilot.state_row(low)[date];
                    slopes.push_back(
                        gap > 0.0 ? std::log(pilot.deflator_row(high)[date] / pilot.deflator_row(low)[date]) / gap : 0.0);
                }
                return slopes;
            }

            /// Whether a path is paid anything on grid date i.
            static bool pays_on(const std::vector<Real> &flows, std::size_t dates, std::size_t i)
            {
                for (std::size_t at = i; at < flows.size(); at += dates)
                    if (flows[at] != 0.0)
                        return true;
                return false;
            }

            /**
             * The strikes of the calls among `controls`: quantiles of the
             * state at the last date over the paths of the regime that is
             * fitted, the middles of equal shares. A regime may hold one side
             * of the states only (a barrier crossed): a strike no path of it
             * passes would leave of the call its expectation alone, a function
             * of the state at t, which would be taken off the value.
             */
            static void set_strikes(const PilotPaths &pilot, const std::vector<std::size_t> &paths,
                                    std::vector<Control> &controls)
            {
                std::vector<Real> last;
                std::size_t k = 0;
                for (Control &control : controls)
                    if (control.of == Control::Of::Calls)
                        for (Real &strike : control.strikes)
                        {
                            if (last.empty())
                            {
                                for (const std::size_t p : paths)
                                    last.push_back(pilot.state_row(p)[control.date]);
                                std::sort(last.begin(), last.end());
                            }
                            strike = last[(2 * k++ + 1) * last.size() / (4 * kCallPairs)];
                        }
            }

            /**
             * Controls on the events from `first` on, seen from grid date i:
             * all of them, or as many as kMaxControls columns hold, spread
             * over them, the last included.
             *
             * The bond to each event, but for the last date of the grid: the
             * engine draws the pilot under that date's forward measure, where
             * its discount factor is known. That bond controls nothing, and
             * what is computed of it is rounding, whose mean is not zero. The
             * state at that date takes its place (#978), with calls on it, whose
             * strikes set_strikes() gives: its law given the state at t is
             * Gaussian under the same measure, and a payoff read off that state alone
             * is close to a fixed combination of calls (Carr & Madan 1998), so
             * that an option paid then keeps little noise. They come `with_calls`,
             * once nothing is paid before: next to earlier flows they took nothing
             * off that was measured, for half as much time again. A bond whose
             * discount factor moves by less than kLeastMove is left out.
             */
            std::vector<Control> controls_at(const PilotPaths &pilot, const std::vector<Real> &slopes,
                                             bool with_calls, std::size_t i,
                                             std::size_t first, std::size_t width) const
            {
                const std::size_t most = kMaxControls / (2 + width);
                std::vector<Control> all, last;
                for (std::size_t e = first; e < slopes.size(); ++e)
                {
                    const std::size_t date = event_date_[e];
                    const Time t = pilot.times[i], T = pilot.times[date];
                    const HullWhiteCurveModel::Transition move = model_.transition(t, T, T);
                    if (date + 1 == pilot.dates())
                    {
                        if (!(move.variance > 0.0))
                            continue;
                        if (with_calls && kCallPairs < most)
                            last.assign(kCallPairs, {Control::Of::Calls, date, move.drift, move.decay, move.variance});
                        last.push_back({Control::Of::State, date, move.drift, move.decay, move.variance});
                        continue;
                    }
                    const Real spread = std::expm1(slopes[e] * slopes[e] * move.variance);
                    if (!(spread > kLeastMove * kLeastMove))
                        continue;
                    const Real at_zero = model_.zcb(t, T, 0.0);
                    all.push_back({Control::Of::Bond, date, at_zero, std::log(model_.zcb(t, T, 1.0) / at_zero), spread});
                }
                // The last date's come first in the count: earlier events that
                // pay nothing would otherwise leave no column for the calls.
                all = spread_over(all, most - last.size());
                all.insert(all.end(), last.begin(), last.end());
                return all;
            }

            /// `n` of the elements at most, spread over them, the last included.
            template <class T>
            static std::vector<T> spread_over(const std::vector<T> &all, std::size_t n)
            {
                if (all.size() <= n)
                    return all;
                std::vector<T> some;
                for (std::size_t k = 1; k <= n; ++k)
                    some.push_back(all[(k * all.size()) / n - 1]);
                return some;
            }

            /**
             * Subtracts from the targets the combination of the controls that
             * explains them best next to a quadratic of the state and the
             * variables: least squares over the whole sample. `controls` holds
             * for each path and bond C = D(T)/D(t) − P and C² less its
             * expectation. C also enters times the state and each variable,
             * known at t: the hedge of an option depends on them.
             */
            static void take_off_controls(const std::vector<Real> &rows, std::size_t width,
                                          const std::vector<Real> &controls, std::size_t held, std::vector<Real> &targets)
            {
                const std::size_t N = targets.size(), basis = 1 + 2 * width, each = 2 + width;
                // Fifty points a coefficient at least: fewer bonds on a small
                // sample, or none.
                std::vector<std::size_t> used(held);
                std::iota(used.begin(), used.end(), std::size_t{0});
                used = spread_over(used, N / 50 > basis ? (N / 50 - basis) / each : 0);
                const std::size_t bonds = used.size(), columns = basis + each * bonds;
                if (bonds == 0)
                    return;
                std::vector<Real> mean(width, 0.0), scale(width, 0.0), size(2 * held, 0.0);
                for (std::size_t p = 0; p < N; ++p)
                {
                    for (std::size_t k = 0; k < width; ++k)
                        mean[k] += rows[p * width + k] / static_cast<Real>(N);
                    for (std::size_t c = 0; c < size.size(); ++c)
                        size[c] += controls[p * size.size() + c] * controls[p * size.size() + c] / static_cast<Real>(N);
                }
                for (std::size_t p = 0; p < N; ++p)
                    for (std::size_t k = 0; k < width; ++k)
                        scale[k] += std::pow(rows[p * width + k] - mean[k], 2) / static_cast<Real>(N);
                const auto inverse = [](Real variance)
                { return variance > 0.0 ? 1.0 / std::sqrt(variance) : 0.0; };
                std::transform(scale.begin(), scale.end(), scale.begin(), inverse);
                std::transform(size.begin(), size.end(), size.begin(), inverse);

                const auto index = [](std::size_t k)
                { return static_cast<Eigen::Index>(k); };
                // The rows [from, from + count), one a column.
                constexpr std::size_t kBlock = 256;
                Eigen::MatrixXd block(index(columns), index(kBlock));
                const auto fill_block = [&](std::size_t from, std::size_t count)
                {
                    for (std::size_t r = 0; r < count; ++r)
                    {
                        const Real *x = rows.data() + (from + r) * width, *c = controls.data() + (from + r) * 2 * held;
                        Real *out = block.data() + r * columns, *z = out + 1;
                        out[0] = 1.0;
                        for (std::size_t k = 0; k < width; ++k)
                        {
                            z[k] = scale[k] * (x[k] - mean[k]);
                            z[width + k] = z[k] * z[k];
                        }
                        Real *at = out + basis;
                        for (const std::size_t b : used)
                        {
                            at[0] = size[2 * b] * c[2 * b];
                            at[1] = size[2 * b + 1] * c[2 * b + 1];
                            for (std::size_t k = 0; k < width; ++k)
                                at[2 + k] = at[0] * z[k];
                            at += each;
                        }
                    }
                };
                Eigen::MatrixXd normal = Eigen::MatrixXd::Zero(index(columns), index(columns));
                Eigen::VectorXd right = Eigen::VectorXd::Zero(index(columns));
                for (std::size_t from = 0; from < N; from += kBlock)
                {
                    const std::size_t count = std::min(kBlock, N - from);
                    fill_block(from, count);
                    normal.selfadjointView<Eigen::Lower>().rankUpdate(block.leftCols(index(count)));
                    right.noalias() += block.leftCols(index(count)) *
                                       Eigen::Map<const Eigen::VectorXd>(targets.data() + from, index(count));
                }
                // Bonds to dates close together are nearly the same control: a
                // small ridge keeps their coefficients finite. Any coefficients
                // leave the expectation alone.
                normal.diagonal().array() += 1e-9 * static_cast<Real>(N);
                const Eigen::VectorXd beta = normal.selfadjointView<Eigen::Lower>().ldlt().solve(right);
                if (!beta.allFinite())
                    return;
                const Eigen::Index controlled = index(columns - basis);
                for (std::size_t from = 0; from < N; from += kBlock)
                {
                    const std::size_t count = std::min(kBlock, N - from);
                    fill_block(from, count);
                    Eigen::Map<Eigen::VectorXd>(targets.data() + from, index(count)).noalias() -=
                        block.block(index(basis), 0, controlled, index(count)).transpose() * beta.tail(controlled);
                }
            }

            /// What the path just run pays on each grid date.
            void flows_of(const Scratch &scratch, std::size_t dates, Real *cashflows) const
            {
                std::fill(cashflows, cashflows + dates, 0.0);
                for (std::size_t e = 0; e < events_.size(); ++e)
                    cashflows[event_date_[e]] += scratch.cumulative[e] - (e == 0 ? 0.0 : scratch.cumulative[e - 1]);
            }

            static void require_finite(Real x)
            {
                if (!std::isfinite(x))
                    throw InvalidInput("script future value: the script reads spot(), and the "
                                       "exposure engine simulates rates only");
            }

            /// The scenario of one path: at each event, a numeraire of one
            /// and the discount factors the script asks for, from the state.
            void fill(Scratch &scratch, const Real *state, bool state_is_per_event) const
            {
                for (std::size_t e = 0; e < events_.size(); ++e)
                {
                    const Real x = state[state_is_per_event ? e : event_date_[e]];
                    Sample<Real> &sample = scratch.scenario[e];
                    sample.numeraire = 1.0;
                    const std::vector<Time> &mats = defline_[e].discount_mats;
                    for (std::size_t k = 0; k < mats.size(); ++k)
                        sample.discounts[k] = model_.zcb(events_[e], mats[k], x);
                }
            }

            void run(Scratch &scratch, const Real *state, bool state_is_per_event = false) const
            {
                fill(scratch, state, state_is_per_event);
                if (exercises_)
                {
                    scratch.product.replay(scratch.scenario, scratch.cumulative, &scratch.named, &scratch.exercised);
                    scratch.variables.clear();
                    for (std::size_t e = 0; e < events_.size(); ++e)
                    {
                        const auto row = scratch.named.begin() + static_cast<std::ptrdiff_t>(e * variables_);
                        scratch.variables.insert(scratch.variables.end(), row,
                                                 row + static_cast<std::ptrdiff_t>(variables_));
                        scratch.variables.push_back(scratch.exercised[e] ? 1.0 : 0.0);
                    }
                }
                else
                    scratch.product.replay(scratch.scenario, scratch.cumulative, &scratch.variables);
                require_finite(scratch.cumulative.back());
            }

            Real one_date(std::size_t i, const Real *state, bool flow) const
            {
                // The state is only known up to date i: later events read a
                // copy padded with the last known state, and are not used.
                const std::size_t n = fits_.size();
                std::vector<Real> padded(n, state[i]);
                std::copy(state, state + i + 1, padded.begin());
                std::vector<Real> values(n), flows(n);
                Scratch scratch(*this);
                evaluate_path(padded.data(), n, values.data(), flows.data(), &scratch);
                return flow ? flows[i] : values[i];
            }

            std::string script_;
            ValuationContext ctx_;
            const HullWhiteCurveModel &model_;
            AmcSettings regression_;
            /// The state is the last regressor, after the script's variables.
            bool state_last_;
            bool bond_controls_;
            ScriptExposureSettings settings_;
            /// Set once the sensitivities are asked for.
            std::optional<ScriptSensitivityPaths> sensitivities_;
            mutable std::optional<Amounts> sensitivities_today_;
            const simm::MarginTable sensitivity_vertices_table_ = simm::margin_table();
            const Time *sensitivity_vertices_ = sensitivity_vertices_table_.vertex_years;
            /// The exposure grid.
            std::vector<Time> grid_;
            TimeLine events_;
            std::vector<SampleDef> defline_;
            std::size_t variables_ = 0;
            bool exercises_ = false;
            scripting::ExercisePolicy policy_;
            Real today_ = 0.0, today_error_ = 0.0;
            /// Grid index of each event.
            std::vector<std::size_t> event_date_;
            /// Per grid date: the last event at or before it (kNone: none yet).
            std::vector<std::size_t> last_event_;
            std::vector<Fit> fits_;
            bool fitted_ = false;
        };
    } // namespace

    std::unique_ptr<FutureValue> make_script_future_value(const std::string &script,
                                                          const ValuationContext &ctx,
                                                          const HullWhiteCurveModel &model,
                                                          const ScriptExposureSettings &settings)
    {
        return std::make_unique<ScriptFutureValue>(script, ctx, model, settings);
    }

} // namespace quantModeling
