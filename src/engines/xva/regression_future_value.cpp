#include "quantModeling/engines/xva/regression_future_value.hpp"

#include "quantModeling/engines/xva/pilot_targets.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>

namespace quantModeling
{
    namespace
    {
        class RegressionFutureValue final : public FutureValue
        {
          public:
            RegressionFutureValue(std::unique_ptr<FutureValue> trade, const AmcSettings &settings)
                : trade_(std::move(trade)), settings_(settings)
            {
                if (!trade_)
                    throw InvalidInput("AMC: null trade");
                resolved(settings_); // validates
                if (settings_.target == RegressionTarget::ControlVariate)
                    throw InvalidInput("AMC: the regression twin of a trade has no control variate; only a "
                                       "Bermudan swaption has one");
                if (settings_.target == RegressionTarget::NextDate && settings_.differential > 0.0)
                    throw InvalidInput("AMC: the differentials are those of the realised cash flows, not of "
                                       "the next date's value");
            }

            std::vector<Time> event_times() const override { return trade_->event_times(); }
            Time maturity() const override { return trade_->maturity(); }
            Real value_today() const override { return trade_->value_today(); }

            void bind(const std::vector<Time> &grid) override
            {
                trade_->bind(grid);
                fits_.assign(grid.size(), {});
            }

            bool needs_pilot() const override { return true; }

            /// The trade's own rule, when it is on nodes, is also asked at the
            /// pilot's states: fit() builds it, once it knows them.
            bool needs_range() const override { return trade_->needs_range(); }
            void tabulate(const StateRange &range) override { range_ = range; }

            /// The trade's own fit comes first and is done with; then one
            /// date's future flows and sample, with as many regressors as a
            /// trade may have, and for the differential fit the targets and
            /// derivatives of every date (engines/xva/pilot_targets.hpp).
            std::size_t fit_memory(std::size_t paths) const override
            {
                const std::size_t kept = settings_.differential > 0.0 ? 2 * fits_.size() + 2 : 0;
                const std::size_t own = paths * (kept + 1 + 2 * (kMaxRegressors + 1)) * sizeof(Real) +
                                        regression_memory(paths, kMaxRegressors, settings_);
                return std::max(own, trade_->fit_memory(paths));
            }

            void fit(const PilotPaths &pilot) override
            {
                // The trade itself may be valued by regression (its regime
                // may depend on a fitted exercise rule).
                if (trade_->needs_pilot())
                    trade_->fit(pilot);
                const std::size_t n = pilot.dates();
                const std::size_t N = pilot.paths;
                if (n != fits_.size())
                    throw InvalidInput("AMC: the pilot paths are not on the trade's grid");
                if (trade_->needs_range())
                {
                    if (range_.from.size() != n)
                        throw InvalidInput("AMC: tabulate() must run before the fit of a trade valued on nodes");
                    StateRange range = range_;
                    for (std::size_t p = 0; p < N; ++p)
                        for (std::size_t i = 0; i < n; ++i)
                        {
                            range.from[i] = std::min(range.from[i], pilot.state_row(p)[i]);
                            range.to[i] = std::max(range.to[i], pilot.state_row(p)[i]);
                        }
                    trade_->tabulate(range);
                }
                fits_.assign(n, {}); // an earlier pilot's, on the same grid

                if (settings_.differential > 0.0)
                {
                    fit_differential(pilot);
                    return;
                }

                // future[p] = Σ_{j>i} flow_j deflator_j on path p, built
                // backward: what the value at t_i is the expectation of, once
                // divided by deflator_i. With NextDate the flows after t_{i+1}
                // are replaced by the value fitted there.
                std::vector<Real> future(N, 0.0);
                struct Sample
                {
                    std::size_t regressors = 0;
                    std::vector<Real> rows;
                    std::vector<Real> targets;
                };
                std::array<Real, kMaxRegressors> z{};
                for (std::size_t i = n; i-- > 0;)
                {
                    std::map<std::size_t, Sample> by_regime;
                    for (std::size_t p = 0; p < N; ++p)
                    {
                        if (!pilot.fits(p, i))
                            continue;
                        const Real *state = pilot.state_row(p);
                        Sample &sample = by_regime[trade_->regime(i, state)];
                        const std::size_t count = trade_->regressors(i, state, z.data());
                        if (sample.targets.empty())
                            sample.regressors = count;
                        else if (count != sample.regressors)
                            throw InvalidInput("AMC: a regime must have the same regressors on "
                                               "every path at a given date");
                        sample.rows.insert(sample.rows.end(), z.begin(),
                                           z.begin() + static_cast<std::ptrdiff_t>(count));
                        sample.targets.push_back(future[p] / pilot.deflator_row(p)[i]);
                    }
                    for (auto &[regime, sample] : by_regime)
                        fits_[i].emplace_back(regime,
                                              BucketedRegression::fit(sample.rows, sample.regressors,
                                                                      sample.targets, settings_));
                    if (settings_.target == RegressionTarget::NextDate)
                        for (std::size_t p = 0; p < N; ++p)
                            future[p] = value(i, pilot.state_row(p)) * pilot.deflator_row(p)[i];
                    for (std::size_t p = 0; p < N; ++p)
                        future[p] += trade_->cashflow(i, pilot.state_row(p)) * pilot.deflator_row(p)[i];
                }
            }

