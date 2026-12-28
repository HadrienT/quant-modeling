#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"

#include "adjoint_support.hpp"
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

        /// The second currency, or one asset: its curve (or yield) and rate
        /// model, its spot, and its correlations with the domestic rate.
        template <class T>
        struct AssetParams
        {
            std::vector<T> zero_f;
            T a_f, sigma_f;
            T spot, sigma_s;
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

            /// Every input in the order of XvaRisks::factors.
            std::vector<const T *> all() const
            {
                std::vector<const T *> out;
                for (const T &z : zero_d)
                    out.push_back(&z);
                const AssetParams<T> &first = assets.front();
                for (const T &z : first.zero_f)
                    out.push_back(&z);
                for (const T *x : {&a_d, &sigma_d, &first.a_f, &first.sigma_f, &first.spot, &first.sigma_s,
                                   &first.rho_df, &first.rho_ds, &first.rho_fs})
                    out.push_back(x);
                // The rate that stands for a yield does not move: it has
                // no inputs of its own worth a line per asset.
                for (std::size_t k = 1; k < assets.size(); ++k)
                    for (const T *x : {&assets[k].zero_f.front(), &assets[k].spot, &assets[k].sigma_s,
                                       &assets[k].rho_ds})
                        out.push_back(x);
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
                return out;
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
            };
            std::vector<Option> options;

            /// The swaps and swaptions of each currency, and the half-width
            /// of the ramp of each one that is an option (0 otherwise).
            xva::ExposureProgram program_d, program_f;
            std::vector<Real> widths_d, widths_f;

            /// The known flows paid at each date, per currency.
            std::vector<Real> paid_d, paid_f;
            bool collateralised = false;
            /// Its `reporting` is always filled; the rest only under a CSA.
            CollateralPlan plan;

            bool flows() const { return collateralised && plan.needs_cashflows(); }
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
                : p_(params), q_(params.assets[asset]), domestic(fixed.domestic, params.zero_d), foreign(fixed.foreign[asset], q_.zero_f)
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

            /// σ_F(u)² of the forward to T: the squared norm of its volatility.
            T forward_variance_rate(Time u, Time T_) const
            {
                const T &s = q_.sigma_s;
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
                    variance = variance + gauss_legendre(t + (T_ - t) * k / pieces, t + (T_ - t) * (k + 1) / pieces,
                                                         [this, T_](Time u)
                                                         { return forward_variance_rate(u, T_); });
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
                const T &ad = p_.a_d, &af = q_.a_f, &sd = p_.sigma_d, &sf = q_.sigma_f, &ss = q_.sigma_s;
                const T &rdf = q_.rho_df, &rds = q_.rho_ds, &rfs = q_.rho_fs;
                const HullWhiteTransition<T> dom = hull_white_transition(ad, sd, s, t, horizon);
                const Time d = t - s;

                Transition out;
                out.decay = {dom.decay, T(exp(-af * d))};
                out.drift[0] = dom.drift;
                out.drift[1] = gauss_legendre(s, t,
                                              [&](Time u)
                                              {
                                                  return T(exp(-af * (t - u)) *
                                                           (y_f(u) - rfs * sf * ss - rdf * sf * sd * G_d(u, horizon)));
                                              });
                const T variance_z = gauss_legendre(s, t,
                                                    [&](Time u)
                                                    { return forward_variance_rate(u, horizon); });
                out.drift[2] = T(-0.5 * variance_z);

                const T c00 = dom.variance;
                const T c11 = sf * sf * (-expm1_of(T(-2.0 * af * d))) / (2.0 * af);
                const T sum = ad + af;
                const T c01 = rdf * sd * sf * (-expm1_of(T(-sum * d))) / sum;
                const T c02 = gauss_legendre(s, t,
                                             [&](Time u)
                                             {
                                                 return T(exp(-ad * (t - u)) * sd *
                                                          (rds * ss - rdf * sf * G_f(u, horizon) +
                                                           sd * G_d(u, horizon)));
                                             });
                const T c12 = gauss_legendre(s, t,
                                             [&](Time u)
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
        std::vector<T> residual_factor(const Params<T> &p, const Model<T> &m,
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
            const T bond = gauss_legendre(s, t, volatility);
            const T bond_squared = gauss_legendre(s, t,
                                                  [&](Time u)
                                                  {
                                                      const T d = volatility(u);
                                                      return T(d * d);
                                                  });
            // Those of the foreign rate and of the two bonds, for the same reason.
            const AssetParams<T> &fx = p.assets.front();
            const auto decayed = [&](Time u)
            { return T(exp(-fx.a_f * (t - u)) * fx.sigma_f); };
            const auto foreign_bond = [&](Time u)
            { return T(fx.sigma_f * m.G_f(u, horizon)); };
            T rate_level(0.0), rate_bond(0.0), foreign_level(0.0), foreign_product(0.0);
            if (currency)
            {
                rate_level = gauss_legendre(s, t, decayed);
                rate_bond = gauss_legendre(s, t, [&](Time u)
                                           { return T(decayed(u) * volatility(u)); });
                foreign_level = gauss_legendre(s, t, foreign_bond);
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
                    const T covariance = p.rho_foreign[k - 1] * b.sigma_s * rate_level + fx.rho_df * rate_bond;
                    loading = (covariance - own[0].cholesky[1] * own[k].cholesky[3]) / own[0].cholesky[2];
                    variance = variance - loading * loading;
                    foreign_loading.push_back(loading);
                }
                for (std::size_t j = 0; j < k; ++j)
                {
                    const AssetParams<T> &a = p.assets[j];
                    T c = p.rho_assets[pair_index(j, k)] * a.sigma_s * b.sigma_s * (t - s) +
                          (a.rho_ds * a.sigma_s + b.rho_ds * b.sigma_s) * bond + bond_squared -
                          own[j].cholesky[3] * own[k].cholesky[3];
                    if (currency)
                    {
                        if (j == 0)
                            c = c - p.rho_foreign[k - 1] * b.sigma_s * foreign_level - fx.rho_df * foreign_product -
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

            /// The swaps and swaptions of each currency.
            ProgramSetup<T> program_d, program_f;

            /// Per output, the weight of each reporting date.
            std::array<std::vector<T>, kXvaOutputs> weights;
            /// The collateral held today: the call on today's value.
            T held_today;
        };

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

            // A bond P(t, T) given the state: P(0, T) / P(0, t) e^{-½ G² y(t)} e^{-G x}.
            const auto bond = [&](Curve<T> &curve, const T &G, const T &y, Time t, Time maturity, Real amount)
            {
                return Bond<T>{
                    T(amount * exp(curve.log_discount(maturity) - curve.log_discount(t) - 0.5 * G * G * y)), G};
            };

            Time previous = 0.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                const Time t = f.times[i];
                std::vector<typename Model<T>::Transition> own;
                for (const auto &model : models)
                    own.push_back(model->transition(previous, t, horizon));
                for (const T &x : residual_factor(p, m, own, previous, t, horizon, s.foreign_loading))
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
                    s.bonds_d.push_back(bond(m.domestic, m.G_d(t, f.flows_d[j].time), y_d, t, f.flows_d[j].time,
                                             f.flows_d[j].amount));
                s.offset_f.push_back(s.bonds_f.size());
                for (std::size_t j = f.first_f[i]; j < f.flows_f.size(); ++j)
                    s.bonds_f.push_back(bond(m.foreign, m.G_f(t, f.flows_f[j].time), y_f.front(), t, f.flows_f[j].time,
                                             f.flows_f[j].amount));
                previous = t;
            }

            for (const Fixed::Option &o : f.options)
            {
                Model<T> &own = *models[o.asset];
                s.option_offset.push_back(s.option_dates.size());
                for (std::size_t i = 0; i < o.expiry_index; ++i)
                {
                    const Time t = f.times[i];
                    s.option_dates.push_back(
                        {bond(m.domestic, m.G_d(t, o.expiry), m.y_d(t), t, o.expiry, 1.0),
                         bond(own.foreign, own.G_f(t, o.expiry), own.y_f(t), t, o.expiry, 1.0),
                         T(sqrt(own.forward_variance(t, o.expiry)))});
                }
            }

            RateSide<T> side_d{p.a_d, p.sigma_d, m.domestic}, side_f{p.assets.front().a_f, p.assets.front().sigma_f, m.foreign};
            build_program(f.program_d, side_d, s.program_d);
            build_program(f.program_f, side_f, s.program_f);

            push_default_and_funding_weights<T>(f, p, s);

            // The collateral held today is the call on today's value, in
            // domestic currency: every trade seen from today.
            s.held_today = T(0.0);
            if (f.collateralised)
            {
                T value(0.0), foreign(0.0);
                for (const Fixed::Flow &flow : f.flows_d)
                    value += flow.amount * exp(m.domestic.log_discount(flow.time));
                for (const Fixed::Flow &flow : f.flows_f)
                    foreign += flow.amount * exp(m.foreign.log_discount(flow.time));
                for (const Fixed::Option &o : f.options)
                {
                    Model<T> &own = *models[o.asset];
                    const T bond_d = exp(m.domestic.log_discount(o.expiry));
                    const T forward = p.assets[o.asset].spot * exp(own.foreign.log_discount(o.expiry)) / bond_d;
                    value += o.notional * bond_d *
                             black(forward, o.strike, T(sqrt(own.forward_variance(0.0, o.expiry))), o.call);
                }
                value += program_value_today(f.program_d, s.program_d, side_d);
                foreign += program_value_today(f.program_f, s.program_f, side_f);
                value += p.assets.front().spot * foreign;
                s.held_today =
                    balance_after_call(T(0.0), variation_margin_required(value, f.plan.terms), f.plan.terms);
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

            Workspace(const Fixed &f, std::size_t A)
                : x_d(f.times.size()), x_f(f.times.size() * A), spot(f.times.size() * A), value(f.times.size()), flow(f.times.size()), held(f.times.size()), x(A), z(A), normal(A)
            {
                for (std::size_t k = 0; k < A; ++k)
                {
                    draw_f.emplace_back(f.seed ^ xva_streams::of_asset(xva_streams::kForeignStream, k));
                    draw_s.emplace_back(f.seed ^ xva_streams::of_asset(xva_streams::kFxStream, k));
                }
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

        /// One path: the three factors, the value of the netting set at
        /// every date, and its own CVA, DVA, FCA, FBA and unilateral CVA.
        template <class T>
        void evaluate_path(const Fixed &f, const Setup<T> &s, std::uint64_t path, Workspace<T> &ws,
                           std::array<T, kXvaOutputs> &out)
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
                for (std::size_t i = 0; i < o.expiry_index; ++i)
                {
                    const T domestic = dates[i].domestic.amount * exp(-dates[i].domestic.G * ws.x_d[i]);
                    const T foreign = dates[i].foreign.amount * exp(-dates[i].foreign.G * x_f[i]);
                    const T forward = spot[i] * foreign / domestic;
                    ws.value[i] = ws.value[i] + o.notional * domestic * black(forward, o.strike, dates[i].deviation, o.call);
                }
            }

            if (flows)
                for (const Fixed::Option &o : f.options)
                {
                    // Settled in cash at the expiry.
                    const T &spot = ws.spot[o.asset * n + o.expiry_index];
                    const T payoff = o.call ? T(spot - o.strike) : T(o.strike - spot);
                    if (value_of(payoff) > 0.0)
                        ws.flow[o.expiry_index] += o.notional * payoff;
                }

            add_program(f.program_d, s.program_d, f.widths_d, ws.x_d.data(), static_cast<const T *>(nullptr), flows,
                        ws);
            add_program(f.program_f, s.program_f, f.widths_f, ws.x_f.data(), ws.spot.data(), flows, ws);

            CollateralPlanView plan = view(f.plan);
            plan.dates = static_cast<int>(n);
            if (f.collateralised)
                collateral_balances(plan, ws.value.data(), ws.held.data(), s.held_today);

            for (T &o : out)
                o = T(0.0);
            const std::size_t reporting = f.plan.reporting.size();
            for (std::size_t r = 0; r < reporting; ++r)
            {
                const std::size_t i = static_cast<std::size_t>(f.plan.reporting[r]);
                const T v = s.weight_scale[i] * exp(s.G_d[i] * ws.x_d[i]) *
                            (f.collateralised
                                 ? collateralised_value(plan, static_cast<int>(r), ws.value.data(), ws.flow.data(),
                                                        ws.held.data(), s.held_today)
                                 : ws.value[i]);
                accumulate_outputs(v, r, s.weights, out);
            }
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
    };

    void CrossCurrencyExposureEngine::prepare_risk_run(ExposureSimulationSettings &settings,
                                                       const XvaRiskInputs &inputs, RiskRun &run) const
    {
        if (trades_.empty())
            throw InvalidInput("two-currency engine: no trade");
        if (settings.paths == 0)
            throw InvalidInput("two-currency engine: the number of paths must be > 0");
        if (settings.jump_at_default)
            throw InvalidInput("xVA risks: the sensitivities do not cover a jump at default");
        if (settings.historical)
            throw InvalidInput("xVA risks: adjustments are prices and need the pricing measure");
        if (!(inputs.lgd_counterparty >= 0.0 && inputs.lgd_counterparty <= 1.0) ||
            !(inputs.lgd_own >= 0.0 && inputs.lgd_own <= 1.0))
            throw InvalidInput("xVA risks: loss given default must be in [0, 1]");
        if (!std::isfinite(inputs.borrowing_spread) || !std::isfinite(inputs.lending_spread))
            throw InvalidInput("xVA risks: the funding spreads must be finite");
        if (!(inputs.exercise_smoothing >= 0.0))
            throw InvalidInput("xVA risks: the exercise smoothing must be >= 0");
        if (inputs.csa)
        {
            inputs.csa->validate();
            settings.grid.margin_period_of_risk = inputs.csa->margin_period_of_risk;
        }

        for (std::size_t k = 0; k < trades_.size(); ++k)
            if (trades_[k].value->needs_pilot())
                throw InvalidInput("two-currency xVA risks: trade " + std::to_string(k) + " is " +
                                   trades_[k].value->name() +
                                   ", valued by regression: it has no formula on a path to "
                                   "differentiate, and its sensitivities are not computed");

        Fixed &f = run.fixed;
        f.times = grid(settings.grid);
        f.seed = settings.seed;

        // The netting set in flat terms, quantities included. A rate trade
        // of one currency gives the one-currency engine's own terms, which
        // need the grid.
        std::map<Time, Real> by_time_d, by_time_f;
        xva::TwoFactorTerms terms;
        Real value_today = 0.0;
        for (std::size_t k = 0; k < trades_.size(); ++k)
        {
            const Real q = trades_[k].quantity;
            trades_[k].value->bind(f.times);
            value_today += q * trades_[k].value->value_today();
            const std::size_t flows_d = terms.domestic.size(), flows_f = terms.foreign.size();
            const std::size_t options = terms.options.size();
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
                                     trades_[k].asset});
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
        p.assets.resize(assets());
        const auto asset_inputs = [&](std::size_t k)
        {
            const CrossCurrencyHullWhiteModel &model = asset(k);
            AssetParams<Real> &q = p.assets[k];
            zero_rates(model.foreign().discount(), f.foreign[k], q.zero_f, XvaRiskFactor::ForeignZeroRate, "foreign");
            q.a_f = model.foreign().mean_reversion();
            q.sigma_f = model.foreign().sigma();
            q.spot = model.spot();
            q.sigma_s = model.fx_volatility();
            q.rho_df = model.correlations().domestic_foreign;
            q.rho_ds = model.correlations().domestic_fx;
            q.rho_fs = model.correlations().foreign_fx;
        };
        // In the order of Params::all().
        asset_inputs(0);
        add(XvaRiskFactor::MeanReversion, 0.0, "domestic Hull-White mean reversion");
        add(XvaRiskFactor::Sigma, 0.0, "domestic Hull-White volatility");
        add(XvaRiskFactor::ForeignMeanReversion, 0.0, "foreign Hull-White mean reversion");
        add(XvaRiskFactor::ForeignSigma, 0.0, "foreign Hull-White volatility");
        add(XvaRiskFactor::Spot, 0.0, "spot");
        add(XvaRiskFactor::SpotVolatility, 0.0, "spot volatility");
        add(XvaRiskFactor::CorrelationDomesticForeign, 0.0, "correlation of the two rates");
        add(XvaRiskFactor::CorrelationDomesticSpot, 0.0, "correlation of the domestic rate and the spot");
        add(XvaRiskFactor::CorrelationForeignSpot, 0.0, "correlation of the foreign rate and the spot");
        for (std::size_t k = 1; k < assets(); ++k)
        {
            owner = {k, k};
            asset_inputs(k);
            add(XvaRiskFactor::Spot, 0.0, "spot");
            add(XvaRiskFactor::SpotVolatility, 0.0, "spot volatility");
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

        // The ramp of each swaption: a fraction of the standard deviation of
        // its swap's value at the expiry, |dV/dx| sd(x) at the mean state of
        // its own rate, in its own currency.
        const std::size_t count_d = f.program_d.trades.size(), count_f = f.program_f.trades.size();
        if (!inputs.smoothing_widths.empty())
        {
            if (inputs.smoothing_widths.size() != count_d + count_f)
                throw InvalidInput("xVA risks: one smoothing width per rate trade is needed");
            f.widths_d.assign(inputs.smoothing_widths.begin(),
                              inputs.smoothing_widths.begin() + static_cast<std::ptrdiff_t>(count_d));
            f.widths_f.assign(inputs.smoothing_widths.begin() + static_cast<std::ptrdiff_t>(count_d),
                              inputs.smoothing_widths.end());
            return;
        }
        f.widths_d.assign(count_d, 0.0);
        f.widths_f.assign(count_f, 0.0);
        if (!(inputs.exercise_smoothing > 0.0) || count_d + count_f == 0)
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
    }

    XvaValues CrossCurrencyExposureEngine::xva_values(ExposureSimulationSettings settings,
                                                      const XvaRiskInputs &inputs, ThreadPool *pool)
    {
        RiskRun run;
        prepare_risk_run(settings, inputs, run);
        const Fixed &f = run.fixed;
        Setup<Real> setup;
        build(f, run.params, setup);

        XvaValues result = xva_values_over_batches(
            settings.paths, pool, [&f]
            { return Workspace<Real>(f, f.foreign.size()); },
            [&](Workspace<Real> &ws, std::size_t path, std::array<Real, kXvaOutputs> &out)
            { evaluate_path(f, setup, path, ws, out); });
        result.smoothing_widths = f.widths_d;
        result.smoothing_widths.insert(result.smoothing_widths.end(), f.widths_f.begin(), f.widths_f.end());
        return result;
    }

    XvaRisks CrossCurrencyExposureEngine::xva_risks(ExposureSimulationSettings settings,
                                                    const XvaRiskInputs &inputs, ThreadPool *pool)
    {
        RiskRun run;
        prepare_risk_run(settings, inputs, run);
        const Fixed &f = run.fixed;
        XvaRisks result = xva_risks_over_batches<Params<Number>, Setup<Number>>(
            settings.paths, pool, run.params.all(),
            [&](Params<Number> &q, Setup<Number> &setup)
            {
                // The inputs are the leaves, in the order of Params::all();
                // the set-up is recorded once, before the mark.
                const Params<Real> &p = run.params;
                for (const Real z : p.zero_d)
                    q.zero_d.emplace_back(z);
                q.a_d = Number(p.a_d);
                q.sigma_d = Number(p.sigma_d);
                q.assets.resize(p.assets.size());
                for (std::size_t k = 0; k < p.assets.size(); ++k)
                {
                    const AssetParams<Real> &from = p.assets[k];
                    AssetParams<Number> &to = q.assets[k];
                    for (const Real z : from.zero_f)
                        to.zero_f.emplace_back(z);
                    to.a_f = Number(from.a_f);
                    to.sigma_f = Number(from.sigma_f);
                    to.spot = Number(from.spot);
                    to.sigma_s = Number(from.sigma_s);
                    to.rho_df = Number(from.rho_df);
                    to.rho_ds = Number(from.rho_ds);
                    to.rho_fs = Number(from.rho_fs);
                }
                for (const Real rho : p.rho_assets)
                    q.rho_assets.emplace_back(rho);
                for (const Real rho : p.rho_foreign)
                    q.rho_foreign.emplace_back(rho);
                for (const Real h : p.hazard_c)
                    q.hazard_c.emplace_back(h);
                for (const Real h : p.hazard_i)
                    q.hazard_i.emplace_back(h);
                q.lgd_c = Number(p.lgd_c);
                q.lgd_i = Number(p.lgd_i);
                q.spread_b = Number(p.spread_b);
                q.spread_l = Number(p.spread_l);
                build(f, q, setup);
                return std::make_unique<Workspace<Number>>(f, p.assets.size());
            },
            [&f](const Setup<Number> &setup, std::size_t path, Workspace<Number> &ws,
                 std::array<Number, kXvaOutputs> &out)
            { evaluate_path(f, setup, path, ws, out); });
        result.smoothing_widths = f.widths_d;
        result.smoothing_widths.insert(result.smoothing_widths.end(), f.widths_f.begin(), f.widths_f.end());
        result.factors = run.factors;
        result.tenors = run.tenors;
        result.labels = run.labels;
        result.assets = run.assets;
        result.currency_and_shares = assets_ != nullptr && assets_->has_currency();
        return result;
    }

} // namespace quantModeling
