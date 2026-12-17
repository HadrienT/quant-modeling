#ifndef MARKET_CALIBRATION_LEVENBERG_MARQUARDT_HPP
#define MARKET_CALIBRATION_LEVENBERG_MARQUARDT_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/calibration/objective_function.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling::calibration
{

    struct LevenbergMarquardtSettings
    {
        std::size_t max_iterations = 200;
        std::size_t max_lambda_retries = 30; ///< per-iteration retries before giving up on that step
        Real initial_lambda = 1e-3;
        Real lambda_up = 10.0;
        Real lambda_down = 0.1;
        Real gradient_tol = 1e-10; ///< convergence on ||J^T W r||_inf
        Real step_tol = 1e-12;     ///< convergence on ||delta params||_inf, relative to ||params||_inf
        Real cost_tol = 1e-14;     ///< convergence on relative cost decrease
        Real fd_step = 1e-6;       ///< relative step for the finite-difference Jacobian
        /// Central differences (2 n objective calls per Jacobian, O(h^2)) or
        /// forward from the current residuals (n calls, O(h)): forward is
        /// enough when the objective is smooth and each call is expensive
        /// (a whole Heston surface).
        bool central_differences = true;
        /// Threads the finite-difference Jacobian's columns are computed on
        /// (each column its own objective calls, so the Jacobian is the same
        /// whatever the count); the objective's residuals() must then be
        /// safe to call concurrently.
        std::size_t jacobian_threads = 1;
    };

    struct CalibrationReport
    {
        std::vector<Real> params;
        std::size_t iterations = 0;
        Real rmse = 0.0;           ///< unweighted RMS of residuals(), in whatever unit residuals() returns
        Real worst_residual = 0.0; ///< max |residual|, unweighted
        bool converged = false;
        double wall_time_seconds = 0.0;
    };

    /**
     * Levenberg-Marquardt on a weighted nonlinear least-squares ObjectiveFunction.
     *
     * Box constraints are enforced by clamping every accepted step to
     * [lower_bounds(), upper_bounds()] (projected LM). That is a simplification
     * — a proper active-set or interior treatment would handle bounds more
     * carefully — but it is standard practice for the parameter counts this
     * framework targets (a handful of smile parameters per slice, not
     * thousands), and it composes with any objective without extra machinery.
     *
     * The Jacobian is central (or forward) finite differences; there is no analytic
     * gradient path yet because nothing in the tree is differentiable end to
     * end before WP17 (AAD). This is the numerical-Jacobian oracle that a
     * future AAD-based Jacobian must reproduce to machine precision.
     */
    CalibrationReport levenberg_marquardt(
        const ObjectiveFunction &objective,
        std::vector<Real> initial_params,
        const LevenbergMarquardtSettings &settings = {});

    /// Multi-start Levenberg-Marquardt (#715): every start scouts for a few
    /// iterations, the best `finalists` by RMSE continue to convergence.
    struct MultiStartSettings
    {
        std::size_t scout_iterations = 10;
        std::size_t finalists = 2;
        std::size_t threads = 1; ///< starts run at most this many at a time
    };

    /**
     * Levenberg-Marquardt from each of `starts`: a scouting leg of at most
     * `multi.scout_iterations` iterations per start, then the `multi.finalists`
     * lowest-RMSE starts continue from where their scouting stopped (a
     * finalist whose scouting already converged is not run again). The
     * returned report is the lowest-RMSE finalist's, its `iterations` the
     * total over both legs of that start (scouting + continuation: every
     * Jacobian evaluated on its path), and `settings.max_iterations` bounds
     * that total. `wall_time_seconds` covers the whole search.
     *
     * Throws InvalidInput when `starts` is empty.
     */
    CalibrationReport multi_start_levenberg_marquardt(
        const ObjectiveFunction &objective,
        const std::vector<std::vector<Real>> &starts,
        const LevenbergMarquardtSettings &settings = {},
        const MultiStartSettings &multi = {});

} // namespace quantModeling::calibration

#endif
