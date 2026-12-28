#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-10;
        /// The regression's own defaults; the pilot carries no sensitivities.
        AmcSettings plain(AmcSettings s)
        {
            s = resolved(s);
            s.differential = 0.0;
            return s;
        }

        class EarlyExerciseOption final : public CrossCurrencyFutureValue
        {
          public:
            EarlyExerciseOption(const VanillaOption &option, const CrossCurrencyHullWhiteModel &model,
                                const AmcSettings &settings, std::shared_ptr<const SmileMap> smile)
                : model_(model), strike_(option.payoff->strike()), notional_(option.notional), call_(option.payoff->type() == OptionType::Call), american_(option.exercise->type() == ExerciseType::American),
                  // A rate that stands for a known yield is not a variable of
                  // the state: a regressor that does not move.
                  foreign_moves_(model.foreign().sigma() > kDeterministicRateVolatility),
                  settings_(plain(settings)),
                  smile_(std::move(smile)),
                  dates_(option.exercise->dates())
            {
                if (!std::isfinite(notional_))
                    throw InvalidInput("early-exercise option: the notional must be finite");
                if (american_ && dates_.size() != 1)
                    throw InvalidInput("early-exercise option: an American option has one date, its expiry");
                Time previous = 0.0;
                for (const Time t : dates_)
                {
                    if (!(t > previous + kTimeEps) || !std::isfinite(t))
                        throw InvalidInput("early-exercise option: the exercise dates must be in the future "
                                           "and strictly increasing");
                    previous = t;
                }
                // One unit of it; it checks the strike.
                const VanillaOption at_the_end(option.payoff, std::make_shared<EuropeanExercise>(dates_.back()), 1.0);
                european_ = smile_ ? make_smile_option(at_the_end, model, smile_)
                                   : make_cross_currency_future_value(at_the_end, model);
            }

            std::vector<Time> event_times() const override { return dates_; }
            Time maturity() const override { return dates_.back(); }

            Real value_today() const override
            {
                fitted();
                return notional_ * today_;
            }
            Real value_today_error() const override
            {
                fitted();
                return std::abs(notional_) * today_error_;
            }

            void bind(const std::vector<Time> &grid) override
            {
                european_->bind(grid); // the expiry is on the grid
                const auto index = [&grid](Time t)
                {
                    const auto at = std::lower_bound(grid.begin(), grid.end(), t - kTimeEps);
                    if (at == grid.end() || std::abs(*at - t) > kTimeEps)
                        throw InvalidInput("two-currency engine: an exercise date is not on the grid");
                    return static_cast<std::size_t>(at - grid.begin());
                };
                expiry_index_ = index(dates_.back());
                exercisable_.assign(expiry_index_ + 1, american_);
                for (const Time t : dates_)
                    exercisable_[index(t)] = true;
                premium_.assign(expiry_index_ + 1, {});
                fitted_ = false;
            }

            bool needs_pilot() const override { return true; }
            bool early_exercise() const override { return true; }
            std::string name() const override { return american_ ? "an American option" : "a Bermudan option"; }

            std::size_t fit_memory(std::size_t paths) const override
            {
                // The European on every path and date, the premium held, one
                // date's regressors and targets, and the fit itself.
                return paths * (premium_.size() + 1 + kRegressors + 1) * sizeof(Real) +
                       regression_memory(paths, kRegressors, settings_);
            }

            void fit(const CrossCurrencyPilot &pilot) override
            {
                const std::size_t N = pilot.paths, n = pilot.dates(), m = premium_.size();
                if (m == 0 || n < m || std::abs(pilot.times[expiry_index_] - maturity()) > kTimeEps || N < 2)
                    throw InvalidInput("early-exercise option: the pilot paths are not on the trade's grid");
                premium_.assign(m, {});
                std::vector<Real> european(N * m);
                for (std::size_t p = 0; p < N; ++p)
                    european_->evaluate_path(pilot.path(p), m, european.data() + p * m, nullptr);

                // held[p]: on path p, what the exercise after t_i under the
                // rule fitted so far is worth above the European, deflated; 0
                // when it waits until the expiry. Backward in time.
                std::vector<Real> held(N, 0.0), rows, targets(N);
                bool early = false; // some path exercises after t_i
                for (std::size_t i = expiry_index_; i-- > 0;)
                {
                    if (early)
                    {
                        rows.clear();
                        std::array<Real, kRegressors> z{};
                        for (std::size_t p = 0; p < N; ++p)
                        {
                            const std::size_t count = regressors(i, pilot.path(p), z.data());
                            rows.insert(rows.end(), z.begin(), z.begin() + static_cast<std::ptrdiff_t>(count));
                            targets[p] = held[p] / pilot.deflator[p * n + i];
                        }
                        premium_[i] = BucketedRegression::fit(rows, rows.size() / N, targets, settings_);
                    }
                    if (!exercisable_[i])
                        continue;
                    for (std::size_t p = 0; p < N; ++p)
                    {
                        const CrossCurrencyPath path = pilot.path(p);
                        const Real payoff = payoff_at(european_->underlying_price(i, path)), waiting = european[p * m + i];
                        if (exercises(payoff, waiting + premium(i, path)))
                        {
                            held[p] = (payoff - waiting) * pilot.deflator[p * n + i];
                            early = true;
                        }
                    }
                }

                Real sum = 0.0, sum2 = 0.0;
                for (const Real h : held)
                {
                    sum += h;
                    sum2 += h * h;
                }
                const Real count = static_cast<Real>(N), mean = sum / count;
                today_ = european_->value_today() + std::max(mean, 0.0);
                today_error_ = std::sqrt(std::max(sum2 / count - mean * mean, 0.0) / (count - 1.0));
                // An American can be exercised today.
                const Real now = payoff_at(model_.spot());
                exercised_today_ = american_ && now >= today_;
                if (exercised_today_)
                {
                    today_ = now;
                    today_error_ = 0.0;
                }
                fitted_ = true;
            }

            void evaluate_path(const CrossCurrencyPath &path, std::size_t dates, Real *values,
                               Real *cashflows) const override
            {
                fitted();
                european_->evaluate_path(path, dates, values, nullptr);
                if (cashflows != nullptr)
                    std::fill(cashflows, cashflows + dates, 0.0);
                for (std::size_t i = 0; i < std::min(dates, expiry_index_ + 1); ++i)
                {
                    const Real waiting = values[i] + premium(i, path);
                    const Real payoff = exercisable_[i] ? payoff_at(european_->underlying_price(i, path)) : 0.0;
                    if (exercises(payoff, waiting))
                    {
                        // Paid at once; nothing is left from this date on.
                        if (cashflows != nullptr)
                            cashflows[i] = notional_ * payoff;
                        std::fill(values + i, values + dates, 0.0);
                        return;
                    }
                    values[i] = notional_ * waiting;
                }
            }

            /// One unit of it, once fitted.
            bool describe(xva::TwoFactorTerms &terms) const override
            {
                fitted();
                terms.early.push_back({{strike_, dates_.back(), call_, notional_, smile_},
                                       exercisable_,
                                       premium_,
                                       foreign_moves_,
                                       today_ - european_->value_today(),
                                       exercised_today_});
                return true;
            }

            /// CRE52.40: the spot, as for the European.
            bool has_underlying_price() const override { return true; }
            Real underlying_price(std::size_t i, const CrossCurrencyPath &path) const override
            {
                return european_->underlying_price(i, path);
            }
            Real underlying_price_today() const override { return model_.spot(); }
            bool underlying_is_the_spot() const override { return true; }
            bool follows_smile() const override { return smile_ != nullptr; }

          private:
            static constexpr std::size_t kRegressors = 3;

            void fitted() const
            {
                if (!fitted_)
                    throw InvalidInput("early-exercise option: fit() must run before it is valued");
            }

            Real payoff_at(Real spot) const { return std::max(call_ ? spot - strike_ : strike_ - spot, 0.0); }

            /// The holder's rule. `waiting` is the option not exercised.
            static bool exercises(Real payoff, Real waiting) { return payoff > 0.0 && payoff >= waiting; }

            std::size_t regressors(std::size_t i, const CrossCurrencyPath &path, Real *out) const
            {
                out[0] = std::log(path.spot[i] / strike_);
                out[1] = path.domestic[i];
                if (!foreign_moves_)
                    return 2;
                out[2] = path.foreign[i];
                return 3;
            }

            /// What the later exercise dates add to the European at grid[i],
            /// for one unit: never negative, which a polynomial does not know.
            Real premium(std::size_t i, const CrossCurrencyPath &path) const
            {
                if (premium_[i].empty())
                    return 0.0;
                std::array<Real, kRegressors> z{};
                regressors(i, path, z.data());
                return std::max(premium_[i](z.data()), 0.0);
            }

            const CrossCurrencyHullWhiteModel &model_;
            Real strike_, notional_;
            bool call_, american_, foreign_moves_;
            AmcSettings settings_;
            std::shared_ptr<const SmileMap> smile_; ///< of the share it is written on, or none
            std::vector<Time> dates_;               ///< exercise dates, the last one the expiry
            std::unique_ptr<CrossCurrencyFutureValue> european_;
            std::size_t expiry_index_ = 0;
            std::vector<bool> exercisable_;           ///< per grid date up to the expiry
            std::vector<BucketedRegression> premium_; ///< empty where nothing exercises later
            Real today_ = 0.0, today_error_ = 0.0;
            bool exercised_today_ = false;
            bool fitted_ = false;
        };
    } // namespace

    std::unique_ptr<CrossCurrencyFutureValue>
    make_early_exercise_option(const VanillaOption &option, const CrossCurrencyHullWhiteModel &model,
                               const AmcSettings &settings, std::shared_ptr<const SmileMap> smile)
    {
        if (!option.payoff || !option.exercise || option.exercise->dates().empty())
            throw InvalidInput("early-exercise option: a payoff and exercise dates are needed");
        return std::make_unique<EarlyExerciseOption>(option, model, settings, std::move(smile));
    }

} // namespace quantModeling
