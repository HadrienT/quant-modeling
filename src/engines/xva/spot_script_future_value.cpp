#include "quantModeling/engines/xva/spot_script_future_value.hpp"

#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <mutex>
#include <set>
#include <utility>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-10;
        constexpr std::size_t kNone = static_cast<std::size_t>(-1);
        /// A variable with at most this many values on the pilot paths is a
        /// regime, not a number.
        constexpr std::size_t kMaxStates = 4;

        std::size_t date_index(const std::vector<Time> &dates, Time t)
        {
            const auto it = std::lower_bound(dates.begin(), dates.end(), t - kTimeEps);
            if (it == dates.end() || std::abs(*it - t) > kTimeEps)
                throw InvalidInput("spot script: the simulated dates miss the script's date t=" + std::to_string(t));
            return static_cast<std::size_t>(it - dates.begin());
        }

        AmcSettings regression_of(AmcSettings s)
        {
            s = resolved(s);
            if (s.target != RegressionTarget::Realised)
                throw InvalidInput("spot script: a script is regressed from its own cash flows only");
            s.differential = 0.0; // the pilot carries no sensitivities
            return s;
        }

        /// What an event does: whether it can pay, and the variables whose
        /// value after it can differ from one path to another -- set to
        /// something else than a number, or inside an `if`.
        struct Actions
        {
            bool pays = false;
            std::set<std::string> moved;

            void read(const scripting::Node &node, bool conditional = false)
            {
                if (dynamic_cast<const scripting::NodePays *>(&node) != nullptr)
                    pays = true;
                if (dynamic_cast<const scripting::NodeIf *>(&node) != nullptr)
                    conditional = true;
                if (dynamic_cast<const scripting::NodeAssign *>(&node) != nullptr)
                    if (const auto *v = dynamic_cast<const scripting::NodeVar *>(node.arguments[0].get()))
                        if (conditional ||
                            dynamic_cast<const scripting::NodeConst *>(node.arguments[1].get()) == nullptr)
                            moved.insert(v->name);
                for (const scripting::ExprTree &child : node.arguments)
                    if (child)
                        read(*child, conditional);
            }
        };

        ScriptSettings hard_script()
        {
            ScriptSettings s;
            s.bytecode = false; // replay() runs the tree
            s.knock_outs_as_thresholds = true;
            return s;
        }

        class SpotScriptFutureValue final : public CrossCurrencyFutureValue
        {
          public:
            SpotScriptFutureValue(std::string script, const ValuationContext &ctx,
                                  std::map<Date, std::vector<double>> fixings,
                                  const CrossCurrencyHullWhiteModel &model, const SpotScriptSettings &settings)
                : script_(std::move(script)), ctx_(ctx), fixings_(std::move(fixings)), model_(model), foreign_moves_(model.foreign().sigma() > kDeterministicRateVolatility), regression_(regression_of(settings.regression))
            {
                const ScriptedProduct<Real> product(script_, ctx_, hard_script(), fixings_);
                events_ = product.timeline();
                defline_ = product.defline();
                variables_ = product.variable_names().size();
                if (events_.empty())
                    throw InvalidInput("spot script: the script has no event after the valuation date");
                if (product.n_underlyings() > 1)
                    throw InvalidInput("spot script: the script reads several underlyings");
                if (product.has_exercise())
                    throw InvalidInput("spot script: exercise() and call() are not supported");
                for (const SampleDef &def : defline_)
                {
                    if (def.inst_vol)
                        throw InvalidInput("spot script: vol() is not available, the share has a constant volatility");
                    for (const StepMonitor &m : def.monitors)
                        if (m.kind == StepQuantity::Survival || m.kind == StepQuantity::KnockOut)
                            throw InvalidInput("spot script: survivalAbove() and survivalBelow() are not available, "
                                               "a path is known on the script's dates only");
                }
                read_events(product.variable_names());
                const auto variable = [&](const std::string &name)
                {
                    const auto &names = product.variable_names();
                    const auto at = std::find(names.begin(), names.end(), name);
                    if (at == names.end())
                        throw InvalidInput("spot script: the script has no variable '" + name + "'");
                    return static_cast<std::size_t>(at - names.begin());
                };
                if (settings.average_sum.empty() != settings.average_count.empty())
                    throw InvalidInput("spot script: an average is a sum and a count");
                if (!settings.average_sum.empty())
                {
                    sum_ = variable(settings.average_sum);
                    count_ = variable(settings.average_count);
                    if (!product.baseline().empty())
                        average_today_ = average(product.baseline().data(), model_.spot());
                }
            }

            std::string name() const override { return "a script on a share"; }
            std::vector<Time> event_times() const override { return paying_; }
            std::vector<Time> monitoring_times() const override { return events_; }
            Time maturity() const override { return events_.back(); }
            bool reads_past() const override { return true; }

            Real value_today() const override
            {
                fitted();
                return today_;
            }
            Real value_today_error() const override
            {
                fitted();
                return today_error_;
            }

            void bind(const std::vector<Time> &grid) override
            {
                dates_ = date_index(grid, maturity()) + 1;
                grid_.assign(grid.begin(), grid.begin() + static_cast<std::ptrdiff_t>(dates_));
                // The last event at or before each exposure date, and the
                // exposure date of each event that can pay.
                last_event_.assign(dates_, kNone);
                for (std::size_t i = 0, e = 0; i < dates_; ++i)
                {
                    while (e < events_.size() && events_[e] <= grid_[i] + kTimeEps)
                        ++e;
                    last_event_[i] = e == 0 ? kNone : e - 1;
                }
                paid_at_.assign(events_.size(), kNone);
                for (std::size_t e = 0; e < events_.size(); ++e)
                    if (can_pay_[e])
                        paid_at_[e] = date_index(grid_, events_[e]);
                bind_monitoring(grid);
                fits_.assign(dates_, {});
                fitted_ = false;
            }

            void bind_monitoring(const std::vector<Time> &simulated) override
            {
                // bind() calls it with the exposure dates alone, which can
                // miss an event: the engine then gives all of them.
                simulated_at_.clear();
                for (const Time t : events_)
                {
                    const auto it = std::lower_bound(simulated.begin(), simulated.end(), t - kTimeEps);
                    const bool found = it != simulated.end() && std::abs(*it - t) <= kTimeEps;
                    simulated_at_.push_back(found ? static_cast<std::size_t>(it - simulated.begin()) : kNone);
                }
            }

            // ── The fit ─────────────────────────────────────────────────

            bool needs_pilot() const override { return true; }

            /// Per path: what it pays and remembers at each exposure date,
            /// and its last spot.
            std::size_t pilot_memory(std::size_t paths) const override
            {
                return paths * (dates_ * (1 + kept_.size()) + 1) * sizeof(Real);
            }
            std::size_t fit_memory(std::size_t paths) const override
            {
                const std::size_t width = factors() + kept_.size();
                // The flows to come and a regression's targets; the rows, the
                // targets and the two gains, in vectors that grow by doubling.
                return paths * (2 + 2 * (width + 4)) * sizeof(Real) + regression_memory(paths, width, regression_);
            }

            void start_pilot(std::size_t paths) override
            {
                flows_.assign(paths * dates_, 0.0);
                memory_.assign(paths * dates_ * kept_.size(), 0.0);
                last_spot_.assign(paths, 0.0);
            }

            void observe_pilot(std::size_t p, const CrossCurrencyPath &path) override
            {
                const Borrowed scratch(*this);
                run(*scratch, path);
                flows_of(*scratch, flows_.data() + p * dates_);
                for (std::size_t i = 0; i < dates_; ++i)
                    if (last_event_[i] != kNone)
                        for (std::size_t c = 0; c < kept_.size(); ++c)
                            memory_[(p * dates_ + i) * kept_.size() + c] =
                                scratch->variables[last_event_[i] * variables_ + kept_[c]];
                last_spot_[p] = path.spot[simulated_at_.back()];
            }

            void fit(const CrossCurrencyPilot &pilot) override
            {
                const std::size_t N = pilot.paths, n = pilot.dates(), last = dates_ - 1;
                if (n < dates_ || std::abs(pilot.times[last] - maturity()) > kTimeEps || N < 2 ||
                    last_spot_.size() != N)
                    throw InvalidInput("spot script: the pilot paths are not on the trade's grid");

                // Backward: to_come[p], what is paid after t_i, deflated.
                std::vector<Real> to_come(N, 0.0);
                const auto deflated_share = [&](std::size_t p)
                { return last_spot_[p] * pilot.deflator[p * n + last]; };
                fits_.assign(dates_, {});
                for (std::size_t i = last; i-- > 0;)
                {
                    for (std::size_t p = 0; p < N; ++p)
                        to_come[p] += flows_[p * dates_ + i + 1] * pilot.deflator[p * n + i + 1];
                    fit_date(i, pilot, to_come);
                }
                for (std::size_t p = 0; p < N; ++p)
                    to_come[p] += flows_[p * dates_] * pilot.deflator[p * n];

                // Today: the mean, with the share as control variate.
                const Real held = model_.spot() * model_.foreign().discount().discount(maturity());
                const Real count = static_cast<Real>(N);
                Real mean = 0.0, mean_m = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                {
                    mean += to_come[p] / count;
                    mean_m += (deflated_share(p) - held) / count;
                }
                Real cross = 0.0, square = 0.0, own = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                {
                    const Real x = to_come[p] - mean, m = deflated_share(p) - held - mean_m;
                    cross += x * m;
                    square += m * m;
                    own += x * x;
                }
                const Real beta = square > 0.0 ? cross / square : 0.0;
                today_ = mean - beta * mean_m;
                today_error_ = std::sqrt(std::max(own - beta * cross, 0.0) / count / (count - 1.0));
                // Given back: the trade keeps its regressions alone.
                std::vector<Real>().swap(flows_);
                std::vector<Real>().swap(memory_);
                std::vector<Real>().swap(last_spot_);
                fitted_ = true;
            }

            // ── A path ──────────────────────────────────────────────────

            void evaluate_path(const CrossCurrencyPath &path, std::size_t dates, Real *values,
                               Real *cashflows) const override
            {
                fitted();
                const Borrowed scratch(*this);
                run(*scratch, whole(path));
                std::fill(values, values + dates, 0.0);
                if (cashflows != nullptr)
                {
                    std::fill(cashflows, cashflows + dates, 0.0);
                    if (dates < dates_)
                        throw InvalidInput("spot script: the path stops before the script's last date");
                    flows_of(*scratch, cashflows);
                }
                std::array<Real, kMaxRegressors> z{};
                for (std::size_t i = 0; i + 1 < std::min(dates, dates_); ++i)
                {
                    const DateFit &f = fits_[i];
                    const Real *variables = memory_at(*scratch, i);
                    const auto regime = std::find_if(f.regimes.begin(), f.regimes.end(),
                                                     [&](const Regime &r)
                                                     {
                                                         for (std::size_t k = 0; k < f.flags.size(); ++k)
                                                             if (variables[kept_[f.flags[k]]] != r.key[k])
                                                                 return false;
                                                         return true;
                                                     });
                    // A regime no pilot path was in: nothing to estimate it
                    // from, and it is worth nothing here.
                    if (regime == f.regimes.end() || regime->value.empty())
                        continue;
                    std::size_t width = market(path.spot[i], path.domestic[i], path.foreign[i], z.data());
                    for (const std::size_t c : f.numbers)
                        z[width++] = variables[kept_[c]];
                    regime->index.apply(z.data());
                    values[i] = std::clamp(regime->value(z.data()), regime->least, regime->most);
                }
            }

            /// CRE52.42: for an option on an average, its current value.
            bool has_underlying_price() const override { return sum_ != kNone; }
            Real underlying_price_today() const override { return average_today_ > 0.0 ? average_today_ : model_.spot(); }
            void underlying_prices(const CrossCurrencyPath &path, std::size_t dates, Real *out) const override
            {
                const Borrowed scratch(*this);
                run(*scratch, whole(path));
                for (std::size_t i = 0; i < dates; ++i)
                {
                    const std::size_t e = last_event_[std::min(i, dates_ - 1)];
                    out[i] = e != kNone             ? average(scratch->variables.data() + e * variables_, path.spot[i])
                             : average_today_ > 0.0 ? average_today_
                                                    : path.spot[i];
                }
            }

          private:
            /// The first regressor cuts the buckets. Next to an average or an
            /// extremum the value bends along neither the spot nor the
            /// number but along a mix of the two: `apply` puts the linear fit
            /// of the target on the regressors first, and the first where the
            /// one it leans on most was. Invertible, so that a bucket's
            /// polynomials are the same: the cut alone changes.
            struct Index
            {
                std::vector<Real> weights; ///< empty: the regressors as they are
                std::size_t replaced = 0;

                void apply(Real *z) const
                {
                    if (weights.empty())
                        return;
                    Real index = 0.0;
                    for (std::size_t k = 0; k < weights.size(); ++k)
                        index += weights[k] * z[k];
                    z[replaced] = z[0];
                    z[0] = index;
                }
            };
            struct Regime
            {
                std::vector<Real> key;    ///< the values of the flags
                Index index;              ///< what cuts the buckets
                BucketedRegression value; ///< empty: worth nothing
                Real least = 0.0, most = 0.0;
            };
            /// The regressions of one exposure date.
            struct DateFit
            {
                /// Among kept_: those that make the regime, and those that
                /// are regressors next to the market.
                std::vector<std::size_t> flags, numbers;
                std::vector<Regime> regimes;
            };

            /// What one thread runs the script in.
            struct Scratch
            {
                explicit Scratch(const SpotScriptFutureValue &owner)
                    : product(owner.script_, owner.ctx_, hard_script(), owner.fixings_), start(product.baseline())
                {
                    allocate_scenario(scenario, owner.defline_, 1);
                    start.resize(owner.variables_, 0.0);
                }
                ScriptedProduct<Real> product;
                Scenario<Real> scenario;
                std::vector<Real> start;                 ///< the variables before the first event to come
                std::vector<Real> cumulative, variables; ///< per event
            };
            /// A Scratch lent for one path: building one parses the script.
            class Borrowed
            {
              public:
                explicit Borrowed(const SpotScriptFutureValue &owner)
                    : owner_(owner)
                {
                    {
                        const std::lock_guard<std::mutex> lock(owner_.lending_);
                        if (!owner_.idle_.empty())
                        {
                            scratch_ = std::move(owner_.idle_.back());
                            owner_.idle_.pop_back();
                        }
                    }
                    if (!scratch_)
                        scratch_ = std::make_unique<Scratch>(owner_);
                }
                ~Borrowed()
                {
                    const std::lock_guard<std::mutex> lock(owner_.lending_);
                    owner_.idle_.push_back(std::move(scratch_));
                }
                Borrowed(const Borrowed &) = delete;
                Borrowed &operator=(const Borrowed &) = delete;
                Scratch &operator*() const { return *scratch_; }
                Scratch *operator->() const { return scratch_.get(); }

              private:
                const SpotScriptFutureValue &owner_;
                std::unique_ptr<Scratch> scratch_;
            };

            void fitted() const
            {
                if (!fitted_)
                    throw InvalidInput("spot script: fit() must run before it is valued");
            }

            /// Which events can pay, and which variables a path can change.
            void read_events(const std::vector<std::string> &names)
            {
                std::vector<scripting::Event> events = scripting::parse_script(script_);
                std::stable_sort(events.begin(), events.end(),
                                 [](const scripting::Event &a, const scripting::Event &b)
                                 { return a.date < b.date; });
                scripting::prepare_knock_outs(events, true);
                can_pay_.assign(events_.size(), 0);
                Actions all;
                for (const scripting::Event &event : events)
                {
                    const Time t = ctx_.t(event.date);
                    if (t < events_.front() - kTimeEps)
                        continue; // a past fixing
                    all.pays = false;
                    for (const scripting::ExprTree &statement : event.statements)
                        if (statement)
                            all.read(*statement);
                    if (all.pays)
                        can_pay_[date_index(events_, t)] = 1;
                }
                for (std::size_t v = 0; v < names.size(); ++v)
                    if (all.moved.count(names[v]) != 0)
                        kept_.push_back(v);
                for (std::size_t e = 0; e < events_.size(); ++e)
                    if (can_pay_[e] || e + 1 == events_.size())
                        paying_.push_back(events_[e]);
            }

            const CrossCurrencyPath &whole(const CrossCurrencyPath &path) const
            {
                return path.monitored != nullptr ? *path.monitored : path;
            }

            /// Replays the script on a path given on every simulated date.
            void run(Scratch &s, const CrossCurrencyPath &path) const
            {
                for (std::size_t e = 0; e < events_.size(); ++e)
                {
                    const std::size_t at = simulated_at_[e];
                    if (at == kNone)
                        throw InvalidInput("spot script: the simulated dates miss an event of the script");
                    const Time t = events_[e];
                    const Real spot = path.spot[at];
                    Sample<Real> &sample = s.scenario[e];
                    sample.numeraire = 1.0;
                    sample.spots[0] = spot;
                    const SampleDef &def = defline_[e];
                    for (std::size_t k = 0; k < def.discount_mats.size(); ++k)
                        sample.discounts[k] = model_.domestic().zcb(t, def.discount_mats[k], path.domestic[at]);
                    for (std::size_t k = 0; k < def.forward_mats.size(); ++k)
                        sample.forwards[k] = spot * model_.foreign().zcb(t, def.forward_mats[k], path.foreign[at]) /
                                             model_.domestic().zcb(t, def.forward_mats[k], path.domestic[at]);
                    // The payoffs themselves: a last step without variance.
                    if (!def.monitors.empty())
                        mc::fill_last_step(def, sample, spot, Real(0.0));
                }
                s.product.replay(s.scenario, s.cumulative, &s.variables);
                if (!std::isfinite(s.cumulative.back()))
                    throw InvalidInput("spot script: the script pays an amount that is not a number");
            }

            /// The flows of the path just run, by exposure date.
            void flows_of(const Scratch &s, Real *flows) const
            {
                Real before = 0.0;
                for (std::size_t e = 0; e < events_.size(); ++e)
                {
                    if (paid_at_[e] != kNone)
                        flows[paid_at_[e]] = s.cumulative[e] - before;
                    before = s.cumulative[e];
                }
            }

            const Real *memory_at(const Scratch &s, std::size_t i) const
            {
                return last_event_[i] == kNone ? s.start.data() : s.variables.data() + last_event_[i] * variables_;
            }

            Real average(const Real *variables, Real spot) const
            {
                return variables[count_] > 0.0 ? variables[sum_] / variables[count_] : spot;
            }

            std::size_t factors() const { return foreign_moves_ ? 3 : 2; }
            std::size_t market(Real spot, Real domestic, Real foreign, Real *out) const
            {
                out[0] = std::log(spot);
                out[1] = domestic;
                if (foreign_moves_)
                    out[2] = foreign;
                return factors();
            }

            void fit_date(std::size_t i, const CrossCurrencyPilot &pilot, const std::vector<Real> &to_come)
            {
                const std::size_t N = pilot.paths, n = pilot.dates(), C = kept_.size();
                DateFit &f = fits_[i];
                const auto memory = [&](std::size_t p, std::size_t c)
                { return memory_[(p * dates_ + i) * C + c]; };
                if (last_event_[i] != kNone)
                    for (std::size_t c = 0; c < C; ++c)
                    {
                        std::vector<Real> seen;
                        for (std::size_t p = 0; p < N && seen.size() <= kMaxStates; ++p)
                            if (std::find(seen.begin(), seen.end(), memory(p, c)) == seen.end())
                                seen.push_back(memory(p, c));
                        if (seen.size() > kMaxStates)
                            f.numbers.push_back(c);
                        else if (seen.size() > 1)
                            f.flags.push_back(c);
                    }
                const std::size_t width = factors() + f.numbers.size();
                if (width > kMaxRegressors)
                    throw InvalidInput("spot script: the script remembers " + std::to_string(f.numbers.size()) +
                                       " numbers at one date; the regression of its value takes at most " +
                                       std::to_string(kMaxRegressors - factors()));

                struct Points
                {
                    std::vector<Real> rows, targets, share, straddle;
                };
                std::vector<Points> points;
                std::vector<Real> key;
                const Time t = grid_[i];
                const std::size_t last = dates_ - 1;
                // F(T, T) / F(t, T) is lognormal of variance v: what a
                // straddle struck at F is worth per unit, and the deviations
                // that scale the two gains.
                const Real v = model_.forward_variance(t, maturity());
                const Real straddle = 2.0 * (2.0 * norm_cdf(0.5 * std::sqrt(v)) - 1.0);
                const Real share_deviation = std::sqrt(std::expm1(v));
                const Real straddle_deviation = std::sqrt(std::max(std::expm1(v) - straddle * straddle, 1e-300));
                for (std::size_t p = 0; p < N; ++p)
                {
                    key.clear();
                    for (const std::size_t c : f.flags)
                        key.push_back(memory(p, c));
                    std::size_t r = 0;
                    while (r < f.regimes.size() && f.regimes[r].key != key)
                        ++r;
                    if (r == f.regimes.size())
                    {
                        f.regimes.push_back({key, {}, {}, std::numeric_limits<Real>::infinity(), -std::numeric_limits<Real>::infinity()});
                        points.emplace_back();
                    }
                    const std::size_t at = p * n + i;
                    const Real target = to_come[p] / pilot.deflator[at];
                    f.regimes[r].least = std::min(f.regimes[r].least, target);
                    f.regimes[r].most = std::max(f.regimes[r].most, target);
                    std::array<Real, kMaxRegressors> z{};
                    std::size_t w = market(pilot.spot[at], pilot.domestic[at], pilot.foreign[at], z.data());
                    for (const std::size_t c : f.numbers)
                        z[w++] = memory(p, c);
                    points[r].rows.insert(points[r].rows.end(), z.begin(), z.begin() + static_cast<std::ptrdiff_t>(w));
                    points[r].targets.push_back(target);
                    // Of the share, per unit of its forward: S(T) / F(t, T)
                    // paid at T, and the straddle struck at that forward.
                    const Real bond = model_.domestic().zcb(t, maturity(), pilot.domestic[at]);
                    const Real forward =
                        pilot.spot[at] * model_.foreign().zcb(t, maturity(), pilot.foreign[at]) / bond;
                    const Real discounted = pilot.deflator[p * n + last] / pilot.deflator[at];
                    const Real growth = last_spot_[p] / forward;
                    points[r].share.push_back((growth * discounted - bond) / share_deviation);
                    points[r].straddle.push_back((std::abs(growth - 1.0) * discounted - straddle * bond) /
                                                 straddle_deviation);
                }
                for (std::size_t r = 0; r < f.regimes.size(); ++r)
                {
                    Regime &regime = f.regimes[r];
                    Points &sample = points[r];
                    // No path of this regime is paid anything any more.
                    if (regime.least == 0.0 && regime.most == 0.0)
                        continue;
                    if (!f.numbers.empty())
                    {
                        regime.index = index_of(sample.rows, width, sample.targets);
                        for (std::size_t j = 0; j < sample.targets.size(); ++j)
                            regime.index.apply(sample.rows.data() + j * width);
                    }
                    take_noise_out(sample.rows, width, sample.targets, sample.share);
                    take_noise_out(sample.rows, width, sample.targets, sample.straddle);
                    regime.value = BucketedRegression::fit(sample.rows, width, sample.targets, regression_);
                }
            }

            /// The linear least squares of the targets on standardised
            /// regressors, by Gaussian elimination of the normal equations.
            static Index index_of(const std::vector<Real> &rows, std::size_t width, const std::vector<Real> &targets)
            {
                const std::size_t count = targets.size();
                std::array<Real, kMaxRegressors + 1> mean{};
                std::array<std::array<Real, kMaxRegressors + 1>, kMaxRegressors + 1> c{};
                const auto at = [&](std::size_t j, std::size_t k)
                { return k < width ? rows[j * width + k] : targets[j]; };
                for (std::size_t j = 0; j < count; ++j)
                    for (std::size_t k = 0; k <= width; ++k)
                        mean[k] += at(j, k) / static_cast<Real>(count);
                for (std::size_t j = 0; j < count; ++j)
                    for (std::size_t k = 0; k <= width; ++k)
                        for (std::size_t l = k; l <= width; ++l)
                            c[k][l] += (at(j, k) - mean[k]) * (at(j, l) - mean[l]) / static_cast<Real>(count);
                std::array<Real, kMaxRegressors + 1> scale{};
                for (std::size_t k = 0; k <= width; ++k)
                    scale[k] = std::sqrt(c[k][k]);
                if (!(scale[width] > 0.0))
                    return {};
                for (std::size_t k = 0; k <= width; ++k)
                    for (std::size_t l = k; l <= width; ++l)
                    {
                        const Real s = scale[k] * scale[l];
                        c[k][l] = c[l][k] = s > 0.0 ? c[k][l] / s : 0.0;
                    }
                // A regressor that does not move, or that the others already
                // give, has no weight.
                std::array<bool, kMaxRegressors> used{};
                for (std::size_t k = 0; k < width; ++k)
                {
                    if (!(c[k][k] > 1e-8))
                        continue;
                    used[k] = true;
                    for (std::size_t l = 0; l < width; ++l)
                        if (l != k)
                        {
                            const Real ratio = c[l][k] / c[k][k];
                            for (std::size_t m = 0; m <= width; ++m)
                                c[l][m] -= ratio * c[k][m];
                        }
                }
                Index out;
                Real most = 0.0;
                std::vector<Real> weights(width, 0.0);
                for (std::size_t k = 0; k < width; ++k)
                    if (used[k])
                    {
                        const Real beta = c[k][width] / c[k][k];
                        weights[k] = beta / scale[k];
                        if (std::abs(beta) > most)
                        {
                            most = std::abs(beta);
                            out.replaced = k;
                        }
                    }
                if (most > 0.0)
                    out.weights = std::move(weights);
                return out;
            }

            /// targets -= β(state) gain, β = E[(target − value) gain | state]
            /// for a gain of mean zero and variance about one given the state.
            /// The value and β at a path come from the other half of the
            /// paths: independent of its own gain, they change no expectation
            /// (from the same paths, a point the fit leans on would be pulled
            /// to zero).
            void take_noise_out(const std::vector<Real> &rows, std::size_t width, std::vector<Real> &targets,
                                const std::vector<Real> &gain) const
            {
                const std::size_t count = targets.size();
                if (count < 400) // too few to estimate β on a half
                    return;
                std::array<BucketedRegression, 2> value, beta;
                std::vector<Real> half_rows, half;
                for (std::size_t h = 0; h < 2; ++h)
                {
                    half_rows.clear();
                    half.clear();
                    for (std::size_t p = h; p < count; p += 2)
                    {
                        const auto row = rows.begin() + static_cast<std::ptrdiff_t>(p * width);
                        half_rows.insert(half_rows.end(), row, row + static_cast<std::ptrdiff_t>(width));
                        half.push_back(targets[p]);
                    }
                    value[h] = BucketedRegression::fit(half_rows, width, half, regression_);
                    for (std::size_t j = 0; j < half.size(); ++j)
                        half[j] = (half[j] - value[h](half_rows.data() + j * width)) * gain[2 * j + h];
                    beta[h] = BucketedRegression::fit(half_rows, width, half, regression_);
                }
                for (std::size_t p = 0; p < count; ++p)
                    targets[p] -= beta[1 - p % 2](rows.data() + p * width) * gain[p];
            }

            std::string script_;
            ValuationContext ctx_;
            std::map<Date, std::vector<double>> fixings_;
            const CrossCurrencyHullWhiteModel &model_;
            bool foreign_moves_;
            AmcSettings regression_;
            TimeLine events_;
            std::vector<SampleDef> defline_;
            std::size_t variables_ = 0;
            std::vector<char> can_pay_;     ///< per event
            std::vector<Time> paying_;      ///< the exposure dates it asks for
            std::vector<std::size_t> kept_; ///< the variables a path can change
            std::size_t sum_ = kNone, count_ = kNone;
            Real average_today_ = 0.0;

            std::size_t dates_ = 0; ///< exposure dates up to the last event
            std::vector<Time> grid_;
            std::vector<std::size_t> last_event_, paid_at_, simulated_at_;

            /// Of the pilot, between start_pilot() and fit().
            std::vector<Real> flows_, memory_, last_spot_;
            std::vector<DateFit> fits_;
            Real today_ = 0.0, today_error_ = 0.0;
            bool fitted_ = false;

            mutable std::mutex lending_;
            mutable std::vector<std::unique_ptr<Scratch>> idle_;
        };
    } // namespace

    std::unique_ptr<CrossCurrencyFutureValue>
    make_spot_script_future_value(const std::string &script, const ValuationContext &ctx,
                                  const std::map<Date, std::vector<double>> &fixings,
                                  const CrossCurrencyHullWhiteModel &model, const SpotScriptSettings &settings)
    {
        return std::make_unique<SpotScriptFutureValue>(script, ctx, fixings, model, settings);
    }

} // namespace quantModeling
