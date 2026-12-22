#include "quantModeling/risk/trade_risks.hpp"

#include "../engines/analytic/linear_legs.hpp"

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/analytic/american_alo.hpp"
#include "quantModeling/market/credit_bootstrap.hpp"
#include "quantModeling/market/discount_curve.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <type_traits>

namespace quantModeling
{
    namespace
    {
        using aad::Number;

        /// The thread's tape for the length of a valuation: kept from one trade
        /// to the next, since allocating its first blocks costs more than
        /// pricing a swap.
        struct TapeScope
        {
            aad::Tape *previous;
            TapeScope()
                : previous(Number::tape)
            {
                static thread_local aad::Tape tape;
                tape.rewind();
                Number::tape = &tape;
            }
            ~TapeScope() { Number::tape = previous; }
            TapeScope(const TapeScope &) = delete;
            TapeScope &operator=(const TapeScope &) = delete;
        };

        /// Two times closer than this are the same date.
        constexpr Time same_day = 0.5 / 365.0;

        /// A flow or an expiry before the valuation has no value left, and the
        /// curves would extend to it without a word.
        void refuse_past(Time t, const char *what)
        {
            if (!(t >= 0.0) || !std::isfinite(t))
                throw InvalidInput("trade: the " + std::string(what) + " is before the valuation date");
        }

        template <class M>
        const typename M::mapped_type &find(const M &inputs, const std::string &name, const char *what)
        {
            const auto it = inputs.find(name);
            if (it == inputs.end())
                throw InvalidInput("trade: the market has no " + std::string(what) + " '" + name + "'");
            return it->second;
        }

        /// Interpolation of a quantity x(t) t known at pillars, DiscountCurve's
        /// own: linear between two of them, x flat outside.
        DiscountCurve interpolator(const std::vector<Time> &times, const std::vector<Real> &x)
        {
            std::vector<Real> p;
            for (std::size_t i = 0; i < times.size() && i < x.size(); ++i)
                p.push_back(std::exp(-x[i] * times[i]));
            if (p.size() != times.size() || p.size() != x.size())
                throw InvalidInput("trade: a curve needs one rate per pillar");
            return DiscountCurve(times, p, CurveExtrapolation::FlatZeroRate);
        }

        /// The inputs a value reads, in T: each becomes a leaf of the tape the
        /// first time it is read.
        template <class T>
        class Inputs
        {
          public:
            explicit Inputs(const TradeMarket &market)
                : market_(market) {}

            struct Leaf
            {
                FactorRisk description;
                T value;
            };
            struct Curve
            {
                DiscountCurve shape;
                std::vector<Leaf *> zeros;
                std::vector<std::pair<std::size_t, Real>> weights;

                T log_discount(Time t)
                {
                    shape.log_discount_weights(t, weights);
                    T sum = T(0.0);
                    for (const auto &[i, w] : weights)
                        sum -= w * shape.pillar_times()[i] * zeros[i]->value;
                    return sum;
                }
                T discount(Time t)
                {
                    using std::exp;
                    return T(exp(log_discount(t)));
                }
            };
            struct Hazards
            {
                CreditCurve curve;
                std::vector<T> hazards;
                std::vector<Leaf *> spreads;
                const IssuerQuote *quote;

                T hazard(Time t) const { return hazards[segment(t)]; }
                T survival(Time t) const
                {
                    using std::exp;
                    T sum = T(0.0);
                    Time from = 0.0;
                    for (std::size_t i = 0; i < hazards.size() && from < t; ++i)
                    {
                        const Time to = i + 1 < hazards.size() ? std::min(t, curve.times()[i]) : t;
                        sum += (to - from) * hazards[i];
                        from = to;
                    }
                    return T(exp(-sum));
                }
                std::size_t segment(Time t) const
                {
                    const auto &ts = curve.times();
                    const auto it = std::lower_bound(ts.begin(), ts.end(), t);
                    return std::min(static_cast<std::size_t>(it - ts.begin()), hazards.size() - 1);
                }
            };

