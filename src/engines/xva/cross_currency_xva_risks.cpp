#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"

#include "adjoint_support.hpp"
#include "path_adjustments.hpp"
#include "regression_adjoint.hpp"
#include "two_factor_streams.hpp"

#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <numeric>
#include <string>

// blueprint/wp/23-xva.md §14.17: the adjoint of the two-currency exposure
// engine — two Hull-White rates and a lognormal exchange rate, or one rate
// and one or several assets. The structure is that of the one-rate adjoint
// (xva_risks.cpp, lot X8): one generic code, instantiated on the
// differentiable number for the risks and on double for the values they are
// checked against; the set-up recorded once before the mark, the paths after
// it, the adjoints of a batch carried down to the inputs.

namespace quantModeling::aad
{
    /// A rounded amount does not move with what it rounds: a constant
    /// (risk/collateral_path.hpp finds this overload by its argument).
    inline Number round_to_multiple(const Number &x, double unit)
    {
        return Number(std::round(x.value() / unit) * unit);
    }
} // namespace quantModeling::aad

namespace quantModeling
{
    namespace
    {
        using aad::Number;
        using namespace xva_adjoint;

        constexpr Real kTimeEps = 1e-10;

        inline double cdf_of(double x)
        {
            return norm_cdf(x);
        }
        inline Number cdf_of(const Number &x)
        {
            return Number(aad::normal_cdf(x));
        }
        inline Direction cdf_of(const Direction &x)
        {
            return normal_cdf(x);
        }

        /// The second currency, or one asset: its curve (or yield) and rate
        /// model, its spot, and its correlations with the domestic rate.
        template <class T>
        struct AssetParams
        {
            std::vector<T> zero_f;
            T a_f, sigma_f;
            T spot;
            std::vector<T> sigma_s; ///< one per period of SpotVolatility
            T rho_df, rho_ds, rho_fs;
        };

        /// The inputs the adjustments are differentiated to.
        template <class T>
        struct Params
        {
            std::vector<T> zero_d;
            T a_d, sigma_d;
            std::vector<AssetParams<T>> assets;
            /// Of the assets with one another, the pairs j < k in the order
            /// of pair_index().
            std::vector<T> rho_assets;
            /// Next to a second currency (asset 0): of its rate with each share,
            /// asset k at k - 1. Empty otherwise.
            std::vector<T> rho_foreign;
            std::vector<T> hazard_c, hazard_i;
            T lgd_c, lgd_i, spread_b, spread_l;
            std::vector<T> extra; ///< add_extra_inputs()

            /// Every input in the order of XvaRisks::factors.
            std::vector<const T *> all() const
            {
                std::vector<const T *> out;
                for (const T &z : zero_d)
                    out.push_back(&z);
                const AssetParams<T> &first = assets.front();
                for (const T &z : first.zero_f)
                    out.push_back(&z);
                for (const T *x : {&a_d, &sigma_d, &first.a_f, &first.sigma_f, &first.spot})
                    out.push_back(x);
                for (const T &s : first.sigma_s)
                    out.push_back(&s);
                for (const T *x : {&first.rho_df, &first.rho_ds, &first.rho_fs})
                    out.push_back(x);
                // The rate that stands for a yield does not move: it has
                // no inputs of its own worth a line per asset.
                for (std::size_t k = 1; k < assets.size(); ++k)
                {
                    out.push_back(&assets[k].zero_f.front());
                    out.push_back(&assets[k].spot);
                    for (const T &s : assets[k].sigma_s)
                        out.push_back(&s);
                    out.push_back(&assets[k].rho_ds);
                }
                for (const T &rho : rho_assets)
                    out.push_back(&rho);
                for (const T &rho : rho_foreign)
                    out.push_back(&rho);
                for (const T &h : hazard_c)
                    out.push_back(&h);
                for (const T &h : hazard_i)
                    out.push_back(&h);
                for (const T *x : {&lgd_c, &lgd_i, &spread_b, &spread_l})
                    out.push_back(x);
                for (const T &x : extra)
                    out.push_back(&x);
                return out;
            }

            /// Where in all() are the inputs the paths of asset k depend on:
            /// the domestic rate's and its own.
            std::vector<std::size_t> of_asset(std::size_t k) const
            {
                const std::size_t d = zero_d.size(), shared = d + assets.front().zero_f.size();
                std::vector<std::size_t> out(d);
                std::iota(out.begin(), out.end(), 0);
                const auto add = [&out](std::size_t from, std::size_t count)
                {
                    for (std::size_t j = 0; j < count; ++j)
                        out.push_back(from + j);
                };
                add(shared, 2);
                if (k == 0)
                {
                    add(d, assets.front().zero_f.size());
                    add(shared + 2, 6 + assets.front().sigma_s.size());
                }
                else
                {
                    // As many inputs as periods of its volatility, and three.
                    std::size_t from = shared + 8 + assets.front().sigma_s.size();
                    for (std::size_t j = 1; j < k; ++j)
                        from += 3 + assets[j].sigma_s.size();
                    add(from, 3 + assets[k].sigma_s.size());
                }
                return out;
            }

            /// The same inputs in another number type, as constants or leaves.
            template <class U>
            Params<U> as() const
            {
                Params<U> q;
                for (const T &z : zero_d)
                    q.zero_d.emplace_back(z);
                q.a_d = U(a_d);
                q.sigma_d = U(sigma_d);
                q.assets.resize(assets.size());
                for (std::size_t k = 0; k < assets.size(); ++k)
                {
                    const AssetParams<T> &from = assets[k];
                    AssetParams<U> &to = q.assets[k];
                    for (const T &z : from.zero_f)
                        to.zero_f.emplace_back(z);
                    to.a_f = U(from.a_f);
                    to.sigma_f = U(from.sigma_f);
                    to.spot = U(from.spot);
                    for (const T &v : from.sigma_s)
                        to.sigma_s.emplace_back(v);
                    to.rho_df = U(from.rho_df);
                    to.rho_ds = U(from.rho_ds);
                    to.rho_fs = U(from.rho_fs);
                }
                for (const T &rho : rho_assets)
                    q.rho_assets.emplace_back(rho);
                for (const T &rho : rho_foreign)
                    q.rho_foreign.emplace_back(rho);
                for (const T &h : hazard_c)
                    q.hazard_c.emplace_back(h);
                for (const T &h : hazard_i)
                    q.hazard_i.emplace_back(h);
                q.lgd_c = U(lgd_c);
                q.lgd_i = U(lgd_i);
                q.spread_b = U(spread_b);
                q.spread_l = U(spread_l);
                for (const T &x : extra)
                    q.extra.emplace_back(x);
                return q;
            }
        };

        /// Where the correlation of assets j < k is in Params::rho_assets.
        std::size_t pair_index(std::size_t j, std::size_t k)
        {
            return k * (k - 1) / 2 + j;
        }

        /// A curve given by the zero rates of its pillars.
        struct CurveShape
        {
            std::vector<Time> pillar_times;
            bool flat_forward = true;
        };

        /// What does not depend on the inputs.
        struct Fixed
        {
            std::vector<Time> times;
            CurveShape domestic;
            std::vector<CurveShape> foreign; ///< one per asset
            /// The ends of the periods of each spot's volatility.
            std::vector<std::vector<Time>> volatility_ends;
            std::vector<Time> hazard_times_c, hazard_times_i;
            std::uint64_t seed = 0;

            /// The cash flows of the netting set, quantities included, one
            /// per payment date and currency: flows of one date share their
            /// discounting and add up before it.
            struct Flow
            {
                Time time;
                Real amount;
            };
            std::vector<Flow> flows_d, flows_f;
            /// first_d[i] .. flows_d.size(): the flows strictly after date i
            /// (they are sorted by time).
            std::vector<std::size_t> first_d, first_f;

            struct Option
            {
                Real strike;
                Time expiry;
                bool call;
                /// Units × quantity: negative for a sold option.
                Real notional;
                std::size_t expiry_index;
                std::size_t asset;
                /// The share it is written on (SmileMap); nullptr when it is
                /// the simulated one.
                std::shared_ptr<const SmileMap> smile = nullptr;
            };
            std::vector<Option> options;

            /// What an early exercise adds to the European it is an option
            /// with, regressed on ln(S / K) and the rates' states.
            struct Early
            {
                std::size_t option; ///< into `options`
                std::vector<bool> exercisable;
                bool exercised_today;
                FittedValue fit;
                RegressionSlopes slopes; ///< its `today`: the premium's
                /// Per date up to the expiry, the half-width of the ramp.
                std::vector<Real> widths;
            };
            std::vector<Early> early;
            /// Per option, its place in `early`, or -1 for a European.
            std::vector<int> early_of;

            /// The swaps and swaptions of each currency, and the half-width
            /// of the ramp of each one that is an option (0 otherwise).
            xva::ExposureProgram program_d, program_f;
            std::vector<Real> widths_d, widths_f;

            /// The known flows paid at each date, per currency.
            std::vector<Real> paid_d, paid_f;
            bool collateralised = false;
            /// Its `reporting` is always filled; the rest only under a CSA.
            CollateralPlan plan;

            /// Initial margin, capital, hazards that follow the value.
            PathAdjustments adjustments;

            bool flows() const { return collateralised && (plan.needs_cashflows() || adjustments.margin); }

            /// XvaValues::smoothing_widths.
            std::vector<Real> all_widths() const
            {
                std::vector<Real> out = widths_d;
                out.insert(out.end(), widths_f.begin(), widths_f.end());
                for (const Early &e : early)
                    out.insert(out.end(), e.widths.begin(), e.widths.end());
                return out;
            }
        };

        /// ln P(0, t) of one of the two curves, in T, kept by date.
        template <class T>
        class Curve
        {
          public:
            Curve(const CurveShape &shape, const std::vector<T> &zero)
                : shape_(shape), zero_(zero)
            {
                for (std::size_t k = 0; k < shape_.pillar_times.size(); ++k)
                    log_df_.push_back(T(-zero_[k] * shape_.pillar_times[k]));
            }

