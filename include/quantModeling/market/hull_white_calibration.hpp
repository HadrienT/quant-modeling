#ifndef QM_MARKET_HULL_WHITE_CALIBRATION_HPP
#define QM_MARKET_HULL_WHITE_CALIBRATION_HPP

#include "quantModeling/market/calibration/levenberg_marquardt.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/models/rates/hull_white_curve.hpp"

#include <array>
#include <optional>
#include <vector>

namespace quantModeling
{

    /// An at-the-money swaption quoted in normal (Bachelier) vol: expiry and
    /// tenor in years, the vol in rate units (0.01 = 100bp).
    struct SwaptionVolQuote
    {
        Time expiry;
        Time tenor;
        Real normal_vol;
        Real weight = 1.0; ///< shapes the fit only
    };

    struct HullWhiteCalibration
    {
        Real mean_reversion = 0.0;
        Real sigma = 0.0;
        /// False when a was fixed or the fit stopped at a bound of a: σ alone
        /// then follows the quotes (hull_white_calibration_sensitivity).
        bool mean_reversion_free = false;
        /// rmse and worst_residual in basis points of normal vol.
        calibration::CalibrationReport report;
        std::vector<Real> strikes;     ///< the ATM forward swap rate of each quote
        std::vector<Real> market_vols; ///< normal vol, rate units
        std::vector<Real> model_vols;  ///< the calibrated model's, same unit
    };

    /// The model's ATM normal vol for one quote: Hull-White price inverted
    /// through Bachelier on the quote's own forward and annuity.
    Real hull_white_atm_normal_vol(const HullWhiteCurveModel &model, Time expiry, Time tenor,
                                   int fixed_frequency = 1, int float_frequency = 4);

    /**
     * @brief Calibrate Hull-White (a, σ) to a grid of ATM swaption normal
     *        vols (blueprint/wp/21-rates.md §3), on a fixed discount and
     *        projection curve.
     *
     * Residual = model normal vol − market normal vol, in basis points, so
     * the report reads in bp of vol. Levenberg-Marquardt within
     * a ∈ [1e-4, 1], σ ∈ [1e-5, 0.2]. With `fixed_mean_reversion`, only σ is
     * fitted: a constant-parameter Hull-White cannot match a whole cube, and
     * desks commonly fix a (from a historical or Bermudan-vs-European
     * argument) and fit σ to the co-terminal swaptions the trade depends on.
     * `stop`: LevenbergMarquardtSettings::stop.
     */
    HullWhiteCalibration calibrate_hull_white(const DiscountCurve &discount, const DiscountCurve &projection,
                                              const std::vector<SwaptionVolQuote> &quotes,
                                              int fixed_frequency = 1, int float_frequency = 4,
                                              std::optional<Real> fixed_mean_reversion = std::nullopt,
                                              const calibration::StopTest &stop = {});

    /**
     * @brief How a calibration of (a, σ) moves with what it was fitted to:
     *        the swaption vols and the curve's zero rates (WP 23 §14.13, lot
     *        X8; issue #320).
     *
     * At the optimum the gradient of the cost vanishes,
     * F(θ; z, m) = J(θ, z)ᵀ W (v(θ, z) − m) = 0, v the model's vols and
     * J = ∂v/∂θ, so by the implicit function theorem
     * dθ/dm = (∂F/∂θ)⁻¹ JᵀW and dθ/dz = −(∂F/∂θ)⁻¹ ∂F/∂z. ∂F/∂θ keeps the
     * second derivatives of the vols (two parameters do not fit six quotes:
     * the residuals are not small). A mean reversion fixed, or at a bound of
     * calibrate_hull_white, is frozen: its rows are 0. The derivatives of
     * these smooth closed forms are central differences (error ~1e-9).
     *
     * The curve is the model's discount curve, which also projects (one
     * curve, as the SOFR market of the library's swaps); a zero rate z_k is
     * that of its k-th pillar, the curve rebuilt from the moved zero rates
     * with its own extrapolation.
     */
    struct HullWhiteCalibrationSensitivity
    {
        /// False when a was fixed or sits at a bound: only σ moves.
        bool mean_reversion_free = false;
        /// (da, dσ) / d vol_j, one per quote.
        std::vector<std::array<Real, 2>> to_vols;
        /// (da, dσ) / d z_k, one per pillar of the model's discount curve.
        std::vector<std::array<Real, 2>> to_zero_rates;
    };

    /// The central difference of the gradient F in θ takes the steps of J
    /// (1e-4 in a, 1 % of σ): ~1e-5 of relative error in dθ/dm against a
    /// recalibration. Ten times those steps, xVA's until issue #637, left
    /// ~1e-3.
    /// @throws InvalidInput without a quote, or when the vols do not
    ///         determine a and σ separately (∂F/∂θ singular).
    HullWhiteCalibrationSensitivity hull_white_calibration_sensitivity(const HullWhiteCurveModel &model,
                                                                       const std::vector<SwaptionVolQuote> &quotes,
                                                                       int fixed_frequency, int float_frequency,
                                                                       bool mean_reversion_fixed);

} // namespace quantModeling

#endif // QM_MARKET_HULL_WHITE_CALIBRATION_HPP
