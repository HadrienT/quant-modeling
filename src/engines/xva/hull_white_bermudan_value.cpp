#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/xva/bermudan_nodes.hpp"
#include "quantModeling/engines/xva/bermudan_sensitivities.hpp"
#include "quantModeling/engines/xva/exercise_dual.hpp"
#include "quantModeling/engines/xva/exposure_program.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-10;
        constexpr std::size_t kNever = static_cast<std::size_t>(-1);

        std::size_t grid_index(const std::vector<Time> &grid, Time t)
        {
            const auto it = std::lower_bound(grid.begin(), grid.end(), t - kTimeEps);
            if (it == grid.end() || std::abs(*it - t) > kTimeEps)
                throw InvalidInput("exposure grid is missing the exercise date t=" + std::to_string(t));
            return static_cast<std::size_t>(it - grid.begin());
        }

        /// A function of the state held on even nodes between the smallest
        /// and the largest state it will be asked at, cubic between them: a
        /// closed form asked at every pilot path of a date.
        class StateTable
        {
          public:
            /// `width`: the scale the function changes on, held by 32 nodes
            /// however far apart the states are.
            template <class F>
            StateTable(Real lo, Real hi, Real width, const F &f)
                : lo_(lo)
            {
                const std::size_t nodes =
                    static_cast<std::size_t>(std::clamp(std::ceil(32.0 * (hi - lo) / width), 256.0, 65536.0));
                step_ = (hi - lo) / static_cast<Real>(nodes - 1);
                values_.reserve(nodes);
                for (std::size_t j = 0; j < nodes; ++j)
                    values_.push_back(f(lo_ + step_ * static_cast<Real>(j)));
            }

            Real operator()(Real x) const
            {
                if (!(step_ > 0.0))
                    return values_[0];
                const Real u = (x - lo_) / step_;
                const std::size_t j =
                    std::min(static_cast<std::size_t>(std::max(u - 1.0, 0.0)), values_.size() - 4);
                const Real z = u - static_cast<Real>(j);
                // Lagrange on nodes 0, 1, 2, 3 from j.
                const Real a = z - 1.0, b = z - 2.0, c = z - 3.0;
                return (-values_[j] * a * b * c + 3.0 * values_[j + 1] * z * b * c -
                        3.0 * values_[j + 2] * z * a * c + values_[j + 3] * z * a * b) /
                       6.0;
            }

          private:
            Real lo_, step_ = 0.0;
            std::vector<Real> values_;
        };

        class HullWhiteBermudanValue final : public FutureValue, public ExerciseRule
        {
          public:
            /// `regression`: how the continuation is regressed on a pilot;
            /// without it, it is tabulated on nodes.
            HullWhiteBermudanValue(const BermudanSwaption &bermudan, const HullWhiteCurveModel &model,
                                   const std::optional<AmcSettings> &regression)
                : bermudan_(bermudan),
                  lattice_(bermudan, model),
                  today_(lattice_.today()),
                  exercise_times_(bermudan.exercise_times),
                  on_nodes_(!regression),
                  settings_(resolved(regression.value_or(AmcSettings{}))),
                  control_(settings_.target == RegressionTarget::ControlVariate),
                  // Cash settled, nothing is held after the last exercise date;
                  // the swap's dates stay on the grid all the same, which the
                  // exercise values are bound to.
                  maturity_(bermudan.swap.maturity()),
                  cash_settled_(bermudan.cash_settled),
                  model_(model)
            {
                if (exercise_times_.empty())
                    throw InvalidInput("Bermudan future value: at least one exercise date is required");
                Time previous = 0.0;
                for (const Time e : exercise_times_)
                {
                    if (!(e > previous + kTimeEps))
                        throw InvalidInput("Bermudan future value: exercise dates must be in the "
                                           "future and strictly increasing");
                    previous = e;
                    const InterestRateSwap tail = bermudan.swap.tail_from(e);
                    if (tail.fixed_leg.empty() || tail.floating_leg.empty())
                        throw InvalidInput("Bermudan future value: no coupon starts on or after the "
                                           "exercise date t=" +
                                           std::to_string(e));
                    // What exercising at e enters into: an exact future value.
                    tails_.push_back(make_future_value(tail, model));
                    entered_.push_back(entered_swap(bermudan.swap, e));
                }
                if (control_)
                    choose_controls(bermudan.swap);
            }

            std::vector<Time> event_times() const override
            {
                std::vector<Time> times = exercise_times_;
                for (const auto &tail : tails_)
                {
                    const std::vector<Time> events = tail->event_times();
                    times.insert(times.end(), events.begin(), events.end());
                }
                return times;
            }

            Time maturity() const override { return maturity_; }

            Real value_today() const override { return today_; }

            void bind(const std::vector<Time> &grid) override
            {
                grid_ = grid;
                exercise_index_.clear();
                for (std::size_t k = 0; k < tails_.size(); ++k)
                {
                    tails_[k]->bind(grid);
                    exercise_index_.push_back(grid_index(grid, exercise_times_[k]));
                }
                continuation_.assign(grid.size(), BucketedRegression{});
                fitted_ = false;
                forget_sensitivities();
            }

            bool needs_range() const override { return on_nodes_; }

            void tabulate(const StateRange &range) override
            {
                if (!on_nodes_ || (fitted_ && range == range_))
                    return;
                if (range.from.size() != continuation_.size() || range.to.size() != continuation_.size())
                    throw InvalidInput("Bermudan future value: the range of states is not on the grid");
                // The pricing measure's states are on the lattice of today's
                // price; a wider one holds scenarios that go further.
                const auto [lo, hi] = lattice_.covered();
                Real reach = 0.0;
                bool inside = true;
                for (std::size_t i = 0; i < exercise_index_.back(); ++i)
                {
                    inside = inside && range.from[i] >= lo && range.to[i] <= hi;
                    reach = std::max({reach, std::abs(range.from[i]), std::abs(range.to[i])});
                }
                std::optional<HullWhiteBermudanLattice> wide;
                if (!inside)
                    // From the last state asked for, what the pricing measure
                    // adds until the last right.
                    wide.emplace(bermudan_, model_,
                                 HullWhiteLatticeSettings{.cover = reach + 4.0 * std::sqrt(model_.y(exercise_times_.back()))});
                continuation_ = bermudan_continuation(
                    wide ? *wide : lattice_, model_, grid_, exercise_index_,
                    [this](std::size_t k, Real x)
                    { return right_value(k, x); },
                    range);
                range_ = range;
                fitted_ = true;
                forget_sensitivities();
            }

            bool needs_pilot() const override { return !on_nodes_; }

            /// The regression's: what is held, and one date's sample and fit; with a
            /// control variate, what the control is held at, its increments,
            /// and the design kept for its two fits.
            std::size_t fit_memory(std::size_t paths) const override
            {
                const std::size_t plain = paths * 3 * sizeof(Real) + regression_memory(paths, 1, settings_);
                const std::size_t terms = static_cast<std::size_t>(settings_.degree) + 1;
                return control_ ? plain + paths * (2 + 2 * terms) * sizeof(Real) : plain;
            }

            void fit(const PilotPaths &pilot) override
            {
                if (on_nodes_)
                    throw InvalidInput("Bermudan future value: on nodes, there is no regression to fit");
                const std::size_t n = pilot.dates();
                const std::size_t N = pilot.paths;
                if (n != continuation_.size())
                    throw InvalidInput("Bermudan future value: the pilot paths are not on the grid");

                // held[p]: on path p, the deflated value of what a holder who
                // has not exercised up to t_i goes on to receive under the
                // rule fitted so far — the exercise value of the first later
                // date at which the rule exercises, 0 if it never does.
                // Backward in time (Longstaff & Schwartz). With NextDate it is
                // the deflated value fitted at t_{i+1} instead.
                std::vector<Real> held(N, 0.0);
                // control[p]: the deflated European swaption of the control
                // variate, at the date at which the rule fitted so far
                // exercises (or its own expiry, if earlier).
                std::vector<Real> control(control_ ? N : 0, 0.0), increments;
                const bool next_date = settings_.target == RegressionTarget::NextDate;
                std::vector<Real> rows, targets;
                rows.reserve(N);
                targets.reserve(N);
                std::size_t next = tails_.size(); // exercise dates after t_i start here
                for (std::size_t i = n; i-- > 0;)
                {
                    const bool exercise_date = next > 0 && exercise_index_[next - 1] == i;
                    // After the last exercise date nothing is left to hold.
                    if (i < exercise_index_.back())
                    {
                        rows.clear();
                        targets.clear();
                        for (std::size_t p = 0; p < N; ++p)
                            if (pilot.fits(p, i))
                            {
                                rows.push_back(pilot.state_row(p)[i]);
                                targets.push_back(held[p] / pilot.deflator_row(p)[i]);
                            }
                        if (control_)
                        {
                            const StateTable european = european_table(controls_[next], pilot, i);
                            increments.clear();
                            for (std::size_t p = 0; p < N; ++p)
                                if (pilot.fits(p, i))
                                    increments.push_back(control[p] / pilot.deflator_row(p)[i] -
                                                         european(pilot.state_row(p)[i]));
                            continuation_[i] = controlled_fit(rows, targets, increments);
                        }
                        else
                        {
                            continuation_[i] = BucketedRegression::fit(rows, 1, targets, settings_);
                        }
                        if (next_date)
                            for (std::size_t p = 0; p < N; ++p)
                                held[p] = std::max(continuation_[i](pilot.state_row(p) + i), 0.0) * pilot.deflator_row(p)[i];
                    }
                    if (exercise_date)
                    {
                        const std::size_t k = --next;
                        const bool new_control = control_ && controls_[k] == k;
                        for (std::size_t p = 0; p < N; ++p)
                        {
                            const Real *state = pilot.state_row(p);
                            const Real exercise = tails_[k]->value(i, state);
                            if (exercises(i, exercise, state[i]))
                                held[p] = exercise * pilot.deflator_row(p)[i];
                            // Before the expiry of the new control nothing is
                            // exercised later than it: it is held at expiry.
                            if (new_control)
                                control[p] = std::max(exercise, 0.0) * pilot.deflator_row(p)[i];
                        }
                        if (control_ && !new_control)
                            stop_control(pilot, k, i, control);
                    }
                }
                fitted_ = true;
            }

            Real value(std::size_t i, const Real *state) const override
            {
                const std::size_t k = exercised_by(i, state);
                if (k != kNever)
                    return cash_settled_ ? 0.0 : tails_[k]->value(i, state);
                // An option not exercised is worth at least nothing; the
                // polynomial, far out of the money, can say otherwise.
                return std::max(continuation_[i](state + i), 0.0);
            }

            Real cashflow(std::size_t i, const Real *state) const override
            {
                const std::size_t k = exercised_by(i, state);
                return k == kNever ? 0.0 : exercised_flow(k, i, state);
            }

            /**
             * The whole path at once (lot A3 of blueprint/wp/23-xva.md §20):
             * the date on which the path exercises does not depend on the
             * date it is valued at -- it is the first exercise date where the
             * rule exercises -- so it is found once, where value() and
             * cashflow() ask exercised_by() at every date and replay every
             * exercise date up to it (each a swap valuation and a regression).
             * The same evaluations, hence the same bits.
             */
            void evaluate_path(const Real *state, std::size_t dates, Real *values, Real *cashflows,
                               Workspace * /*workspace*/) const override
            {
                const std::size_t last = dates == 0 ? 0 : dates - 1;
                const std::size_t k = exercised_by(last, state);
                for (std::size_t i = 0; i < dates; ++i)
                {
                    const bool exercised = k != kNever && exercise_index_[k] <= i;
                    values[i] = exercised ? (cash_settled_ ? 0.0 : tails_[k]->value(i, state))
                                          : std::max(continuation_[i](state + i), 0.0);
                    if (cashflows != nullptr)
                        cashflows[i] = exercised ? exercised_flow(k, i, state) : 0.0;
                }
            }

            bool has_program() const override { return true; }

            /// The swaps an exercise enters into, the rule's regressions and
            /// the dates: what value(), cashflow() and exercised_by() read.
            bool compile(xva::ExposureProgram &program) const override
            {
                if (!fitted_)
                    return false;
                xva::ProgramTrade trade;
                trade.cash_settled = cash_settled_ ? 1 : 0;
                trade.exercise_begin = static_cast<int>(program.exercises.size());
                for (std::size_t k = 0; k < tails_.size(); ++k)
                {
                    // Each swap in its own terms, then moved from the trades
                    // of the netting set to what the exercises enter into.
                    const std::size_t trades = program.trades.size();
                    if (!tails_[k]->compile(program))
                        throw InvalidInput("Bermudan future value: the swap exercised into has no program");
                    program.exercises.push_back({static_cast<int>(exercise_index_[k]),
                                                 static_cast<int>(program.entered.size())});
                    program.entered.push_back(program.trades.back());
                    program.trades.resize(trades);
                    program.today.resize(trades);
                }
                trade.exercise_end = static_cast<int>(program.exercises.size());
                trade.continuation_begin = static_cast<int>(program.continuations.size());
                for (const BucketedRegression &c : continuation_)
                {
                    program.continuations.push_back(
                        {static_cast<int>(program.buckets.edge.size()), static_cast<int>(c.buckets())});
                    append_buckets(program.buckets, c);
                }
                program.trades.push_back(trade);
                program.today.push_back({});
                return true;
            }

            /// The exercised swap's, the exercise date held fixed.
            bool cashflow_gradient(std::size_t i, const Real *state,
                                   std::vector<StateDerivative> &out) const override
            {
                const std::size_t k = exercised_by(i, state);
                if (k == kNever)
                    return true;
                const std::size_t e = exercise_index_[k];
                if (cash_settled_)
                {
                    if (e != i)
                        return true;
                    // The swap's value at e, a sum of bonds amount · P(e, T | x):
                    // each moves by -G(e, T) times itself with the state.
                    std::vector<BondExposure> bonds;
                    std::vector<VolExposure> vols;
                    if (!tails_[k]->sensitivities(i, state, bonds, vols))
                        return false;
                    Real slope = 0.0;
                    for (const BondExposure &b : bonds)
                        slope -= model_.G(exercise_times_[k], b.maturity) * b.amount;
                    out.push_back({i, slope});
                    return true;
                }
                if (!(e < i))
                    return true;
                return tails_[k]->cashflow_gradient(i, state, out);
            }

            // ── Sensitivities (§ #154 S1) ───────────────────────────────

            /// On nodes only: a regression on a pilot has no such tables.
            void prepare_sensitivities() override
            {
                if (!on_nodes_ || !fitted_ || !sensitivity_tables_.empty())
                    return;
                Real reach = 0.0;
                const std::size_t last = exercise_index_.back();
                for (std::size_t i = 0; i < last; ++i)
                    reach = std::max({reach, std::abs(range_.from[i]), std::abs(range_.to[i])});
                sensitivities_ = make_sensitivities(reach);
                for (std::size_t i = 0; i < last; ++i)
                    sensitivity_tables_.push_back(sensitivities_->table(grid_[i], range_.from[i], range_.to[i]));
            }

            std::size_t path_regime(const Real *state, std::size_t dates) const override
            {
                return dates == 0 ? kNever : exercised_by(dates - 1, state);
            }

            /// Before the exercise: the bonds and vegas of BermudanSensitivities.
            /// After: the swap's, or nothing once settled in cash.
            bool sensitivities_in(std::size_t exercised, std::size_t i, const Real *state,
                                  std::vector<BondExposure> &bonds, std::vector<VolExposure> &vols) const override
            {
                if (!on_nodes_ || !sensitivities_)
                    return false;
                if (exercised != kNever && exercise_index_[exercised] <= i)
                    return cash_settled_ || tails_[exercised]->sensitivities(i, state, bonds, vols);
                if (i >= sensitivity_tables_.size())
                    return true;
                std::vector<Real> terms(sensitivities_->size());
                sensitivity_tables_[i].read(*sensitivities_, state[i], terms.data());
                report(*sensitivities_, grid_[i], terms, bonds, vols);
                return true;
            }

            bool sensitivities(std::size_t i, const Real *state, std::vector<BondExposure> &bonds,
                               std::vector<VolExposure> &vols) const override
            {
                return on_nodes_ && sensitivities_in(exercised_by(i, state), i, state, bonds, vols);
            }

            bool sensitivities_today(std::vector<BondExposure> &bonds,
                                     std::vector<VolExposure> &vols) const override
            {
                if (!on_nodes_)
                    return false;
                const std::unique_ptr<BermudanSensitivities> own = sensitivities_ ? nullptr : make_sensitivities(0.0);
                const BermudanSensitivities &source = own ? *own : *sensitivities_;
                std::vector<Real> terms(source.size());
                source.at(0.0, 0.0, terms.data());
                report(source, 0.0, terms, bonds, vols);
                return true;
            }

            /// The kernel has the regressions of the value, not these tables.
            bool has_sensitivity_program() const override { return false; }

            // ── The exercise rule, for the bounds of the price ──────────

            const ExerciseRule *exercise_rule() const override { return fitted_ ? this : nullptr; }
            std::size_t rights() const override { return tails_.size(); }
            std::size_t right_date(std::size_t k) const override { return exercise_index_[k]; }

            /// tails_[k]'s value on its exercise date, as a function of the
            /// state of that date alone (the same up to rounding).
            Real right_value(std::size_t k, Real state) const override
            {
                Real value = 0.0;
                for (const BondTerm &b : entered_[k])
                    value += b.amount * std::exp(-b.G * state);
                return value;
            }

            bool rule_exercises(std::size_t k, Real value, Real state) const override
            {
                return exercises(exercise_index_[k], value, state);
            }

            /// 0 while it is an option; 1 + k once exercised on date k.
            std::size_t regime(std::size_t i, const Real *state) const override
            {
                const std::size_t k = exercised_by(i, state);
                return k == kNever ? 0 : 1 + k;
            }

            std::size_t regressors(std::size_t i, const Real *state, Real *out) const override
            {
                const std::size_t k = exercised_by(i, state);
                if (k != kNever && !cash_settled_)
                    return tails_[k]->regressors(i, state, out);
                out[0] = state[i];
                return 1;
            }

          private:
            void forget_sensitivities()
            {
                sensitivities_.reset();
                sensitivity_tables_.clear();
            }

            std::unique_ptr<BermudanSensitivities> make_sensitivities(Real cover) const
            {
                std::vector<std::vector<EnteredBond>> entered;
                for (const auto &terms : entered_)
                {
                    entered.emplace_back();
                    for (const BondTerm &b : terms)
                        entered.back().push_back({b.maturity, b.G, b.amount});
                }
                return std::make_unique<BermudanSensitivities>(model_, exercise_times_, entered, cover);
            }

            static void report(const BermudanSensitivities &source, Time t, const std::vector<Real> &terms,
                               std::vector<BondExposure> &bonds, std::vector<VolExposure> &vols)
            {
                const std::size_t M = source.maturities().size();
                for (std::size_t j = 0; j < M; ++j)
                    if (source.maturities()[j] > t)
                        bonds.push_back({source.maturities()[j], terms[j]});
                for (std::size_t k = 0; k < source.rights().size(); ++k)
                    if (source.rights()[k] > t + kTimeEps)
                        vols.push_back({source.rights()[k], terms[M + k]});
            }

            /// amount * exp(-G x): a bond on an exercise date, given the state.
            struct BondTerm
            {
                Time maturity;
                Real G;
                Real amount;
            };

            /// The swap entered by exercising at e, its bonds of equal
            /// maturity merged.
            std::vector<BondTerm> entered_swap(const InterestRateSwap &swap, Time e) const
            {
                std::vector<BondCashflow> bonds = swap_as_bonds(swap, e, model_);
                std::stable_sort(bonds.begin(), bonds.end(), [](const BondCashflow &a, const BondCashflow &b)
                                 { return a.time < b.time; });
                std::vector<BondTerm> terms;
                for (std::size_t j = 0; j < bonds.size(); ++j)
                {
                    // zcb(e, T, x) = zcb(e, T, 0) exp(-G(e, T) x).
                    const Real amount = bonds[j].amount * model_.zcb(e, bonds[j].time, 0.0);
                    if (j > 0 && bonds[j].time - bonds[j - 1].time < kTimeEps)
                        terms.back().amount += amount;
                    else
                        terms.push_back({bonds[j].time, model_.G(e, bonds[j].time), amount});
                }
                return terms;
            }

            // ── The control variate (RegressionTarget::ControlVariate) ───
            //
            // The European swaption on one of the rights, in closed form: its
            // deflated value is a martingale, so its value where the path
            // exercises less its value at the date has mean zero given the
            // state of the date (optional stopping).

            /// controls_[k]: of the rights from the k-th on, the one whose
            /// European is dearest today.
            void choose_controls(const InterestRateSwap &swap)
            {
                const std::size_t rights = exercise_times_.size();
                controls_.resize(rights);
                Real best = 0.0;
                for (std::size_t k = rights; k-- > 0;)
                {
                    europeans_.insert(europeans_.begin(),
                                      hull_white_exercise_region(
                                          Swaption{swap.tail_from(exercise_times_[k]), exercise_times_[k]}, model_));
                    const Real price = hull_white_european_swaption(europeans_.front(), model_, 0.0, 0.0);
                    const bool dearest = k + 1 == rights || price > best;
                    controls_[k] = dearest ? k : controls_[k + 1];
                    if (dearest)
                        best = price;
                }
            }

            /// The European on right c at grid date i, over the pilot's states.
            StateTable european_table(std::size_t c, const PilotPaths &pilot, std::size_t i) const
            {
                Real lo = pilot.state_row(0)[i], hi = lo;
                for (std::size_t p = 1; p < pilot.paths; ++p)
                {
                    lo = std::min(lo, pilot.state_row(p)[i]);
                    hi = std::max(hi, pilot.state_row(p)[i]);
                }
                return StateTable(lo, hi, std::sqrt(model_.y(exercise_times_[c])), [&](Real x)
                                  { return hull_white_european_swaption(europeans_[c], model_, pilot.times[i], x); });
            }

            /// The paths that exercise right k, on grid date i before the
            /// control's expiry: the control stops there.
            void stop_control(const PilotPaths &pilot, std::size_t k, std::size_t i, std::vector<Real> &control) const
            {
                const StateTable european = european_table(controls_[k], pilot, i);
                for (std::size_t p = 0; p < pilot.paths; ++p)
                {
                    const Real *state = pilot.state_row(p);
                    if (exercises(i, tails_[k]->value(i, state), state[i]))
                        control[p] = european(state[i]) * pilot.deflator_row(p)[i];
                }
            }

            /// The regression of the targets less beta times the control's
            /// increments, beta fitted bucket by bucket on what a first
            /// regression leaves.
            BucketedRegression controlled_fit(const std::vector<Real> &rows, const std::vector<Real> &targets,
                                              const std::vector<Real> &increments) const
            {
                const BucketedRegressionDesign design(rows, 1, rows.size(), settings_);
                const BucketedRegression first = design.fit(targets);
                const std::vector<Real> &edges = first.edges();
                std::vector<Real> cross(first.buckets(), 0.0), square(first.buckets(), 0.0);
                const auto bucket = [&edges](Real x)
                { return static_cast<std::size_t>(std::upper_bound(edges.begin(), edges.end(), x) - edges.begin()); };
                for (std::size_t p = 0; p < rows.size(); ++p)
                {
                    const std::size_t b = bucket(rows[p]);
                    cross[b] += (targets[p] - first(&rows[p])) * increments[p];
                    square[b] += increments[p] * increments[p];
                }
                std::vector<Real> controlled(targets);
                for (std::size_t p = 0; p < rows.size(); ++p)
                {
                    const std::size_t b = bucket(rows[p]);
                    if (square[b] > 0.0)
                        controlled[p] -= cross[b] / square[b] * increments[p];
                }
                return design.fit(controlled);
            }

            /// What a path exercised on date k receives at grid[i]: the swap's
            /// coupons after the exercise date when physically settled (its
            /// first coupon pays after it); the swap's value, once, on the
            /// exercise date when cash settled.
            Real exercised_flow(std::size_t k, std::size_t i, const Real *state) const
            {
                const std::size_t e = exercise_index_[k];
                if (cash_settled_)
                    return e == i ? tails_[k]->value(i, state) : 0.0;
                return e < i ? tails_[k]->cashflow(i, state) : 0.0;
            }

            /// The holder's rule: enter the swap when it is worth something,
            /// and more than keeping the option.
            bool exercises(std::size_t i, Real exercise, Real x) const
            {
                return exercise > 0.0 && exercise >= continuation_[i](&x);
            }

            /// The exercise date (its index among them) on which the path
            /// exercised, at or before grid[i]; kNever if it has not.
            std::size_t exercised_by(std::size_t i, const Real *state) const
            {
                if (!fitted_)
                    throw InvalidInput("Bermudan future value: tabulate() or fit() must run before the simulation");
                for (std::size_t k = 0; k < tails_.size() && exercise_index_[k] <= i; ++k)
                {
                    const std::size_t e = exercise_index_[k];
                    if (exercises(e, tails_[k]->value(e, state), state[e]))
                        return k;
                }
                return kNever;
            }

            BermudanSwaption bermudan_;
            HullWhiteBermudanLattice lattice_;
            Real today_;
            std::vector<Time> exercise_times_;
            bool on_nodes_;
            AmcSettings settings_;
            bool control_;
            Time maturity_;
            bool cash_settled_;
            const HullWhiteCurveModel &model_;
            /// tails_[k]: the swap entered by exercising on date k.
            std::vector<std::unique_ptr<FutureValue>> tails_;
            /// The same on its exercise date, bond by bond.
            std::vector<std::vector<BondTerm>> entered_;
            /// With a control variate: the European swaption on each right,
            /// and which one controls the dates before each right.
            std::vector<HullWhiteExerciseRegion> europeans_;
            std::vector<std::size_t> controls_;
            std::vector<Time> grid_;
            std::vector<std::size_t> exercise_index_;
            /// What the nodes cover.
            StateRange range_;
            /// Per grid date: the value of the option not yet exercised, as
            /// a function of the state (empty after the last exercise date).
            std::vector<BucketedRegression> continuation_;
            bool fitted_ = false;
            /// prepare_sensitivities()'s, one table per grid date before the
            /// last right.
            std::unique_ptr<BermudanSensitivities> sensitivities_;
            std::vector<BermudanSensitivities::Table> sensitivity_tables_;
        };
    } // namespace

    std::unique_ptr<FutureValue> make_future_value(const BermudanSwaption &bermudan,
                                                   const HullWhiteCurveModel &model,
                                                   const AmcSettings &settings)
    {
        return std::make_unique<HullWhiteBermudanValue>(bermudan, model, settings);
    }

    std::unique_ptr<FutureValue> make_future_value(const BermudanSwaption &bermudan,
                                                   const HullWhiteCurveModel &model)
    {
        return std::make_unique<HullWhiteBermudanValue>(bermudan, model, std::nullopt);
    }

} // namespace quantModeling
