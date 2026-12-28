#include "quantModeling/models/rates/multi_asset_hull_white.hpp"

#include "quantModeling/utils/gauss_legendre.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace quantModeling
{
    namespace
    {
        /// Whether a symmetric matrix (row by row) is positive definite: its
        /// Cholesky factorisation has positive pivots.
        bool positive_definite(std::vector<Real> a, std::size_t n)
        {
            for (std::size_t k = 0; k < n; ++k)
            {
                for (std::size_t j = 0; j <= k; ++j)
                {
                    Real sum = a[k * n + j];
                    for (std::size_t i = 0; i < j; ++i)
                        sum -= a[k * n + i] * a[j * n + i];
                    if (j < k)
                        a[k * n + j] = sum / a[j * n + j];
                    else if (!(sum > 1e-12)) // rounding of a singular matrix
                        return false;
                    else
                        a[k * n + k] = std::sqrt(sum);
                }
            }
            return true;
        }
    } // namespace

    MultiAssetHullWhiteModel::MultiAssetHullWhiteModel(const HullWhiteCurveModel &domestic,
                                                       const std::vector<Asset> &assets,
                                                       std::vector<Real> correlations)
        : rho_(std::move(correlations))
    {
        const std::size_t K = assets.size();
        if (K == 0)
            throw InvalidInput("MultiAssetHullWhiteModel: no asset");
        if (rho_.size() != K * K)
            throw InvalidInput("MultiAssetHullWhiteModel: the correlations of " + std::to_string(K) +
                               " assets are a " + std::to_string(K) + " x " + std::to_string(K) + " matrix");
        for (const Asset &a : assets)
            assets_.push_back(
                make_asset_model(domestic, a.spot, a.dividend_yield, a.volatility, a.rate_correlation));

        check_correlations();
    }

    MultiAssetHullWhiteModel::MultiAssetHullWhiteModel(const CrossCurrencyHullWhiteModel &currencies,
                                                       const std::vector<Asset> &shares,
                                                       std::vector<Real> foreign_rate_correlations,
                                                       std::vector<Real> correlations)
        : assets_{currencies}, rho_(std::move(correlations)), rho_foreign_(std::move(foreign_rate_correlations))
    {
        const std::size_t K = shares.size() + 1;
        if (rho_foreign_.size() != shares.size())
            throw InvalidInput("MultiAssetHullWhiteModel: give the correlation of the foreign rate with "
                               "each share");
        if (rho_.size() != K * K)
            throw InvalidInput("MultiAssetHullWhiteModel: the correlations of the exchange rate and " +
                               std::to_string(K - 1) + " shares are a " + std::to_string(K) + " x " +
                               std::to_string(K) + " matrix");
        rho_foreign_.insert(rho_foreign_.begin(), currencies.correlations().foreign_fx);
        for (const Asset &a : shares)
            assets_.push_back(make_asset_model(currencies.domestic(), a.spot, a.dividend_yield, a.volatility,
                                               a.rate_correlation));
        check_correlations();
    }

    void MultiAssetHullWhiteModel::check_correlations() const
    {
        // The rates and the assets together, the rates first.
        const std::size_t K = assets_.size(), rates = has_currency() ? 2 : 1, n = K + rates;
        std::vector<Real> joint(n * n, 1.0);
        if (has_currency())
        {
            joint[1] = joint[n] = assets_.front().correlations().domestic_foreign;
            for (std::size_t k = 0; k < K; ++k)
            {
                if (!(std::abs(rho_foreign_[k]) < 1.0))
                    throw InvalidInput("MultiAssetHullWhiteModel: the correlations with the foreign rate must "
                                       "be inside (-1, 1)");
                joint[n + k + rates] = joint[(k + rates) * n + 1] = rho_foreign_[k];
            }
        }
        for (std::size_t j = 0; j < K; ++j)
        {
            joint[j + rates] = joint[(j + rates) * n] = assets_[j].correlations().domestic_fx;
            for (std::size_t k = 0; k < K; ++k)
            {
                const Real rho = rho_[j * K + k];
                if (j == k ? rho != 1.0 : !(std::abs(rho) < 1.0) || rho != rho_[k * K + j])
                    throw InvalidInput("MultiAssetHullWhiteModel: the correlations must be symmetric, "
                                       "inside (-1, 1), with a unit diagonal");
                joint[(j + rates) * n + k + rates] = rho;
            }
        }
        if (!positive_definite(std::move(joint), n))
            throw InvalidInput(has_currency()
                                   ? "MultiAssetHullWhiteModel: the correlations of the two rates, the exchange "
                                     "rate and the shares do not form a positive definite matrix"
                                   : "MultiAssetHullWhiteModel: the correlations of the rate and the assets do "
                                     "not form a positive definite matrix");
    }

    Real MultiAssetHullWhiteModel::forward_covariance(std::size_t j, std::size_t k, Time s, Time t,
                                                      Time T) const
    {
        const CrossCurrencyHullWhiteModel &a = asset(j), &b = asset(k);
        // The variance of the forward exchange rate has the foreign rate's too.
        if (has_currency() && j == 0 && k == 0)
            return a.forward_variance(s, T) - a.forward_variance(t, T);
        const Real rho = correlation(j, k), rho_a = a.correlations().domestic_fx, rho_b = b.correlations().domestic_fx;
        const auto volatility = [&](Time u)
        { return domestic().sigma() * domestic().G(u, T); };
        const auto squared = [&](Time u)
        { return volatility(u) * volatility(u); };
        // Over the periods of the one, each over those of the other: both
        // volatilities are constant in what is left.
        const SpotVolatility &va = a.spot_volatility(), &vb = b.spot_volatility();
        const Real covariance =
            over_periods(va.ends(), va.values(), s, t,
                         [&](Time from, Time to, Real sa)
                         {
                             return over_periods(vb.ends(), vb.values(), from, to,
                                                 [&](Time u, Time v, Real sb)
                                                 {
                                                     const Real bond = gauss_legendre(u, v, volatility);
                                                     const Real bond_squared = gauss_legendre(u, v, squared);
                                                     return rho * sa * sb * (v - u) +
                                                            (rho_a * sa + rho_b * sb) * bond + bond_squared;
                                                 });
                         });
        if (!has_currency() || std::min(j, k) != 0)
            return covariance;
        // What the foreign bond of the forward exchange rate takes off.
        const std::size_t share = std::max(j, k);
        const HullWhiteCurveModel &foreign = asset(0).foreign();
        const Real rho_df = asset(0).correlations().domestic_foreign;
        const SpotVolatility &own = asset(share).spot_volatility();
        return covariance - over_periods(own.ends(), own.values(), s, t,
                                         [&](Time from, Time to, Real sigma)
                                         {
                                             return gauss_legendre(
                                                 from, to, [&](Time u)
                                                 { return foreign.sigma() * foreign.G(u, T) *
                                                          (rho_foreign_[share] * sigma + rho_df * volatility(u)); });
                                         });
    }

    Real MultiAssetHullWhiteModel::foreign_rate_covariance(std::size_t k, Time s, Time t, Time T) const
    {
        if (!has_currency() || k == 0)
            throw InvalidInput("MultiAssetHullWhiteModel: the covariance with the foreign rate is that of a "
                               "share next to a second currency");
        const HullWhiteCurveModel &foreign = asset(0).foreign();
        const Real rho_df = asset(0).correlations().domestic_foreign;
        const SpotVolatility &own = asset(k).spot_volatility();
        return over_periods(own.ends(), own.values(), s, t,
                            [&](Time from, Time to, Real sigma)
                            {
                                const Real level = rho_foreign_.at(k) * sigma;
                                return gauss_legendre(
                                    from, to, [&](Time u)
                                    { return std::exp(-foreign.mean_reversion() * (t - u)) * foreign.sigma() *
                                             (level + rho_df * domestic().sigma() * domestic().G(u, T)); });
                            });
    }

    MultiAssetHullWhiteModel::Transition
    MultiAssetHullWhiteModel::transition(Time s, Time t, Time numeraire_maturity) const
    {
        const std::size_t K = assets_.size();
        Transition out;
        for (const CrossCurrencyHullWhiteModel &a : assets_)
            out.assets.push_back(a.transition(s, t, numeraire_maturity));

        // What is left of each z once the normal of the rate, which all
        // share, is taken out: the Cholesky factor of those residuals. (The
        // normal of an asset's yield is its own.)
        out.residual.assign(K * K, 0.0);
        std::vector<Real> &L = out.residual;
        // With a second currency, what the normal of the foreign rate moves is
        // taken out too.
        std::vector<Real> &foreign = out.foreign_loading;
        if (has_currency())
            foreign.assign(K, 0.0);
        for (std::size_t k = 0; k < K; ++k)
        {
            const auto &own = out.assets[k].cholesky[2];
            Real variance = own[2] * own[2];
            if (has_currency() && k > 0)
            {
                const auto &rate = out.assets[0].cholesky[1];
                foreign[k] = (foreign_rate_covariance(k, s, t, numeraire_maturity) - rate[0] * own[0]) / rate[1];
                variance -= foreign[k] * foreign[k];
            }
            for (std::size_t j = 0; j < k; ++j)
            {
                Real c = forward_covariance(j, k, s, t, numeraire_maturity) -
                         out.assets[j].cholesky[2][0] * own[0];
                if (has_currency())
                    c -= (j == 0 ? out.assets[0].cholesky[2][1] : foreign[j]) * foreign[k];
                for (std::size_t i = 0; i < j; ++i)
                    c -= L[j * K + i] * L[k * K + i];
                L[k * K + j] = c / L[j * K + j];
                variance -= L[k * K + j] * L[k * K + j];
            }
            // The first asset's own coefficient, not the root of its square.
            L[k * K + k] = k == 0 ? own[2] : std::sqrt(variance);
            if (!(L[k * K + k] > 0.0))
                throw InvalidInput("MultiAssetHullWhiteModel: the covariance of a step is not positive "
                                   "definite");
        }
        return out;
    }

} // namespace quantModeling