            T log_discount(Time t)
            {
                if (t <= 0.0)
                    return T(0.0);
                const auto found = cache_.find(t);
                if (found != cache_.end())
                    return found->second;
                const T l = curve_log_discount(shape_.pillar_times, shape_.flat_forward, zero_, log_df_, t);
                cache_.emplace(t, l);
                return l;
            }

          private:
            const CurveShape &shape_;
            const std::vector<T> &zero_;
            std::vector<T> log_df_;
            std::map<Time, T> cache_;
        };

        /// CrossCurrencyHullWhiteModel of one asset, in T: the same formulas,
        /// so that the run on doubles is the engine's own simulation.
        template <class T>
        class Model
        {
          public:
            Model(const Fixed &fixed, const Params<T> &params, std::size_t asset)
                : p_(params), q_(params.assets[asset]), ends_(fixed.volatility_ends[asset]), domestic(fixed.domestic, params.zero_d), foreign(fixed.foreign[asset], q_.zero_f)
            {
            }

            static T G(const T &a, Time t, Time maturity)
            {
                return T(-expm1_of(T(-a * (maturity - t))) / a);
            }
            static T y(const T &a, const T &sigma, Time t)
            {
                return T(sigma * sigma * (-expm1_of(T(-2.0 * a * t))) / (2.0 * a));
            }
            T G_d(Time t, Time maturity) const { return G(p_.a_d, t, maturity); }
            T G_f(Time t, Time maturity) const { return G(q_.a_f, t, maturity); }
            T y_d(Time t) const { return y(p_.a_d, p_.sigma_d, t); }
            T y_f(Time t) const { return y(q_.a_f, q_.sigma_f, t); }

            /// ∫ f(u, σ_S(u)) du, split where σ_S changes.
            template <class F>
            T integrate(Time from, Time to, F f) const
            {
                return over_periods(ends_, q_.sigma_s, from, to,
                                    [&f](Time a, Time b, const T &s)
                                    { return gauss_legendre(a, b, [&](Time u)
                                                            { return f(u, s); }); });
            }

            /// σ_F(u)² of the forward to T, where the spot has the volatility
            /// s: the squared norm of its volatility.
            T forward_variance_rate(Time u, Time T_, const T &s) const
            {
                const T d = p_.sigma_d * G_d(u, T_);
                const T f = q_.sigma_f * G_f(u, T_);
                return T(s * s + d * d + f * f + 2.0 * q_.rho_ds * s * d - 2.0 * q_.rho_fs * s * f -
                         2.0 * q_.rho_df * d * f);
            }

            /// ∫_t^T σ_F(u; T)² du, in pieces of at most a year.
            T forward_variance(Time t, Time T_) const
            {
                if (T_ - t < 1e-14)
                    return T(0.0);
                const int pieces = static_cast<int>(std::ceil(T_ - t));
                T variance(0.0);
                for (int k = 0; k < pieces; ++k)
                    variance = variance + integrate(t + (T_ - t) * k / pieces, t + (T_ - t) * (k + 1) / pieces,
                                                    [this, T_](Time u, const T &ss)
                                                    { return forward_variance_rate(u, T_, ss); });
                return variance;
            }

            struct Transition
            {
                std::array<T, 2> decay;
                std::array<T, 3> drift;
                /// l00, l10, l11, l20, l21, l22.
                std::array<T, 6> cholesky;
            };

            /// The exact Gaussian step of (x_d, x_f, z) from s to t under the
            /// domestic forward measure of `horizon`.
            Transition transition(Time s, Time t, Time horizon) const
            {
                using std::exp;
                using std::sqrt;
                const T &ad = p_.a_d, &af = q_.a_f, &sd = p_.sigma_d, &sf = q_.sigma_f;
                const T &rdf = q_.rho_df, &rds = q_.rho_ds, &rfs = q_.rho_fs;
                const HullWhiteTransition<T> dom = hull_white_transition(ad, sd, s, t, horizon);
                const Time d = t - s;

                Transition out;
                out.decay = {dom.decay, T(exp(-af * d))};
                out.drift[0] = dom.drift;
                out.drift[1] = integrate(s, t,
                                         [&](Time u, const T &ss)
                                         {
                                             return T(exp(-af * (t - u)) *
                                                      (y_f(u) - rfs * sf * ss - rdf * sf * sd * G_d(u, horizon)));
                                         });
                const T variance_z = integrate(s, t,
                                               [&](Time u, const T &ss)
                                               { return forward_variance_rate(u, horizon, ss); });
                out.drift[2] = T(-0.5 * variance_z);

                const T c00 = dom.variance;
                const T c11 = sf * sf * (-expm1_of(T(-2.0 * af * d))) / (2.0 * af);
                const T sum = ad + af;
                const T c01 = rdf * sd * sf * (-expm1_of(T(-sum * d))) / sum;
                const T c02 = integrate(s, t,
                                        [&](Time u, const T &ss)
                                        {
                                            return T(exp(-ad * (t - u)) * sd *
                                                     (rds * ss - rdf * sf * G_f(u, horizon) +
                                                      sd * G_d(u, horizon)));
                                        });
                const T c12 = integrate(s, t,
                                        [&](Time u, const T &ss)
                                        {
                                            return T(exp(-af * (t - u)) * sf *
                                                     (rfs * ss - sf * G_f(u, horizon) +
                                                      rdf * sd * G_d(u, horizon)));
                                        });
                const T l00 = sqrt(c00);
                const T l10 = c01 / l00, l20 = c02 / l00;
                const T l11 = sqrt(c11 - l10 * l10);
                const T l21 = (c12 - l20 * l10) / l11;
                const T l22 = sqrt(variance_z - l20 * l20 - l21 * l21);
                if (!std::isfinite(value_of(l11)) || !std::isfinite(value_of(l22)))
                    throw InvalidInput("two-currency xVA risks: the covariance of a step is not positive "
                                       "definite");
                out.cholesky = {l00, l10, l11, l20, l21, l22};
                return out;
            }

          private:
            const Params<T> &p_;
            const AssetParams<T> &q_;
            const std::vector<Time> &ends_;

          public:
            Curve<T> domestic, foreign;
        };

        /// One of the two rates as a model of its own: what the terms of a
        /// swap or a swaption of that currency are functions of.
        template <class T>
        struct RateSide
        {
            const T &a, &sigma;
            Curve<T> &curve;

            T G(Time t, Time maturity) const { return Model<T>::G(a, t, maturity); }
            T y(Time t) const { return Model<T>::y(a, sigma, t); }
            T log_discount(Time t) { return curve.log_discount(t); }
            HullWhiteTransition<T> transition(Time s, Time t, Time numeraire_maturity) const
            {
                return hull_white_transition(a, sigma, s, t, numeraire_maturity);
            }
        };

        /// Undiscounted Black price on a forward, from the deviation of its
        /// logarithm at the expiry.
        template <class T>
        T black(const T &forward, Real strike, const T &deviation, bool call)
        {
            using std::log;
            if (!(value_of(deviation) > 1e-12))
            {
                const bool in = call ? value_of(forward) > strike : value_of(forward) < strike;
                if (!in)
                    return T(0.0);
                return call ? T(forward - strike) : T(strike - forward);
            }
            const T d1 = log(forward / strike) / deviation + 0.5 * deviation;
            const T d2 = d1 - deviation;
            const T price = call ? T(forward * cdf_of(d1) - strike * cdf_of(d2))
                                 : T(strike * cdf_of(T(-d2)) - forward * cdf_of(T(-d1)));
            // Far out of the money the difference of two rounded products can
            // fall a hair below zero: a price does not.
            return value_of(price) < 0.0 ? T(0.0) : price;
        }

        /// What an option on a SmileMap reads beside the path: the map of the
        /// model, F(0, T) and the logarithm of the deviation to T, which moves
        /// the map. None is read without one.
        template <class T>
        struct SmileInputs
        {
            std::shared_ptr<const SmileMap> map;
            T forward_today{}, level{};
        };

        /// A function of the smile as one of T: its value, and its derivatives
        /// times what each input adds to its value.
        template <class T>
        T on_the_smile(const SmileMap::Value &v, const T &forward, const T &deviation, const SmileInputs<T> &in)
        {
            return T(v.value + v.forward * (forward - value_of(forward)) +
                     v.deviation * (deviation - value_of(deviation)) +
                     v.forward_today * (in.forward_today - value_of(in.forward_today)) +
                     v.level * (in.level - value_of(in.level)));
        }

        /// The option's undiscounted price given the simulated forward.
        template <class T>
        T undiscounted(const Fixed::Option &o, const SmileInputs<T> &in, const T &forward, const T &deviation)
        {
            if (!o.smile)
                return black(forward, o.strike, deviation, o.call);
            return on_the_smile(in.map->option(value_of(forward), value_of(deviation), value_of(in.forward_today),
                                               o.strike, o.call),
                                forward, deviation, in);
        }

        /// amount × exp(-G x): a cash flow seen from a date, given the state.
        template <class T>
        struct Bond
        {
            T amount, G;
        };

