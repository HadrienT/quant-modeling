#include "quantModeling/models/rates/cross_currency_hull_white.hpp"

#include "quantModeling/utils/gauss_legendre.hpp"

#include <cmath>
#include <string>
#include <utility>

namespace quantModeling
{
    namespace
    {
        /// ∫ f(u, σ_S(u)) du, split where σ_S changes.
        template <class F>
        Real integrate(const SpotVolatility &volatility, Time from, Time to, F f)
        {
            return over_periods(volatility.ends(), volatility.values(), from, to,
                                [&f](Time a, Time b, Real s)
                                { return gauss_legendre(a, b, [&f, s](Time u)
                                                        { return f(u, s); }); });
        }

        /// A number for a message.
        std::string rounded(Real x)
        {
            std::string s = std::to_string(x);
            s.erase(s.find_last_not_of('0') + 1);
            if (s.back() == '.')
                s.pop_back();
            return s;
        }
    } // namespace

    SpotVolatility::SpotVolatility(Real constant)
        : SpotVolatility({1.0}, {constant}) {}

    SpotVolatility::SpotVolatility(std::vector<Time> ends, std::vector<Real> values)
        : ends_(std::move(ends)), values_(std::move(values))
    {
        if (values_.empty() || ends_.size() != values_.size())
            throw InvalidInput("spot volatility: one end per value is needed, and one value at least");
        for (std::size_t k = 0; k < values_.size(); ++k)
        {
            if (!(ends_[k] > (k == 0 ? 0.0 : ends_[k - 1])) || !std::isfinite(ends_[k]))
                throw InvalidInput("spot volatility: the ends of its periods must increase, from above 0");
            if (!(values_[k] > 0.0) || !std::isfinite(values_[k]))
                throw InvalidInput("spot volatility: it must be finite and > 0");
        }
    }

    Real SpotVolatility::at(Time t) const
    {
        std::size_t k = 0;
        while (k + 1 < values_.size() && ends_[k] < t)
            ++k;
        return values_[k];
    }

    Real CrossCurrencyHullWhiteModel::fx_volatility() const
    {
        if (!fx_volatility_.constant())
            throw InvalidInput("CrossCurrencyHullWhiteModel: the volatility of the spot changes with time; "
                               "read spot_volatility()");
        return fx_volatility_.values().front();
    }

    CrossCurrencyHullWhiteModel::CrossCurrencyHullWhiteModel(HullWhiteCurveModel domestic,
                                                             HullWhiteCurveModel foreign, Real spot,
                                                             SpotVolatility fx_volatility,
                                                             Correlations correlations)
        : domestic_(std::move(domestic)), foreign_(std::move(foreign)), spot_(spot), fx_volatility_(std::move(fx_volatility)), rho_(correlations)
    {
        if (!(spot_ > 0.0) || !std::isfinite(spot_))
            throw InvalidInput("CrossCurrencyHullWhiteModel: the spot must be finite and > 0");
        const Real df = rho_.domestic_foreign, ds = rho_.domestic_fx, fs = rho_.foreign_fx;
        // Positive definite: the leading minors of the correlation matrix.
        const Real determinant = 1.0 + 2.0 * df * ds * fs - df * df - ds * ds - fs * fs;
        if (!(std::abs(df) < 1.0) || !(std::abs(ds) < 1.0) || !(std::abs(fs) < 1.0) ||
            !(determinant > 0.0))
            throw InvalidInput("CrossCurrencyHullWhiteModel: the correlations do not form a "
                               "positive definite matrix");
    }

    Real CrossCurrencyHullWhiteModel::forward_fx(Time T) const
    {
        return spot_ * foreign_.discount().discount(T) / domestic_.discount().discount(T);
    }

    Real CrossCurrencyHullWhiteModel::spot_at(Time t, Time numeraire_maturity, Real x_domestic,
                                              Real x_foreign, Real z) const
    {
        return forward_fx(numeraire_maturity) * std::exp(z) *
               domestic_.zcb(t, numeraire_maturity, x_domestic) /
               foreign_.zcb(t, numeraire_maturity, x_foreign);
    }

