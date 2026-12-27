#ifndef MARKET_HESTON_CALIBRATION_HPP
#define MARKET_HESTON_CALIBRATION_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_exact.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_h1.hpp"
#include "quantModeling/market/calibration/levenberg_marquardt.hpp"
#include "quantModeling/market/calibration/objective_function.hpp"
#include "quantModeling/models/equity/heston.hpp"

#include <cstddef>
#include <optional>
#include <vector>

namespace quantModeling
{

    /// One point of the implied-vol surface to fit: a strike, its maturity
    /// and its Black implied vol.
    struct HestonCalibrationQuote
    {
        Real strike = 0.0;
        Real ttm = 0.0;
        Real implied_vol = 0.0;
        Real weight = 1.0; ///< shapes the fit only -- see calibration::ObjectiveFunction's convention
    };

    /**
     * Weighted least-squares objective for Heston on a whole surface (every
     * maturity at once: Heston's five parameters are shared by all of them).
     *
     * residual_i = (heston_price_i - market_price_i) / market_vega_i, where
     * the market price is Black-76 at the quoted vol and each quote is priced
     * as its out-of-the-money option (put below the forward, call above).
     * To first order this is the model's implied vol minus the market's, so
     * the fit reads in vol points like the SVI and SABR calibrations, while
     * each residual costs a COS price instead of an implied-vol inversion
     * (roadmap chantier 0: calibrate in price, weight by vega). The exact
     * implied-vol error is measured once at the end (HestonCalibration).
     *
     * Parameters are packed [v0, kappa, theta, xi, rho]. Quotes sharing a
     * maturity are priced by one heston_cos_prices call.
     */
    class HestonSurfaceObjective final : public calibration::ObjectiveFunction
    {
      public:
        /// `rates`: Heston under Hull-White rates, each quote priced by the
        /// route rates.approximation names (heston_hull_white_h1.hpp) on the same forward
        /// and discount factor; rho_{S,v} is then bounded to the interval
        /// that keeps the (S, v, r) correlation matrix positive semi-definite.
        /// `pde`: the grid of the exact route.
        HestonSurfaceObjective(std::vector<HestonCalibrationQuote> quotes, Real spot,
                               Real rate, Real dividend,
                               const HestonCOSSettings &cos = {},
                               std::optional<HullWhiteRatesForEquity> rates = std::nullopt,
                               const HestonHullWhitePdeSettings &pde = {});

        std::size_t num_params() const override { return 5; }
        std::size_t num_residuals() const override { return n_quotes_; }
        std::size_t num_maturities() const { return slices_.size(); }
        /// Whether the quotes are priced by the PDE of heston_hull_white_exact.hpp.
        bool exact_route() const noexcept;

        /// Infinite where the route has no price: an affine approximation
        /// refused, a series that has not converged, or an exact price outside
        /// its no-arbitrage bounds or not finite.
        std::vector<Real> residuals(const std::vector<Real> &params) const override;
        std::vector<Real> weights() const override;
        std::vector<Real> lower_bounds() const override;
        std::vector<Real> upper_bounds() const override;

        static HestonParams unpack(const std::vector<Real> &params) noexcept;
        static std::vector<Real> pack(const HestonParams &p);

        /// v0 = theta = the variance of the quote nearest the money at the
        /// shortest maturity, crossed with a small grid of mean-reversion
        /// speeds, vols of vol and correlations: a single start is not
        /// reliable (the kappa/xi valley of the Heston fit is flat).
        std::vector<std::vector<Real>> initial_guess_candidates() const;

        /// Model implied vol minus market implied vol, per quote, in input
        /// order (NaN where the model price has no Black-76 implied vol, and
        /// for a whole maturity where its series has not converged or one of
        /// its exact prices is outside its no-arbitrage bounds: they come from
        /// one series).
        std::vector<Real> implied_vol_errors(const HestonParams &p) const;

      private:
        struct Slice
        {
            Real ttm;
            Real forward;
            Real discount;
            std::vector<std::size_t> index; ///< positions in the input order
            std::vector<Real> strikes;
        };

        /// NaN for the maturities Heston's or the exact route has no price at.
        std::vector<Real> model_prices(const HestonParams &p, bool calls_only) const;

        std::vector<HestonCalibrationQuote> quotes_;
        std::vector<Slice> slices_;
        std::vector<Real> market_price_;
        std::vector<Real> market_vega_;
        std::vector<bool> is_call_;
        std::size_t n_quotes_;
        HestonCOSSettings cos_;
        std::optional<HullWhiteRatesForEquity> rates_;
        HestonHullWhitePdeSettings pde_;
    };