            Curve &curve(const std::string &name, const std::string &currency)
            {
                auto &slot = curves_[name];
                const ZeroRates &q = find(market_.curves, name, "curve");
                if (q.currency != currency)
                    throw InvalidInput("trade: curve '" + name + "' is in " + q.currency + ", not in " + currency);
                if (!slot)
                    slot.reset(new Curve{interpolator(q.times, q.rates),
                                         pillars(MarketFactor::ZeroRate, name, q.currency, q.times, q.rates),
                                         {}});
                return *slot;
            }
            /// The issuer's spread over the curve, as a second curve.
            Curve &bond_spread(const std::string &issuer)
            {
                auto &slot = bond_spreads_[issuer];
                if (!slot)
                {
                    const IssuerQuote &q = find(market_.issuers, issuer, "issuer");
                    if (q.kind != IssuerQuote::Kind::BondSpread)
                        throw InvalidInput("trade: issuer '" + issuer + "' has CDS spreads, not bond spreads");
                    slot.reset(new Curve{interpolator(q.tenors, q.spreads),
                                         pillars(MarketFactor::CreditSpread, issuer, "", q.tenors, q.spreads),
                                         {}});
                }
                return *slot;
            }
            Hazards &hazards(const std::string &issuer)
            {
                auto &slot = hazards_[issuer];
                if (!slot)
                {
                    const IssuerQuote &q = find(market_.issuers, issuer, "issuer");
                    if (q.kind != IssuerQuote::Kind::ParCds)
                        throw InvalidInput("trade: issuer '" + issuer + "' has bond spreads, not CDS spreads");
                    const ZeroRates &r = find(market_.curves, q.curve, "curve");
                    std::vector<CdsQuote> quotes;
                    if (q.tenors.size() != q.spreads.size())
                        throw InvalidInput("trade: issuer '" + issuer + "' needs one spread per tenor");
                    for (std::size_t i = 0; i < q.tenors.size(); ++i)
                        quotes.push_back({q.tenors[i], q.spreads[i] * q.premium_year});
                    const CreditCurve c = bootstrap_credit_curve(quotes, interpolator(r.times, r.rates), q.recovery);
                    std::vector<T> h;
                    for (Real x : c.hazards())
                        h.push_back(T(x));
                    slot.reset(new Hazards{c, h,
                                           pillars(MarketFactor::CreditSpread, issuer, "", q.tenors, q.spreads), &q});
                }
                return *slot;
            }
            const T &spot(const std::string &equity)
            {
                return scalar(MarketFactor::EquitySpot, equity, "", find(market_.equities, equity, "equity").spot);
            }
            const T &repo(const std::string &equity)
            {
                return scalar(MarketFactor::RepoRate, equity, "", find(market_.equities, equity, "equity").repo);
            }
            /// `amount` of `currency` in the valuation currency.
            T converted(const T &amount, const std::string &currency)
            {
                if (currency == market_.currency)
                    return amount;
                return T(amount * scalar(MarketFactor::FxSpot, currency, "", find(market_.fx, currency, "rate of")));
            }
            /// The quote must be the trade's own: a risk goes to the tenor and
            /// the bucket the quote names.
            const T &volatility(const std::string &name, VolatilityOf of, const std::string &underlying, Time expiry,
                                Time underlying_tenor = 0.0)
            {
                const VolatilityQuote &q = find(market_.volatilities, name, "volatility");
                if (q.of != of)
                    throw InvalidInput("trade: volatility '" + name + "' is of another kind of underlying");
                if (q.underlying != underlying)
                    throw InvalidInput("trade: volatility '" + name + "' is of " + q.underlying + ", not of " +
                                       underlying);
                if (!(expiry > 0.0) || !(std::abs(q.expiry - expiry) <= same_day))
                    throw InvalidInput("trade: volatility '" + name + "' is not at the option's expiry, or it is past");
                // A tenor is quoted in years, a swap runs between two dates.
                if (!(std::abs(q.underlying_tenor - underlying_tenor) <= 0.05))
                    throw InvalidInput("trade: volatility '" + name + "' is of a swap of another maturity");
                if (!(q.level > 0.0) || !std::isfinite(q.level))
                    throw InvalidInput("trade: volatility '" + name + "' must be positive");
                const T &v = scalar(MarketFactor::ImpliedVolatility, name, q.underlying, q.level);
                FactorRisk &d = scalars_.at({MarketFactor::ImpliedVolatility, name})->description;
                d.time = q.expiry;
                d.underlying_tenor = q.underlying_tenor;
                d.volatility_of = q.of;
                return v;
            }

