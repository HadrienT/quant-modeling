#ifndef MARKET_JUMP_CALIBRATION_HPP
#define MARKET_JUMP_CALIBRATION_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/market/calibration/levenberg_marquardt.hpp"
#include "quantModeling/market/calibration/objective_function.hpp"
#include "quantModeling/market/heston_calibration.hpp"

#include <complex>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace quantModeling
{

    /**
     * The models with jumps a surface of implied vols can be fitted with,
     * and the order of their parameters here (blueprint/wp/43-jumps.md):
     *
     *  - Bates (1996): v0, kappa, theta, xi, rho, jump_intensity, jump_mean,
     *    jump_vol -- Heston plus log-normal jumps (eq. (1) of the paper,
     *    whose mean relative jump is e^{jump_mean + jump_vol^2 / 2} - 1);
     *  - Merton (1976): sigma, jump_intensity, jump_mean, jump_vol;
     *  - Kou (2002): sigma, jump_intensity, jump_prob_up, jump_eta_up,
     *    jump_eta_down -- double exponential log-jumps, of means
     *    1 / eta_up upwards and 1 / eta_down downwards.
     */
    enum class JumpModel
    {
        Bates,
        Merton,
        Kou
    };

    /// The parameters' names, in the order of every vector below.
    const std::vector<std::string> &jump_parameter_names(JumpModel model);
    /// Where jump_intensity sits in that order.
    std::size_t jump_intensity_index(JumpModel model) noexcept;

    /// E[exp(iu ln(F_T / F_0))]: the diffusion's characteristic function
    /// times exp(T psi(u)), psi the compensated compound Poisson exponent
    /// lambda (E[e^{iuJ}] - 1 - iu (E[e^J] - 1)), so that phi(-i) = 1.
    std::complex<Real> jump_log_return_characteristic_function(
        JumpModel model, const std::vector<Real> &params, Real u, Real ttm);

    /**
     * European prices of one maturity by the COS method (heston_cos.hpp) on
     * the function above. Throws COSSeriesNotConverged where the terms left
     * out could be worth more than 1 bp of implied vol at the money.
     */
    std::vector<Real> jump_cos_prices(
        JumpModel model, const std::vector<Real> &params, Real forward, const std::vector<Real> &strikes, Real ttm,
        Real discount_factor, bool is_call, const HestonCOSSettings &settings = {});

    /**
     * How strongly the jump parameters are drawn to their prior where the
     * surface does not settle them: a Tikhonov penalty, the squared distance
     * to a prior, one of the two usual choices (Cont & Tankov 2004, section
     * 3.2.1). They prefer the relative entropy, because their unknown is a
     * whole Levy measure with no natural distance; ours are three or four
     * numbers, which have one. Fixed, where they would set it from the
     * quotes' bid-ask (Morozov), which the smoothed surface does not carry. A
     * jump parameter one prior width away from its centre adds this much, in
     * vol and in quadrature, to the fit's RMSE. 10 bp of vol:
     * on SPY of 2026-12-04 it costs the fit under 1 bp of RMSE, where intensities
     * from 0.05 to 4 a year fit within 2 bp of each other under Bates
     * (blueprint/wp/43-jumps.md).
     */
    inline constexpr Real kJumpPriorWeight = 1e-3;

    /// The prior: its centre and width per jump parameter, in log for the
    /// intensity and Kou's two rates.
    struct JumpPrior
    {
        std::size_t index; ///< in jump_parameter_names order
        Real centre, width;
        bool log;
    };
    /// Bates and Merton: 0.59 jumps a year of mean -5 % and spread 7 %, what
    /// Bakshi, Cao & Chen (1997, table III, SVJ, all options) estimate on S&P
    /// 500 options. Kou: 1 jump a year, up with probability 0.4, eta 10 and 5
    /// (Kou 2002, section 5.2's example). Widths of a factor e, or 10 %.
    const std::vector<JumpPrior> &jump_prior(JumpModel model);

    /// The least-squares objective of calibrate_jumps: as
    /// HestonSurfaceObjective's, (model price - market price) / market vega
    /// of each quote's out-of-the-money option, a vol error to first order;
    /// then one residual per prior of a free parameter.
    class JumpSurfaceObjective final : public calibration::ObjectiveFunction
    {
      public:
        /// `fixed_intensity`: the jump intensity held there, every other
        /// parameter free (the profile of calibrate_jumps).
        JumpSurfaceObjective(JumpModel model, std::vector<HestonCalibrationQuote> quotes, Real spot, Real rate,
                             Real dividend, std::optional<Real> fixed_intensity = std::nullopt,
                             Real prior_weight = kJumpPriorWeight, const HestonCOSSettings &cos = {});

        std::size_t num_params() const override;
        std::size_t num_residuals() const override { return quotes_.size() + penalties_.size(); }
        std::size_t num_quotes() const { return quotes_.size(); }
        std::size_t num_maturities() const { return slices_.size(); }
        std::vector<Real> residuals(const std::vector<Real> &free) const override;
        std::vector<Real> weights() const override;
        std::vector<Real> lower_bounds() const override;
        std::vector<Real> upper_bounds() const override;

        /// Between the free parameters and the model's own vector.
        std::vector<Real> expand(const std::vector<Real> &free) const;
        std::vector<Real> reduce(const std::vector<Real> &params) const;

        /// Model implied vol minus market implied vol, input order; NaN where
        /// the model price has no Black-76 implied vol.
        std::vector<Real> implied_vol_errors(const std::vector<Real> &params) const;

        /// The Black vol of the quote nearest the money at the shortest maturity.
        Real short_at_the_money_vol() const;

      private:
        struct Slice
        {
            Real ttm, forward, discount;
            std::vector<std::size_t> index;
            std::vector<Real> strikes;
        };
        /// Calls, or each quote's out-of-the-money option.
        std::vector<Real> model_prices(const std::vector<Real> &params, bool calls_only) const;

        JumpModel model_;
        std::vector<HestonCalibrationQuote> quotes_;
        std::vector<Slice> slices_;
        std::vector<Real> market_price_, market_vega_;
        std::vector<bool> is_call_;
        std::vector<JumpPrior> penalties_;
        Real penalty_scale_ = 0.0;
        std::optional<Real> fixed_;
        HestonCOSSettings cos_;
    };

    /// The best fit with the jump intensity held at a value.
    struct JumpProfilePoint
    {
        Real intensity = 0.0;
        std::vector<Real> params;
        Real iv_rmse = 0.0; ///< vol points
    };

    struct JumpCalibration
    {
        JumpModel model = JumpModel::Bates;
        std::vector<Real> params; ///< jump_parameter_names order
        calibration::CalibrationReport report;
        Real iv_rmse = 0.0;
        Real iv_worst = 0.0;
        std::size_t n_quotes = 0;
        std::size_t n_unpriced = 0;
        std::size_t n_maturities = 0;
        std::size_t n_starts = 0;
        std::vector<Real> iv_errors;
        /// Refits at each intensity asked for: how flat the fit is along the
        /// direction vanillas identify worst.
        std::vector<JumpProfilePoint> profile;
    };

    /**
     * Fit one of the jump models to a surface of implied vols by multi-start
     * Levenberg-Marquardt, the quotes priced by COS.
     *
     * What a surface says about jumps is mostly in its short maturities: the
     * skewness and kurtosis jumps give a return fall with the horizon, those
     * of a stochastic variance rise first (Bates 1996, section 1). The
     * quotes should reach down to a few weeks. Even so lambda, the mean and
     * the spread of the jumps trade off against each other -- the surface
     * pins the jumps' contribution to the cumulants, lambda E[J^n], better
     * than its factors -- and, under Bates, against the vol of vol. So:
     *
     *  - Bates starts from Heston's own fit (`heston`, or fitted here)
     *    crossed with several jump settings;
     *  - `prior_weight` (kJumpPriorWeight): among settings that reprice the
     *    surface alike, the one nearest the prior; 0 for none;
     *  - `profile_intensities`: after the fit, every other parameter is
     *    refitted with the intensity held at each of these values, starting
     *    from the nearest point already fitted. Intensities whose iv_rmse is
     *    close to the fit's own reprice the vanillas about as well, and may
     *    not reprice an exotic the same way: that is the calibration's
     *    uncertainty, for the caller to show.
     *
     * Throws InvalidInput on an empty surface or a non-positive input.
     */
    JumpCalibration calibrate_jumps(
        JumpModel model, std::vector<HestonCalibrationQuote> quotes, Real spot, Real rate, Real dividend,
        const std::vector<Real> &profile_intensities = {},
        const std::optional<HestonParams> &heston = std::nullopt,
        const calibration::LevenbergMarquardtSettings &settings = heston_lm_settings(),
        Real prior_weight = kJumpPriorWeight);

} // namespace quantModeling

#endif