    Real CrossCurrencyHullWhiteModel::forward_variance_rate(Time u, Time T, Real s) const
    {
        const Real d = domestic_.sigma() * domestic_.G(u, T);
        const Real f = foreign_.sigma() * foreign_.G(u, T);
        return s * s + d * d + f * f + 2.0 * rho_.domestic_fx * s * d - 2.0 * rho_.foreign_fx * s * f -
               2.0 * rho_.domestic_foreign * d * f;
    }

    Real CrossCurrencyHullWhiteModel::forward_variance_between(Time from, Time to, Time T) const
    {
        return integrate(fx_volatility_, from, to,
                         [this, T](Time u, Real s)
                         { return forward_variance_rate(u, T, s); });
    }

    Real CrossCurrencyHullWhiteModel::fx_implied_volatility(Time T) const
    {
        if (!(T > 0.0))
            throw InvalidInput("CrossCurrencyHullWhiteModel: the expiry must be > 0");
        // In pieces of at most a year: the integrand bends with e^{-a(T-u)}.
        const int pieces = static_cast<int>(std::ceil(T));
        Real variance = 0.0;
        for (int k = 0; k < pieces; ++k)
            variance += forward_variance_between(T * k / pieces, T * (k + 1) / pieces, T);
        return std::sqrt(variance / T);
    }

    Real CrossCurrencyHullWhiteModel::forward_variance(Time t, Time T) const
    {
        if (!(t >= 0.0) || !(T >= t))
            throw InvalidInput("CrossCurrencyHullWhiteModel: need 0 <= t <= T");
        if (T - t < 1e-14)
            return 0.0;
        // In pieces of at most a year, as fx_implied_volatility.
        const int pieces = static_cast<int>(std::ceil(T - t));
        Real variance = 0.0;
        for (int k = 0; k < pieces; ++k)
            variance += forward_variance_between(t + (T - t) * k / pieces, t + (T - t) * (k + 1) / pieces, T);
        return variance;
    }

    Real CrossCurrencyHullWhiteModel::late_payment_convexity(Time t, Time fixing, Time payment) const
    {
        if (!(t >= 0.0) || !(fixing >= t) || !(payment >= fixing))
            throw InvalidInput("CrossCurrencyHullWhiteModel: need 0 <= t <= fixing <= payment");
        if (fixing - t < 1e-14)
            return 0.0;
        const Real sd = domestic_.sigma(), sf = foreign_.sigma();
        // In pieces of at most a year, as fx_implied_volatility.
        const int pieces = static_cast<int>(std::ceil(fixing - t));
        Real covariance = 0.0;
        for (int k = 0; k < pieces; ++k)
            covariance += integrate(fx_volatility_, t + (fixing - t) * k / pieces,
                                    t + (fixing - t) * (k + 1) / pieces,
                                    [&](Time u, Real ss)
                                    {
                                        const Real G = domestic_.G(u, fixing);
                                        return sd * (domestic_.G(u, payment) - G) *
                                               (rho_.domestic_fx * ss -
                                                rho_.domestic_foreign * sf * foreign_.G(u, fixing) + sd * G);
                                    });
        return -covariance;
    }