        /// What moves the spots of several assets together over one step
        /// (MultiAssetHullWhiteModel::transition), in T: A x A, lower
        /// triangular, row by row. With a second currency `foreign_loading`
        /// receives what the foreign rate's normal does to each asset's price.
        template <class T>
        std::vector<T> residual_factor(const Fixed &f, const Params<T> &p, const Model<T> &m,
                                       const std::vector<typename Model<T>::Transition> &own, Time s, Time t,
                                       Time horizon, std::vector<T> &foreign_loading)
        {
            using std::exp;
            using std::sqrt;
            const bool currency = !p.rho_foreign.empty();
            const std::size_t A = own.size();
            std::vector<T> L(A * A, T(0.0));
            L[0] = own[0].cholesky[5];
            if (A == 1)
                return L;
            // The bond of the numeraire in the covariance of two forwards:
            // the same for every pair, so recorded once.
            const auto volatility = [&](Time u)
            { return T(p.sigma_d * m.G_d(u, horizon)); };
            // One per piece of the step on which no asset's volatility changes.
            struct Piece
            {
                Time length;
                T bond, bond_squared;
                std::vector<const T *> sigma; ///< of each asset
                /// Of the foreign rate and of its bond; 0 without a currency.
                T rate_level, foreign_level;
            };
            // Those of the foreign rate and of the two bonds, for the same reason.
            const AssetParams<T> &fx = p.assets.front();
            const auto decayed = [&](Time u)
            { return T(exp(-fx.a_f * (t - u)) * fx.sigma_f); };
            const auto foreign_bond = [&](Time u)
            { return T(fx.sigma_f * m.G_f(u, horizon)); };
            std::vector<Time> cuts{s, t};
            for (const std::vector<Time> &ends : f.volatility_ends)
                for (std::size_t e = 0; e + 1 < ends.size(); ++e)
                    if (ends[e] > s && ends[e] < t)
                        cuts.push_back(ends[e]);
            std::sort(cuts.begin(), cuts.end());
            cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
            std::vector<Piece> pieces;
            for (std::size_t c = 0; c + 1 < cuts.size(); ++c)
            {
                const Time from = cuts[c], to = cuts[c + 1];
                Piece piece{to - from, gauss_legendre(from, to, volatility), gauss_legendre(from, to, [&](Time u)
                                                                                            {
                                               const T d = volatility(u);
                                               return T(d * d); }),
                            {},
                            T(0.0),
                            T(0.0)};
                for (std::size_t k = 0; k < A; ++k)
                {
                    const std::vector<Time> &ends = f.volatility_ends[k];
                    std::size_t e = 0;
                    while (e + 1 < ends.size() && ends[e] <= from)
                        ++e;
                    piece.sigma.push_back(&p.assets[k].sigma_s[e]);
                }
                pieces.push_back(std::move(piece));
            }
            // σ of asset k against one of the two levels, over the step.
            const auto times_sigma = [&pieces](const T &rho, std::size_t k, T Piece::*level)
            {
                T sum = rho * *pieces.front().sigma[k] * (pieces.front().*level);
                for (std::size_t q = 1; q < pieces.size(); ++q)
                    sum = sum + rho * *pieces[q].sigma[k] * (pieces[q].*level);
                return sum;
            };
            T rate_bond(0.0), foreign_product(0.0);
            if (currency)
            {
                for (std::size_t q = 0; q < pieces.size(); ++q)
                    pieces[q].rate_level = gauss_legendre(cuts[q], cuts[q + 1], decayed);
                rate_bond = gauss_legendre(s, t, [&](Time u)
                                           { return T(decayed(u) * volatility(u)); });
                for (std::size_t q = 0; q < pieces.size(); ++q)
                    pieces[q].foreign_level = gauss_legendre(cuts[q], cuts[q + 1], foreign_bond);
                foreign_product = gauss_legendre(s, t, [&](Time u)
                                                 { return T(foreign_bond(u) * volatility(u)); });
            }
            const std::size_t first_loading = foreign_loading.size();
            if (currency)
                foreign_loading.push_back(T(0.0)); // the exchange rate's is its own
            for (std::size_t k = 1; k < A; ++k)
            {
                const AssetParams<T> &b = p.assets[k];
                T variance = own[k].cholesky[5] * own[k].cholesky[5];
                T loading(0.0);
                if (currency)
                {
                    const T covariance = times_sigma(p.rho_foreign[k - 1], k, &Piece::rate_level) + fx.rho_df * rate_bond;
                    loading = (covariance - own[0].cholesky[1] * own[k].cholesky[3]) / own[0].cholesky[2];
                    variance = variance - loading * loading;
                    foreign_loading.push_back(loading);
                }
                for (std::size_t j = 0; j < k; ++j)
                {
                    const AssetParams<T> &a = p.assets[j];
                    const T &rho = p.rho_assets[pair_index(j, k)];
                    const auto covariance = [&](const Piece &piece)
                    {
                        const T &sa = *piece.sigma[j], &sb = *piece.sigma[k];
                        return T(rho * sa * sb * piece.length + (a.rho_ds * sa + b.rho_ds * sb) * piece.bond +
                                 piece.bond_squared);
                    };
                    T c = covariance(pieces.front());
                    for (std::size_t q = 1; q < pieces.size(); ++q)
                        c = c + covariance(pieces[q]);
                    c = c - own[j].cholesky[3] * own[k].cholesky[3];
                    if (currency)
                    {
                        if (j == 0)
                            c = c - times_sigma(p.rho_foreign[k - 1], k, &Piece::foreign_level) - fx.rho_df * foreign_product -
                                own[0].cholesky[4] * loading;
                        else
                            c = c - foreign_loading[first_loading + j] * loading;
                    }
                    for (std::size_t i = 0; i < j; ++i)
                        c = c - L[j * A + i] * L[k * A + i];
                    L[k * A + j] = c / L[j * A + j];
                    variance = variance - L[k * A + j] * L[k * A + j];
                }
                L[k * A + k] = sqrt(variance);
                if (!(value_of(L[k * A + k]) > 0.0))
                    throw InvalidInput("two-currency xVA risks: the covariance of a step is not positive "
                                       "definite");
            }
            return L;
        }

        /// Everything the paths read, as functions of the inputs: recorded
        /// before the mark in a differentiable run.
        template <class T>
        struct Setup
        {
            /// Per date.
            std::vector<T> weight_scale, G_d;
            /// Per date i and asset k, at i A + k.
            std::vector<typename Model<T>::Transition> steps;
            std::vector<T> spot_scale, G_f;
            /// Per date, A x A (residual_factor).
            std::vector<T> residual;
            /// Per date and asset, next to a second currency; empty otherwise.
            std::vector<T> foreign_loading;
            /// The flows after each date, as bonds seen from it:
            /// bonds_d[offset_d[i] + j] is flow first_d[i] + j.
            std::vector<Bond<T>> bonds_d, bonds_f;
            std::vector<std::size_t> offset_d, offset_f;

            /// Per option and date before its expiry: both bonds to the
            /// expiry and the deviation the forward still has to accumulate.
            struct OptionDate
            {
                Bond<T> domestic, foreign;
                T deviation;
            };
            std::vector<OptionDate> option_dates;
            std::vector<std::size_t> option_offset;
            std::vector<SmileInputs<T>> smiles; ///< one per option
            /// Per Fixed::early: its regressions' coefficients.
            std::vector<std::vector<T>> fitted;

            /// The swaps and swaptions of each currency.
            ProgramSetup<T> program_d, program_f;

            /// Per output, the weight of each reporting date.
            std::array<std::vector<T>, kXvaOutputs> weights;
            /// The collateral held today: the call on today's value.
            T held_today;
            AdjustmentSetup<T> adjustments; ///< when the run has some
        };

        /// A bond P(t, T) given the state: P(0, T) / P(0, t) e^{-½ G² y(t)} e^{-G x}.
        template <class T>
        Bond<T> bond_seen(Curve<T> &curve, const T &G, const T &y, Time t, Time maturity, Real amount)
        {
            using std::exp;
            return {T(amount * exp(curve.log_discount(maturity) - curve.log_discount(t) - 0.5 * G * G * y)), G};
        }

        /// What an option's European is read from at grid date t, before its
        /// expiry: `m` holds the domestic curve, `own` the asset's.
        template <class T>
        typename Setup<T>::OptionDate option_date(Model<T> &m, Model<T> &own, Time t, Time expiry)
        {
            using std::sqrt;
            return {bond_seen(m.domestic, m.G_d(t, expiry), m.y_d(t), t, expiry, 1.0),
                    bond_seen(own.foreign, own.G_f(t, expiry), own.y_f(t), t, expiry, 1.0),
                    T(sqrt(own.forward_variance(t, expiry)))};
        }

        /// `m` holds the domestic curve, `own` the asset's, `spot` its price today.
        template <class T>
        SmileInputs<T> smile_inputs(Model<T> &m, Model<T> &own, const T &spot, const Fixed::Option &o)
        {
            using std::exp;
            using std::log;
            using std::sqrt;
            if (!o.smile)
                return {};
            const T deviation = sqrt(own.forward_variance(0.0, o.expiry));
            return {smile_under(o.smile, value_of(deviation)),
                    T(spot * exp(own.foreign.log_discount(o.expiry) - m.domestic.log_discount(o.expiry))),
                    T(log(deviation))};
        }

        /// The spot an option is written on, at a date before its expiry (or
        /// at it, without `date`), when the simulated one is `spot`.
        template <class T>
        T payoff_spot(const typename Setup<T>::OptionDate *date, const Fixed::Option &o, const SmileInputs<T> &in,
                      const T &x_d, const T &x_f, const T &spot)
        {
            using std::exp;
            if (!o.smile)
                return spot;
            const T carry = date == nullptr ? T(1.0)
                                            : T(date->foreign.amount * exp(-date->foreign.G * x_f) /
                                                (date->domestic.amount * exp(-date->domestic.G * x_d)));
            const T deviation = date == nullptr ? T(0.0) : date->deviation, forward = spot * carry;
            return T(on_the_smile(in.map->expected_forward(value_of(forward), value_of(deviation),
                                                           value_of(in.forward_today)),
                                  forward, deviation, in) /
                     carry);
        }

        /// The European at that date, for one unit.
        template <class T>
        T european(const typename Setup<T>::OptionDate &date, const Fixed::Option &o, const SmileInputs<T> &in,
                   const T &x_d, const T &x_f, const T &spot)
        {
            using std::exp;
            const T domestic = date.domestic.amount * exp(-date.domestic.G * x_d);
            const T foreign = date.foreign.amount * exp(-date.foreign.G * x_f);
            const T forward = spot * foreign / domestic;
            return T(domestic * undiscounted(o, in, forward, date.deviation));
        }

