#ifndef QM_MARKET_HISTORICAL_RATE_DYNAMICS_HPP
#define QM_MARKET_HISTORICAL_RATE_DYNAMICS_HPP

#include "quantModeling/core/types.hpp"

#include <array>
#include <cstddef>
#include <vector>

namespace quantModeling
{

    /**
     * @brief How the short rate has actually moved: its dynamics under the
     *        historical (real-world) measure, as a mean-reverting Gaussian
     *        process (blueprint/wp/23-xva.md §3.1, lot X1b)
     *
     *   dr = a (θ - r) dt + σ dW.
     *
     * Gregory's distinction: CVA is a price, so its exposure is simulated
     * under the risk-neutral measure, calibrated to option prices. PFE and
     * credit limits are risk measures — "how large can the exposure really
     * get" — and belong to the historical measure: the volatility rates have
     * shown, around the level they have reverted to. The two differ: implied
     * volatility carries a risk premium, and the forward curve is not a
     * forecast.
     *
     * The exposure engine simulates the rate with these dynamics and still
     * **prices** each trade, on each path, with the risk-neutral model: what
     * a swap would be worth in a scenario is a market price, whatever the
     * probability of the scenario.
     */
    struct HistoricalRateDynamics
    {
        /// a: speed of mean reversion, per year.
        Real mean_reversion = 0.0;
        /// θ: the level the rate reverts to (a decimal: 0.03 = 3 %).
        Real long_run_rate = 0.0;
        /// σ: absolute volatility of the rate, per sqrt(year).
        Real sigma = 0.0;

        /// Time for a deviation from θ to halve: ln 2 / a.
        Time half_life() const;

        /// The exact Gaussian move over `dt`: r(t + dt) = decay r(t) + level + sd Z.
        /// a = 0 is the driftless random walk (θ is then not read).
        struct Step
        {
            Real decay, level, sd;
        };
        Step step(Time dt) const;
        /// @throws InvalidInput unless a > 0, σ > 0 and θ is finite.
        void validate() const;
    };

    /// An estimate, with what it rests on. The standard errors matter: the
    /// volatility is well determined by a few years of daily data, the mean
    /// reversion and the long-run level are not (a rate that takes years to
    /// revert has reverted only a few times in the sample).
    struct HistoricalRateEstimate
    {
        HistoricalRateDynamics dynamics;
        Real mean_reversion_std_error = 0.0;
        Real long_run_rate_std_error = 0.0;
        Real sigma_std_error = 0.0;
        std::size_t observations = 0;
    };

    /**
     * @brief Estimates (a, θ, σ) from a series of the rate observed every
     *        `dt` years, by maximum likelihood.
     *
     * The process sampled at a fixed step is exactly an AR(1),
     *
     *   r_{k+1} = θ (1 - b) + b r_k + ε,  b = e^{-a dt},  Var ε = σ² (1 - b²) / (2a),
     *
     * so the maximum-likelihood estimates are the least-squares regression of
     * r_{k+1} on r_k, mapped back (no Euler discretisation error).
     *
     * @param rates the observations, oldest first, as decimals.
     * @param dt    their spacing in years (1/252 for business days).
     * @throws InvalidInput on fewer than 30 observations, a constant series,
     *         or a series with no measurable mean reversion (b >= 1: it
     *         behaves like a random walk over the sample — use a longer
     *         history, or estimate_historical_volatility with a chosen a).
     */
    HistoricalRateEstimate estimate_historical_rate_dynamics(const std::vector<Real> &rates, Time dt);

