#ifndef QM_ENGINES_ANALYTIC_CHEYETTE_SV_SWAPTION_HPP
#define QM_ENGINES_ANALYTIC_CHEYETTE_SV_SWAPTION_HPP

#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/rates/cheyette_sv.hpp"

#include <vector>

namespace quantModeling
{

    struct CheyetteSvTransformSettings
    {
        /// How the swap rate's volatility sigma a(t, x, y) sees the curve.
        enum class Loading
        {
            Frozen,     ///< a at the expected state (Sepp & Rakhmonov 2025)
            FirstOrder, ///< and the first variation in its slope (Brongers 2026)
        };
        Loading loading = Loading::FirstOrder;
        /// How the equations in sigma are solved.
        enum class Volatility
        {
            Grid,      ///< finite differences in ln sigma
            Polynomial ///< the paper's E1 polynomials: to compare with its tables only
        };
        Volatility volatility = Volatility::Grid;
        int steps_per_year = 24; ///< of the expected state and of the equations in sigma; at least 48 in all
        int vol_points = 161;    ///< of the grid in ln sigma
        int frequencies = 48;    ///< of the Fourier integral; more for a strike beyond 8 sd
    };

    /**
     * @brief European swaptions under CheyetteSvModel, one expiry and swap,
     *        many strikes, by Fourier inversion: the fast approximation a
     *        calibration needs (blueprint/wp/39-rates-smile.md §5).
     *
     * Under the annuity measure the swap rate is a martingale,
     * dS = sigma a(t, x, y) dW, a = alpha dS/dx (Brongers 2026,
     * arXiv 2608.29423, eq. 2.12 and 2.21). Two approximations make its
     * transform tractable:
     *
     *  - the annuity's drift d ln A / dx is frozen along a deterministic
     *    path (xbar, ybar) of the state, that of sigma's mean (eq. 2.13);
     *  - a is replaced by its value there, a0 (eq. 2.14) or, FirstOrder, by
     *    a0 + a_x (x - xbar) + a_y (y - ybar), of which the transform keeps
     *    the first variation (eq. 2.23, 3.40).
     *
     * The transform and its variation then solve four linear equations in
     * (t, ln sigma) (eq. 3.43 to 3.47), by Crank-Nicolson and centred
     * differences. Volatility::Polynomial replaces them by the paper's
     * expansion in powers of sigma - theta (E1), which adds an error and
     * fails at a broad volatility; the paper calibrates its ordinary
     * regimes with it.
     *
     * The approximations' error is not zero: against the model's own prices,
     * up to 0.06 bp of normal volatility for FirstOrder in the paper's
     * ordinary regimes. simulate_swaption prices the model itself.
     *
     * `swap.fixed_rate` is not read; `swap.payer` gives the side.
     * @return today's value of the swaption struck at each of `strikes`.
     * @throws InvalidInput when a price is not finite, or a strike more than
     *         64 standard deviations from the forward.
     */
    std::vector<Real> cheyette_sv_swaptions(const InterestRateSwap &swap, Time expiry, const std::vector<Real> &strikes,
                                            const CheyetteSvModel &model,
                                            const CheyetteSvTransformSettings &settings = {});

} // namespace quantModeling

#endif // QM_ENGINES_ANALYTIC_CHEYETTE_SV_SWAPTION_HPP