        template <class T>
        void build(const Fixed &f, const Params<T> &p, Setup<T> &s)
        {
            using std::exp;
            using std::sqrt;
            const std::size_t n = f.times.size(), A = p.assets.size();
            // Not copied: a curve keeps references to its inputs.
            std::vector<std::unique_ptr<Model<T>>> models;
            for (std::size_t k = 0; k < A; ++k)
                models.push_back(std::make_unique<Model<T>>(f, p, k));
            // The rates' trades are on the domestic rate and, with a second
            // currency, on its own: the first model has both.
            Model<T> &m = *models.front();
            const Time horizon = f.times.back();

            Time previous = 0.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                const Time t = f.times[i];
                std::vector<typename Model<T>::Transition> own;
                for (const auto &model : models)
                    own.push_back(model->transition(previous, t, horizon));
                for (const T &x : residual_factor(f, p, m, own, previous, t, horizon, s.foreign_loading))
                    s.residual.push_back(x);
                s.steps.insert(s.steps.end(), own.begin(), own.end());
                const T y_d = m.y_d(t);
                std::vector<T> y_f, G_f, convexity_f, log_f; // one per asset
                for (const auto &model : models)
                    y_f.push_back(model->y_f(t));
                const T G_d = m.G_d(t, horizon);
                for (const auto &model : models)
                    G_f.push_back(model->G_f(t, horizon));
                const T convexity_d = 0.5 * G_d * G_d * y_d;
                for (std::size_t k = 0; k < A; ++k)
                    convexity_f.push_back(T(0.5 * G_f[k] * G_f[k] * y_f[k]));
                const T log_d = m.domestic.log_discount(t);
                for (const auto &model : models)
                    log_f.push_back(model->foreign.log_discount(t));
                // The discount weight P_d(0, T*) / P_d(t, T*), up to P_d(0, T*),
                // and the spot F(0, T*) e^z P_d(t, T*) / P_f(t, T*).
                s.weight_scale.push_back(T(exp(log_d + convexity_d)));
                for (std::size_t k = 0; k < A; ++k)
                    s.spot_scale.push_back(
                        T(p.assets[k].spot * exp(log_f[k] - log_d + convexity_f[k] - convexity_d)));
                s.G_d.push_back(G_d);
                s.G_f.insert(s.G_f.end(), G_f.begin(), G_f.end());

                s.offset_d.push_back(s.bonds_d.size());
                for (std::size_t j = f.first_d[i]; j < f.flows_d.size(); ++j)
                    s.bonds_d.push_back(bond_seen(m.domestic, m.G_d(t, f.flows_d[j].time), y_d, t, f.flows_d[j].time,
                                                  f.flows_d[j].amount));
                s.offset_f.push_back(s.bonds_f.size());
                for (std::size_t j = f.first_f[i]; j < f.flows_f.size(); ++j)
                    s.bonds_f.push_back(bond_seen(m.foreign, m.G_f(t, f.flows_f[j].time), y_f.front(), t, f.flows_f[j].time,
                                                  f.flows_f[j].amount));
                previous = t;
            }

            for (const Fixed::Option &o : f.options)
            {
                Model<T> &own = *models[o.asset];
                s.option_offset.push_back(s.option_dates.size());
                s.smiles.push_back(smile_inputs(m, own, p.assets[o.asset].spot, o));
                for (std::size_t i = 0; i < o.expiry_index; ++i)
                    s.option_dates.push_back(option_date(m, own, f.times[i], o.expiry));
            }
            for (const Fixed::Early &e : f.early)
                s.fitted.push_back(e.slopes.template coefficients<T>());

            RateSide<T> side_d{p.a_d, p.sigma_d, m.domestic}, side_f{p.assets.front().a_f, p.assets.front().sigma_f, m.foreign};
            build_program(f.program_d, side_d, s.program_d);
            build_program(f.program_f, side_f, s.program_f);

            push_default_and_funding_weights<T>(f, p, s);

            // The collateral held today is the call on today's value, in
            // domestic currency: every trade seen from today.
            s.held_today = T(0.0);
            T value(0.0);
            if (f.collateralised)
            {
                T foreign(0.0);
                for (const Fixed::Flow &flow : f.flows_d)
                    value += flow.amount * exp(m.domestic.log_discount(flow.time));
                for (const Fixed::Flow &flow : f.flows_f)
                    foreign += flow.amount * exp(m.foreign.log_discount(flow.time));
                for (std::size_t k = 0; k < f.options.size(); ++k)
                {
                    const Fixed::Option &o = f.options[k];
                    if (f.early_of[k] >= 0)
                    {
                        const Fixed::Early &e = f.early[static_cast<std::size_t>(f.early_of[k])];
                        if (e.exercised_today)
                        {
                            const T &spot = p.assets[o.asset].spot;
                            value += o.notional * (o.call ? T(spot - o.strike) : T(o.strike - spot));
                            continue;
                        }
                        value += o.notional * e.slopes.template value_today<T>(p.all());
                    }
                    Model<T> &own = *models[o.asset];
                    const T bond_d = exp(m.domestic.log_discount(o.expiry));
                    const T forward = p.assets[o.asset].spot * exp(own.foreign.log_discount(o.expiry)) / bond_d;
                    value += o.notional * bond_d *
                             undiscounted(o, s.smiles[k], forward, T(sqrt(own.forward_variance(0.0, o.expiry))));
                }
                value += program_value_today(f.program_d, s.program_d, side_d);
                foreign += program_value_today(f.program_f, s.program_f, side_f);
                value += p.assets.front().spot * foreign;
                s.held_today =
                    balance_after_call(T(0.0), variation_margin_required(value, f.plan.terms), f.plan.terms);
            }
            if (f.adjustments.any())
            {
                build_adjustments(f.adjustments, f, p, [&m](Time t)
                                  { return m.domestic.log_discount(t); }, value, s.adjustments);
                if (!f.adjustments.spot_unmargined.empty())
                    s.adjustments.spot_ratio = T(p.assets.front().spot / f.adjustments.spot);
            }
        }

        template <class T>
        struct Workspace
        {
            /// x_f and spot: the dates of asset 0, then those of asset 1, …
            std::vector<T> x_d, x_f, spot, value, flow, held;
            /// Per asset, along the path.
            std::vector<T> x, z;
            std::vector<Real> normal;
            std::vector<PhiloxGaussianSource> draw_f, draw_s;
            PathRows<T> rows; ///< of the adjustments that read more than these
            AdjustmentRows<T> amounts;

            Workspace(const Fixed &f, std::size_t A)
                : x_d(f.times.size()), x_f(f.times.size() * A), spot(f.times.size() * A), value(f.times.size()), flow(f.times.size()), held(f.times.size()), x(A), z(A), normal(A)
            {
                for (std::size_t k = 0; k < A; ++k)
                {
                    draw_f.emplace_back(f.seed ^ xva_streams::of_asset(xva_streams::kForeignStream, k));
                    draw_s.emplace_back(f.seed ^ xva_streams::of_asset(xva_streams::kFxStream, k));
                }
                if (f.adjustments.any())
                    rows.resize(f.adjustments);
            }
        };

        /**
         * The swaps and swaptions of one currency on one path, added to the
         * value (and to the cash flows) of the netting set: read on that
         * currency's rate, and, for the foreign one, converted at the spot of
         * each date. A swaption becomes its swap at the expiry on the paths
         * that exercise; the indicator is a ramp over [-width, width] of the
         * swap's value, in the swap's own currency (xva_risks.hpp).
         */
        template <class T>
        void add_program(const xva::ExposureProgram &prog, const ProgramSetup<T> &setup,
                         const std::vector<Real> &widths, const T *state, const T *spot, bool flows,
                         Workspace<T> &ws)
        {
            const xva::BasicProgramView<T> view = setup.view(prog);
            const int n = static_cast<int>(prog.dates);
            const auto add = [spot](T &to, int i, const T &amount)
            {
                if (spot != nullptr)
                    to += spot[i] * amount;
                else
                    to += amount;
            };
            for (std::size_t k = 0; k < prog.trades.size(); ++k)
            {
                const xva::ProgramTrade &trade = prog.trades[k];
                const Real q = trade.quantity;
                const int e = trade.expiry;
                if (e < 0)
                {
                    for (int i = 0; i < n; ++i)
                    {
                        add(ws.value[static_cast<std::size_t>(i)], i,
                            T(q * xva::program_linear_value(view, trade, i, state)));
                        if (flows)
                            add(ws.flow[static_cast<std::size_t>(i)], i,
                                T(q * xva::program_linear_cashflow(view, trade, i, state)));
                    }
                    continue;
                }
                for (int i = 0; i < e; ++i)
                    add(ws.value[static_cast<std::size_t>(i)], i,
                        T(q * xva::program_option_value(view, trade, i, state)));
                const T at_expiry = xva::program_linear_value(view, trade, e, state);
                const Real width = widths[k];
                const Real v = value_of(at_expiry);
                if (width > 0.0 ? v <= -width : !(v > 0.0))
                    continue;
                // Fully exercised, or on the ramp.
                const bool whole = !(width > 0.0) || v >= width;
                const T gate = whole ? T(1.0) : T(0.5 + at_expiry / (2.0 * width));
                add(ws.value[static_cast<std::size_t>(e)], e, T(q * gate * at_expiry));
                for (int i = e + 1; i < n; ++i)
                {
                    add(ws.value[static_cast<std::size_t>(i)], i,
                        T(q * gate * xva::program_linear_value(view, trade, i, state)));
                    if (flows)
                        add(ws.flow[static_cast<std::size_t>(i)], i,
                            T(q * gate * xva::program_linear_cashflow(view, trade, i, state)));
                }
            }
        }

        /// What the regressions of an early exercise read.
        template <class T>
        void early_regressors(const T &log_spot, Real strike, const T &x_d, const T &x_f, std::array<T, kStates> &z)
        {
            z[0] = log_spot - std::log(strike);
            z[1] = x_d;
            z[2] = x_f;
        }