            const TradeMarket &market() const { return market_; }
            const std::vector<std::unique_ptr<Leaf>> &leaves() const { return leaves_; }
            const std::map<std::string, std::unique_ptr<Hazards>> &calibrated() const { return hazards_; }

          private:
            Leaf *leaf(MarketFactor factor, const std::string &name, const std::string &underlying, Time time,
                       Real level)
            {
                FactorRisk d;
                d.factor = factor;
                d.name = name;
                d.underlying = underlying;
                d.time = time;
                d.level = level;
                leaves_.push_back(std::unique_ptr<Leaf>(new Leaf{d, T(level)}));
                return leaves_.back().get();
            }
            std::vector<Leaf *> pillars(MarketFactor factor, const std::string &name, const std::string &underlying,
                                        const std::vector<Time> &times, const std::vector<Real> &levels)
            {
                std::vector<Leaf *> out;
                for (std::size_t i = 0; i < times.size(); ++i)
                    out.push_back(leaf(factor, name, underlying, times[i], levels[i]));
                return out;
            }
            const T &scalar(MarketFactor factor, const std::string &name, const std::string &underlying, Real level)
            {
                Leaf *&slot = scalars_[{factor, name}];
                if (!slot)
                    slot = leaf(factor, name, underlying, 0.0, level);
                return slot->value;
            }

            const TradeMarket &market_;
            std::vector<std::unique_ptr<Leaf>> leaves_;
            std::map<std::string, std::unique_ptr<Curve>> curves_, bond_spreads_;
            std::map<std::string, std::unique_ptr<Hazards>> hazards_;
            std::map<std::pair<MarketFactor, std::string>, Leaf *> scalars_;
        };

        Real american(bool is_call, Real S, Real K, Time T, Real r, Real q, Real sigma)
        {
            return alo_american_price(is_call, S, K, T, r, q, sigma);
        }
        Number american(bool is_call, const Number &S, Real K, Time T, const Number &r, const Number &q,
                        const Number &sigma)
        {
            const Real s = S.value(), r0 = r.value(), q0 = q.value(), v = sigma.value();
            const AloResult base = alo_american(is_call, s, K, T, r0, q0, v);
            // Central differences of a price good to 5e-10 (american_alo.hpp).
            // The exercise premium bends within a point of rate: a step of
            // 1e-3 errs by 1e-4 of the risk, 1e-4 by a hundredth of that,
            // still above the noise.
            constexpr Real h = 1e-4;
            const auto slope = [&](Real dr, Real dq, Real dv)
            {
                return (american(is_call, s, K, T, r0 + dr, q0 + dq, v + dv) -
                        american(is_call, s, K, T, r0 - dr, q0 - dq, v - dv)) /
                       (2.0 * h);
            };
            return Number::from_partials(base.price, {&S, &r, &q, &sigma},
                                         {base.delta, slope(h, 0.0, 0.0), slope(0.0, h, 0.0), slope(0.0, 0.0, h)});
        }

        template <class T>
        std::pair<T, T> cds_legs_of(Inputs<T> &in, const CreditDefaultSwap &cds, const std::string &curve_name,
                                    const std::string &issuer)
        {
            auto &curve = in.curve(curve_name, find(in.market().curves, curve_name, "curve").currency);
            auto &credit = in.hazards(issuer);
            std::vector<Time> knots = credit.curve.times();
            const auto &pillars = curve.shape.pillar_times();
            knots.insert(knots.end(), pillars.begin(), pillars.end());
            std::sort(knots.begin(), knots.end());
            knots.erase(std::unique(knots.begin(), knots.end()), knots.end());
            const auto legs = linear_legs::credit_legs<T>(
                cds, knots, [&](Time t)
                { return curve.discount(t); },
                [&](Time t)
                { return credit.survival(t); },
                [&](Time t)
                { return credit.hazard(t); });
            return {T((1.0 - credit.quote->recovery) * legs.protection), T(legs.coupons + legs.accrued_on_default)};
        }

