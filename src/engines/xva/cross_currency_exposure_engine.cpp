#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"

#include "forward_rate_today.hpp"
#include "two_factor_streams.hpp"

#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/instruments/fx/cross_currency_swap.hpp"
#include "quantModeling/instruments/equity/digital.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/philox.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-10;
        /// Paths per task, as in the one-currency engine.
        constexpr std::size_t kChunk = 256;

        /// Where each date of `times` is in `simulated`, which holds them all.
        std::vector<std::size_t> places(const std::vector<Time> &times, const std::vector<Time> &simulated)
        {
            std::vector<std::size_t> out;
            for (const Time t : times)
                out.push_back(static_cast<std::size_t>(
                    std::lower_bound(simulated.begin(), simulated.end(), t) - simulated.begin()));
            return out;
        }

        /// A cash flow known today: > 0 received by the bank.
        struct Flow
        {
            Time time;
            Real amount;
        };

        /// A stream of known flows in one currency, valued on the grid:
        /// Σ_{T_j > t_i} c_j P(t_i, T_j | x), each bond a closed form of x.
        class Leg
        {
          public:
            Leg(std::vector<Flow> flows, const HullWhiteCurveModel &model)
                : flows_(std::move(flows)), model_(model)
            {
                std::sort(flows_.begin(), flows_.end(),
                          [](const Flow &a, const Flow &b)
                          { return a.time < b.time; });
            }

            const std::vector<Flow> &flows() const { return flows_; }

            Real value_today() const
            {
                Real sum = 0.0;
                for (const Flow &f : flows_)
                    sum += f.amount * model_.discount().discount(f.time);
                return sum;
            }

            void bind(const std::vector<Time> &grid)
            {
                const std::size_t n = grid.size();
                first_.assign(n + 1, 0);
                coefficient_.clear();
                G_.clear();
                paid_.assign(n, 0.0);
                for (const Flow &f : flows_)
                {
                    const auto at = std::lower_bound(grid.begin(), grid.end(), f.time - kTimeEps);
                    if (at == grid.end() || std::abs(*at - f.time) > kTimeEps)
                        throw InvalidInput("two-currency engine: a payment date is not on the grid");
                    paid_[static_cast<std::size_t>(at - grid.begin())] += f.amount;
                }
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Time t = grid[i];
                    first_[i] = coefficient_.size();
                    const Real y = model_.y(t), today = model_.discount().discount(t);
                    for (const Flow &f : flows_)
                    {
                        if (f.time <= t + kTimeEps)
                            continue;
                        const Real g = model_.G(t, f.time);
                        // c P(0, T) / P(0, t) exp(-½ G² y(t)), then exp(-G x).
                        coefficient_.push_back(f.amount * model_.discount().discount(f.time) / today *
                                               std::exp(-0.5 * g * g * y));
                        G_.push_back(g);
                    }
                }
                first_[n] = coefficient_.size();
            }

            Real value(std::size_t i, Real x) const
            {
                Real sum = 0.0;
                for (std::size_t j = first_[i]; j < first_[i + 1]; ++j)
                    sum += coefficient_[j] * std::exp(-G_[j] * x);
                return sum;
            }

            Real paid(std::size_t i) const { return paid_[i]; }

          private:
            std::vector<Flow> flows_;
            const HullWhiteCurveModel &model_;
            std::vector<std::size_t> first_;
            std::vector<Real> coefficient_, G_, paid_;
        };

        class CashflowStreams final : public CrossCurrencyFutureValue
        {
          public:
            CashflowStreams(std::vector<Flow> domestic, std::vector<Flow> foreign,
                            const CrossCurrencyHullWhiteModel &model)
                : domestic_(std::move(domestic), model.domestic()),
                  foreign_(std::move(foreign), model.foreign()),
                  spot_(model.spot())
            {
                for (const Leg *leg : {&domestic_, &foreign_})
                    for (const Flow &f : leg->flows())
                        if (!(f.time > kTimeEps) || !std::isfinite(f.time) || !std::isfinite(f.amount))
                            throw InvalidInput("two-currency engine: cash flows must be finite and in "
                                               "the future");
                if (domestic_.flows().empty() && foreign_.flows().empty())
                    throw InvalidInput("two-currency engine: a trade without cash flows");
            }

            std::vector<Time> event_times() const override
            {
                std::vector<Time> times;
                for (const Leg *leg : {&domestic_, &foreign_})
                    for (const Flow &f : leg->flows())
                        times.push_back(f.time);
                return times;
            }

            Time maturity() const override
            {
                Time last = 0.0;
                for (const Leg *leg : {&domestic_, &foreign_})
                    if (!leg->flows().empty())
                        last = std::max(last, leg->flows().back().time);
                return last;
            }

            Real value_today() const override
            {
                return domestic_.value_today() + spot_ * foreign_.value_today();
            }

            void bind(const std::vector<Time> &grid) override
            {
                domestic_.bind(grid);
                foreign_.bind(grid);
            }

            void evaluate_path(const CrossCurrencyPath &path, std::size_t dates, Real *values,
                               Real *cashflows) const override
            {
                for (std::size_t i = 0; i < dates; ++i)
                    values[i] = domestic_.value(i, path.domestic[i]) +
                                path.spot[i] * foreign_.value(i, path.foreign[i]);
                if (cashflows != nullptr)
                    for (std::size_t i = 0; i < dates; ++i)
                        cashflows[i] = domestic_.paid(i) + path.spot[i] * foreign_.paid(i);
            }

            bool describe(xva::TwoFactorTerms &terms) const override
            {
                for (const Flow &f : domestic_.flows())
                    terms.domestic.push_back({f.time, f.amount});
                for (const Flow &f : foreign_.flows())
                    terms.foreign.push_back({f.time, f.amount});
                return true;
            }

          private:
            Leg domestic_, foreign_;
            Real spot_;
        };

        /// Undiscounted Black price on a forward, from the standard
        /// deviation of its logarithm at the expiry.
        Real black(Real forward, Real strike, Real deviation, bool call)
        {
            if (!(deviation > 1e-12))
                return std::max(call ? forward - strike : strike - forward, 0.0);
            const Real d1 = std::log(forward / strike) / deviation + 0.5 * deviation;
            const Real d2 = d1 - deviation;
            // Far out of the money the difference of two rounded products
            // can fall a hair below zero: a price does not.
            return std::max(call ? forward * norm_cdf(d1) - strike * norm_cdf(d2)
                                 : strike * norm_cdf(-d2) - forward * norm_cdf(-d1),
                            0.0);
        }

        /**
         * The spot a payoff at `expiry` is written on: the simulated one, or
         * the share a SmileMap makes of it, whose forward today and deviation
         * are those of the model.
         */
        class PayoffSpot
        {
          public:
            PayoffSpot(std::shared_ptr<const SmileMap> smile, Time expiry, const CrossCurrencyHullWhiteModel &model)
                : smile_(std::move(smile)), expiry_(expiry), model_(model)
            {
                if (!smile_)
                    return;
                if (std::abs(smile_->expiry() - expiry_) > 1e-8)
                    throw InvalidInput("smile option: the smile is at another expiry than the option");
                forward_today_ = model_.forward_fx(expiry_);
                smile_ = smile_under(smile_, std::sqrt(model_.forward_variance(0.0, expiry_)));
            }

            const std::shared_ptr<const SmileMap> &smile() const { return smile_; }

            /// Before any path: the dates before the expiry, the deviation the
            /// forward still has to accumulate at each, and the option struck at
            /// `strike` that option() is asked for (none for a digital).
            void bind(const std::vector<Time> &times, const std::vector<Real> &deviation, const Real *strike, bool call)
            {
                times_ = times;
                forwards_.clear();
                options_.clear();
                if (!smile_)
                    return;
                const Real total = model_.forward_variance(0.0, expiry_);
                const auto curve = [&](Real left, const auto &f)
                {
                    // Where F(t, T) is on nearly every path.
                    const Real moved = std::sqrt(std::max(total - left * left, 0.0));
                    return SmileCurve(f, forward_today_, 6.0 * moved + left, left);
                };
                for (const Real v : deviation)
                {
                    forwards_.push_back(curve(v, [map = smile_, v, today = forward_today_](Real F)
                                              { return map->expected_forward(F, v, today); }));
                    if (strike != nullptr)
                        options_.push_back(
                            curve(v, [map = smile_, v, today = forward_today_, K = *strike, call](Real F)
                                  { return map->option(F, v, today, K, call); }));
                }
            }

            /// The option's undiscounted value today, given the simulated
            /// forward.
            Real option(Real forward, Real strike, Real deviation, bool call) const
            {
                return smile_ ? smile_->option(forward, deviation, forward_today_, strike, call).value
                              : black(forward, strike, deviation, call);
            }
            /// The same at the i-th date bound, for the option bound.
            Real option_at(std::size_t i, Real forward) const { return options_[i](forward); }

            /// The spot of the payoff at the i-th date bound, or at the expiry
            /// when i is their number, when the simulated one is `spot`.
            Real at(std::size_t i, Real spot, Real x_domestic, Real x_foreign) const
            {
                if (!smile_ || i > times_.size())
                    return spot;
                if (i == times_.size())
                    return smile_->expected_forward(spot, 0.0, forward_today_).value;
                const Real carry =
                    model_.foreign().zcb(times_[i], expiry_, x_foreign) / model_.domestic().zcb(times_[i], expiry_, x_domestic);
                return forwards_[i](spot * carry) / carry;
            }
            /// The simulated spot at the expiry for which that of the payoff
            /// is `strike`.
            Real simulated_strike(Real strike) const
            {
                return smile_ ? smile_->simulated_strike(strike, forward_today_) : strike;
            }

          private:
            std::shared_ptr<const SmileMap> smile_;
            Time expiry_;
            const CrossCurrencyHullWhiteModel &model_;
            Real forward_today_ = 0.0;
            std::vector<Time> times_;
            std::vector<SmileCurve> forwards_, options_; ///< per date
        };

        /**
         * A European option on the exchange rate, settled in cash in
         * domestic currency, **bought** — an option on an asset when the
         * "foreign currency" is one (make_asset_model). At t < T,
         *
         *   V(t) = N P_d(t, T) Black(F(t, T), K, √v(t, T)),
         *   F(t, T) = S(t) P_f(t, T) / P_d(t, T),
         *
         * v(t, T) the variance the forward still has to accumulate, known
         * today (CrossCurrencyHullWhiteModel::forward_variance): a closed
         * form of the state on every path. At T it pays N (S − K)^+ or
         * N (K − S)^+, and is worth nothing after.
         */
        class SpotOption final : public CrossCurrencyFutureValue
        {
          public:
            SpotOption(Real strike, Time expiry, bool call, Real notional,
                       const CrossCurrencyHullWhiteModel &model, std::shared_ptr<const SmileMap> smile = nullptr)
                : strike_(strike), expiry_(expiry), call_(call), notional_(notional), model_(model), underlying_(std::move(smile), expiry, model)
            {
                if (!(strike_ > 0.0) || !std::isfinite(strike_))
                    throw InvalidInput("spot option: the strike must be finite and > 0");
                if (!(expiry_ > kTimeEps) || !std::isfinite(expiry_))
                    throw InvalidInput("spot option: the expiry must be in the future");
                if (!std::isfinite(notional_))
                    throw InvalidInput("spot option: the notional must be finite");
            }

            std::vector<Time> event_times() const override { return {expiry_}; }
            Time maturity() const override { return expiry_; }

            Real value_today() const override
            {
                return notional_ * model_.domestic().discount().discount(expiry_) *
                       underlying_.option(model_.forward_fx(expiry_), strike_,
                                          std::sqrt(model_.forward_variance(0.0, expiry_)), call_);
            }

            void bind(const std::vector<Time> &grid) override
            {
                const auto at = std::lower_bound(grid.begin(), grid.end(), expiry_ - kTimeEps);
                if (at == grid.end() || std::abs(*at - expiry_) > kTimeEps)
                    throw InvalidInput("two-currency engine: an expiry is not on the grid");
                expiry_index_ = static_cast<std::size_t>(at - grid.begin());
                times_.assign(grid.begin(), grid.begin() + static_cast<std::ptrdiff_t>(expiry_index_));
                deviation_.clear();
                for (const Time t : times_)
                    deviation_.push_back(std::sqrt(model_.forward_variance(t, expiry_)));
                underlying_.bind(times_, deviation_, &strike_, call_);
            }

            /// CRE52.40: the spot (the asset's price, or the exchange rate).
            /// Up to the expiry; the share of the smile when there is one.
            bool has_underlying_price() const override { return true; }
            Real underlying_price(std::size_t i, const CrossCurrencyPath &path) const override
            {
                return underlying_.at(i, path.spot[i], path.domestic[i], path.foreign[i]);
            }
            Real underlying_price_today() const override { return model_.spot(); }
            bool underlying_is_the_spot() const override { return true; }
            bool follows_smile() const override { return underlying_.smile() != nullptr; }

            void evaluate_path(const CrossCurrencyPath &path, std::size_t dates, Real *values,
                               Real *cashflows) const override
            {
                const std::size_t alive = std::min(dates, expiry_index_);
                const bool smile = follows_smile();
                for (std::size_t i = 0; i < alive; ++i)
                {
                    const Real domestic = model_.domestic().zcb(times_[i], expiry_, path.domestic[i]);
                    const Real foreign = model_.foreign().zcb(times_[i], expiry_, path.foreign[i]);
                    values[i] = notional_ * domestic *
                                (smile ? underlying_.option_at(i, path.spot[i] * foreign / domestic)
                                       : black(path.spot[i] * foreign / domestic, strike_, deviation_[i], call_));
                }
                for (std::size_t i = alive; i < dates; ++i)
                    values[i] = 0.0;
                if (cashflows == nullptr)
                    return;
                for (std::size_t i = 0; i < dates; ++i)
                    cashflows[i] = 0.0;
                if (expiry_index_ < dates)
                {
                    const Real spot = underlying_price(expiry_index_, path);
                    cashflows[expiry_index_] =
                        notional_ * std::max(call_ ? spot - strike_ : strike_ - spot, 0.0);
                }
            }

            bool describe(xva::TwoFactorTerms &terms) const override
            {
                terms.options.push_back({strike_, expiry_, call_, notional_, underlying_.smile()});
                return true;
            }

          private:
            Real strike_;
            Time expiry_;
            bool call_;
            Real notional_;
            const CrossCurrencyHullWhiteModel &model_;
            PayoffSpot underlying_;
            std::size_t expiry_index_ = 0;
            std::vector<Time> times_;
            std::vector<Real> deviation_;
        };

        /**
         * A cash-or-nothing option on the spot, **bought**: SpotOption's
         * forward and variance, V(t) = N P_d(t, T) Φ(±d_2),
         * d_2 = ln(F(t, T) / K) / √v − √v / 2. At T it pays N where S > K
         * (a call) or S < K (a put), and is worth nothing after.
         */
        class SpotDigital final : public CrossCurrencyFutureValue
        {
          public:
            SpotDigital(Real strike, Time expiry, bool call, Real cash, const CrossCurrencyHullWhiteModel &model,
                        std::shared_ptr<const SmileMap> smile = nullptr)
                : strike_(strike), expiry_(expiry), call_(call), cash_(cash), model_(model), underlying_(std::move(smile), expiry, model)
            {
                if (!(strike_ > 0.0) || !std::isfinite(strike_))
                    throw InvalidInput("digital option: the strike must be finite and > 0");
                if (!(expiry_ > kTimeEps) || !std::isfinite(expiry_))
                    throw InvalidInput("digital option: the expiry must be in the future");
                if (!std::isfinite(cash_))
                    throw InvalidInput("digital option: the cash amount must be finite");
                strike_ = underlying_.simulated_strike(strike);
                if (!(strike_ > 0.0))
                    throw InvalidInput("digital option: the smile leaves no share under its strike");
            }

            std::string name() const override { return "a digital option"; }
            std::vector<Time> event_times() const override { return {expiry_}; }
            Time maturity() const override { return expiry_; }
            Real value_today() const override
            {
                return cash_ * model_.domestic().discount().discount(expiry_) *
                       probability(model_.forward_fx(expiry_), std::sqrt(model_.forward_variance(0.0, expiry_)));
            }

            void bind(const std::vector<Time> &grid) override
            {
                const auto at = std::lower_bound(grid.begin(), grid.end(), expiry_ - kTimeEps);
                if (at == grid.end() || std::abs(*at - expiry_) > kTimeEps)
                    throw InvalidInput("two-currency engine: an expiry is not on the grid");
                times_.assign(grid.begin(), at);
                deviation_.clear();
                for (const Time t : times_)
                    deviation_.push_back(std::sqrt(model_.forward_variance(t, expiry_)));
                underlying_.bind(times_, deviation_, nullptr, call_);
            }

            /// CRE52.42: the current value of the underlying.
            bool has_underlying_price() const override { return true; }
            bool underlying_is_the_spot() const override { return true; }
            bool follows_smile() const override { return underlying_.smile() != nullptr; }
            Real underlying_price(std::size_t i, const CrossCurrencyPath &path) const override
            {
                return underlying_.at(i, path.spot[i], path.domestic[i], path.foreign[i]);
            }
            Real underlying_price_today() const override { return model_.spot(); }

            void evaluate_path(const CrossCurrencyPath &path, std::size_t dates, Real *values,
                               Real *cashflows) const override
            {
                const std::size_t expiry = times_.size();
                for (std::size_t i = 0; i < std::min(dates, expiry); ++i)
                {
                    const Real domestic = model_.domestic().zcb(times_[i], expiry_, path.domestic[i]);
                    const Real foreign = model_.foreign().zcb(times_[i], expiry_, path.foreign[i]);
                    values[i] = cash_ * domestic * probability(path.spot[i] * foreign / domestic, deviation_[i]);
                }
                for (std::size_t i = expiry; i < dates; ++i)
                    values[i] = 0.0;
                if (cashflows == nullptr)
                    return;
                std::fill(cashflows, cashflows + dates, 0.0);
                if (expiry < dates && pays(path.spot[expiry]))
                    cashflows[expiry] = cash_;
            }

          private:
            bool pays(Real spot) const { return call_ ? spot > strike_ : spot < strike_; }
            Real probability(Real forward, Real deviation) const
            {
                if (!(deviation > 1e-12))
                    return pays(forward) ? 1.0 : 0.0;
                const Real d2 = std::log(forward / strike_) / deviation - 0.5 * deviation;
                return norm_cdf(call_ ? d2 : -d2);
            }

            Real strike_; ///< of the simulated spot
            Time expiry_;
            bool call_;
            Real cash_;
            const CrossCurrencyHullWhiteModel &model_;
            PayoffSpot underlying_;
            std::vector<Time> times_; ///< the dates before the expiry
            std::vector<Real> deviation_;
        };

        /// The instrument as its two streams of flows — or, for an option or
        /// a floating swap, as its own future value.
        class StreamBuilder final : public IInstrumentVisitor
        {
          public:
            explicit StreamBuilder(const CrossCurrencyHullWhiteModel &model,
                                   std::shared_ptr<const SmileMap> smile = nullptr, const AmcSettings &settings = {})
                : model_(model), smile_(std::move(smile)), settings_(settings) {}

            std::vector<Flow> domestic, foreign;
            std::unique_ptr<CrossCurrencyFutureValue> own;

            /// An option on the exchange rate (or on the asset the foreign
            /// currency stands for), cash-settled, on `notional` units: a
            /// closed form for a European, a regression with early exercise.
            void visit(const VanillaOption &o) override
            {
                if (!o.payoff || !o.exercise || o.exercise->dates().empty())
                    throw InvalidInput("two-currency engine: an option needs a payoff and an exercise");
                if (o.exercise->type() != ExerciseType::European)
                {
                    own = make_early_exercise_option(o, model_, settings_, smile_);
                    return;
                }
                if (o.exercise->dates().size() != 1)
                    throw InvalidInput("two-currency engine: a European option has one exercise date");
                own = std::make_unique<SpotOption>(o.payoff->strike(), o.exercise->dates().front(),
                                                   o.payoff->type() == OptionType::Call, o.notional,
                                                   model_, smile_);
            }

            void visit(const DigitalOption &o) override
            {
                if (!o.payoff || !o.exercise || o.exercise->type() != ExerciseType::European ||
                    o.exercise->dates().size() != 1)
                    throw InvalidInput("two-currency engine: a digital option needs a payoff and one exercise date");
                if (o.payoff_type != DigitalPayoffType::CashOrNothing)
                    throw UnsupportedInstrument("two-currency engine: a digital option pays cash or nothing");
                own = std::make_unique<SpotDigital>(o.payoff->strike(), o.exercise->dates().front(),
                                                    o.payoff->type() == OptionType::Call,
                                                    o.cash_amount * o.notional, model_, smile_);
            }

            void visit(const FXForward &forward) override
            {
                if (!(forward.maturity > 0.0) || !(forward.strike > 0.0))
                    throw InvalidInput("FX forward: maturity and delivery rate must be > 0");
                // Receives the foreign notional, pays it at the delivery rate.
                foreign.push_back({forward.maturity, forward.notional});
                domestic.push_back({forward.maturity, -forward.notional * forward.strike});
            }

            void visit(const CrossCurrencySwap &swap) override
            {
                if (!(swap.maturity > 0.0) || swap.frequency < 1)
                    throw InvalidInput("cross-currency swap: maturity must be > 0 and frequency >= 1");
                if (!(swap.foreign_notional > 0.0) || !(swap.domestic_notional > 0.0))
                    throw InvalidInput("cross-currency swap: both notionals must be > 0");
                // The coupon dates are counted back from the maturity. A swap
                // between two of them (one traded some time ago) pays its
                // coupon in progress in full on the next date: a fixed coupon
                // does not depend on when one looks at it.
                const Real coupons = swap.maturity * swap.frequency;
                const long count = static_cast<long>(std::ceil(coupons - 1e-8));
                if (count < 1)
                    throw InvalidInput("cross-currency swap: no coupon is left");
                const bool whole = std::abs(coupons - static_cast<Real>(count)) <= 1e-8;
                const Real side = swap.receive_foreign ? 1.0 : -1.0;
                const Real period = 1.0 / swap.frequency;
                for (long k = 1; k <= count; ++k)
                {
                    // A whole number of periods keeps its dates to the bit.
                    const Time t = k == count
                                       ? swap.maturity
                                   : whole ? static_cast<Real>(k) * period
                                           : swap.maturity - static_cast<Real>(count - k) * period;
                    foreign.push_back({t, side * swap.foreign_notional * swap.foreign_rate * period});
                    domestic.push_back({t, -side * swap.domestic_notional * swap.domestic_rate * period});
                }
                // The notionals come back at maturity.
                foreign.push_back({swap.maturity, side * swap.foreign_notional});
                domestic.push_back({swap.maturity, -side * swap.domestic_notional});
            }

            void visit(const CrossCurrencyBasisSwap &swap) override
            {
                if (smile_)
                    throw UnsupportedInstrument("smile option: the instrument is not an option");
                own = make_cross_currency_basis_swap(swap, model_);
            }

          private:
            const CrossCurrencyHullWhiteModel &model_;
            std::shared_ptr<const SmileMap> smile_;
            AmcSettings settings_;
        };

        /// A trade of one currency: the one-currency future value, read on
        /// that currency's rate, converted at the spot when it is foreign.
        class SingleCurrency final : public CrossCurrencyFutureValue
        {
          public:
            SingleCurrency(std::unique_ptr<FutureValue> trade, bool foreign, Real spot_today)
                : trade_(std::move(trade)), foreign_(foreign), spot_today_(spot_today)
            {
                if (!trade_)
                    throw InvalidInput("two-currency engine: null trade");
                if (!trade_->closed_form())
                    throw UnsupportedInstrument("A trade without a closed form is not supported by the "
                                                "two-currency exposure engine.");
            }

            std::vector<Time> event_times() const override { return trade_->event_times(); }
            Time maturity() const override { return trade_->maturity(); }
            Real value_today() const override
            {
                return (foreign_ ? spot_today_ : 1.0) * trade_->value_today();
            }
            void bind(const std::vector<Time> &grid) override { trade_->bind(grid); }

            void evaluate_path(const CrossCurrencyPath &path, std::size_t dates, Real *values,
                               Real *cashflows) const override
            {
                trade_->evaluate_path(foreign_ ? path.foreign : path.domestic, dates, values, cashflows,
                                      nullptr);
                if (!foreign_)
                    return;
                for (std::size_t i = 0; i < dates; ++i)
                    values[i] *= path.spot[i];
                if (cashflows != nullptr)
                    for (std::size_t i = 0; i < dates; ++i)
                        cashflows[i] *= path.spot[i];
            }

            bool has_underlying_price() const override { return trade_->has_underlying_price(); }
            Real underlying_price(std::size_t i, const CrossCurrencyPath &path) const override
            {
                return trade_->underlying_price(i, foreign_ ? path.foreign : path.domestic);
            }
            Real underlying_price_today() const override { return trade_->underlying_price_today(); }

            /// The one-currency engine's own flat terms; the trade must be
            /// bound to the grid.
            bool describe(xva::TwoFactorTerms &terms) const override
            {
                // The two-factor adjoint reads closed forms alone.
                return trade_->closed_form() && trade_->compile(foreign_ ? terms.foreign_program : terms.domestic_program);
            }

          private:
            std::unique_ptr<FutureValue> trade_;
            bool foreign_;
            Real spot_today_;
        };
    } // namespace

    std::unique_ptr<CrossCurrencyFutureValue>
    make_cross_currency_future_value(const Instrument &instrument,
                                     const CrossCurrencyHullWhiteModel &model)
    {
        StreamBuilder builder(model);
        instrument.accept(builder);
        if (builder.own)
            return std::move(builder.own);
        return std::make_unique<CashflowStreams>(std::move(builder.domestic),
                                                 std::move(builder.foreign), model);
    }

    std::unique_ptr<CrossCurrencyFutureValue>
    make_smile_option(const Instrument &instrument, const CrossCurrencyHullWhiteModel &model,
                      std::shared_ptr<const SmileMap> smile, const AmcSettings &settings)
    {
        if (!smile)
            throw InvalidInput("smile option: a smile is needed");
        StreamBuilder builder(model, std::move(smile), settings);
        instrument.accept(builder);
        if (!builder.own)
            throw UnsupportedInstrument("smile option: the instrument is not an option");
        return std::move(builder.own);
    }

    std::shared_ptr<const SmileMap> make_smile_map(const std::vector<SmileQuote> &quotes, Time expiry,
                                                   const CrossCurrencyHullWhiteModel &model)
    {
        return std::make_shared<const SmileMap>(quotes, model.forward_fx(expiry), expiry,
                                                std::sqrt(model.forward_variance(0.0, expiry)));
    }

    std::unique_ptr<CrossCurrencyFutureValue> in_domestic_currency(std::unique_ptr<FutureValue> trade)
    {
        return std::make_unique<SingleCurrency>(std::move(trade), false, 1.0);
    }

    std::unique_ptr<CrossCurrencyFutureValue> in_foreign_currency(std::unique_ptr<FutureValue> trade,
                                                                  Real spot_today)
    {
        return std::make_unique<SingleCurrency>(std::move(trade), true, spot_today);
    }

    CrossCurrencyExposureEngine::CrossCurrencyExposureEngine(const CrossCurrencyHullWhiteModel &model)
        : model_(model)
    {
    }

    CrossCurrencyExposureEngine::CrossCurrencyExposureEngine(const MultiAssetHullWhiteModel &model)
        : model_(model.asset(0)), assets_(&model)
    {
    }

    std::size_t CrossCurrencyExposureEngine::add_on_asset(std::size_t k, const Instrument &instrument,
                                                          Real quantity)
    {
        return add_on_asset(k, make_cross_currency_future_value(instrument, asset_model(k)), quantity);
    }

    std::size_t CrossCurrencyExposureEngine::add_on_asset(std::size_t k,
                                                          std::unique_ptr<CrossCurrencyFutureValue> value,
                                                          Real quantity)
    {
        asset_model(k); // there is such an asset
        const std::size_t trade = add(std::move(value), quantity);
        trades_.back().asset = k;
        return trade;
    }

    const CrossCurrencyHullWhiteModel &CrossCurrencyExposureEngine::asset_model(std::size_t k) const
    {
        if (k >= assets())
            throw InvalidInput("two-currency engine: there is no asset " + std::to_string(k));
        return asset(k);
    }

    std::size_t CrossCurrencyExposureEngine::add(const Instrument &instrument, Real quantity)
    {
        return add(make_cross_currency_future_value(instrument, model_), quantity);
    }

    std::size_t CrossCurrencyExposureEngine::add_domestic(const Instrument &instrument, Real quantity)
    {
        return add(in_domestic_currency(make_hull_white_future_value(instrument, model_.domestic())),
                   quantity);
    }

    std::size_t CrossCurrencyExposureEngine::add_foreign(const Instrument &instrument, Real quantity)
    {
        return add(in_foreign_currency(make_hull_white_future_value(instrument, model_.foreign()),
                                       model_.spot()),
                   quantity);
    }

    std::size_t CrossCurrencyExposureEngine::add(std::unique_ptr<CrossCurrencyFutureValue> trade,
                                                 Real quantity)
    {
        if (!trade)
            throw InvalidInput("two-currency engine: null trade");
        if (!std::isfinite(quantity))
            throw InvalidInput("two-currency engine: the quantity must be finite");
        trades_.push_back({std::move(trade), quantity, 0});
        return trades_.size() - 1;
    }

    std::vector<Time> CrossCurrencyExposureEngine::grid(const ExposureGridSettings &settings) const
    {
        if (trades_.empty())
            throw InvalidInput("two-currency engine: no trade");
        Time horizon = 0.0;
        std::vector<Time> events, shape;
        for (const Trade &trade : trades_)
        {
            horizon = std::max(horizon, trade.value->maturity());
            const std::vector<Time> times = trade.value->event_times();
            events.insert(events.end(), times.begin(), times.end());
            const std::vector<Time> bends = trade.value->shape_times();
            shape.insert(shape.end(), bends.begin(), bends.end());
        }
        return exposure_grid(horizon, events, settings, shape);
    }

    std::vector<Time> CrossCurrencyExposureEngine::simulated_dates(const std::vector<Time> &times) const
    {
        std::vector<Time> monitored;
        for (const Trade &trade : trades_)
            for (const Time t : trade.value->monitoring_times())
                if (t > kTimeEps && t < times.back())
                    monitored.push_back(t);
        std::sort(monitored.begin(), monitored.end());
        // The exposure dates keep their exact values.
        std::vector<Time> added;
        for (const Time t : monitored)
        {
            const auto next = std::lower_bound(times.begin(), times.end(), t - kTimeEps);
            if (*next - t > kTimeEps && (added.empty() || t - added.back() > kTimeEps))
                added.push_back(t);
        }
        std::vector<Time> out(times.size() + added.size());
        std::merge(times.begin(), times.end(), added.begin(), added.end(), out.begin());
        return out;
    }

    std::size_t CrossCurrencyExposureEngine::fit_regressions(const ExposureSimulationSettings &settings,
                                                             const std::vector<Time> &times,
                                                             const std::vector<Time> &simulated, ThreadPool *pool)
    {
        std::size_t used = 0;
        for (std::size_t k = 0; k < assets(); ++k)
        {
            std::vector<std::size_t> all; // the trades of this asset to fit
            for (std::size_t j = 0; j < trades_.size(); ++j)
                if (trades_[j].asset == k && trades_[j].value->needs_pilot())
                    all.push_back(j);
            const auto dates_to = [&times](Time last)
            { return static_cast<std::size_t>(std::upper_bound(times.begin(), times.end(), last + kTimeEps) - times.begin()); };

            // As many trades on one pilot as the memory holds, then the same
            // paths again for the next ones: a fit reads its own trade and the
            // paths, so the grouping changes no figure.
            for (std::size_t from_trade = 0; from_trade < all.size();)
            {
                CrossCurrencyPilot pilot;
                pilot.paths = used = HullWhiteExposureEngine::pilot_paths(settings);
                const std::size_t N = pilot.paths;
                std::size_t matrices = 0, working = 0;
                std::vector<std::size_t> fitted;
                Time last = 0.0;
                for (; from_trade < all.size(); ++from_trade)
                {
                    const CrossCurrencyFutureValue &trade = *trades_[all[from_trade]].value;
                    const Time until = std::max(last, trade.maturity());
                    const std::size_t n = dates_to(until);
                    const std::size_t with = matrices + trade.pilot_memory(N);
                    const std::size_t needed =
                        4 * N * n * sizeof(Real) + with + std::max(working, trade.fit_memory(N));
                    if (needed > settings.memory_limit_bytes)
                    {
                        if (!fitted.empty())
                            break;
                        throw InvalidInput("trade " + std::to_string(all[from_trade]) + ": the pilot of " +
                                           std::to_string(N) + " paths x " + std::to_string(n) +
                                           " dates and the regression fitted on it need " +
                                           std::to_string((needed >> 20) + 1) + " MiB, over the memory limit of " +
                                           std::to_string(settings.memory_limit_bytes >> 20) +
                                           " MiB; reduce the paths or raise memory_limit_bytes");
                    }
                    matrices = with;
                    last = until;
                    working = std::max(working, trade.fit_memory(N));
                    fitted.push_back(all[from_trade]);
                }
                pilot.times.assign(times.begin(), times.begin() + static_cast<std::ptrdiff_t>(dates_to(last)));
                const std::size_t n = pilot.dates();
                const std::size_t held = 4 * N * n * sizeof(Real) + matrices;

                // The transitions of this asset alone, to the horizon of the
                // whole netting set: the numeraire of the run.
                const CrossCurrencyHullWhiteModel &model = asset(k);
                const HullWhiteCurveModel &domestic = model.domestic();
                const Time horizon = times.back();
                // Every date simulated, of which the pilot keeps the exposure
                // dates: kept[i] is the place of the i-th.
                const std::vector<Time> drawn(simulated.begin(),
                                              std::upper_bound(simulated.begin(), simulated.end(), last + kTimeEps));
                const std::vector<std::size_t> kept = places(pilot.times, drawn);
                std::vector<CrossCurrencyHullWhiteModel::Transition> steps;
                std::vector<Real> weight(n), G(n);
                for (std::size_t j = 0; j < drawn.size(); ++j)
                    steps.push_back(model.transition(j == 0 ? 0.0 : drawn[j - 1], drawn[j], horizon));
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Time t = pilot.times[i];
                    G[i] = domestic.G(t, horizon);
                    weight[i] = domestic.discount().discount(t) * std::exp(0.5 * G[i] * G[i] * domestic.y(t));
                }
                for (const std::size_t j : fitted)
                    trades_[j].value->start_pilot(N);
                for (std::vector<Real> *matrix : {&pilot.domestic, &pilot.foreign, &pilot.spot, &pilot.deflator})
                    matrix->resize(N * n);
                // Streams the run never draws: those of the seed's complement.
                const std::uint64_t seed = ~settings.seed;
                const auto draw = [&](std::size_t first, std::size_t end)
                {
                    PhiloxGaussianSource draw_d(seed);
                    PhiloxGaussianSource draw_f(seed ^ xva_streams::of_asset(xva_streams::kForeignStream, k));
                    PhiloxGaussianSource draw_s(seed ^ xva_streams::of_asset(xva_streams::kFxStream, k));
                    std::vector<Real> domestic_row(drawn.size()), foreign_row(drawn.size()), spot_row(drawn.size());
                    const CrossCurrencyPath path{domestic_row.data(), foreign_row.data(), spot_row.data()};
                    for (std::size_t p = first; p < end; ++p)
                    {
                        draw_d.set_path(p);
                        draw_f.set_path(p);
                        draw_s.set_path(p);
                        Real d = 0.0, f = 0.0, z = 0.0;
                        for (std::size_t j = 0; j < drawn.size(); ++j)
                        {
                            const CrossCurrencyHullWhiteModel::Transition &step = steps[j];
                            const Real z0 = draw_d.next(), z1 = draw_f.next(), z2 = draw_s.next();
                            d = step.decay[0] * d + step.drift[0] + step.cholesky[0][0] * z0;
                            f = step.decay[1] * f + step.drift[1] + step.cholesky[1][0] * z0 +
                                step.cholesky[1][1] * z1;
                            z += step.drift[2] + step.cholesky[2][0] * z0 + step.cholesky[2][1] * z1 +
                                 step.cholesky[2][2] * z2;
                            domestic_row[j] = d;
                            foreign_row[j] = f;
                            spot_row[j] = model.spot_at(drawn[j], horizon, d, f, z);
                        }
                        for (std::size_t i = 0; i < n; ++i)
                        {
                            const std::size_t at = p * n + i, j = kept[i];
                            pilot.domestic[at] = domestic_row[j];
                            pilot.foreign[at] = foreign_row[j];
                            pilot.spot[at] = spot_row[j];
                            pilot.deflator[at] = weight[i] * std::exp(G[i] * domestic_row[j]);
                        }
                        for (const std::size_t j : fitted)
                            trades_[j].value->observe_pilot(p, path);
                    }
                    return true;
                };
                run_in_chunks(pool, N, kChunk, draw);
                // The trades are fitted side by side, as many at once as the
                // memory left holds. Each fit is its own trade's: neither that
                // number nor the threads change it.
                const std::size_t at_once =
                    std::max<std::size_t>(1, (settings.memory_limit_bytes - held) / std::max<std::size_t>(1, working));
                for (std::size_t from = 0; from < fitted.size();)
                {
                    const std::size_t wave = std::min(at_once, fitted.size() - from);
                    run_in_chunks(pool, wave, 1,
                                  [&](std::size_t first, std::size_t end)
                                  {
                                      for (std::size_t j = first; j < end; ++j)
                                      {
                                          const std::size_t trade = fitted[from + j];
                                          try
                                          {
                                              trades_[trade].value->fit(pilot);
                                          }
                                          catch (const InvalidInput &e)
                                          {
                                              throw InvalidInput("trade " + std::to_string(trade) + ": " + e.what());
                                          }
                                      }
                                      return true;
                                  });
                    from += wave;
                }
            }
        }
        return used;
    }

    ExposurePaths CrossCurrencyExposureEngine::simulate(const ExposureSimulationSettings &settings,
                                                        ThreadPool *pool,
                                                        CrossCurrencyScenarios *scenarios)
    {
        if (settings.paths == 0)
            throw InvalidInput("two-currency engine: the number of paths must be > 0");
        if (settings.historical)
            throw InvalidInput("two-currency engine: the historical measure of one rate does not cover a second "
                               "currency; give historical_currencies");
        const HistoricalCurrencyDynamics *const real_world =
            settings.historical_currencies ? &*settings.historical_currencies : nullptr;
        if (real_world != nullptr)
        {
            real_world->validate();
            if (assets_ != nullptr)
                throw InvalidInput("two-currency engine: the historical measure covers two rates and the exchange "
                                   "rate, not a share, whose expected return no history pins down");
            if (settings.jump_at_default)
                throw InvalidInput("two-currency engine: a jump at default is a scenario of the pricing measure");
            for (std::size_t k = 0; k < trades_.size(); ++k)
                if (trades_[k].value->needs_pilot())
                    throw InvalidInput("two-currency engine: trade " + std::to_string(k) + " is " +
                                       trades_[k].value->name() +
                                       ", valued by a regression on scenarios of the pricing measure, which may not "
                                       "go where the historical ones do");
        }
        if (settings.simm)
            throw InvalidInput("two-currency engine: SIMM on every path is not supported");
        if (settings.device == ComputeDevice::Gpu)
            throw InvalidInput("two-currency engine: it runs on the CPU only");

        const bool jumps = settings.jump_at_default.has_value();
        if (jumps)
        {
            const std::vector<Real> &sizes = settings.jump_at_default->sizes;
            if (sizes.size() != assets())
                throw InvalidInput("two-currency engine: a jump at default needs one size per asset (one for "
                                   "the exchange rate)");
            for (const Real J : sizes)
                if (!(J > -1.0) || !std::isfinite(J))
                    throw InvalidInput("two-currency engine: a jump at default must be finite and > -1");
            // The value at default on a date takes the spot as it was until then:
            // an exercise decided on the jumped spot of an earlier date is
            // another contract.
            for (std::size_t k = 0; k < trades_.size(); ++k)
                if (trades_[k].value->reads_past())
                    throw InvalidInput("two-currency engine: trade " + std::to_string(k) + " is " +
                                       trades_[k].value->name() +
                                       ", whose payoff depends on the past of its share or of the exchange rate; a jump at default is not "
                                       "computed with it");
                else if (trades_[k].value->follows_smile())
                    throw InvalidInput("two-currency engine: trade " + std::to_string(k) +
                                       " is valued on the smile, which is that of a share without a jump; a jump at "
                                       "default is not computed with it");
                else if (trades_[k].value->early_exercise())
                    throw InvalidInput("two-currency engine: trade " + std::to_string(k) +
                                       " is an American option, whose exercise depends on the past of its share; "
                                       "a jump at default is not computed with it");
        }

        ExposurePaths out;
        if (real_world != nullptr)
            out.measure = ExposureMeasure::Historical;
        out.times = grid(settings.grid);
        if (settings.device == ComputeDevice::Auto)
            out.device_note = "the two-currency exposure engine runs on the CPU";
        const std::size_t n = out.times.size(), N = settings.paths, K = trades_.size(), A = assets();
        const Time horizon = out.times.back();

        // The options whose underlying price is kept (#154 B5).
        std::vector<std::size_t> options;
        if (settings.option_underlying)
            for (std::size_t k = 0; k < K; ++k)
                if (trades_[k].value->has_underlying_price())
                    options.push_back(k);
        const std::size_t cube = K * (settings.keep_cashflows ? 2 : 1) + 1;
        // The capital projection works on its own copy of the options' prices.
        const std::size_t matrices = (jumps ? 3 : 1) * cube + (scenarios ? 2 + A : 0) + 2 * options.size() +
                                     (settings.rate_level_tenor ? 1 : 0);
        if (N > settings.memory_limit_bytes / sizeof(Real) / n / matrices)
            throw InvalidInput("two-currency engine: " + std::to_string(K) + " trades x " +
                               std::to_string(N) + " paths x " + std::to_string(n) +
                               " dates exceed the memory limit of " +
                               std::to_string(settings.memory_limit_bytes >> 20) +
                               " MiB; reduce the paths or raise memory_limit_bytes");

        for (Trade &trade : trades_)
            trade.value->bind(out.times);
        // The dates simulated, m of them: the exposure dates, and those only
        // read by a payoff on its way, which nothing is kept of.
        const std::vector<Time> simulated = simulated_dates(out.times);
        const std::size_t m = simulated.size();
        const bool monitored = m > n;
        const std::vector<std::size_t> kept = places(out.times, simulated);
        for (Trade &trade : trades_)
            trade.value->bind_monitoring(simulated);
        out.pilot_paths = fit_regressions(settings, out.times, simulated, pool);
        for (const Trade &trade : trades_)
        {
            out.trade_values_today.push_back(trade.quantity * trade.value->value_today());
            // 0 for a closed form.
            out.trade_values_today_error.push_back(std::abs(trade.quantity) * trade.value->value_today_error());
        }

        // The transitions, the discount weight P_d(0, T*) / P_d(t, T*) and
        // the spot F(0, T*) e^z P_d(t, T*) / P_f(t, T*), date by date; what
        // belongs to asset k (the exchange rate is asset 0) is at i A + k.
        const HullWhiteCurveModel &domestic = model_.domestic();
        std::vector<CrossCurrencyHullWhiteModel::Transition> steps(m * A);
        // What moves the spots together: at date i, A x A from i A A.
        std::vector<Real> residual(m * A * A);
        // Next to a second currency, what the foreign rate's normal does to each
        // share: at date i, asset a, at i A + a.
        const bool currency = assets_ != nullptr && assets_->has_currency();
        std::vector<Real> foreign_loading(currency ? m * A : 0);
        std::vector<Real> weight_scale(m), G_domestic(m), G_foreign(m * A), spot_scale(m * A);
        Time previous = 0.0;
        for (std::size_t i = 0; i < m; ++i)
        {
            const Time t = simulated[i];
            if (real_world != nullptr)
            {
                // Both short rates and ln S move as they have, from today's:
                // the states are x = r - f(0, ·) as in the one-currency engine,
                // z is ln S(t) / S(0), and nothing is discounted.
                const Time dt = t - previous;
                const HistoricalRateDynamics::Step d = real_world->domestic.step(dt), f = real_world->foreign.step(dt);
                const auto drift = [&](const HistoricalRateDynamics::Step &step, const DiscountCurve &curve)
                { return step.decay * forward_rate_today(curve, previous) + step.level - forward_rate_today(curve, t); };
                const Real vol = real_world->spot_volatility;
                steps[i] = {{d.decay, f.decay},
                            {drift(d, domestic.discount()), drift(f, model_.foreign().discount()),
                             (real_world->spot_drift - 0.5 * vol * vol) * dt},
                            real_world->cholesky(dt)};
                residual[i] = steps[i].cholesky[2][2];
                G_domestic[i] = G_foreign[i] = 0.0;
                weight_scale[i] = 1.0;
                spot_scale[i] = model_.spot();
                previous = t;
                continue;
            }
            if (assets_ != nullptr)
            {
                const MultiAssetHullWhiteModel::Transition step = assets_->transition(previous, t, horizon);
                std::copy(step.assets.begin(), step.assets.end(), steps.begin() + static_cast<std::ptrdiff_t>(i * A));
                std::copy(step.residual.begin(), step.residual.end(),
                          residual.begin() + static_cast<std::ptrdiff_t>(i * A * A));
                std::copy(step.foreign_loading.begin(), step.foreign_loading.end(),
                          foreign_loading.begin() + static_cast<std::ptrdiff_t>(i * A));
            }
            else
            {
                steps[i] = model_.transition(previous, t, horizon);
                residual[i] = steps[i].cholesky[2][2];
            }
            G_domestic[i] = domestic.G(t, horizon);
            const Real convexity_d = 0.5 * G_domestic[i] * G_domestic[i] * domestic.y(t);
            const Real today_d = domestic.discount().discount(t);
            weight_scale[i] = today_d * std::exp(convexity_d);
            for (std::size_t a = 0; a < A; ++a)
            {
                const HullWhiteCurveModel &foreign = asset(a).foreign();
                const Real G = foreign.G(t, horizon), today_f = foreign.discount().discount(t);
                const Real convexity_f = 0.5 * G * G * foreign.y(t);
                G_foreign[i * A + a] = G;
                spot_scale[i * A + a] = asset(a).forward_fx(horizon) *
                                        (domestic.discount().discount(horizon) / today_d) /
                                        (foreign.discount().discount(horizon) / today_f) *
                                        std::exp(convexity_f - convexity_d);
            }
            previous = t;
        }
        for (const Time t : out.times)
            out.discount.push_back(real_world != nullptr ? 1.0 : domestic.discount().discount(t));

        out.paths = N;
        out.discount_weight.resize(N * n);
        std::vector<RateLevel> rate_level;
        if (settings.rate_level_tenor)
        {
            for (const Time t : out.times)
                rate_level.emplace_back(domestic, t, *settings.rate_level_tenor);
            out.rate_level_tenor = *settings.rate_level_tenor;
            out.rate_level.resize(N * n);
        }
        out.trade_values.assign(K, std::vector<Real>(N * n));
        if (settings.keep_cashflows)
            out.trade_cashflows.assign(K, std::vector<Real>(N * n));
        if (scenarios != nullptr)
            for (std::vector<Real> *matrix : {&scenarios->domestic, &scenarios->foreign, &scenarios->spot})
                matrix->assign(N * n, 0.0);
        if (scenarios != nullptr)
            scenarios->other_spots.assign(A - 1, std::vector<Real>(N * n));
        if (settings.option_underlying)
        {
            out.option_underlying.assign(K, {});
            out.option_exercised_at.assign(K, {});
            for (const std::size_t k : options)
            {
                out.option_underlying[k].resize(N * n);
                if (trades_[k].value->early_exercise())
                    out.option_exercised_at[k].resize(N);
            }
        }

        // The two cubes of a jump at default, and what multiplies the spot of
        // asset a at date i in each, at a n + i: S_C(t_i)^J_a while the
        // counterparty is alive, that times 1 + J_a when it defaults at t_i.
        std::shared_ptr<JumpAtDefaultPaths> jump;
        std::vector<Real> alive_factor, default_factor;
        if (jumps)
        {
            const JumpAtDefault &j = *settings.jump_at_default;
            jump = std::make_shared<JumpAtDefaultPaths>();
            jump->sizes = j.sizes;
            jump->compensated = j.compensated;
            for (const Time t : out.times)
                jump->survival.push_back(j.counterparty.survival(t));
            for (const Real J : j.sizes)
                for (const Real survival : jump->survival)
                {
                    alive_factor.push_back(j.compensated ? std::pow(survival, J) : 1.0);
                    default_factor.push_back(alive_factor.back() * (1.0 + J));
                }
            jump->underlying_factor.resize(K);
            for (const std::size_t k : options)
                if (trades_[k].value->underlying_is_the_spot())
                {
                    const auto first = alive_factor.begin() + static_cast<std::ptrdiff_t>(trades_[k].asset * n);
                    jump->underlying_factor[k].assign(first, first + static_cast<std::ptrdiff_t>(n));
                }
            for (ExposurePaths *with : {&jump->alive, &jump->at_default})
            {
                with->times = out.times;
                with->discount = out.discount;
                with->paths = N;
                with->trade_values_today = out.trade_values_today;
                with->trade_values_today_error = out.trade_values_today_error;
                with->trade_values.assign(K, std::vector<Real>(N * n));
                if (settings.keep_cashflows)
                    with->trade_cashflows.assign(K, std::vector<Real>(N * n));
            }
        }

        const auto run_chunk = [&](std::size_t first, std::size_t last)
        {
            // x_f and spot: the dates of asset 0, then those of asset 1, …
            // On every date simulated, then on the exposure dates alone.
            std::vector<Real> x_d(m), x_f(m * A), spot(m * A), values(n), flows(n);
            std::vector<Real> kept_d(monitored ? n : 0), kept_f(kept_d.size() * A), kept_spot(kept_d.size() * A);
            PhiloxGaussianSource draw_d(settings.seed);
            std::vector<PhiloxGaussianSource> draw_f, draw_s;
            for (std::size_t a = 0; a < A; ++a)
            {
                draw_f.emplace_back(settings.seed ^ xva_streams::of_asset(xva_streams::kForeignStream, a));
                draw_s.emplace_back(settings.seed ^ xva_streams::of_asset(xva_streams::kFxStream, a));
            }
            std::vector<Real> f(A), z(A), z2(A);
            std::vector<CrossCurrencyPath> whole, views;
            for (std::size_t a = 0; a < A; ++a)
                whole.push_back({x_d.data(), x_f.data() + a * m, spot.data() + a * m});
            for (std::size_t a = 0; a < A; ++a)
                views.push_back(monitored ? CrossCurrencyPath{kept_d.data(), kept_f.data() + a * n,
                                                              kept_spot.data() + a * n, &whole[a]}
                                          : whole[a]);
            std::vector<Real> moved(jumps ? n * A : 0);
            // Every trade on the path whose spots are `on`, into row `row` of `into`.
            const auto value_trades = [&](ExposurePaths &into, const std::vector<CrossCurrencyPath> &on, std::size_t row)
            {
                for (std::size_t k = 0; k < K; ++k)
                {
                    const Real quantity = trades_[k].quantity;
                    const bool exercise = settings.option_underlying && !out.option_exercised_at[k].empty();
                    trades_[k].value->evaluate_path(on[trades_[k].asset], n, values.data(),
                                                    settings.keep_cashflows || exercise ? flows.data() : nullptr);
                    if (exercise) // never under a jump: refused above
                    {
                        // Its one payment is that of its exercise.
                        const auto paid = std::find_if(flows.begin(), flows.end(), [](Real flow)
                                                       { return flow != 0.0; });
                        out.option_exercised_at[k][row / n] =
                            paid == flows.end() ? std::numeric_limits<Time>::infinity()
                                                : out.times[static_cast<std::size_t>(paid - flows.begin())];
                    }
                    std::vector<Real> &stored = into.trade_values[k];
                    for (std::size_t i = 0; i < n; ++i)
                        stored[row + i] = quantity * values[i];
                    if (settings.keep_cashflows)
                    {
                        std::vector<Real> &stored_flows = into.trade_cashflows[k];
                        for (std::size_t i = 0; i < n; ++i)
                            stored_flows[row + i] = quantity * flows[i];
                    }
                }
            };
            std::vector<CrossCurrencyPath> moved_views = views;
            for (std::size_t a = 0; jumps && a < A; ++a)
                moved_views[a].spot = moved.data() + a * n;
            for (std::size_t p = first; p < last; ++p)
            {
                draw_d.set_path(p);
                for (std::size_t a = 0; a < A; ++a)
                {
                    draw_f[a].set_path(p);
                    draw_s[a].set_path(p);
                    f[a] = z[a] = 0.0;
                }
                Real d = 0.0;
                const std::size_t row = p * n;
                for (std::size_t i = 0; i < m; ++i)
                {
                    // The rate's own step is the same in every asset's model.
                    const CrossCurrencyHullWhiteModel::Transition *step = steps.data() + i * A;
                    const Real z0 = draw_d.next();
                    d = step->decay[0] * d + step->drift[0] + step->cholesky[0][0] * z0;
                    x_d[i] = d;
                    Real foreign_normal = 0.0;
                    for (std::size_t a = 0; a < A; ++a, ++step)
                    {
                        const Real z1 = draw_f[a].next();
                        if (a == 0)
                            foreign_normal = z1;
                        z2[a] = draw_s[a].next();
                        f[a] = step->decay[1] * f[a] + step->drift[1] + step->cholesky[1][0] * z0 +
                               step->cholesky[1][1] * z1;
                        const Real *mix = residual.data() + (i * A + a) * A;
                        Real move = step->drift[2] + step->cholesky[2][0] * z0 + step->cholesky[2][1] * z1;
                        for (std::size_t b = 0; b <= a; ++b)
                            move += mix[b] * z2[b];
                        if (currency)
                            move += foreign_loading[i * A + a] * foreign_normal;
                        z[a] += move;
                        x_f[a * m + i] = f[a];
                        spot[a * m + i] = spot_scale[i * A + a] *
                                          std::exp(z[a] - G_domestic[i] * d + G_foreign[i * A + a] * f[a]);
                    }
                }
                for (std::size_t i = 0; i < n; ++i)
                {
                    const std::size_t j = kept[i];
                    out.discount_weight[row + i] = weight_scale[j] * std::exp(G_domestic[j] * x_d[j]);
                    if (!rate_level.empty())
                        out.rate_level[row + i] = rate_level[i](x_d[j]);
                    if (!monitored)
                        continue;
                    kept_d[i] = x_d[j];
                    for (std::size_t a = 0; a < A; ++a)
                    {
                        kept_f[a * n + i] = x_f[a * m + j];
                        kept_spot[a * n + i] = spot[a * m + j];
                    }
                }
                if (scenarios != nullptr)
                    for (std::size_t i = 0; i < n; ++i)
                    {
                        scenarios->domestic[row + i] = views[0].domestic[i];
                        scenarios->foreign[row + i] = views[0].foreign[i];
                        scenarios->spot[row + i] = views[0].spot[i];
                        for (std::size_t a = 1; a < A; ++a)
                            scenarios->other_spots[a - 1][row + i] = views[a].spot[i];
                    }
                for (const std::size_t k : options)
                    trades_[k].value->underlying_prices(views[trades_[k].asset], n,
                                                        out.option_underlying[k].data() + row);
                value_trades(out, views, row);
                if (jumps)
                {
                    // No trade reads the monitoring dates under a jump.
                    for (std::size_t c = 0; c < n * A; ++c)
                        moved[c] = views[c / n].spot[c % n] * alive_factor[c];
                    value_trades(jump->alive, moved_views, row);
                    for (std::size_t c = 0; c < n * A; ++c)
                        moved[c] = views[c / n].spot[c % n] * default_factor[c];
                    value_trades(jump->at_default, moved_views, row);
                }
            }
            return true;
        };

        // Every chunk finishes before leaving, even if one failed: they all
        // write into `out`.
        run_in_chunks(pool, N, kChunk, run_chunk);
        if (jumps)
        {
            jump->alive.discount_weight = out.discount_weight;
            jump->at_default.discount_weight = out.discount_weight;
            out.jump = std::move(jump);
        }
        return out;
    }

} // namespace quantModeling