        /**
         * An option exercised early on one path, added to the value (and to
         * the cash flows) of the netting set. Until it is exercised it is
         * worth its European and the premium regressed; exercised, it pays at
         * once and nothing is left. The indicator is a ramp over
         * [-width, width] of what exercising is worth above waiting.
         */
        template <class T>
        void add_early(const Fixed::Option &o, const Fixed::Early &e, const std::vector<T> &fitted,
                       const typename Setup<T>::OptionDate *dates, const SmileInputs<T> &in, const T *x_f,
                       const T *spot, bool flows, Workspace<T> &ws)
        {
            using std::log;
            const auto intrinsic = [&](std::size_t i)
            {
                const T s = payoff_spot<T>(i < o.expiry_index ? dates + i : nullptr, o, in, ws.x_d[i], x_f[i], spot[i]);
                return o.call ? T(s - o.strike) : T(o.strike - s);
            };
            T alive(1.0); // the part of the option still held
            std::array<T, kStates> z;
            for (std::size_t i = 0; i < o.expiry_index; ++i)
            {
                T waiting = european<T>(dates[i], o, in, ws.x_d[i], x_f[i], spot[i]);
                if (e.fit.fitted(i))
                {
                    early_regressors<T>(log(spot[i]), o.strike, ws.x_d[i], x_f[i], z);
                    waiting += xva::program_positive(e.fit.value(i, z.data(), fitted.data()));
                }
                if (e.exercisable[i])
                {
                    const T payoff = intrinsic(i);
                    const T gain = payoff - waiting;
                    const Real width = e.widths[i], v = value_of(gain);
                    const bool whole = width > 0.0 ? v >= width : v >= 0.0 && value_of(payoff) > 0.0;
                    if (whole || (width > 0.0 && v > -width))
                    {
                        const T part = whole ? alive : T(alive * (0.5 + gain / (2.0 * width)));
                        if (flows)
                            ws.flow[i] += o.notional * part * payoff;
                        if (whole)
                            return;
                        alive = alive - part;
                    }
                }
                ws.value[i] += o.notional * alive * waiting;
            }
            if (!flows)
                return;
            const T payoff = intrinsic(o.expiry_index);
            if (value_of(payoff) > 0.0)
                ws.flow[o.expiry_index] += o.notional * alive * payoff;
        }

        /// What a path of one asset's pilot reads.
        template <class T>
        struct PilotSetup
        {
            std::vector<typename Model<T>::Transition> steps;
            std::vector<T> log_spot_scale, weight_scale, G_d, G_f;
            std::vector<typename Setup<T>::OptionDate> dates;
            SmileInputs<T> smile;
        };

        /// `o`: an option on asset k, whose pilot it is.
        template <class T>
        PilotSetup<T> pilot_setup(const Fixed &f, const Params<T> &p, const Fixed::Option &o)
        {
            using std::exp;
            using std::log;
            Model<T> m(f, p, o.asset);
            const Time horizon = f.times.back();
            PilotSetup<T> s;
            s.smile = smile_inputs(m, m, p.assets[o.asset].spot, o);
            Time previous = 0.0;
            for (std::size_t i = 0; i < o.expiry_index; ++i)
            {
                const Time t = f.times[i];
                s.steps.push_back(m.transition(previous, t, horizon));
                const T G_d = m.G_d(t, horizon), G_f = m.G_f(t, horizon);
                const T convexity = 0.5 * G_d * G_d * m.y_d(t);
                const T log_d = m.domestic.log_discount(t);
                s.weight_scale.push_back(T(exp(log_d + convexity)));
                s.log_spot_scale.push_back(T(log(p.assets[o.asset].spot) + m.foreign.log_discount(t) - log_d +
                                             0.5 * G_f * G_f * m.y_f(t) - convexity));
                s.G_d.push_back(G_d);
                s.G_f.push_back(G_f);
                s.dates.push_back(option_date(m, m, t, o.expiry));
                previous = t;
            }
            return s;
        }

        /// One path of the pilot, for regression_slopes(): the paths of
        /// CrossCurrencyExposureEngine::fit_regressions and the targets of the
        /// fit, what an exercise is worth above the European.
        struct PilotReplay
        {
            const Fixed &f;
            const Fixed::Option &o;
            const Fixed::Early &e;

            template <class T>
            struct Space
            {
                std::vector<T> x_d, x_f, log_spot, phi;
                PhiloxGaussianSource draw_d, draw_f, draw_s;
            };
            template <class T>
            Space<T> workspace() const
            {
                const std::size_t n = o.expiry_index;
                const std::uint64_t seed = ~f.seed;
                return {std::vector<T>(n), std::vector<T>(n), std::vector<T>(n), {}, PhiloxGaussianSource(seed), PhiloxGaussianSource(seed ^ xva_streams::of_asset(xva_streams::kForeignStream, o.asset)), PhiloxGaussianSource(seed ^ xva_streams::of_asset(xva_streams::kFxStream, o.asset))};
            }

            template <class T>
            void operator()(const PilotSetup<T> &s, Space<T> &ws, std::size_t path, std::uint8_t *memo, bool decide,
                            Score<T> &score, std::vector<Real> *normal,
                            const std::vector<std::size_t> &normal_begin) const
            {
                using std::exp;
                const std::size_t n = o.expiry_index;
                ws.draw_d.set_path(path);
                ws.draw_f.set_path(path);
                ws.draw_s.set_path(path);
                T d(0.0), x(0.0), z(0.0);
                for (std::size_t i = 0; i < n; ++i)
                {
                    const typename Model<T>::Transition &step = s.steps[i];
                    const Real z0 = ws.draw_d.next(), z1 = ws.draw_f.next(), z2 = ws.draw_s.next();
                    d = step.decay[0] * d + step.drift[0] + step.cholesky[0] * z0;
                    x = step.decay[1] * x + step.drift[1] + step.cholesky[1] * z0 + step.cholesky[2] * z1;
                    z = z + step.drift[2] + step.cholesky[3] * z0 + step.cholesky[4] * z1 + step.cholesky[5] * z2;
                    ws.x_d[i] = d;
                    ws.x_f[i] = x;
                    ws.log_spot[i] = s.log_spot_scale[i] + z - s.G_d[i] * d + s.G_f[i] * x;
                }
                const auto deflator = [&](std::size_t i)
                { return T(s.weight_scale[i] * exp(s.G_d[i] * ws.x_d[i])); };
                T held(0.0); // deflated, above the European
                bool any = false;
                std::array<T, kStates> at;
                for (std::size_t i = n; i-- > 0;)
                {
                    early_regressors<T>(ws.log_spot[i], o.strike, ws.x_d[i], ws.x_f[i], at);
                    const bool fitted = e.fit.fitted(i);
                    if (decide)
                        memo[i] = fitted ? static_cast<std::uint8_t>(e.fit.bucket(i, value_of(at[0])) -
                                                                     e.fit.bucket_begin[i])
                                         : std::uint8_t{0};
                    if (fitted)
                        add_to_score(e.fit, e.fit.bucket_begin[i] + (memo[i] & kBucket), at.data(),
                                     any ? T(held / deflator(i)) : T(0.0), score, ws.phi, normal, normal_begin);
                    if (!e.exercisable[i] || (!decide && (memo[i] & kExercised) == 0))
                        continue;
                    const T spot = exp(ws.log_spot[i]);
                    const T own = payoff_spot<T>(&s.dates[i], o, s.smile, ws.x_d[i], ws.x_f[i], spot);
                    const T payoff = o.call ? T(own - o.strike) : T(o.strike - own);
                    if (decide && !(value_of(payoff) > 0.0))
                        continue;
                    const T waiting = european<T>(s.dates[i], o, s.smile, ws.x_d[i], ws.x_f[i], spot);
                    if (decide)
                    {
                        std::array<Real, kStates> levels;
                        for (std::size_t k = 0; k < kStates; ++k)
                            levels[k] = value_of(at[k]);
                        if (value_of(payoff) <
                            value_of(waiting) + std::max(e.fit.value(i, levels.data(), e.fit.beta.data()), 0.0))
                            continue;
                        memo[i] |= kExercised;
                    }
                    held = (payoff - waiting) * deflator(i);
                    any = true;
                }
                score.today += held;
            }
        };

        CollateralPlanView view_of(const Fixed &f)
        {
            CollateralPlanView v = view(f.plan);
            v.dates = static_cast<int>(f.times.size());
            return v;
        }