        template <class T>
        T flows_value(Inputs<T> &in, const CashFlows &flows, const std::string &curve, const std::string &currency)
        {
            T sum = T(0.0);
            for (const auto &[t, amount] : flows)
                refuse_past(t, "flow");
            for (const auto &[t, amount] : flows)
                sum += amount * in.curve(curve, currency).discount(t);
            return sum;
        }

        /// The value in the trade's own currency, and that currency.
        template <class T>
        struct Valuer
        {
            Inputs<T> &in;

            T operator()(const CashTrade &t) const { return in.converted(T(t.amount), t.currency); }

            T operator()(const EquityTrade &t) const
            {
                return in.converted(T(t.quantity * in.spot(t.equity)), currency_of(t.equity));
            }

            T operator()(const EquityFutureTrade &t) const
            {
                using std::exp;
                refuse_past(t.expiry, "expiry of the future");
                const EquityQuote &q = find(in.market().equities, t.equity, "equity");
                const T log_carry = -in.curve(t.curve, q.currency).log_discount(t.expiry) -
                                    (in.repo(t.equity) + q.dividend_yield) * t.expiry;
                return in.converted(T(t.quantity * (in.spot(t.equity) * exp(log_carry) - t.strike)), q.currency);
            }

            T operator()(const AmericanOptionTrade &t) const
            {
                const EquityQuote &q = find(in.market().equities, t.equity, "equity");
                const T &sigma = in.volatility(t.volatility, VolatilityOf::Equity, t.equity, t.expiry);
                const T r = -in.curve(t.curve, q.currency).log_discount(t.expiry) / t.expiry;
                const T carry = in.repo(t.equity) + q.dividend_yield;
                const T v = american(t.is_call, in.spot(t.equity), t.strike, t.expiry, r, carry, sigma);
                return in.converted(T(t.quantity * v), q.currency);
            }

            T operator()(const FxTrade &t) const
            {
                refuse_past(t.time, "settlement");
                const T receive = in.converted(
                    T(t.receive * in.curve(t.receive_curve, t.receive_currency).discount(t.time)), t.receive_currency);
                const T pay = in.converted(T(t.pay * in.curve(t.pay_curve, t.pay_currency).discount(t.time)),
                                           t.pay_currency);
                if (t.volatility.empty())
                    return T(t.quantity * (receive - pay));
                const auto &[first, second] = std::minmax(t.receive_currency, t.pay_currency);
                const T sd =
                    in.volatility(t.volatility, VolatilityOf::Fx, first + "_" + second, t.time) * std::sqrt(t.time);
                return T(t.quantity * linear_legs::exchange_option<T>(receive, pay, sd));
            }

            T operator()(const SwapTrade &t) const
            {
                T v = flows_value(in, t.known, t.discount, t.currency);
                const auto legs = legs_of(t.swap, t);
                const Real side = (t.swap.payer ? 1.0 : -1.0) * t.swap.notional;
                v += side * (legs.floating - t.swap.fixed_rate * legs.annuity);
                return in.converted(v, t.currency);
            }

            T operator()(const SwaptionTrade &t) const
            {
                const InterestRateSwap &swap = t.swaption.swap;
                if (swap.start() < t.swaption.expiry - 1e-10)
                    throw InvalidInput("swaption: the underlying swap must start on or after the expiry");
                const auto legs = legs_of(swap, t);
                const T forward = legs.floating / legs.annuity;
                const T v = linear_legs::bachelier<T>(swap.payer, forward, swap.fixed_rate, t.swaption.expiry,
                                                      in.volatility(t.volatility, VolatilityOf::Rate, t.currency,
                                                                    t.swaption.expiry, swap.maturity() - swap.start()),
                                                      legs.annuity);
                return in.converted(T(t.quantity * swap.notional * v), t.currency);
            }