            Real value(std::size_t i, const Real *state) const override
            {
                const std::size_t regime = trade_->regime(i, state);
                for (const auto &[r, regression] : fits_[i])
                    if (r == regime)
                    {
                        std::array<Real, kMaxRegressors> z{};
                        trade_->regressors(i, state, z.data());
                        return regression(z.data());
                    }
                // A regime no pilot path was in: nothing to estimate it from.
                return 0.0;
            }

            Real cashflow(std::size_t i, const Real *state) const override
            {
                return trade_->cashflow(i, state);
            }

            bool cashflow_gradient(std::size_t i, const Real *state,
                                   std::vector<StateDerivative> &out) const override
            {
                return trade_->cashflow_gradient(i, state, out);
            }

            std::size_t regime(std::size_t i, const Real *state) const override
            {
                return trade_->regime(i, state);
            }

            std::size_t regressors(std::size_t i, const Real *state, Real *out) const override
            {
                return trade_->regressors(i, state, out);
            }

          private:
            /**
             * The differential regression (blueprint/wp/25-ml.md §3.3, lot
             * M2): each date's targets Y_i and their pathwise derivatives
             * Z_i = ∂Y_i/∂state_i (engines/xva/pilot_targets.hpp, lot M1),
             * regime by regime. Z_i is a derivative with respect to the
             * state of the date; it is used where the regime's first
             * regressor is that state on every pilot path (the default
             * regressors, a swap, an exercised swaption) and the plain fit
             * is kept where it is not (a script's own state variables).
             */
            void fit_differential(const PilotPaths &pilot)
            {
                const std::size_t n = pilot.dates();
                const std::size_t N = pilot.paths;
                const PilotTargets targets = pilot_targets(*trade_, pilot, true);
                struct Sample
                {
                    std::size_t regressors = 0;
                    bool on_state = true; ///< the first regressor is state_i on every path
                    std::vector<Real> rows, targets, derivatives;
                };
                std::array<Real, kMaxRegressors> z{};
                for (std::size_t i = n; i-- > 0;)
                {
                    std::map<std::size_t, Sample> by_regime;
                    for (std::size_t p = 0; p < N; ++p)
                    {
                        if (!pilot.fits(p, i))
                            continue;
                        const Real *state = pilot.state_row(p);
                        Sample &sample = by_regime[trade_->regime(i, state)];
                        const std::size_t count = trade_->regressors(i, state, z.data());
                        if (sample.targets.empty())
                            sample.regressors = count;
                        else if (count != sample.regressors)
                            throw InvalidInput("AMC: a regime must have the same regressors on "
                                               "every path at a given date");
                        sample.on_state = sample.on_state && z[0] == state[i];
                        sample.rows.insert(sample.rows.end(), z.begin(),
                                           z.begin() + static_cast<std::ptrdiff_t>(count));
                        sample.targets.push_back(targets.value[p * n + i]);
                        sample.derivatives.push_back(targets.differential[p * n + i]);
                    }
                    for (auto &[regime, sample] : by_regime)
                        fits_[i].emplace_back(
                            regime, sample.on_state
                                        ? BucketedRegression::fit(sample.rows, sample.regressors, sample.targets,
                                                                  sample.derivatives, settings_)
                                        : BucketedRegression::fit(sample.rows, sample.regressors, sample.targets,
                                                                  settings_));
                }
            }

            std::unique_ptr<FutureValue> trade_;
            AmcSettings settings_;
            StateRange range_;
            /// Per date: one regression per regime seen on the pilot paths.
            std::vector<std::vector<std::pair<std::size_t, BucketedRegression>>> fits_;
        };
    } // namespace

    std::unique_ptr<FutureValue> make_regression_future_value(std::unique_ptr<FutureValue> trade,
                                                              const AmcSettings &settings)
    {
        return std::make_unique<RegressionFutureValue>(std::move(trade), settings);
    }

} // namespace quantModeling