    /**
     * @brief How two short rates and the exchange rate between their
     *        currencies have moved together, under the historical measure
     *        (#154 M2):
     *
     *   dr_d = a_d (θ_d − r_d) dt + σ_d dW_d
     *   dr_f = a_f (θ_f − r_f) dt + σ_f dW_f
     *   dS/S = μ dt + σ_S dW_S,
     *
     * S the price of one unit of foreign currency in domestic currency, the
     * three Brownian motions correlated. Unlike under the pricing measure the
     * drift of S is not the difference of the two rates: what a currency has
     * earned in history is not what covered interest parity prices, and the
     * models of its time did not forecast it better than "no change" (Meese &
     * Rogoff 1983).
     * With μ = 0 the expected rate is today's at every date.
     *
     * A rate with a = 0 is a random walk from today's level.
     */
    struct HistoricalCurrencyDynamics
    {
        HistoricalRateDynamics domestic, foreign;
        Real spot_drift = 0.0;      ///< μ, per year
        Real spot_volatility = 0.0; ///< σ_S
        Real domestic_foreign = 0.0;
        Real domestic_spot = 0.0;
        Real foreign_spot = 0.0;

        /// @throws InvalidInput unless both a >= 0, the three volatilities are
        ///         > 0, every number is finite and the correlation matrix is
        ///         positive definite.
        void validate() const;

        /// The covariances of the three exact moves over `dt` (r_d, r_f, ln S):
        /// row by row, the lower triangle of its Cholesky factor. The first
        /// row is HistoricalRateDynamics::step of the domestic rate.
        std::array<std::array<Real, 3>, 3> cholesky(Time dt) const;
    };

    struct HistoricalCurrencyEstimate
    {
        /// Its `spot_drift` is the estimate too: whether to believe it is the
        /// caller's choice (its standard error is what says so).
        HistoricalCurrencyDynamics dynamics;
        /// False for a rate taken as a random walk; its a and θ are then 0.
        bool domestic_reverts = true, foreign_reverts = true;
        Real domestic_mean_reversion_error = 0.0, domestic_long_run_rate_error = 0.0, domestic_sigma_error = 0.0;
        Real foreign_mean_reversion_error = 0.0, foreign_long_run_rate_error = 0.0, foreign_sigma_error = 0.0;
        Real spot_drift_error = 0.0, spot_volatility_error = 0.0;
        std::size_t observations = 0;
    };

    /**
     * @brief The three factors estimated together, by maximum likelihood on
     *        observations of the same dates, every `dt` years.
     *
     * Sampled at a fixed step the process is exactly
     *
     *   r_{k+1} = c + b r_k + ε   (each rate),   ln S_{k+1} − ln S_k = m + ε_S,
     *
     * three regressions with different regressors and correlated residuals:
     * least squares equation by equation is not the maximum likelihood, the
     * iterated generalised least squares of Zellner (1962, "seemingly
     * unrelated regressions") is. The covariance of the residuals is mapped
     * back to the volatilities and correlations of the Brownian motions,
     * without a discretisation error.
     *
     * **A mean reversion the sample does not measure** — b >= 1, or a below
     * its own standard error — would come with a long-run rate that means
     * nothing. That rate is then taken as a random walk (b = 1, c = 0) and
     * the rest estimated again under it. This is a guard, not a test of the
     * mean reversion: a unit-root test (Dickey & Fuller 1979) asks for close
     * to three standard errors, which decades of a short rate rarely give.
     *
     * Sample them weekly: series fixed at different hours of the day are not
     * simultaneous, which biases a correlation of daily moves towards zero.
     *
     * @param spot the exchange rate itself, not its logarithm.
     * @throws InvalidInput on series of different lengths, fewer than 30
     *         observations, a constant or non-finite series, or a spot <= 0.
     */
    HistoricalCurrencyEstimate estimate_historical_currency_dynamics(const std::vector<Real> &domestic,
                                                                     const std::vector<Real> &foreign,
                                                                     const std::vector<Real> &spot, Time dt);

    /**
     * @brief The volatility alone, sd(Δr) / sqrt(dt), for when the mean
     *        reversion and the long-run level are chosen rather than
     *        estimated. Over a daily step the drift is negligible against
     *        the diffusion, so this does not depend on them.
     */
    Real estimate_historical_volatility(const std::vector<Real> &rates, Time dt);

} // namespace quantModeling

#endif // QM_MARKET_HISTORICAL_RATE_DYNAMICS_HPP