    CrossCurrencyHullWhiteModel::Transition
    CrossCurrencyHullWhiteModel::transition(Time s, Time t, Time numeraire_maturity) const
    {
        if (!(t > s) || !(s >= 0.0) || !(numeraire_maturity >= t))
            throw InvalidInput("CrossCurrencyHullWhiteModel: need 0 <= s < t <= numeraire maturity");
        const Time T = numeraire_maturity;
        const Real ad = domestic_.mean_reversion(), af = foreign_.mean_reversion();
        const Real sd = domestic_.sigma(), sf = foreign_.sigma();
        const Real rdf = rho_.domestic_foreign, rds = rho_.domestic_fx, rfs = rho_.foreign_fx;

        // The domestic rate: the one-currency model's transition, unchanged.
        const HullWhiteCurveModel::Transition domestic = domestic_.transition(s, t, T);

        Transition out;
        out.decay = {domestic.decay, std::exp(-af * (t - s))};
        // The foreign rate under the domestic T*-forward measure: its own
        // drift y_f, the quanto term, and the change to the forward measure
        // through its correlation with the domestic rate.
        out.drift[0] = domestic.drift;
        out.drift[1] = integrate(fx_volatility_, s, t,
                                 [&](Time u, Real ss)
                                 {
                                     return std::exp(-af * (t - u)) *
                                            (foreign_.y(u) - rfs * sf * ss - rdf * sf * sd * domestic_.G(u, T));
                                 });
        const Real variance_z = forward_variance_between(s, t, T);
        // A martingale: the drift of its logarithm is minus half its variance.
        out.drift[2] = -0.5 * variance_z;

        // Covariances of the three Gaussian increments.
        const Real c00 = domestic.variance;
        const Real c11 = sf * sf * -std::expm1(-2.0 * af * (t - s)) / (2.0 * af);
        const Real c01 = rdf * sd * sf *
                         (std::abs(ad + af) > 1e-12 ? -std::expm1(-(ad + af) * (t - s)) / (ad + af)
                                                    : t - s);
        const Real c02 = integrate(fx_volatility_, s, t,
                                   [&](Time u, Real ss)
                                   {
                                       return std::exp(-ad * (t - u)) * sd *
                                              (rds * ss - rdf * sf * foreign_.G(u, T) + sd * domestic_.G(u, T));
                                   });
        const Real c12 = integrate(fx_volatility_, s, t,
                                   [&](Time u, Real ss)
                                   {
                                       return std::exp(-af * (t - u)) * sf *
                                              (rfs * ss - sf * foreign_.G(u, T) + rdf * sd * domestic_.G(u, T));
                                   });
        const Real c22 = variance_z;

        // Cholesky, first row the domestic rate's own standard deviation.
        const Real l00 = std::sqrt(c00);
        const Real l10 = c01 / l00, l20 = c02 / l00;
        const Real l11 = std::sqrt(c11 - l10 * l10);
        const Real l21 = (c12 - l20 * l10) / l11;
        const Real l22 = std::sqrt(c22 - l20 * l20 - l21 * l21);
        if (!std::isfinite(l11) || !std::isfinite(l22))
            throw InvalidInput("CrossCurrencyHullWhiteModel: the covariance of a step is not positive "
                               "definite");
        out.cholesky = {{{l00, 0.0, 0.0}, {l10, l11, 0.0}, {l20, l21, l22}}};
        return out;
    }

    Real calibrated_fx_volatility(const HullWhiteCurveModel &domestic, const HullWhiteCurveModel &foreign,
                                  const CrossCurrencyHullWhiteModel::Correlations &correlations,
                                  Time expiry, Real market_volatility)
    {
        if (!(expiry > 0.0) || !(market_volatility > 0.0))
            throw InvalidInput("FX volatility calibration: expiry and market volatility must be > 0");
        // The Black variance is T s² + B s + C in the spot volatility s:
        // two evaluations give B and C.
        const auto variance = [&](Real s)
        {
            const Real v =
                CrossCurrencyHullWhiteModel(domestic, foreign, 1.0, s, correlations).fx_implied_volatility(expiry);
            return v * v * expiry;
        };
        const Real s1 = 0.5 * market_volatility, s2 = 1.5 * market_volatility;
        const Real v1 = variance(s1), v2 = variance(s2);
        const Real B = (v2 - v1) / (s2 - s1) - expiry * (s1 + s2);
        const Real C = v1 - expiry * s1 * s1 - B * s1 - market_volatility * market_volatility * expiry;
        const Real discriminant = B * B - 4.0 * expiry * C;
        const Real root = discriminant >= 0.0 ? (-B + std::sqrt(discriminant)) / (2.0 * expiry) : -1.0;
        if (!(root > 0.0))
            throw InvalidInput("FX volatility calibration: the two rates alone move the forward more "
                               "than the market's volatility at this expiry");
        return root;
    }

