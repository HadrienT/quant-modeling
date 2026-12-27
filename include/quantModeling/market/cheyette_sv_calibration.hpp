#ifndef QM_MARKET_CHEYETTE_SV_CALIBRATION_HPP
#define QM_MARKET_CHEYETTE_SV_CALIBRATION_HPP

#include "quantModeling/engines/analytic/cheyette_sv_swaption.hpp"
#include "quantModeling/market/calibration/levenberg_marquardt.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/models/rates/cheyette_sv.hpp"

#include <vector>

namespace quantModeling
{

    /// One strike of a swaption smile, in normal (Bachelier) volatility.
    struct SwaptionSmileQuote
    {
        Time expiry;
        Time tenor;
        Real strike;
        Real normal_vol;
        Real weight = 1.0; ///< shapes the fit only
    };

    struct CheyetteSvCalibrationSettings
    {
        int fixed_frequency = 1;
        int float_frequency = 4;
        CheyetteSvTransformSettings transform{};
        /// Threads of the Jacobian's columns; the fit does not depend on it.
        std::size_t threads = 1;
        calibration::StopTest stop = {}; ///< LevenbergMarquardtSettings::stop
    };

    struct CheyetteSvCalibration
    {
        CheyetteSvParams params;
        /// In basis points of normal volatility, params in the fit's
        /// coordinates (ln alpha, beta, ln epsilon, bucket by bucket).
        calibration::CalibrationReport report;
        std::vector<Real> model_vols; ///< one per quote; NaN where the price implies none
    };

    /**
     * @brief Fits alpha, beta and epsilon of every bucket to swaption smiles
     *        by the transform pricer (blueprint/wp/39-rates-smile.md §5).
     *
     * `initial` gives the starting point, the buckets and what is not fitted:
     * the rate's mean reversion, kappa1, kappa2, theta and sigma0, as in
     * Brongers 2026 (arXiv 2608.29423, Table 1). The residual is his
     * eq. 4.16, the price's error over the quote's normal vega, floored at a
     * fifth of the at-the-money vega. alpha within [1e-5, 0.2], |beta| <= 3,
     * epsilon within [1e-3, 3].
     *
     * @throws InvalidInput without at least as many quotes as parameters, on
     *         a bucket with fewer than three quotes that expire after its
     *         start (nothing would determine it), or on a quote that is not positive or finite.
     */
    CheyetteSvCalibration calibrate_cheyette_sv(const DiscountCurve &discount, const DiscountCurve &projection,
                                                const CheyetteSvParams &initial,
                                                const std::vector<SwaptionSmileQuote> &quotes,
                                                const CheyetteSvCalibrationSettings &settings = {});

} // namespace quantModeling

#endif // QM_MARKET_CHEYETTE_SV_CALIBRATION_HPP
