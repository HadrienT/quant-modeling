#ifndef MARKET_SVI_CALIBRATION_HPP
#define MARKET_SVI_CALIBRATION_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/calibration/levenberg_marquardt.hpp"
#include "quantModeling/market/calibration/objective_function.hpp"
#include "quantModeling/market/raw_vol_surface.hpp"
#include "quantModeling/market/svi.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling
{

    /// One market observation to fit, already in the (log-moneyness, vol)
    /// coordinates a single SVI slice is calibrated in.
    struct SVISliceQuote
    {
        Real log_moneyness = 0.0; ///< k = ln(K / F_T)
        Real market_iv = 0.0;
        Real weight = 1.0; ///< shapes the fit only -- see ObjectiveFunction's convention
    };

    /**
     * Weighted least-squares objective for one SVI slice: residual_i =
     * svi_implied_vol(k_i) - market_iv_i, i.e. residuals in implied-vol
     * points, per the project's calibration-report convention. Parameters are
     * packed as [a, b, rho, m, sigma].
     */
    class SVISliceObjective final : public calibration::ObjectiveFunction
    {
      public:
        SVISliceObjective(std::vector<SVISliceQuote> quotes, Real ttm);

        std::size_t num_params() const override { return 5; }
        std::size_t num_residuals() const override { return quotes_.size(); }

        std::vector<Real> residuals(const std::vector<Real> &params) const override;
        std::vector<Real> weights() const override;
        std::vector<Real> lower_bounds() const override { return lower_; }
        std::vector<Real> upper_bounds() const override { return upper_; }

        static SVIParams unpack(const std::vector<Real> &params) noexcept;
        static std::vector<Real> pack(const SVIParams &p);

        /// A data-driven starting point: m0 = mean(k), sigma0 from the spread
        /// of k, b0 small and positive, rho0 = 0 (no skew assumed a priori),
        /// a0 set so the slice minimum roughly matches the smallest observed
        /// total variance.
        std::vector<Real> initial_guess() const;

        /// Several perturbations of initial_guess() (varying rho0 and the
        /// sigma0 scale), for calibrate_svi_slice's multi-start search. SVI
        /// is not convex: a single start can converge to a poor local
        /// optimum (or stall at a bound) on a real, noisy chain, even when
        /// it fits a clean synthetic one perfectly -- found by testing
        /// against a real GOOGL chain, where most slices failed to
        /// converge from the single data-driven start and several ended up
        /// outside the butterfly-arbitrage-free region entirely.
        std::vector<std::vector<Real>> initial_guess_candidates() const;

      private:
        std::vector<SVISliceQuote> quotes_;
        Real ttm_;
        std::vector<Real> lower_;
        std::vector<Real> upper_;
    };

    struct SVISliceCalibration
    {
        Real ttm = 0.0;
        SVIParams params;
        calibration::CalibrationReport report;
        bool butterfly_arbitrage_free = false;
    };

    namespace detail
    {
        /// The box of SVI's linear parameters for fixed (m, sigma), in the
        /// quasi-explicit coordinates of De Marco & Martini (Zeliade 2009):
        /// y = (k - m) / sigma, w = a + d y + c sqrt(y^2 + 1), c = b sigma,
        /// d = rho b sigma. a in [a_lo, a_hi], c in [0, c_hi], |d| <= rho_max c:
        /// exactly SVISliceObjective's bounds on a, b and rho.
        struct SviLinearBounds
        {
            Real a_lo = 0.0, a_hi = 0.0, c_hi = 0.0, rho_max = 0.999;
        };

        struct SviLinearFit
        {
            Real a = 0.0, c = 0.0, d = 0.0;
            Real cost = 0.0; ///< sum_i u_i (a + d y_i + c r_i - z_i)^2 at the fit
        };

        /// The exact minimiser of sum_i u_i (a + d y_i + c r_i - z_i)^2 on the
        /// polytope of `bounds` (r_i = sqrt(y_i^2 + 1)): a convex quadratic on
        /// a polytope, so its minimum is the lowest feasible minimiser over the
        /// affine hulls of the faces, which are enumerated (at most three of
        /// the six constraints active, 42 linear solves), as Zeliade's paper
        /// does on its own constraint set.
        SviLinearFit svi_linear_fit(const std::vector<Real> &y, const std::vector<Real> &z,
                                    const std::vector<Real> &u, const SviLinearBounds &bounds);

        /// The slice's weighted implied-vol cost minimised over (a, b, rho) for
        /// fixed (m, sigma): Gauss-Newton on sqrt(w / T), each step a
        /// svi_linear_fit in total variance, with backtracking so the cost
        /// never rises. `params` receives the minimiser; returns the cost
        /// sum_i weight_i (iv_model_i - iv_i)^2.
        Real svi_profile_cost(const std::vector<SVISliceQuote> &quotes, Real ttm, Real m, Real sigma,
                              const SviLinearBounds &bounds, SVIParams &params);
    } // namespace detail

    /**
     * Fit SVI to one maturity slice's cleaned quotes, by the quasi-explicit
     * reduction (De Marco & Martini, Zeliade 2009, cited by Bossu 2014 ch. 2
     * "Focus on SVI model fitting"; the two-step routine of Teng & Li 2025
     * §4.3): for fixed (m, sigma) the total variance is linear in (a, c, d),
     * so the cost profiled over them (detail::svi_profile_cost) leaves a
     * two-parameter search, run by Nelder-Mead in (m, ln sigma) from the best
     * points of a grid. Raw SVI's a, b and sigma trade off along a flat
     * valley when the quoted range shows little curvature; Levenberg-Marquardt
     * on all five parameters stopped there at its iteration cap on 95 of 140
     * stored slices (#794), so the slice returned depended on the path. The
     * profile removes that valley's three linear directions exactly.
     *
     * The cost is the objective's own (weighted implied-vol residuals, same
     * bounds as SVISliceObjective), and the candidates are ranked by it,
     * arbitrage-free ones first. `settings.max_iterations` bounds the
     * Nelder-Mead iterations of each start; `report.iterations` sums them
     * over the starts and `report.converged` says whether the chosen start
     * met its tolerance.
     */
    SVISliceCalibration calibrate_svi_slice(
        std::vector<SVISliceQuote> quotes, Real ttm,
        const calibration::LevenbergMarquardtSettings &settings = {});

    /**
     * Build SVISliceQuote observations directly from a RawVolSurface's
     * cleaned quotes at one maturity (matched to `ttm` within
     * `ttm_tolerance`, since a real chain's quotes for one expiry share one
     * TTM value by construction), weighted by Black-Scholes vega evaluated at
     * each quote's own market IV -- so the ATM region, which carries the most
     * information about the level of the smile, is not swamped by noisy wing
     * quotes with large absolute price but tiny vega.
     *
     * On quotes cleaned at ingestion (CleaningParams::ingestion_cleaned, WP 31
     * D4) the weight is instead 1 / (half-spread / vega)^2: the inverse
     * variance of the quote's IV error, the spread standing for its price
     * error, floored at 0.01 vol point. A quote with no spread keeps the vega.
     */
    std::vector<SVISliceQuote> svi_quotes_from_raw_surface(
        const RawVolSurface &surface, Real ttm, Real ttm_tolerance = 1e-9);

    /**
     * Calendar-arbitrage check between two already-calibrated adjacent
     * slices (shorter.ttm < longer.ttm): total variance must be
     * non-decreasing in maturity at every log-moneyness, i.e.
     * w_shorter(k) <= w_longer(k) for every k sampled on [k_min, k_max].
     */
    bool svi_slices_are_calendar_arbitrage_free(
        const SVISliceCalibration &shorter, const SVISliceCalibration &longer,
        Real k_min, Real k_max, std::size_t n_grid = 200);

} // namespace quantModeling

#endif
