#ifndef MODELS_RATES_MULTI_ASSET_HULL_WHITE_HPP
#define MODELS_RATES_MULTI_ASSET_HULL_WHITE_HPP

#include "quantModeling/models/base.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace quantModeling
{

    /**
     * @brief Several assets under one Hull-White rate, every pair of them
     *        correlated (blueprint/wp/23-xva.md §14.19, issue #173).
     *
     * Each asset is the asset of make_asset_model: lognormal, a known
     * dividend yield, correlated with the rate. Its own law, and that of an
     * asset with the rate, are those of the model of that asset alone; what
     * this class adds is how the assets move together:
     *
     *   dS_k/S_k = (r − q_k) dt + σ_k dW_k,   d<W_j, W_k> = ρ_jk dt,
     *   d<W_d, W_k> = ρ_dk dt.
     *
     * With z_k the logarithm of the forward price of asset k to T*, over its
     * value today, the state (x_d, z_1, …, z_K) is Gaussian and Markov under
     * the domestic T*-forward measure, so that its transitions are exact,
     * as with one asset (Brigo & Mercurio 2006, §14.3 and appendix B).
     */
    class MultiAssetHullWhiteModel final : public IModel
    {
      public:
        struct Asset
        {
            Real spot;
            Real dividend_yield;
            SpotVolatility volatility; ///< of the spot in the model: a number, or one per period
            Real rate_correlation;     ///< with the domestic rate
        };

        /**
         * @param correlations of the assets with one another, K × K row by
         *        row: symmetric, with a unit diagonal.
         * @throws InvalidInput without any asset, or when the matrix of the
         *         rate and the assets together is not a positive definite
         *         correlation matrix.
         */
        MultiAssetHullWhiteModel(const HullWhiteCurveModel &domestic, const std::vector<Asset> &assets,
                                 std::vector<Real> correlations);

        std::size_t assets() const { return assets_.size(); }
        /// Asset k alone with the rate: what an option on it is valued on.
        const CrossCurrencyHullWhiteModel &asset(std::size_t k) const { return assets_.at(k); }
        const HullWhiteCurveModel &domestic() const { return assets_.front().domestic(); }
        Real correlation(std::size_t j, std::size_t k) const { return rho_.at(j * assets_.size() + k); }

        /**
         * @brief The covariance of the logarithms of the forward prices of
         *        two assets to T, accumulated over [s, t]:
         *
         *   ∫_s^t [ρ_jk σ_j σ_k + σ_d G_d(u, T) (ρ_dj σ_j + ρ_dk σ_k) + σ_d² G_d(u, T)²] du.
         *
         * The bond of the numeraire is in both forwards: two assets that are
         * uncorrelated still have forwards that are not. Volatilities that
         * change with time are read period by period, each asset with its
         * own dates.
         */
        Real forward_covariance(std::size_t j, std::size_t k, Time s, Time t, Time T) const;

        /**
         * @brief The exact Gaussian step from s to t of every asset with the
         *        rate, under the domestic T*-forward measure. Asset k moves as
         *        its own model's transition says, except that the last term of
         *        its z, `cholesky[2][2] Z`, becomes
         *
         *   Σ_{j ≤ k} residual[k K + j] Z_j,
         *
         * Z_j the normal of asset j that nothing else uses. The first asset
         * keeps its own coefficient to the bit, and asset k reads the normals
         * of the assets before it only: adding an asset changes no other
         * one's path.
         */
        struct Transition
        {
            std::vector<CrossCurrencyHullWhiteModel::Transition> assets;
            std::vector<Real> residual; ///< K × K, lower triangular, row by row
        };
        Transition transition(Time s, Time t, Time numeraire_maturity) const;

        std::string model_name() const noexcept override { return "MultiAssetHullWhiteModel"; }

      private:
        std::vector<CrossCurrencyHullWhiteModel> assets_;
        std::vector<Real> rho_;
    };

} // namespace quantModeling

#endif
