#include "quantModeling/models/rates/multi_asset_hull_white.hpp"

#include "quantModeling/utils/gauss_legendre.hpp"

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

        // The rate and the assets together, the rate first.
        const std::size_t n = K + 1;
        std::vector<Real> joint(n * n, 1.0);
        for (std::size_t j = 0; j < K; ++j)
        {
            joint[j + 1] = joint[(j + 1) * n] = assets[j].rate_correlation;
            for (std::size_t k = 0; k < K; ++k)
            {
                const Real rho = rho_[j * K + k];
                if (j == k ? rho != 1.0 : !(std::abs(rho) < 1.0) || rho != rho_[k * K + j])
                    throw InvalidInput("MultiAssetHullWhiteModel: the correlations must be symmetric, "
                                       "inside (-1, 1), with a unit diagonal");
                joint[(j + 1) * n + k + 1] = rho;
            }
        }
        if (!positive_definite(std::move(joint), n))
            throw InvalidInput("MultiAssetHullWhiteModel: the correlations of the rate and the assets do "
                               "not form a positive definite matrix");
    }

    Real MultiAssetHullWhiteModel::forward_covariance(std::size_t j, std::size_t k, Time s, Time t,
                                                      Time T) const
    {
        const CrossCurrencyHullWhiteModel &a = asset(j), &b = asset(k);
        const Real rho = correlation(j, k), rho_a = a.correlations().domestic_fx, rho_b = b.correlations().domestic_fx;
        const auto volatility = [&](Time u)
        { return domestic().sigma() * domestic().G(u, T); };
        const auto squared = [&](Time u)
        { return volatility(u) * volatility(u); };
        // Over the periods of the one, each over those of the other: both
        // volatilities are constant in what is left.
        const SpotVolatility &va = a.spot_volatility(), &vb = b.spot_volatility();
        return over_periods(va.ends(), va.values(), s, t,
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
        for (std::size_t k = 0; k < K; ++k)
        {
            const auto &own = out.assets[k].cholesky[2];
            Real variance = own[2] * own[2];
            for (std::size_t j = 0; j < k; ++j)
            {
                Real c = forward_covariance(j, k, s, t, numeraire_maturity) -
                         out.assets[j].cholesky[2][0] * own[0];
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
