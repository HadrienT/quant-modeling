#include "quantModeling/risk/trade_risks.hpp"

#include "../engines/analytic/linear_legs.hpp"

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/analytic/american_alo.hpp"
#include "quantModeling/market/credit_bootstrap.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"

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

        void require_positive(Real x, const std::string &what)
        {
            if (!(x > 0.0) || !std::isfinite(x))
                throw InvalidInput("trade: the " + what + " must be positive");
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

        /// The hazards of par CDS quotes when a shock has taken a spread below
        /// zero. The standard allows no floor there (MAR21.8 FAQ7), so the
        /// hazards are negative where the spreads are: bootstrap_credit_curve
        /// refuses such quotes, as no market shows them. Secant, pillar by
        /// pillar, on the same legs.
        std::vector<Real> unfloored_hazards(const std::vector<CdsQuote> &quotes, const DiscountCurve &discount,
                                            Real recovery)
        {
            std::vector<Real> h, integrals{0.0}; // at the pillars
            std::vector<Time> times{0.0};
            for (const CdsQuote &q : quotes)
            {
                const CreditDefaultSwap cds = make_cds(q.maturity, 1.0, 4);
                std::vector<Time> knots = times;
                knots.insert(knots.end(), discount.pillar_times().begin(), discount.pillar_times().end());
                std::sort(knots.begin(), knots.end());
                knots.erase(std::unique(knots.begin(), knots.end()), knots.end());
                const auto excess = [&](Real last)
                {
                    const auto segment = [&](Time t)
                    { return static_cast<std::size_t>(std::lower_bound(times.begin() + 1, times.end(), t) - times.begin()) - 1; };
                    const auto hazard = [&](Time t)
                    { return segment(t) < h.size() ? h[segment(t)] : last; };
                    const auto legs = linear_legs::credit_legs<Real>(
                        cds, knots, [&](Time t)
                        { return discount.discount(t); },
                        [&](Time t)
                        { return std::exp(-(integrals[segment(t)] + hazard(t) * (t - times[segment(t)]))); },
                        hazard);
                    return (1.0 - recovery) * legs.protection - q.spread * (legs.coupons + legs.accrued_on_default);
                };
                Real a = q.spread / (1.0 - recovery), b = a + 1e-4, fa = excess(a), fb = excess(b);
                for (int i = 0; i < 50 && std::fabs(b - a) > 1e-15 && fb != fa; ++i)
                {
                    const Real next = b - fb * (b - a) / (fb - fa);
                    a = b;
                    fa = fb;
                    b = next;
                    fb = excess(b);
                }
                if (!std::isfinite(b) || !(std::fabs(fb) < 1e-12))
                    throw InvalidInput("trade: the shocked spreads have no hazard rates");
                integrals.push_back(integrals.back() + b * (q.maturity - times.back()));
                times.push_back(q.maturity);
                h.push_back(b);
            }
            return h;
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
                std::vector<Time> times;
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
                        const Time to = i + 1 < hazards.size() ? std::min(t, times[i]) : t;
                        sum += (to - from) * hazards[i];
                        from = to;
                    }
                    return T(exp(-sum));
                }
                std::size_t segment(Time t) const
                {
                    const auto it = std::lower_bound(times.begin(), times.end(), t);
                    return std::min(static_cast<std::size_t>(it - times.begin()), hazards.size() - 1);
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
            /// Breakeven rates of a price index: the growth to t is 1 / discount(t).
            Curve &inflation(const std::string &name, const std::string &currency)
            {
                auto &slot = inflation_[name];
                const ZeroRates &q = find(market_.inflation, name, "price index");
                if (q.currency != currency)
                    throw InvalidInput("trade: price index '" + name + "' is in " + q.currency + ", not in " + currency);
                if (!slot)
                    slot.reset(new Curve{interpolator(q.times, q.rates),
                                         pillars(MarketFactor::InflationRate, name, q.currency, q.times, q.rates),
                                         {}});
                return *slot;
            }
            /// The basis of a currency over `over`, as a spread curve.
            Curve &basis(const std::string &name, const std::string &over)
            {
                auto &slot = basis_[name];
                const BasisQuote &q = find(market_.basis, name, "cross-currency basis");
                if (q.over != over || q.spreads.currency == over)
                    throw InvalidInput("trade: basis '" + name + "' is not of another currency over " + over);
                if (!slot)
                    slot.reset(new Curve{interpolator(q.spreads.times, q.spreads.rates),
                                         pillars(MarketFactor::CrossCurrencyBasis, name, q.spreads.currency + "_" + over,
                                                 q.spreads.times, q.spreads.rates),
                                         {}});
                return *slot;
            }
            /// The forward price of a commodity at t.
            T commodity(const std::string &name, Time t)
            {
                const CommodityQuote &q = find(market_.commodities, name, "commodity");
                if (q.times.empty() || q.times.size() != q.prices.size() ||
                    std::adjacent_find(q.times.begin(), q.times.end(), [](Time a, Time b)
                                       { return !(a < b); }) != q.times.end())
                    throw InvalidInput("trade: commodity '" + name + "' needs one price per increasing pillar");
                for (Real price : q.prices)
                    if (!std::isfinite(price))
                        throw InvalidInput("trade: commodity '" + name + "' has a price that is not finite");
                auto &leaves = commodities_[name];
                if (leaves.empty())
                    leaves = pillars(MarketFactor::CommodityForward, name, "", q.times, q.prices);
                const auto above = std::lower_bound(q.times.begin(), q.times.end(), t);
                if (above == q.times.begin())
                    return leaves.front()->value;
                if (above == q.times.end())
                    return leaves.back()->value;
                const auto i = static_cast<std::size_t>(above - q.times.begin());
                const Real w = (t - q.times[i - 1]) / (q.times[i] - q.times[i - 1]);
                return T((1.0 - w) * leaves[i - 1]->value + w * leaves[i]->value);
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
                    const DiscountCurve discount = interpolator(r.times, r.rates);
                    // A shock may take the spreads below zero or steepen an
                    // inverted curve; a quote may not.
                    std::vector<T> h;
                    for (Real x : q.shocked ? unfloored_hazards(quotes, discount, q.recovery)
                                            : bootstrap_credit_curve(quotes, discount, q.recovery).hazards())
                        h.push_back(T(x));
                    slot.reset(new Hazards{q.tenors, h,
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
            std::map<std::string, std::unique_ptr<Curve>> curves_, bond_spreads_, inflation_, basis_;
            std::map<std::string, std::vector<Leaf *>> commodities_;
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
            std::vector<Time> knots = credit.times;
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

        /// The issuer's discount factor at t; no issuer: the curve's alone.
        template <class T>
        T risky_discount(Inputs<T> &in, const std::string &curve, const std::string &currency,
                         const std::string &issuer, Time t)
        {
            using std::exp;
            auto &rates = in.curve(curve, currency); // read first: the order of the risks
            if (issuer.empty())
                return rates.discount(t);
            return T(exp(rates.log_discount(t) + in.bond_spread(issuer).log_discount(t)));
        }

        /// Gauss-Legendre on [low, high], fine enough for a normal density of
        /// deviation `sd`: nodes closer than 0.8 of it.
        struct Nodes
        {
            std::vector<Real> x, weight;
            Nodes(Real low, Real high, Real sd)
            {
                if (!(high > low))
                    return;
                const Real wanted = std::max(32.0, std::ceil(2.0 * (high - low) / sd));
                if (!(wanted < 5000.0))
                    throw InvalidInput("autocallable: two observations are too close to each other");
                const int n = static_cast<int>(wanted);
                x.resize(static_cast<std::size_t>(n));
                weight.resize(x.size());
                gauss_legendre_rule(n, x.data(), weight.data());
                for (std::size_t i = 0; i < x.size(); ++i)
                {
                    x[i] = low + 0.5 * (high - low) * (1.0 + x[i]);
                    weight[i] *= 0.5 * (high - low);
                }
            }
        };

        /**
         * Value per unit of notional of an autocallable. x = ln(S / initial);
         * C_k(x) is the value of what is paid after date k if the note is still
         * alive, in money of today. Over the next date the paid amounts jump at
         * the barriers and are normal probabilities; C_{k+1} is smooth where
         * the note lives on, x < ln(autocall), and is integrated by
         * Gauss-Legendre, from 8 deviations under the spot to 8 over it at
         * most. The nodes do not move with the inputs: the tape differentiates
         * at fixed nodes.
         *
         * `paid[k]`: discount factor at the payment of date k; `log_forward[k]`:
         * ln of the forward over the spot.
         */
        template <class T>
        T autocall_value(const AutocallTrade &t, const T &log_moneyness, const T &sigma, const std::vector<T> &paid,
                         const std::vector<T> &log_forward)
        {
            using linear_legs::cdf;
            using linear_legs::pdf;
            using std::exp;
            const std::size_t last = t.dates.size() - 1;
            const Real autocall = std::log(t.autocall), coupon = std::log(t.coupon_barrier),
                       protection = std::log(t.protection);
            const Real spot = to_double(log_moneyness);
            const Real reach = 8.0 * to_double(sigma) * std::sqrt(t.dates[last].first) +
                               std::fabs(to_double(log_forward[last]));
            const Real bottom = std::min(spot, autocall) - reach, top = std::min(autocall, spot + reach);
            const auto step = [&](std::size_t k)
            { return t.dates[k].first - (k ? t.dates[k - 1].first : 0.0); };

            std::vector<Nodes> nodes; // where C_{k+1} is known, for the step to date k
            for (std::size_t k = 0; k < last; ++k)
            {
                // The next step is the scale of what is integrated.
                const Real sd = to_double(sigma) * std::sqrt(step(k));
                const Real finest = to_double(sigma) * std::sqrt(std::min(step(k), step(k + 1)));
                const Real from = spot + to_double(log_forward[0]), around = k ? reach + top - bottom : 9.0 * sd;
                nodes.emplace_back(std::max(bottom, from - around), std::min(top, from + around), finest);
            }
            std::vector<T> after;                                     // C_{k+1} there
            const auto before = [&](std::size_t k, const T &x) -> T { // what date k and the next ones are worth, from x at date k - 1
                const T sd = sigma * std::sqrt(step(k));
                const T mean = x + log_forward[k] - (k ? log_forward[k - 1] : T(0.0)) - 0.5 * sd * sd;
                const auto above = [&](Real level) -> T
                { return cdf(T((mean - level) / sd)); };
                T v = t.coupon * paid[k] * above(coupon);
                if (k == last)
                {
                    const T below = cdf(T((protection - mean) / sd - sd));
                    return T(v + paid[k] * (above(protection) + exp(mean + 0.5 * sd * sd) * below));
                }
                v += paid[k] * above(autocall);
                for (std::size_t i = 0; i < after.size(); ++i)
                    v += nodes[k].weight[i] * after[i] * pdf(T((nodes[k].x[i] - mean) / sd)) / sd;
                return v;
            };
            for (std::size_t k = last; k > 0; --k)
            {
                std::vector<T> now;
                now.reserve(nodes[k - 1].x.size());
                for (const Real x : nodes[k - 1].x)
                    now.push_back(before(k, T(x)));
                after = std::move(now);
            }
            return before(0, log_moneyness);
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

            T operator()(const EuropeanOptionTrade &t) const
            {
                using std::exp;
                const EquityQuote &q = find(in.market().equities, t.equity, "equity");
                require_positive(q.spot, "spot of '" + t.equity + "'");
                require_positive(t.strike, "strike");
                const T sd = in.volatility(t.volatility, VolatilityOf::Equity, t.equity, t.expiry) * std::sqrt(t.expiry);
                const T &spot = in.spot(t.equity); // read first: the order of the risks
                const T share = spot * exp(-(in.repo(t.equity) + q.dividend_yield) * t.expiry);
                const T strike = t.strike * in.curve(t.curve, q.currency).discount(t.expiry);
                const T v = t.is_call ? linear_legs::exchange_option<T>(share, strike, sd)
                                      : linear_legs::exchange_option<T>(strike, share, sd);
                return in.converted(T(t.quantity * v), q.currency);
            }

            T operator()(const AutocallTrade &t) const
            {
                using std::log;
                if (t.dates.empty() || !(t.initial > 0.0) || !(t.protection > 0.0) ||
                    !(t.coupon_barrier >= t.protection) || !(t.autocall >= t.coupon_barrier))
                    throw InvalidInput("autocallable: needs dates, and 0 < protection <= coupon barrier <= autocall");
                require_positive(find(in.market().equities, t.equity, "equity").spot, "spot of '" + t.equity + "'");
                for (std::size_t k = 0; k < t.dates.size(); ++k)
                {
                    refuse_past(t.dates[k].first, "observation of the autocallable");
                    if (!(t.dates[k].second >= t.dates[k].first) ||
                        !(t.dates[k].first > (k ? t.dates[k - 1].first : 0.0)))
                        throw InvalidInput("autocallable: the observations must increase, and be paid after");
                }
                const EquityQuote &q = find(in.market().equities, t.equity, "equity");
                const T &sigma = in.volatility(t.volatility, VolatilityOf::Equity, t.equity, t.dates.back().first);
                auto &curve = in.curve(t.curve, q.currency);
                const T carry = in.repo(t.equity) + q.dividend_yield;
                std::vector<T> paid, log_forward;
                for (const auto &[observed, payment] : t.dates)
                {
                    paid.push_back(curve.discount(payment));
                    log_forward.push_back(T(-curve.log_discount(observed) - carry * observed));
                }
                const T v = autocall_value<T>(t, T(log(in.spot(t.equity) / t.initial)), sigma, paid, log_forward);
                return in.converted(T(t.notional * v), q.currency);
            }

            T operator()(const CommodityForwardTrade &t) const
            {
                refuse_past(t.expiry, "settlement");
                const std::string &currency = find(in.market().commodities, t.commodity, "commodity").currency;
                const T gain = in.commodity(t.commodity, t.expiry) - t.strike;
                return in.converted(T(t.quantity * gain * in.curve(t.curve, currency).discount(t.expiry)), currency);
            }

            T operator()(const CommodityOptionTrade &t) const
            {
                const std::string &currency = find(in.market().commodities, t.commodity, "commodity").currency;
                const T &sigma = in.volatility(t.volatility, VolatilityOf::Commodity, t.commodity, t.expiry);
                const T r = -in.curve(t.curve, currency).log_discount(t.expiry) / t.expiry;
                const T v = american(t.is_call, in.commodity(t.commodity, t.expiry), t.strike, t.expiry, r, r, sigma);
                return in.converted(T(t.quantity * v), currency);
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
                for (const auto &[time, amount] : t.flows)
                    refuse_past(time, "flow");
                T sum = T(0.0);
                for (const auto &[time, amount] : t.flows)
                    sum += amount * risky_discount(in, t.curve, t.currency, t.issuer, time);
                return in.converted(sum, t.currency);
            }

            T operator()(const InflationTrade &t) const
            {
                T sum = T(0.0);
                in.curve(t.curve, t.currency);
                auto &breakeven = in.inflation(t.inflation, t.currency);
                for (const InflationTrade::Flow &f : t.indexed)
                {
                    refuse_past(f.payment, "indexed flow");
                    refuse_past(f.growth, "fixing of an indexed flow");
                    sum += f.amount * risky_discount(in, t.curve, t.currency, t.issuer, f.payment) /
                           breakeven.discount(f.growth);
                }
                for (const auto &[time, amount] : t.fixed)
                {
                    refuse_past(time, "flow");
                    sum += amount * risky_discount(in, t.curve, t.currency, t.issuer, time);
                }
                return in.converted(sum, t.currency);
            }

            T operator()(const CollaredNoteTrade &t) const
            {
                if (t.volatilities.size() != t.coupons.size() || !(t.cap > t.floor))
                    throw InvalidInput("collared note: needs one volatility per coupon, and a cap above its floor");
                T sum = T(0.0);
                const auto discount = [&](Time time)
                { return risky_discount(in, t.discount, t.currency, t.issuer, time); };
                auto &projection = in.curve(t.projection, t.currency);
                for (std::size_t i = 0; i < t.coupons.size(); ++i)
                {
                    const CouponPeriod &c = t.coupons[i];
                    refuse_past(c.start, "floating coupon to fix");
                    if (!(c.end > c.start) || !(c.payment >= c.end) || !(c.accrual > 0.0))
                        throw InvalidInput("collared note: a coupon needs start < end <= payment and an accrual");
                    const T forward = (projection.discount(c.start) / projection.discount(c.end) - 1.0) / c.accrual;
                    const T &sigma = in.volatility(t.volatilities[i], VolatilityOf::Rate, t.currency, c.start,
                                                   c.end - c.start);
                    const T one = T(1.0);
                    const T rate =
                        forward + t.margin +
                        linear_legs::bachelier<T>(false, forward, t.floor - t.margin, c.start, sigma, one) -
                        linear_legs::bachelier<T>(true, forward, t.cap - t.margin, c.start, sigma, one);
                    sum += t.notional * c.accrual * rate * discount(c.payment);
                }
                for (const auto &[time, amount] : t.known)
                {
                    refuse_past(time, "flow");
                    sum += amount * discount(time);
                }
                return in.converted(sum, t.currency);
            }

            T operator()(const ResettingSwapTrade &t) const
            {
                T sum = T(0.0);
                auto &curve = in.curve(t.curve, t.currency);
                auto &basis = in.basis(t.basis, t.currency);
                for (const auto &[start, end] : t.periods)
                {
                    refuse_past(start, "start of a resetting period");
                    if (!(end > start))
                        throw InvalidInput("resetting swap: a period ends after its start");
                    sum += curve.discount(start) *
                           linear_legs::expm1_of(T(basis.log_discount(end) - basis.log_discount(start)));
                }
                return in.converted(T((t.receive_foreign ? t.notional : -t.notional) * sum), t.currency);
            }

            T operator()(const CdsOptionTrade &t) const
            {
                using std::log;
                const Time expiry = t.cds.protection_start;
                if (!(expiry > 0.0) || t.cds.accrual_start != expiry)
                    throw InvalidInput("option on a CDS: the contract must start at the expiry, and after today");
                auto &curve = in.curve(t.curve, t.currency);
                const auto [protection, annuity] = cds_legs_of(in, t.cds, t.curve, t.issuer);
                T forward = protection / annuity;
                if (t.front_end_protection)
                {
                    const auto &credit = in.hazards(t.issuer);
                    forward += (1.0 - credit.quote->recovery) * (1.0 - credit.survival(expiry)) *
                               curve.discount(expiry) / annuity;
                }
                const T sd = in.volatility(t.volatility, VolatilityOf::Credit, t.issuer, expiry) * std::sqrt(expiry);
                const T strike = T(t.cds.spread);
                if (!(to_double(forward) > 0.0)) // no lognormal law: the option will, or will not, be exercised
                    return in.converted(t.cds.protection_buyer ? T(0.0) : T(t.quantity * t.cds.notional * annuity * (strike - forward)), t.currency);
                const T v = t.cds.protection_buyer ? linear_legs::exchange_option<T>(forward, strike, sd)
                                                   : linear_legs::exchange_option<T>(strike, forward, sd);
                return in.converted(T(t.quantity * t.cds.notional * annuity * v), t.currency);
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
                case MarketFactor::InflationRate:
                    return at(m.inflation.at(r.name).times, m.inflation.at(r.name).rates);
                case MarketFactor::CrossCurrencyBasis:
                    return at(m.basis.at(r.name).spreads.times, m.basis.at(r.name).spreads.rates);
                case MarketFactor::CommodityForward:
                    return at(m.commodities.at(r.name).times, m.commodities.at(r.name).prices);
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
                                  r.factor == MarketFactor::RepoRate || r.factor == MarketFactor::InflationRate ||
                                  r.factor == MarketFactor::CrossCurrencyBasis;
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
        return std::holds_alternative<AmericanOptionTrade>(trade) || std::holds_alternative<SwaptionTrade>(trade) ||
               std::holds_alternative<EuropeanOptionTrade>(trade) || std::holds_alternative<AutocallTrade>(trade) ||
               std::holds_alternative<CommodityOptionTrade>(trade) ||
               std::holds_alternative<CollaredNoteTrade>(trade) || std::holds_alternative<CdsOptionTrade>(trade);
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
                m.issuers.at(shock.name).shocked = true;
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
            case MarketShock::Kind::Commodity:
                if (!m.commodities.count(shock.name))
                    throw missing();
                for (Real &price : m.commodities.at(shock.name).prices)
                    price *= 1.0 + shock.size;
                return m;
        }
        throw InvalidInput("shock: unknown kind");
    }

} // namespace quantModeling