        /// One path: the three factors, the value of the netting set at every
        /// date, its cash flows when they are read, and the collateral.
        template <class T>
        void simulate_path(const Fixed &f, const Setup<T> &s, std::uint64_t path, Workspace<T> &ws)
        {
            using std::exp;
            const std::size_t n = f.times.size(), A = ws.x.size();
            const bool flows = f.flows();

            // The draws of the pricing engine, stream by stream.
            PhiloxGaussianSource draw_d(f.seed);
            draw_d.set_path(path);
            T d(0.0);
            for (std::size_t k = 0; k < A; ++k)
            {
                ws.draw_f[k].set_path(path);
                ws.draw_s[k].set_path(path);
                ws.x[k] = T(0.0);
                ws.z[k] = T(0.0);
            }
            for (std::size_t i = 0; i < n; ++i)
            {
                const typename Model<T>::Transition *step = s.steps.data() + i * A;
                const Real z0 = draw_d.next();
                d = step->decay[0] * d + step->drift[0] + step->cholesky[0] * z0;
                ws.x_d[i] = d;
                Real foreign_normal = 0.0;
                for (std::size_t k = 0; k < A; ++k, ++step)
                {
                    const Real z1 = ws.draw_f[k].next();
                    if (k == 0)
                        foreign_normal = z1;
                    ws.normal[k] = ws.draw_s[k].next();
                    T &x = ws.x[k], &z = ws.z[k];
                    x = step->decay[1] * x + step->drift[1] + step->cholesky[1] * z0 + step->cholesky[2] * z1;
                    const T *mix = s.residual.data() + (i * A + k) * A;
                    z = z + step->drift[2] + step->cholesky[3] * z0 + step->cholesky[4] * z1 + mix[0] * ws.normal[0];
                    for (std::size_t j = 1; j <= k; ++j)
                        z = z + mix[j] * ws.normal[j];
                    if (k > 0 && !s.foreign_loading.empty())
                        z = z + s.foreign_loading[i * A + k] * foreign_normal;
                    ws.x_f[k * n + i] = x;
                    ws.spot[k * n + i] = s.spot_scale[i * A + k] * exp(z - s.G_d[i] * d + s.G_f[i * A + k] * x);
                }
            }

            // The known flows: Σ c_d P_d(t, T) + S(t) Σ c_f P_f(t, T).
            for (std::size_t i = 0; i < n; ++i)
            {
                T domestic(0.0), foreign(0.0);
                const std::size_t count_d = f.flows_d.size() - f.first_d[i];
                const Bond<T> *b = s.bonds_d.data() + s.offset_d[i];
                for (std::size_t j = 0; j < count_d; ++j)
                    domestic = domestic + b[j].amount * exp(-b[j].G * ws.x_d[i]);
                const std::size_t count_f = f.flows_f.size() - f.first_f[i];
                b = s.bonds_f.data() + s.offset_f[i];
                for (std::size_t j = 0; j < count_f; ++j)
                    foreign = foreign + b[j].amount * exp(-b[j].G * ws.x_f[i]);
                ws.value[i] = count_f > 0 ? T(domestic + ws.spot[i] * foreign) : domestic;
                if (flows)
                    ws.flow[i] = f.paid_f[i] != 0.0 ? T(f.paid_d[i] + ws.spot[i] * f.paid_f[i]) : T(f.paid_d[i]);
            }

            // The options: Black on the forward of the path, until the expiry.
            for (std::size_t k = 0; k < f.options.size(); ++k)
            {
                const Fixed::Option &o = f.options[k];
                const typename Setup<T>::OptionDate *dates = s.option_dates.data() + s.option_offset[k];
                const T *x_f = ws.x_f.data() + o.asset * n, *spot = ws.spot.data() + o.asset * n;
                if (f.early_of[k] >= 0)
                {
                    const std::size_t e = static_cast<std::size_t>(f.early_of[k]);
                    add_early(o, f.early[e], s.fitted[e], dates, s.smiles[k], x_f, spot, flows, ws);
                    continue;
                }
                for (std::size_t i = 0; i < o.expiry_index; ++i)
                {
                    const T domestic = dates[i].domestic.amount * exp(-dates[i].domestic.G * ws.x_d[i]);
                    const T foreign = dates[i].foreign.amount * exp(-dates[i].foreign.G * x_f[i]);
                    const T forward = spot[i] * foreign / domestic;
                    ws.value[i] = ws.value[i] + o.notional * domestic * undiscounted(o, s.smiles[k], forward, dates[i].deviation);
                }
            }

            if (flows)
                for (std::size_t k = 0; k < f.options.size(); ++k)
                {
                    if (f.early_of[k] >= 0)
                        continue;
                    const Fixed::Option &o = f.options[k];
                    // Settled in cash at the expiry.
                    const std::size_t at = o.asset * n + o.expiry_index;
                    const T spot = payoff_spot<T>(nullptr, o, s.smiles[k], ws.x_d[o.expiry_index], ws.x_f[at],
                                                  ws.spot[at]);
                    const T payoff = o.call ? T(spot - o.strike) : T(o.strike - spot);
                    if (value_of(payoff) > 0.0)
                        ws.flow[o.expiry_index] += o.notional * payoff;
                }

            add_program(f.program_d, s.program_d, f.widths_d, ws.x_d.data(), static_cast<const T *>(nullptr), flows,
                        ws);
            add_program(f.program_f, s.program_f, f.widths_f, ws.x_f.data(), ws.spot.data(), flows, ws);

            if (f.collateralised)
                collateral_balances(view_of(f), ws.value.data(), ws.held.data(), s.held_today);
        }

        /// The discount weight of date i, D(t_i) in the simulation's measure.
        template <class T>
        T discount_weight(const Setup<T> &s, const Workspace<T> &ws, std::size_t i)
        {
            using std::exp;
            return s.weight_scale[i] * exp(s.G_d[i] * ws.x_d[i]);
        }

        /// The exposure of the simulated path at reporting date r, before any
        /// initial margin.
        template <class T>
        T exposure_at(const Fixed &f, const Setup<T> &s, const CollateralPlanView &plan, const Workspace<T> &ws,
                      std::size_t r)
        {
            if (!f.collateralised)
                return ws.value[static_cast<std::size_t>(f.plan.reporting[r])];
            return collateralised_value(plan, static_cast<int>(r), ws.value.data(), ws.flow.data(), ws.held.data(),
                                        s.held_today);
        }

        /// The simulated path as path_adjustments.hpp reads it.
        template <class T>
        void fill_rows(const Fixed &f, const Setup<T> &s, const Workspace<T> &ws, PathRows<T> &rows)
        {
            const CollateralPlanView plan = view_of(f);
            for (std::size_t i = 0; i < f.times.size(); ++i)
            {
                rows.value[i] = ws.value[i];
                if (f.flows())
                    rows.flow[i] = ws.flow[i];
                rows.weight[i] = discount_weight(s, ws, i);
            }
            for (std::size_t r = 0; r < f.plan.reporting.size(); ++r)
                rows.exposure[r] = exposure_at(f, s, plan, ws, r);
        }

        /// The adjustments of one path.
        template <class T>
        void evaluate_path(const Fixed &f, const Setup<T> &s, std::uint64_t path, Workspace<T> &ws,
                           std::array<T, kXvaOutputs> &out)
        {
            simulate_path(f, s, path, ws);
            if (f.adjustments.any())
            {
                fill_rows(f, s, ws, ws.rows);
                evaluate_adjustments(f.adjustments, s.adjustments, ws.rows, ws.amounts, out);
                return;
            }
            const CollateralPlanView plan = view_of(f);
            for (T &o : out)
                o = T(0.0);
            for (std::size_t r = 0; r < f.plan.reporting.size(); ++r)
            {
                const T v = discount_weight(s, ws, static_cast<std::size_t>(f.plan.reporting[r])) *
                            exposure_at(f, s, plan, ws, r);
                accumulate_outputs(v, r, s.weights, out);
            }
        }

        /// Solves what the adjustments hold, on the paths [first, first + count).
        void solve(Fixed &f, const Params<Real> &p, const ExposureSimulationSettings &settings,
                   const XvaRiskInputs &inputs, std::size_t first, std::size_t count, ThreadPool *pool)
        {
            if (!f.adjustments.solved())
                return;
            Setup<Real> setup;
            build(f, p, setup);
            Curve<Real> domestic(f.domestic, p.zero_d);
            SolveInputs in{inputs, first, count, settings.memory_limit_bytes, {}};
            for (const Time t : f.times)
                in.discount.push_back(std::exp(domestic.log_discount(t)));
            solve_adjustments(
                f.adjustments, in,
                [&]
                {
                    Setup<Real> now;
                    build(f, p, now);
                    return now.adjustments;
                },
                [&]() -> PathReader
                {
                    auto ws = std::make_shared<Workspace<Real>>(f, f.foreign.size());
                    return [&f, &setup, ws](std::size_t path, PathRows<Real> &rows)
                    {
                        simulate_path(f, setup, path, *ws);
                        fill_rows(f, setup, *ws, rows);
                    };
                },
                pool);
        }

        /// The flows of one currency, netted by payment date and sorted.
        std::vector<Fixed::Flow> netted(const std::map<Time, Real> &by_time)
        {
            std::vector<Fixed::Flow> out;
            for (const auto &[time, amount] : by_time)
                out.push_back({time, amount});
            return out;
        }

        /// For each grid date, the first flow strictly after it.
        std::vector<std::size_t> first_after(const std::vector<Time> &times, const std::vector<Fixed::Flow> &flows)
        {
            std::vector<std::size_t> out;
            std::size_t j = 0;
            for (const Time t : times)
            {
                while (j < flows.size() && flows[j].time <= t + kTimeEps)
                    ++j;
                out.push_back(j);
            }
            return out;
        }