    struct HestonCalibration
    {
        HestonParams params;
        calibration::CalibrationReport report; ///< the winning start's LM report (vega-scaled residuals; iterations over scouting + continuation)
        Real iv_rmse = 0.0;                    ///< exact implied-vol RMSE, vol points
        Real iv_worst = 0.0;                   ///< exact worst |implied-vol error|, vol points
        std::size_t n_quotes = 0;
        std::size_t n_unpriced = 0; ///< quotes without a model price or its Black-76 implied vol (left out of the RMSE)
        std::size_t n_maturities = 0;
        std::size_t n_starts = 0;
        bool feller = false; ///< 2 kappa theta > xi^2 (informational, see heston.hpp)
        /// Model implied vol minus market implied vol per quote, input order
        /// (NaN where the model price has no Black-76 implied vol).
        std::vector<Real> iv_errors;
    };

    /**
     * Fit Heston (v0, kappa, theta, xi, rho) to a surface of implied vols by
     * Levenberg-Marquardt: every candidate start runs a few scouting
     * iterations, the two best go on to convergence, and the lowest cost
     * wins. The starts run on at most available_cpus() threads. `spot`, `rate` and `dividend` set each maturity's forward and
     * discount factor (flat rate and yield, the convention of the vol-surface
     * pipeline the quotes usually come from).
     *
     * A maturity whose series 8 times cos.max_terms leave unfinished has no
     * value (#851); heston_cos_prices itself stops at max_terms.
     *
     * Throws InvalidInput on an empty surface or a non-positive input.
     */
    /**
     * The Levenberg-Marquardt settings of the Heston fit (#97): forward
     * differences (each objective call prices a whole surface), and
     * tolerances in the residuals' own unit, vol points -- a relative cost
     * change of 1e-9 or a gradient of 1e-7 is far below any bid-ask, where
     * the generic 1e-14 / 1e-10 kept a run going to its iteration cap.
     */
    calibration::LevenbergMarquardtSettings heston_lm_settings();

    HestonCalibration calibrate_heston(
        std::vector<HestonCalibrationQuote> quotes, Real spot, Real rate, Real dividend,
        const calibration::LevenbergMarquardtSettings &settings = heston_lm_settings(),
        const HestonCOSSettings &cos = {});

    /**
     * Heston's parameters fitted to the surface under Hull-White rates
     * (issue 616): the Hull-White calibration (a, sigma_r) and the two
     * rates correlations are given, and each quote is priced by the model's
     * own characteristic function under the T-forward measure
     * (heston_hull_white_exact.hpp), or by the approximation
     * rates.approximation names, instead of Heston's deterministic-rate one. The forwards and
     * discount factors are the quotes' own (spot, rate, dividend), as
     * calibrate_heston's: under Hull-White a call is P(0, T) E^T[(F_T - K)^+]
     * whatever the curve, so the curve only enters through them. The same
     * starts, settings and report as calibrate_heston; rho_{S,v} stays in
     * the interval spot_variance_correlation_interval allows (less 1e-3).
     * The multi-start search runs on H1-HW at rho_{v,r} = 0 and
     * Levenberg-Marquardt polishes its winner on the linear stand-in, then,
     * with rates.approximation = Exact (the default), on the stand-in plus
     * its gap to the exact route, measured with its slope in the parameters,
     * until the gap is the one predicted: the
     * exact route prices every quote of the result. With H1Linear it stops at the
     * stand-in. The report's iterations and wall time cover every stage.
     * settings.max_iterations bounds the search; each Levenberg-Marquardt run
     * of a polish (one per measure of the gap) gets what is left of it, and
     * never under 20 iterations (or max_iterations if smaller), so the total
     * can pass max_iterations (#862).
     *
     * Throws InvalidInput where no start could be left, for want of a price
     * next to it: the parameters would be a guess, not a fit (#829).
     */
    HestonCalibration calibrate_heston_hull_white(
        std::vector<HestonCalibrationQuote> quotes, Real spot, Real rate, Real dividend,
        const HullWhiteRatesForEquity &rates,
        const calibration::LevenbergMarquardtSettings &settings = heston_lm_settings(),
        const HestonCOSSettings &cos = {});

} // namespace quantModeling

#endif