    SpotVolatilityFit fit_spot_volatility(const HullWhiteCurveModel &domestic, const HullWhiteCurveModel &foreign,
                                          const CrossCurrencyHullWhiteModel::Correlations &correlations,
                                          const std::vector<SpotVolatilityQuote> &quotes)
    {
        if (quotes.empty())
            throw InvalidInput("FX volatility calibration: no option quote");
        Time before = 0.0;
        for (const SpotVolatilityQuote &q : quotes)
        {
            if (!(q.expiry > before) || !std::isfinite(q.expiry) || !(q.volatility > 0.0) ||
                !std::isfinite(q.volatility))
                throw InvalidInput("FX volatility calibration: the expiries must increase, from above 0, and "
                                   "the market volatilities be > 0");
            before = q.expiry;
        }

        std::vector<Time> ends;
        std::vector<Real> values;
        std::vector<SpotVolatilityQuote> fitted;
        std::vector<SpotVolatilityFit::LeftOut> left_out;
        for (const SpotVolatilityQuote &q : quotes)
        {
            const Time T = q.expiry, last = ends.empty() ? 0.0 : ends.back();
            // The Black variance of T with the volatility s from `last` on.
            const auto variance = [&](Real s)
            {
                std::vector<Time> e = ends;
                std::vector<Real> v = values;
                e.push_back(T);
                v.push_back(s);
                return CrossCurrencyHullWhiteModel(domestic, foreign, 1.0,
                                                   SpotVolatility(std::move(e), std::move(v)), correlations)
                    .forward_variance(0.0, T);
            };
            // A s² + B s + C: two evaluations give B and C.
            const Real target = q.volatility * q.volatility * T, A = T - last;
            const Real s1 = 0.5 * q.volatility, s2 = 1.5 * q.volatility;
            const Real v1 = variance(s1), v2 = variance(s2);
            const Real B = (v2 - v1) / (s2 - s1) - A * (s1 + s2), C = v1 - A * s1 * s1 - B * s1;
            const Real discriminant = B * B - 4.0 * A * (C - target);
            const Real root = discriminant >= 0.0 ? (-B + std::sqrt(discriminant)) / (2.0 * A) : -1.0;
            if (!(root > 0.0))
            {
                const Real least = B < 0.0 ? C - B * B / (4.0 * A) : C; // over s > 0
                left_out.push_back({q, std::sqrt(std::max(least, 0.0) / T)});
                continue;
            }
            // The first one by the formula of a single volatility, to the bit.
            values.push_back(ends.empty()
                                 ? calibrated_fx_volatility(domestic, foreign, correlations, T, q.volatility)
                                 : root);
            ends.push_back(T);
            fitted.push_back(q);
        }
        if (values.empty())
            throw InvalidInput("FX volatility calibration: the two rates alone move the forward more "
                               "than the market's volatility at every expiry");
        return {SpotVolatility(std::move(ends), std::move(values)), std::move(fitted), std::move(left_out)};
    }

    SpotVolatility calibrated_spot_volatility(const HullWhiteCurveModel &domestic,
                                              const HullWhiteCurveModel &foreign,
                                              const CrossCurrencyHullWhiteModel::Correlations &correlations,
                                              const std::vector<SpotVolatilityQuote> &quotes)
    {
        SpotVolatilityFit fit = fit_spot_volatility(domestic, foreign, correlations, quotes);
        if (!fit.left_out.empty())
        {
            const SpotVolatilityFit::LeftOut &out = fit.left_out.front();
            throw InvalidInput("FX volatility calibration: at the expiry of " + rounded(out.quote.expiry) +
                               " years the market volatility " + rounded(out.quote.volatility) +
                               " is under " + rounded(out.lowest) +
                               ", what the expiries before it and the rates already give: the variance left "
                               "to the spot would be negative");
        }
        return std::move(fit.volatility);
    }

    CrossCurrencyHullWhiteModel make_asset_model(HullWhiteCurveModel domestic, Real spot,
                                                 Real dividend_yield, SpotVolatility volatility,
                                                 Real rate_asset_correlation)
    {
        if (!std::isfinite(dividend_yield))
            throw InvalidInput("asset model: the dividend yield must be finite");
        // Any mean reversion does: nothing moves. The domestic one's keeps
        // the two rates on one time scale.
        HullWhiteCurveModel yield(domestic.mean_reversion(), kDeterministicRateVolatility,
                                  DiscountCurve(dividend_yield));
        return CrossCurrencyHullWhiteModel(
            std::move(domestic), std::move(yield), spot, std::move(volatility),
            CrossCurrencyHullWhiteModel::Correlations{0.0, rate_asset_correlation, 0.0});
    }

} // namespace quantModeling