            T operator()(const BondTrade &t) const
            {
                using std::exp;
                if (t.issuer.empty())
                    return in.converted(flows_value(in, t.flows, t.curve, t.currency), t.currency);
                for (const auto &[time, amount] : t.flows)
                    refuse_past(time, "flow");
                T sum = T(0.0);
                auto &curve = in.curve(t.curve, t.currency); // read first: the order of the risks
                auto &spread = in.bond_spread(t.issuer);
                for (const auto &[time, amount] : t.flows)
                    sum += amount * exp(curve.log_discount(time) + spread.log_discount(time));
                return in.converted(sum, t.currency);
            }

            T operator()(const CdsTrade &t) const
            {
                for (const Time paid : t.cds.payment_times)
                    refuse_past(paid, "coupon of the CDS");
                in.curve(t.curve, t.currency);
                const auto [protection, annuity] = cds_legs_of(in, t.cds, t.curve, t.issuer);
                const Real side = (t.cds.protection_buyer ? 1.0 : -1.0) * t.cds.notional;
                return in.converted(T(side * (protection - t.cds.spread * annuity)), t.currency);
            }

          private:
            const std::string &currency_of(const std::string &equity) const
            {
                return find(in.market().equities, equity, "equity").currency;
            }
            template <class Booked>
            linear_legs::SwapLegs<T> legs_of(const InterestRateSwap &swap, const Booked &t) const
            {
                for (const CouponPeriod &c : swap.fixed_leg)
                    refuse_past(c.payment, "fixed coupon");
                for (const CouponPeriod &c : swap.floating_leg)
                    refuse_past(std::min(c.start, c.payment), "floating coupon to fix");
                auto &discount = in.curve(t.discount, t.currency);
                auto &projection = in.curve(t.projection, t.currency);
                return linear_legs::swap_legs<T>(
                    swap, [&](Time s)
                    { return discount.discount(s); },
                    [&](Time s)
                    { return projection.discount(s); });
            }
        };

        /// F_i = protection_i - s_i annuity_i (ACT/360 premiums) of the calibration contracts.
        std::vector<Number> par_conditions(Inputs<Number> &in, const std::string &issuer)
        {
            std::vector<Number> out;
            const auto &credit = in.hazards(issuer);
            for (std::size_t i = 0; i < credit.spreads.size(); ++i)
            {
                const CreditDefaultSwap cds = make_cds(credit.quote->tenors[i], credit.quote->spreads[i], 4);
                const auto [protection, annuity] = cds_legs_of(in, cds, credit.quote->curve, issuer);
                out.push_back(Number(protection - credit.quote->premium_year * credit.spreads[i]->value * annuity));
            }
            return out;
        }

        /// V - λ·F with F_h^T λ = V_h, for every calibrated issuer: at constant
        /// hazards its derivatives in the spreads and the rates are those of V
        /// through the calibration.
        void through_calibration(Inputs<Number> &in, Number value)
        {
            Number total = value;
            for (const auto &[issuer, credit] : in.calibrated())
            {
                std::vector<Number> f = par_conditions(in, issuer);
                const std::size_t n = f.size();
                const auto hazard_gradient = [&](Number &y)
                {
                    Number::tape->reset_adjoints();
                    y.propagate_to_start();
                    std::vector<Real> g;
                    for (Number &h : credit->hazards)
                        g.push_back(h.adjoint());
                    return g;
                };
                const std::vector<Real> v = hazard_gradient(value);
                std::vector<std::vector<Real>> jacobian; // [i][j] = dF_i / dh_j, zero for j > i
                for (Number &fi : f)
                    jacobian.push_back(hazard_gradient(fi));
                std::vector<Real> lambda(n);
                for (std::size_t j = n; j-- > 0;)
                {
                    Real rest = v[j];
                    for (std::size_t i = j + 1; i < n; ++i)
                        rest -= jacobian[i][j] * lambda[i];
                    lambda[j] = rest / jacobian[j][j];
                }
                for (std::size_t i = 0; i < n; ++i)
                    total -= lambda[i] * f[i];
            }
            Number::tape->reset_adjoints();
            total.propagate_to_start();
        }

        template <class T>
        T valued(const Trade &trade, Inputs<T> &in)
        {
            return std::visit(Valuer<T>{in}, trade);
        }

