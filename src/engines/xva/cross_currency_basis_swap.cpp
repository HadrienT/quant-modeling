#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/instruments/rates/swap.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-10;

        struct Period
        {
            Time start, end;
        };

        std::size_t place(const std::vector<Time> &grid, Time t)
        {
            const auto at = std::lower_bound(grid.begin(), grid.end(), t - kTimeEps);
            if (at == grid.end() || std::abs(*at - t) > kTimeEps)
                throw InvalidInput("cross-currency basis swap: a date is not on the grid");
            return static_cast<std::size_t>(at - grid.begin());
        }

        /**
         * The periods left, counted back from the maturity: the first one
         * starts today, or before when the swap is running.
         */
        std::vector<Period> periods_of(const CrossCurrencyBasisSwap &swap)
        {
            const auto bad = [](Real x)
            { return !std::isfinite(x); };
            if (bad(swap.maturity) || !(swap.maturity > kTimeEps) || swap.frequency < 1)
                throw InvalidInput("cross-currency basis swap: maturity must be > 0 and frequency >= 1");
            if (bad(swap.foreign_notional) || bad(swap.domestic_notional) || !(swap.foreign_notional > 0.0) ||
                !(swap.domestic_notional > 0.0))
                throw InvalidInput("cross-currency basis swap: both notionals must be finite and > 0");
            if (bad(swap.foreign_spread) || bad(swap.domestic_spread))
                throw InvalidInput("cross-currency basis swap: the spreads must be finite");
            const Real left = swap.maturity * swap.frequency;
            // One period at least, however little of it is left.
            const long count = std::max(1L, static_cast<long>(std::ceil(left - 1e-8)));
            const bool whole = std::abs(left - static_cast<Real>(count)) <= 1e-8;
            const Real length = 1.0 / swap.frequency;
            const auto date = [&](long k)
            {
                if (k == count)
                    return swap.maturity;
                return whole ? static_cast<Real>(k) * length
                             : swap.maturity - static_cast<Real>(count - k) * length;
            };
            std::vector<Period> periods;
            for (long k = 0; k < count; ++k)
                periods.push_back({date(k), date(k + 1)});
            if (!whole)
            {
                if (!swap.foreign_fixing || !swap.domestic_fixing)
                    throw InvalidInput("cross-currency basis swap: a swap already running needs the rate "
                                       "each leg was set at for the period in progress");
                if (bad(*swap.foreign_fixing) || bad(*swap.domestic_fixing))
                    throw InvalidInput("cross-currency basis swap: the fixings must be finite");
            }
            else if (swap.foreign_fixing || swap.domestic_fixing)
                throw InvalidInput("cross-currency basis swap: its first period begins today, its rates are "
                                   "set on today's curves and not given");
            return periods;
        }

        /// The rate model a leg is read on: its currency's, or the same with
        /// the discount curve as the index's.
        HullWhiteCurveModel leg_model(const HullWhiteCurveModel &model, FloatingIndex index)
        {
            if (index == FloatingIndex::Projection)
                return model;
            return HullWhiteCurveModel(model.mean_reversion(), model.sigma(), model.discount());
        }

        /**
         * The domestic leg with a notional reset, **received**: loans of
         * N_f S(s) from s to e, one after the other, the first of a notional
         * already known.
         */
        class ResettingLeg final : public CrossCurrencyFutureValue
        {
          public:
            ResettingLeg(const CrossCurrencyBasisSwap &swap, std::vector<Period> periods,
                         const CrossCurrencyHullWhiteModel &model)
                : periods_(std::move(periods)), foreign_notional_(swap.foreign_notional), model_(model), rates_(leg_model(model.domestic(), swap.domestic_index)), spread_(swap.domestic_spread / swap.frequency)
            {
                const Period &first = periods_.front();
                const DiscountCurve &d = rates_.discount();
                const Real growth = first.start < -kTimeEps ? 1.0 + *swap.domestic_fixing / swap.frequency
                                                            : basis(first) / d.discount(first.end);
                first_amount_ = swap.domestic_notional * (growth + spread_);
            }

            /// The first loan's start is today or behind.
            std::vector<Time> event_times() const override
            {
                std::vector<Time> times;
                for (const Period &p : periods_)
                    times.push_back(p.end);
                return times;
            }
            /**
             * The exposure starts again from zero at each reset and grows
             * like the square root of the time since: at 1/9 and 4/9 of the
             * period that root is 1/3 and 2/3 of its last value, and the
             * trapezoid over the four dates misses 3 % of its integral,
             * instead of a quarter with the two ends alone.
             */
            std::vector<Time> shape_times() const override
            {
                std::vector<Time> times;
                for (const Period &p : periods_)
                    for (const Real part : {1.0 / 9.0, 4.0 / 9.0})
                        times.push_back(p.start + part * (p.end - p.start));
                return times;
            }
            Time maturity() const override { return periods_.back().end; }
            /// The notional in progress is the spot of the date it was set.
            bool reads_past() const override { return periods_.size() > 1; }

            Real value_today() const override
            {
                Real sum = first_amount_ * rates_.discount().discount(periods_.front().end);
                for (std::size_t k = 1; k < periods_.size(); ++k)
                {
                    const Future f = future(0.0, periods_[k]);
                    sum += model_.spot() * (f.plain + f.spread);
                }
                return sum;
            }

            void bind(const std::vector<Time> &grid) override
            {
                loans_.clear();
                for (std::size_t k = 0; k < periods_.size(); ++k)
                {
                    const Period &p = periods_[k];
                    Loan loan{k == 0 ? 0 : place(grid, p.start), place(grid, p.end), 0.0, 0.0};
                    if (k > 0)
                    {
                        // 1 + τ L(s) = β / P_d(s, e | x(s)).
                        loan.g = rates_.G(p.start, p.end);
                        loan.growth = basis(p) / rates_.zcb(p.start, p.end, 0.0);
                    }
                    loans_.push_back(loan);
                }
                dates_.assign(grid.size(), {});
                for (std::size_t i = 0; i < grid.size(); ++i)
                {
                    const Time t = grid[i];
                    if (t > maturity() - kTimeEps)
                        break;
                    Date &date = dates_[i];
                    while (periods_[date.running].end <= t + kTimeEps)
                        ++date.running;
                    const Time end = periods_[date.running].end;
                    date.bond = rates_.zcb(t, end, 0.0);
                    date.G = rates_.G(t, end);
                    for (std::size_t k = date.running + 1; k < periods_.size(); ++k)
                    {
                        const Future f = future(t, periods_[k]);
                        // Nothing to add on one curve, without a spread.
                        if (f.plain != 0.0 || f.spread != 0.0)
                            date.futures.push_back(f);
                    }
                }
            }

            void evaluate_path(const CrossCurrencyPath &path, std::size_t dates, Real *values,
                               Real *cashflows) const override
            {
                for (std::size_t i = 0; i < dates; ++i)
                {
                    const Date &date = dates_[i];
                    if (date.bond == 0.0)
                    {
                        values[i] = 0.0;
                        continue;
                    }
                    const Real x_d = path.domestic[i], x_f = path.foreign[i];
                    Real to_come = 0.0;
                    for (const Future &f : date.futures)
                        to_come += std::exp(-f.G_f * x_f) * (f.plain + f.spread * std::exp(-f.G_d * x_d));
                    values[i] = repaid(date.running, path) * date.bond * std::exp(-date.G * x_d) +
                                path.spot[i] * to_come;
                }
                if (cashflows == nullptr)
                    return;
                std::fill(cashflows, cashflows + dates, 0.0);
                for (std::size_t k = 0; k < loans_.size(); ++k)
                {
                    if (loans_[k].end < dates)
                        cashflows[loans_[k].end] += repaid(k, path);
                    if (k > 0 && loans_[k].start < dates)
                        cashflows[loans_[k].start] -= foreign_notional_ * path.spot[loans_[k].start];
                }
            }

            std::string name() const override { return "the leg of a cross-currency swap whose notional is reset"; }

          private:
            /// A loan on the grid; growth e^{g x(start)} is 1 + τ L.
            struct Loan
            {
                std::size_t start, end;
                Real growth, g;
            };
            /// What a loan not begun is worth at a date, in units of foreign
            /// currency: e^{-G_f x_f} (plain + spread e^{-G_d x_d}).
            struct Future
            {
                Real plain, spread, G_f, G_d;
            };
            struct Date
            {
                std::size_t running = 0;
                /// The bond to the end of the loan in progress; 0 once the
                /// leg is over.
                Real bond = 0.0, G = 0.0;
                std::vector<Future> futures;
            };

            /// β = (1 + τ F(0)) P_d(0, e) / P_d(0, s); exactly 1 on one curve.
            Real basis(const Period &p) const
            {
                const DiscountCurve &d = rates_.discount(), &index = rates_.projection();
                return (index.discount(p.start) / index.discount(p.end)) / (d.discount(p.start) / d.discount(p.end));
            }

            Future future(Time t, const Period &p) const
            {
                const Real bond_f = foreign_notional_ * model_.foreign().zcb(t, p.start, 0.0);
                Future f{bond_f * (basis(p) - 1.0), 0.0, model_.foreign().G(t, p.start), 0.0};
                if (spread_ != 0.0)
                {
                    f.G_d = rates_.G(t, p.end) - rates_.G(t, p.start);
                    f.spread = bond_f * spread_ * rates_.zcb(t, p.end, 0.0) / rates_.zcb(t, p.start, 0.0) *
                               std::exp(model_.late_payment_convexity(t, p.start, p.end));
                }
                return f;
            }

            /// What loan k pays back at its end, interest included.
            Real repaid(std::size_t k, const CrossCurrencyPath &path) const
            {
                if (k == 0)
                    return first_amount_;
                const Loan &loan = loans_[k];
                return foreign_notional_ * path.spot[loan.start] *
                       (loan.growth * std::exp(loan.g * path.domestic[loan.start]) + spread_);
            }

            std::vector<Period> periods_;
            Real foreign_notional_;
            const CrossCurrencyHullWhiteModel &model_;
            HullWhiteCurveModel rates_;
            Real spread_; ///< × τ
            Real first_amount_;
            std::vector<Loan> loans_;
            std::vector<Date> dates_;
        };

        /// The pieces of the swap, each with its sign, valued together.
        class BasisSwap final : public CrossCurrencyFutureValue
        {
          public:
            BasisSwap(const CrossCurrencyBasisSwap &swap, const CrossCurrencyHullWhiteModel &model)
                : domestic_(leg_model(model.domestic(), swap.domestic_index)),
                  foreign_(leg_model(model.foreign(), swap.foreign_index)),
                  resets_(swap.resets)
            {
                const std::vector<Period> periods = periods_of(swap);
                const Real side = swap.receive_foreign ? 1.0 : -1.0;
                add_leg(swap, periods, foreign_, side * swap.foreign_notional, swap.foreign_spread,
                        swap.foreign_fixing, true, model.spot());
                if (resets_)
                    parts_.push_back({std::make_unique<ResettingLeg>(swap, periods, model), -side});
                else
                    add_leg(swap, periods, domestic_, -side * swap.domestic_notional, swap.domestic_spread,
                            swap.domestic_fixing, false, 1.0);
            }

            std::vector<Time> event_times() const override
            {
                std::vector<Time> times;
                for (const Part &part : parts_)
                {
                    const std::vector<Time> more = part.value->event_times();
                    times.insert(times.end(), more.begin(), more.end());
                }
                return times;
            }
            std::vector<Time> shape_times() const override
            {
                std::vector<Time> times;
                for (const Part &part : parts_)
                {
                    const std::vector<Time> more = part.value->shape_times();
                    times.insert(times.end(), more.begin(), more.end());
                }
                return times;
            }
            Time maturity() const override
            {
                Time last = 0.0;
                for (const Part &part : parts_)
                    last = std::max(last, part.value->maturity());
                return last;
            }
            Real value_today() const override
            {
                Real sum = 0.0;
                for (const Part &part : parts_)
                    sum += part.side * part.value->value_today();
                return sum;
            }
            void bind(const std::vector<Time> &grid) override
            {
                for (const Part &part : parts_)
                    part.value->bind(grid);
            }
            bool reads_past() const override
            {
                return std::any_of(parts_.begin(), parts_.end(),
                                   [](const Part &part)
                                   { return part.value->reads_past(); });
            }

            void evaluate_path(const CrossCurrencyPath &path, std::size_t dates, Real *values,
                               Real *cashflows) const override
            {
                std::fill(values, values + dates, 0.0);
                if (cashflows != nullptr)
                    std::fill(cashflows, cashflows + dates, 0.0);
                thread_local std::vector<Real> v, c;
                v.resize(dates);
                c.resize(dates);
                for (const Part &part : parts_)
                {
                    part.value->evaluate_path(path, dates, v.data(), cashflows != nullptr ? c.data() : nullptr);
                    for (std::size_t i = 0; i < dates; ++i)
                        values[i] += part.side * v[i];
                    if (cashflows != nullptr)
                        for (std::size_t i = 0; i < dates; ++i)
                            cashflows[i] += part.side * c[i];
                }
            }

            /// Legs of a constant notional are the one-currency engine's
            /// trades, which it can describe.
            bool describe(xva::TwoFactorTerms &terms) const override
            {
                if (resets_)
                    return false;
                for (const Part &part : parts_)
                    part.value->describe(terms);
                return true;
            }

            std::string name() const override
            {
                return resets_ ? "a cross-currency swap whose notional is reset" : "a cross-currency basis swap";
            }

          private:
            struct Part
            {
                std::unique_ptr<CrossCurrencyFutureValue> value;
                Real side;
            };

            /// A leg of constant notional, > 0 received: the coupon in
            /// progress when it was set before today, the floating leg of a
            /// swap for the others, and the notional at maturity.
            void add_leg(const CrossCurrencyBasisSwap &swap, const std::vector<Period> &periods,
                         const HullWhiteCurveModel &model, Real notional, Real spread,
                         const std::optional<Real> &fixing, bool foreign, Real spot)
            {
                const auto keep = [&](std::unique_ptr<FutureValue> value)
                {
                    parts_.push_back({foreign ? in_foreign_currency(std::move(value), spot)
                                              : in_domestic_currency(std::move(value)),
                                      1.0});
                };
                const Real accrual = 1.0 / swap.frequency;
                InterestRateSwap floating;
                floating.notional = std::abs(notional);
                floating.payer = notional > 0.0; // a payer receives the floating leg
                floating.spread = spread;
                for (const Period &p : periods)
                    if (p.start < -kTimeEps)
                        keep(make_cash_flow_future_value(p.end, notional * accrual * (*fixing + spread), model));
                    else
                        floating.floating_leg.push_back({p.start, p.end, p.end, accrual});
                if (!floating.floating_leg.empty())
                {
                    // A swap has two legs: this one's fixed leg pays nothing.
                    floating.fixed_leg = {floating.floating_leg.back()};
                    keep(make_future_value(floating, model));
                }
                keep(make_cash_flow_future_value(periods.back().end, notional, model));
            }

            /// What the parts are valued on; they refer to them.
            const HullWhiteCurveModel domestic_, foreign_;
            bool resets_;
            std::vector<Part> parts_;
        };
    } // namespace

    std::unique_ptr<CrossCurrencyFutureValue>
    make_cross_currency_basis_swap(const CrossCurrencyBasisSwap &swap, const CrossCurrencyHullWhiteModel &model)
    {
        return std::make_unique<BasisSwap>(swap, model);
    }

    Real par_cross_currency_basis(CrossCurrencyBasisSwap swap, const CrossCurrencyHullWhiteModel &model)
    {
        // The value is linear in the spread: two of them give the root.
        const auto value = [&](Real spread)
        {
            swap.foreign_spread = spread;
            return make_cross_currency_basis_swap(swap, model)->value_today();
        };
        const Real at_zero = value(0.0);
        return at_zero / (at_zero - value(1.0));
    }

} // namespace quantModeling
