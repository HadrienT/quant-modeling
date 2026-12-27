#ifndef MARKET_CALIBRATION_LEVENBERG_MARQUARDT_HPP
#define MARKET_CALIBRATION_LEVENBERG_MARQUARDT_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/calibration/objective_function.hpp"

#include <cstddef>
#include <exception>
#include <functional>
#include <vector>

namespace quantModeling::calibration
{

    /// A stop test: true to give up. A multi-start search calls it from each
    /// of its threads, at the same time. Empty: never stop.
    using StopTest = std::function<bool()>;

    /// A calibration its caller stopped (#846). It says nothing of the data or
    /// the model: not a PricingError nor a std::runtime_error on purpose, so
    /// that no handler takes it for a refusal of the inputs.
    struct CalibrationStopped final : std::exception
    {
        const char *what() const noexcept override { return "the calibration was stopped by its caller"; }
    };

    /// Throws CalibrationStopped when `stop` says so.
    inline void check_stop(const StopTest &stop)
    {
        if (stop && stop())
            throw CalibrationStopped();
    }

    struct LevenbergMarquardtSettings
    {
        std::size_t max_iterations = 200;
        std::size_t max_lambda_retries = 30; ///< per-iteration retries before giving up on that step
        Real initial_lambda = 1e-3;
        Real lambda_up = 10.0;
        Real lambda_down = 0.1;
        Real gradient_tol = 1e-10; ///< convergence on ||J^T W r||_inf over the parameters not held on a bound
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
        /// Read before the first objective call, at the start of every
        /// iteration, and before every step after the iteration's first (an
        /// iteration may try max_lambda_retries of them); true throws
        /// CalibrationStopped. It never changes an iterate: a run that is not
        /// stopped gives the same bits with or without it.
        StopTest stop = {};
    };

    struct CalibrationReport
    {
        std::vector<Real> params;
        std::size_t iterations = 0;
        Real rmse = 0.0;           ///< unweighted RMS of residuals(), in whatever unit residuals() returns
        Real worst_residual = 0.0; ///< max |residual|, unweighted
        bool converged = false;
        double wall_time_seconds = 0.0;
        /// The last iteration met a point the objective has no value at
        /// (objective_function.hpp), as a trial step or a finite-difference
        /// bump. The fit may be held at the edge of that region, where a step
        /// is small because the longer ones were refused: `converged` is then
        /// false, whatever the step and the cost say (#829).
        bool met_no_value = false;
    };

    /**
     * Levenberg-Marquardt on a weighted nonlinear least-squares ObjectiveFunction.
     *
     * Box constraints [lower_bounds(), upper_bounds()] are handled by an
     * active set (#789). A parameter on a bound with its gradient pointing
     * outwards is held there for the iteration and the normal equations are
     * solved on the others; one that the step would take past a bound is put
     * on it and the others are solved again. Convergence is read on the
     * gradient of the parameters not held, the first-order condition of a
     * box-constrained minimum. Clamping the free step instead (projected LM,
     * this function until #789) leaves the other parameters compensating a
     * move that is not made: a Heston-Hull-White fit with rho on its bound
     * stopped at the iteration cap, 15 bp of vol away from its optimum on one
     * quote. With no bound met the iterates are those of plain LM.
     *
     * The Jacobian is central (or forward) finite differences; there is no analytic
     * gradient path yet because nothing in the tree is differentiable end to
     * end before WP17 (AAD). This is the numerical-Jacobian oracle that a
     * future AAD-based Jacobian must reproduce to machine precision.
     *
     * Throws CalibrationStopped when `settings.stop` returns true.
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