        /// The input a risk is to, in a market.
        Real &input(TradeMarket &m, const FactorRisk &r)
        {
            const auto at = [&](const std::vector<Time> &times, std::vector<Real> &levels) -> Real &
            {
                const auto it = std::find(times.begin(), times.end(), r.time);
                return levels.at(static_cast<std::size_t>(it - times.begin()));
            };
            switch (r.factor)
            {
                case MarketFactor::ZeroRate:
                    return at(m.curves.at(r.name).times, m.curves.at(r.name).rates);
                case MarketFactor::CreditSpread:
                    return at(m.issuers.at(r.name).tenors, m.issuers.at(r.name).spreads);
                case MarketFactor::EquitySpot:
                    return m.equities.at(r.name).spot;
                case MarketFactor::RepoRate:
                    return m.equities.at(r.name).repo;
                case MarketFactor::FxSpot:
                    return m.fx.at(r.name);
                case MarketFactor::ImpliedVolatility:
                    return m.volatilities.at(r.name).level;
            }
            throw InvalidInput("trade: unknown market factor");
        }
    } // namespace

    Real trade_value(const Trade &trade, const TradeMarket &market)
    {
        Inputs<Real> in(market);
        return valued<Real>(trade, in);
    }

    TradeRisks trade_risks(const Trade &trade, const TradeMarket &market)
    {
        TapeScope scope;
        Inputs<Number> in(market);
        Number value = valued<Number>(trade, in);
        if (in.calibrated().empty())
            value.propagate_to_start();
        else
            through_calibration(in, value);
        TradeRisks out;
        out.value = value.value();
        for (const auto &leaf : in.leaves())
        {
            out.risks.push_back(leaf->description);
            out.risks.back().derivative = leaf->value.adjoint();
        }
        return out;
    }

    TradeRisks bumped_trade_risks(const Trade &trade, const TradeMarket &market, Real step)
    {
        Inputs<Real> in(market);
        TradeRisks out;
        out.value = valued<Real>(trade, in);
        for (const auto &leaf : in.leaves())
        {
            FactorRisk r = leaf->description;
            const bool absolute = r.factor == MarketFactor::ZeroRate || r.factor == MarketFactor::CreditSpread ||
                                  r.factor == MarketFactor::RepoRate;
            const Real h = absolute ? step : step * r.level;
            TradeMarket m = market;
            Real &x = input(m, r);
            x = r.level + h;
            const Real up = trade_value(trade, m);
            x = r.level - h;
            r.derivative = (up - trade_value(trade, m)) / (2.0 * h);
            out.risks.push_back(r);
        }
        return out;
    }

    bool has_optionality(const Trade &trade)
    {
        if (const auto *fx = std::get_if<FxTrade>(&trade))
            return !fx->volatility.empty();
        return std::holds_alternative<AmericanOptionTrade>(trade) || std::holds_alternative<SwaptionTrade>(trade);
    }

    TradeMarket shocked(const TradeMarket &market, const MarketShock &shock)
    {
        TradeMarket m = market;
        const auto missing = [&]()
        { return InvalidInput("shock: the market has nothing named '" + shock.name + "'"); };
        switch (shock.kind)
        {
            case MarketShock::Kind::Rates:
            {
                bool found = false;
                for (auto &[name, curve] : m.curves)
                    if (curve.currency == shock.name)
                    {
                        found = true;
                        for (Real &r : curve.rates)
                            r += shock.size;
                    }
                if (!found)
                    throw missing();
                return m;
            }
            case MarketShock::Kind::Spreads:
                if (!m.issuers.count(shock.name))
                    throw missing();
                for (Real &s : m.issuers.at(shock.name).spreads)
                    s += shock.size;
                return m;
            case MarketShock::Kind::Equity:
                if (!m.equities.count(shock.name))
                    throw missing();
                m.equities.at(shock.name).spot *= 1.0 + shock.size;
                return m;
            case MarketShock::Kind::Fx:
                if (!m.fx.count(shock.name))
                    throw missing();
                m.fx.at(shock.name) *= 1.0 + shock.size;
                return m;
        }
        throw InvalidInput("shock: unknown kind");
    }

} // namespace quantModeling