        std::size_t grid_index(const std::vector<Time> &grid, Time t)
        {
            const auto at = std::lower_bound(grid.begin(), grid.end(), t - kTimeEps);
            if (at == grid.end() || std::abs(*at - t) > kTimeEps)
                throw InvalidInput("two-currency xVA risks: an expiry is not on the grid");
            return static_cast<std::size_t>(at - grid.begin());
        }
    } // namespace

    struct CrossCurrencyExposureEngine::RiskRun
    {
        Fixed fixed;
        Params<Real> params;
        std::vector<XvaRiskFactor> factors;
        std::vector<Time> tenors;
        std::vector<std::string> labels;
        std::vector<std::array<std::size_t, 2>> assets;
        std::shared_ptr<HeldRegressions> kept;
        double fit_seconds = 0.0;
    };

    void CrossCurrencyExposureEngine::prepare_risk_run(ExposureSimulationSettings &settings,
                                                       const XvaRiskInputs &inputs, RiskRun &run, bool slopes,
                                                       ThreadPool *pool)
    {
        if (trades_.empty())
            throw InvalidInput("two-currency engine: no trade");
        if (settings.paths == 0)
            throw InvalidInput("two-currency engine: the number of paths must be > 0");
        if (settings.jump_at_default)
            throw InvalidInput("xVA risks: the sensitivities do not cover a jump at default");
        if (settings.historical || settings.historical_currencies)
            throw InvalidInput("xVA risks: adjustments are prices and need the pricing measure");
        if (!(inputs.lgd_counterparty >= 0.0 && inputs.lgd_counterparty <= 1.0) ||
            !(inputs.lgd_own >= 0.0 && inputs.lgd_own <= 1.0))
            throw InvalidInput("xVA risks: loss given default must be in [0, 1]");
        if (!std::isfinite(inputs.borrowing_spread) || !std::isfinite(inputs.lending_spread))
            throw InvalidInput("xVA risks: the funding spreads must be finite");
        if (!(inputs.exercise_smoothing >= 0.0))
            throw InvalidInput("xVA risks: the exercise smoothing must be >= 0");
        if (!model_.domestic().single_curve() || !model_.foreign().single_curve())
            throw InvalidInput("two-currency xVA risks: the sensitivities are computed under one curve per "
                               "currency; one of them has a projection curve of its own");
        if (inputs.csa)
        {
            inputs.csa->validate();
            settings.grid.margin_period_of_risk = inputs.csa->margin_period_of_risk;
        }

        // Before any pilot is drawn. What is left is read on the exposure dates
        // alone: they are the dates of the pilot.
        for (std::size_t k = 0; k < trades_.size(); ++k)
            if (trades_[k].value->needs_pilot() && !trades_[k].value->early_exercise())
                throw InvalidInput("two-currency xVA risks: trade " + std::to_string(k) + " is " +
                                   trades_[k].value->name() +
                                   ", valued by regression: it has no formula on a path to "
                                   "differentiate, and its sensitivities are not computed");

        Fixed &f = run.fixed;
        f.times = grid(settings.grid);
        f.seed = settings.seed;
        for (const Trade &trade : trades_)
            trade.value->bind(f.times);
        const auto fitting = std::chrono::steady_clock::now();
        const std::size_t pilot = fit_regressions(settings, f.times, f.times, pool);
        if (pilot > 0)
            run.fit_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - fitting).count();

        // The netting set in flat terms, quantities included. A rate trade
        // of one currency gives the one-currency engine's own terms, which
        // need the grid.
        std::map<Time, Real> by_time_d, by_time_f;
        xva::TwoFactorTerms terms;
        Real value_today = 0.0;
        for (std::size_t k = 0; k < trades_.size(); ++k)
        {
            const Real q = trades_[k].quantity;
            value_today += q * trades_[k].value->value_today();
            const std::size_t flows_d = terms.domestic.size(), flows_f = terms.foreign.size();
            const std::size_t options = terms.options.size(), early = terms.early.size();
            const std::size_t rate_d = terms.domestic_program.trades.size();
            const std::size_t rate_f = terms.foreign_program.trades.size();
            if (!trades_[k].value->describe(terms))
                throw InvalidInput("two-currency xVA risks: trade " + std::to_string(k) +
                                   " has no closed form; its sensitivities are not computed");
            for (std::size_t j = flows_d; j < terms.domestic.size(); ++j)
                by_time_d[terms.domestic[j].time] += q * terms.domestic[j].amount;
            for (std::size_t j = flows_f; j < terms.foreign.size(); ++j)
                by_time_f[terms.foreign[j].time] += q * terms.foreign[j].amount;
            for (std::size_t j = options; j < terms.options.size(); ++j)
            {
                const auto &o = terms.options[j];
                f.options.push_back({o.strike, o.expiry, o.call, q * o.notional, grid_index(f.times, o.expiry),
                                     trades_[k].asset, o.smile});
                f.early_of.push_back(-1);
            }
            for (std::size_t j = early; j < terms.early.size(); ++j)
            {
                const auto &e = terms.early[j];
                f.early_of.push_back(static_cast<int>(f.early.size()));
                Fixed::Early &to = f.early.emplace_back();
                to.option = f.options.size();
                f.options.push_back({e.terms.strike, e.terms.expiry, e.terms.call, q * e.terms.notional,
                                     grid_index(f.times, e.terms.expiry), trades_[k].asset, e.terms.smile});
                to.exercisable = e.exercisable;
                to.exercised_today = e.exercised_today;
                to.fit.regressors = e.foreign_moves ? 3 : 2;
                for (const BucketedRegression &r : e.premium)
                    to.fit.add(r);
                to.slopes.today = e.premium_today;
            }
            for (std::size_t j = rate_d; j < terms.domestic_program.trades.size(); ++j)
                terms.domestic_program.trades[j].quantity = q;
            for (std::size_t j = rate_f; j < terms.foreign_program.trades.size(); ++j)
                terms.foreign_program.trades[j].quantity = q;
        }
        f.program_d = std::move(terms.domestic_program);
        f.program_f = std::move(terms.foreign_program);
        // A program without a trade has no grid of its own.
        f.program_d.dates = f.program_f.dates = f.times.size();
        f.flows_d = netted(by_time_d);
        f.flows_f = netted(by_time_f);
        f.first_d = first_after(f.times, f.flows_d);
        f.first_f = first_after(f.times, f.flows_f);
        const auto paid = [&f](const std::vector<Fixed::Flow> &flows)
        {
            std::vector<Real> out(f.times.size(), 0.0);
            for (const Fixed::Flow &flow : flows)
                out[grid_index(f.times, flow.time)] += flow.amount;
            return out;
        };
        f.paid_d = paid(f.flows_d);
        f.paid_f = paid(f.flows_f);

        f.collateralised = inputs.csa.has_value();
        if (inputs.csa)
            f.plan = collateral_plan(f.times, *inputs.csa, value_today, inputs.cashflows);
        else
        {
            f.plan.reporting.resize(f.times.size());
            std::iota(f.plan.reporting.begin(), f.plan.reporting.end(), 0);
        }

        // The inputs, in the order they are reported in.
        Params<Real> &p = run.params;
        std::array<std::size_t, 2> owner{0, 0};
        const auto add = [&run, &owner](XvaRiskFactor factor, Time tenor, std::string label)
        {
            run.factors.push_back(factor);
            run.tenors.push_back(tenor);
            run.labels.push_back(std::move(label));
            run.assets.push_back(owner);
        };
        const auto zero_rates = [&add](const DiscountCurve &curve, CurveShape &shape, std::vector<Real> &zero,
                                       XvaRiskFactor factor, const std::string &who)
        {
            shape.pillar_times = curve.pillar_times();
            shape.flat_forward = curve.extrapolation() == CurveExtrapolation::FlatForward;
            if (shape.pillar_times.empty())
            {
                zero.push_back(-std::log(curve.discount(1.0)));
                add(factor, 0.0, who + " zero rate, flat curve");
                return;
            }
            for (std::size_t k = 0; k < shape.pillar_times.size(); ++k)
            {
                zero.push_back(-std::log(curve.pillar_discount_factors()[k]) / shape.pillar_times[k]);
                add(factor, shape.pillar_times[k], who + " zero rate " + years(shape.pillar_times[k]));
            }
        };
        const HullWhiteCurveModel &domestic = model_.domestic();
        zero_rates(domestic.discount(), f.domestic, p.zero_d, XvaRiskFactor::ZeroRate, "domestic");
        p.a_d = domestic.mean_reversion();
        p.sigma_d = domestic.sigma();
        f.foreign.resize(assets());
        f.volatility_ends.resize(assets());
        p.assets.resize(assets());
        const auto asset_inputs = [&](std::size_t k)
        {
            const CrossCurrencyHullWhiteModel &model = asset(k);
            AssetParams<Real> &q = p.assets[k];
            zero_rates(model.foreign().discount(), f.foreign[k], q.zero_f, XvaRiskFactor::ForeignZeroRate, "foreign");
            q.a_f = model.foreign().mean_reversion();
            q.sigma_f = model.foreign().sigma();
            q.spot = model.spot();
            q.sigma_s = model.spot_volatility().values();
            f.volatility_ends[k] = model.spot_volatility().ends();
            q.rho_df = model.correlations().domestic_foreign;
            q.rho_ds = model.correlations().domestic_fx;
            q.rho_fs = model.correlations().foreign_fx;
        };
        // One input per period of a spot's volatility, its tenor the end of
        // the period.
        const auto spot_volatility = [&](std::size_t k)
        {
            const SpotVolatility &volatility = asset(k).spot_volatility();
            for (const Time end : volatility.ends())
                if (volatility.constant())
                    add(XvaRiskFactor::SpotVolatility, 0.0, "spot volatility");
                else
                    add(XvaRiskFactor::SpotVolatility, end, "spot volatility until " + years(end));
        };
        // In the order of Params::all().
        asset_inputs(0);
        add(XvaRiskFactor::MeanReversion, 0.0, "domestic Hull-White mean reversion");
        add(XvaRiskFactor::Sigma, 0.0, "domestic Hull-White volatility");
        add(XvaRiskFactor::ForeignMeanReversion, 0.0, "foreign Hull-White mean reversion");
        add(XvaRiskFactor::ForeignSigma, 0.0, "foreign Hull-White volatility");
        add(XvaRiskFactor::Spot, 0.0, "spot");
        spot_volatility(0);
        add(XvaRiskFactor::CorrelationDomesticForeign, 0.0, "correlation of the two rates");
        add(XvaRiskFactor::CorrelationDomesticSpot, 0.0, "correlation of the domestic rate and the spot");
        add(XvaRiskFactor::CorrelationForeignSpot, 0.0, "correlation of the foreign rate and the spot");
        for (std::size_t k = 1; k < assets(); ++k)
        {
            owner = {k, k};
            asset_inputs(k);
            add(XvaRiskFactor::Spot, 0.0, "spot");
            spot_volatility(k);
            add(XvaRiskFactor::CorrelationDomesticSpot, 0.0, "correlation of the domestic rate and the spot");
        }
        for (std::size_t k = 1; k < assets(); ++k)
            for (std::size_t j = 0; j < k; ++j)
            {
                owner = {j, k};
                p.rho_assets.push_back(assets_->correlation(j, k));
                add(XvaRiskFactor::CorrelationOfAssets, 0.0, "correlation of two assets");
            }
        if (assets_ != nullptr && assets_->has_currency())
            for (std::size_t k = 1; k < assets(); ++k)
            {
                owner = {k, k};
                p.rho_foreign.push_back(assets_->foreign_rate_correlation(k));
                add(XvaRiskFactor::CorrelationForeignSpot, 0.0, "correlation of the foreign rate and the spot");
            }
        owner = {0, 0};
        add_credit_and_funding(add, inputs, f, p);
        f.adjustments = plan_adjustments(inputs, f.times, f.plan, std::vector<int>(trades_.size(), -1), {});
        f.adjustments.spot = asset(0).spot();
        add_extra_inputs(add, inputs, f.adjustments, p.extra);

        // How the fitted premiums move with the inputs of the paths: the pilot
        // again.
        if (!f.early.empty())
        {
            const HeldRegressions *held = inputs.regressions.get();
            if (held != nullptr && held->trades.size() != f.early.size())
                throw InvalidInput("xVA risks: the regressions held are another netting set's");
            if (inputs.keep_regressions)
            {
                run.kept = std::make_shared<HeldRegressions>();
                run.kept->trades.resize(f.early.size());
            }
            for (std::size_t c = 0; c < f.early.size(); ++c)
            {
                Fixed::Early &e = f.early[c];
                const Fixed::Option &o = f.options[e.option];
                const HeldRegression *from = held != nullptr ? &held->trades[c] : nullptr;
                if (from != nullptr)
                {
                    if (from->fit.dates() != e.fit.dates() || from->memo.size() != pilot * e.fit.dates())
                        throw InvalidInput("xVA risks: the regressions held are another run's");
                    e.fit = from->fit;
                }
                const Real today = e.slopes.today;
                e.slopes.beta = e.fit.beta;
                if (!slopes && from == nullptr && run.kept == nullptr)
                    continue;
                const std::vector<std::size_t> moving = slopes ? p.of_asset(o.asset) : std::vector<std::size_t>{};
                std::vector<PilotSetup<Direction>> tangents;
                for (std::size_t first = 0; first < moving.size(); first += kDirections)
                {
                    Params<Direction> q = p.as<Direction>();
                    const std::vector<const Direction *> leaves = q.all();
                    for (std::size_t j = first; j < std::min(moving.size(), first + kDirections); ++j)
                        const_cast<Direction *>(leaves[moving[j]])->d[j - first] = 1.0;
                    tangents.push_back(pilot_setup(f, q, o));
                }
                e.slopes = regression_slopes(e.fit, today, moving, pilot, pilot_setup(f, p, o), tangents,
                                             PilotReplay{f, o, e}, pool, from,
                                             run.kept ? &run.kept->trades[c] : nullptr);
            }
        }

        // The ramp of each swaption: a fraction of the standard deviation of
        // its swap's value at the expiry, |dV/dx| sd(x) at the mean state of
        // its own rate, in its own currency.
        const std::size_t count_d = f.program_d.trades.size(), count_f = f.program_f.trades.size();
        std::size_t early_dates = 0;
        for (Fixed::Early &e : f.early)
        {
            e.widths.assign(e.exercisable.size(), 0.0);
            early_dates += e.widths.size();
        }
        if (!inputs.smoothing_widths.empty())
        {
            if (inputs.smoothing_widths.size() != count_d + count_f + early_dates)
                throw InvalidInput("xVA risks: one smoothing width per rate trade is needed, then one per date up "
                                   "to the expiry of each option exercised early");
            f.widths_d.assign(inputs.smoothing_widths.begin(),
                              inputs.smoothing_widths.begin() + static_cast<std::ptrdiff_t>(count_d));
            auto from = inputs.smoothing_widths.begin() + static_cast<std::ptrdiff_t>(count_d);
            f.widths_f.assign(from, from + static_cast<std::ptrdiff_t>(count_f));
            from += static_cast<std::ptrdiff_t>(count_f);
            for (Fixed::Early &e : f.early)
                for (Real &w : e.widths)
                    w = *from++;
            return;
        }
        f.widths_d.assign(count_d, 0.0);
        f.widths_f.assign(count_f, 0.0);
        if (!(inputs.exercise_smoothing > 0.0) || count_d + count_f + early_dates == 0)
            return;
        Setup<Real> setup;
        build(f, p, setup);
        const auto ramps = [&](const xva::ExposureProgram &prog, const ProgramSetup<Real> &coefficients,
                               bool foreign_side, std::vector<Real> &widths)
        {
            // Mean and deviation of that rate's state at each date, under
            // the measure of the simulation.
            std::vector<Real> mean(f.times.size()), sd(f.times.size());
            Real mu = 0.0, variance = 0.0;
            for (std::size_t i = 0; i < f.times.size(); ++i)
            {
                const auto &step = setup.steps[i * p.assets.size()];
                const std::size_t side = foreign_side ? 1 : 0;
                const Real noise = foreign_side ? step.cholesky[1] * step.cholesky[1] +
                                                      step.cholesky[2] * step.cholesky[2]
                                                : step.cholesky[0] * step.cholesky[0];
                mu = step.decay[side] * mu + step.drift[side];
                variance = step.decay[side] * step.decay[side] * variance + noise;
                mean[i] = mu;
                sd[i] = std::sqrt(variance);
            }
            for (std::size_t k = 0; k < prog.trades.size(); ++k)
            {
                const xva::ProgramTrade &trade = prog.trades[k];
                if (trade.expiry < 0)
                    continue;
                const std::size_t e = static_cast<std::size_t>(trade.expiry);
                const xva::ProgramDate &date = prog.date_records[static_cast<std::size_t>(trade.date_begin) + e];
                Real slope = 0.0;
                for (int j = date.exp_begin; j < date.exp_end; ++j)
                {
                    const auto &b = coefficients.exps[static_cast<std::size_t>(j)];
                    slope -= b.G * b.amount * std::exp(-b.G * mean[e]);
                }
                widths[k] = inputs.exercise_smoothing * std::abs(slope) * sd[e];
            }
        };
        ramps(f.program_d, setup.program_d, false, f.widths_d);
        ramps(f.program_f, setup.program_f, true, f.widths_f);

        // The ramp of an early exercise, in ln S at the mean of the rates.
        const std::size_t A = p.assets.size();
        for (std::size_t c = 0; c < f.early.size(); ++c)
        {
            Fixed::Early &e = f.early[c];
            const Fixed::Option &o = f.options[e.option];
            const typename Setup<Real>::OptionDate *dates = setup.option_dates.data() + setup.option_offset[e.option];
            // The law of (x_d, x_f, z) of the asset, date by date.
            std::array<Real, 3> mean{};
            std::array<std::array<Real, 3>, 3> covariance{};
            for (std::size_t i = 0; i < o.expiry_index; ++i)
            {
                const auto &step = setup.steps[i * A + o.asset];
                const std::array<Real, 3> decay{step.decay[0], step.decay[1], 1.0};
                const auto &l = step.cholesky;
                // The last factor's own row, whatever moves it.
                const Real rows[3][3] = {{l[0], 0.0, 0.0}, {l[1], l[2], 0.0}, {l[3], l[4], l[5]}};
                for (std::size_t j = 0; j < 3; ++j)
                {
                    mean[j] = decay[j] * mean[j] + step.drift[j];
                    for (std::size_t k = 0; k < 3; ++k)
                    {
                        covariance[j][k] *= decay[j] * decay[k];
                        for (std::size_t r = 0; r < 3; ++r)
                            covariance[j][k] += rows[j][r] * rows[k][r];
                    }
                }
                if (!e.exercisable[i])
                    continue;
                const std::array<Real, 3> slope{-setup.G_d[i], setup.G_f[i * A + o.asset], 1.0};
                Real centre = std::log(setup.spot_scale[i * A + o.asset]), variance = 0.0;
                for (std::size_t j = 0; j < 3; ++j)
                {
                    centre += slope[j] * mean[j];
                    for (std::size_t k = 0; k < 3; ++k)
                        variance += slope[j] * slope[k] * covariance[j][k];
                }
                const auto gain = [&](Real log_spot)
                {
                    const Real spot = std::exp(log_spot);
                    const Real own = payoff_spot<Real>(dates + i, o, setup.smiles[e.option], mean[0], mean[1], spot);
                    std::array<Real, kStates> z;
                    early_regressors<Real>(log_spot, o.strike, mean[0], mean[1], z);
                    return (o.call ? own - o.strike : o.strike - own) -
                           european<Real>(dates[i], o, setup.smiles[e.option], mean[0], mean[1], spot) -
                           std::max(e.fit.value(i, z.data(), e.slopes.beta.data()), 0.0);
                };
                e.widths[i] = ramp_width(gain, centre, std::sqrt(variance), inputs.exercise_smoothing);
            }
        }
    }

    XvaValues CrossCurrencyExposureEngine::xva_values(ExposureSimulationSettings settings,
                                                      const XvaRiskInputs &inputs, ThreadPool *pool)
    {
        RiskRun run;
        const auto started = std::chrono::steady_clock::now();
        prepare_risk_run(settings, inputs, run, false, pool);
        const double prepared = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        solve(run.fixed, run.params, settings, inputs, 0, settings.paths, pool);
        const Fixed &f = run.fixed;
        Setup<Real> setup;
        build(f, run.params, setup);

        XvaValues result = xva_values_over_batches(
            settings.paths, pool, [&f]
            { return Workspace<Real>(f, f.foreign.size()); },
            [&](Workspace<Real> &ws, std::size_t path, std::array<Real, kXvaOutputs> &out)
            { evaluate_path(f, setup, path, ws, out); });
        result.smoothing_widths = f.all_widths();
        result.regressions = run.kept;
        result.fit_seconds = run.fit_seconds;
        result.replay_seconds = f.early.empty() ? 0.0 : prepared - run.fit_seconds;
        return result;
    }

    XvaRisks CrossCurrencyExposureEngine::xva_risks(ExposureSimulationSettings settings,
                                                    const XvaRiskInputs &inputs, ThreadPool *pool)
    {
        RiskRun run;
        const auto started = std::chrono::steady_clock::now();
        prepare_risk_run(settings, inputs, run, inputs.move_regressions, pool);
        const double prepared = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        solve(run.fixed, run.params, settings, inputs, 0, settings.paths, pool);
        const Fixed &f = run.fixed;
        const auto adjoint = [&](std::size_t paths)
        {
            return xva_risks_over_batches<Params<Number>, Setup<Number>>(
                paths, pool, run.params.all(),
                [&](Params<Number> &q, Setup<Number> &setup)
                {
                    // The inputs are the leaves, in the order of Params::all();
                    // the set-up is recorded once, before the mark.
                    q = run.params.as<Number>();
                    build(f, q, setup);
                    return std::make_unique<Workspace<Number>>(f, f.foreign.size());
                },
                [&f](const Setup<Number> &setup, std::size_t path, Workspace<Number> &ws,
                     std::array<Number, kXvaOutputs> &out)
                { evaluate_path(f, setup, path, ws, out); },
                [&f](const Setup<Number> &setup, std::size_t output, Real *risks)
                {
                    for (std::size_t c = 0; c < f.early.size(); ++c)
                        f.early[c].slopes.chain([&](std::size_t j)
                                                { return const_cast<Number &>(setup.fitted[c][j]).adjoint(output); },
                                                risks);
                },
                f.adjustments.outputs());
        };
        XvaRisks result = adjoint(settings.paths);
        result.smoothing_widths = f.all_widths();
        result.regressions = run.kept;
        result.fit_seconds = run.fit_seconds;
        result.replay_seconds = f.early.empty() ? 0.0 : prepared - run.fit_seconds;
        result.factors = run.factors;
        result.tenors = run.tenors;
        result.labels = run.labels;
        result.assets = run.assets;
        add_noise_of_solving(
            run.fixed.adjustments, result,
            [&](std::size_t first, std::size_t count)
            { solve(run.fixed, run.params, settings, inputs, first, count, pool); }, adjoint);
        result.currency_and_shares = assets_ != nullptr && assets_->has_currency();
        return result;
    }

} // namespace quantModeling
