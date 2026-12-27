#include "quantModeling/market/calibration/levenberg_marquardt.hpp"

#include <Eigen/Dense>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <limits>
#include <numeric>
#include <utility>

namespace quantModeling::calibration
{

    namespace
    {

        Real clamp_to_bounds(Real x, Real lo, Real hi)
        {
            return std::min(std::max(x, lo), hi);
        }

        std::vector<Real> clamp_params(std::vector<Real> params,
                                       const std::vector<Real> &lower,
                                       const std::vector<Real> &upper)
        {
            for (std::size_t j = 0; j < params.size(); ++j)
                params[j] = clamp_to_bounds(params[j], lower[j], upper[j]);
            return params;
        }

        Real weighted_cost(const std::vector<Real> &r, const std::vector<Real> &w)
        {
            Real cost = 0.0;
            for (std::size_t i = 0; i < r.size(); ++i)
                cost += w[i] * r[i] * r[i];
            return cost;
        }

        Real max_abs(const std::vector<Real> &v)
        {
            Real m = 0.0;
            for (const Real x : v)
                m = std::max(m, std::abs(x));
            return m;
        }

        bool all_finite(const std::vector<Real> &v)
        {
            return std::all_of(v.begin(), v.end(), [](Real x)
                               { return std::isfinite(x); });
        }

        /// Finite-difference Jacobian (residuals x params), unweighted:
        /// central, or forward from the current residuals r0 (half the
        /// objective calls; backward at an upper bound). `no_value` is set
        /// when a bump has none.
        Eigen::MatrixXd numerical_jacobian(const ObjectiveFunction &objective,
                                           const std::vector<Real> &params,
                                           const std::vector<Real> &r0,
                                           const std::vector<Real> &lower,
                                           const std::vector<Real> &upper,
                                           Real fd_step, bool central, std::size_t threads, bool &no_value)
        {
            const auto m = static_cast<Eigen::Index>(objective.num_residuals());
            const auto n = static_cast<Eigen::Index>(objective.num_params());
            Eigen::MatrixXd J(m, n);
            std::vector<char> refused(params.size(), 0);

            const auto column = [&](Eigen::Index j)
            {
                const auto jj = static_cast<std::size_t>(j);
                const Real h = fd_step * std::max(Real(1.0), std::abs(params[jj]));

                // The parameter moved by h inside the bounds and its residuals,
                // or the current point where the objective has no value there.
                const auto moved = [&](Real step) -> std::pair<Real, std::vector<Real>>
                {
                    std::vector<Real> p = params;
                    p[jj] = clamp_to_bounds(params[jj] + step, lower[jj], upper[jj]);
                    if (p[jj] == params[jj])
                        return {params[jj], r0};
                    std::vector<Real> r = objective.residuals(p);
                    if (!all_finite(r))
                    {
                        refused[jj] = 1;
                        return {params[jj], r0};
                    }
                    return {p[jj], std::move(r)};
                };
                const auto [up, r_up] = moved(h);
                // Forward differences turn backward where nothing is above.
                const auto [down, r_dn] = central || up == params[jj] ? moved(-h) : std::pair(params[jj], r0);
                const Real denom = up - down;

                for (Eigen::Index i = 0; i < m; ++i)
                {
                    const auto ii = static_cast<std::size_t>(i);
                    J(i, j) = (denom != 0.0) ? (r_up[ii] - r_dn[ii]) / denom : Real(0.0);
                }
            };
            if (threads <= 1 || n <= 1)
            {
                for (Eigen::Index j = 0; j < n; ++j)
                    column(j);
                no_value = std::find(refused.begin(), refused.end(), 1) != refused.end();
                return J;
            }
            // Columns in batches of `threads`, each writing its own column.
            for (Eigen::Index first = 0; first < n; first += static_cast<Eigen::Index>(threads))
            {
                const Eigen::Index last = std::min(n, first + static_cast<Eigen::Index>(threads));
                std::vector<std::future<void>> batch;
                for (Eigen::Index j = first + 1; j < last; ++j)
                    batch.push_back(std::async(std::launch::async, column, j));
                column(first);
                for (auto &f : batch)
                    f.get();
            }
            no_value = std::find(refused.begin(), refused.end(), 1) != refused.end();
            return J;
        }

        /**
         * The damped step in the box: the minimiser of the local quadratic
         * model g.d + d'H d / 2 over the parameters not in `fixed`, the fixed
         * ones staying where they are. A parameter the step takes past a bound
         * is put on that bound and the others are solved again knowing it, so
         * that they do not compensate a move that is not made (#789). At most
         * one solve per parameter; a single solve of the whole system when no
         * bound is met.
         */
        std::vector<Real> step_in_the_box(const Eigen::MatrixXd &H, const Eigen::VectorXd &g,
                                          const std::vector<Real> &params,
                                          const std::vector<Real> &lower, const std::vector<Real> &upper,
                                          std::vector<char> fixed)
        {
            const std::size_t n = params.size();
            std::vector<Real> candidate = params;
            for (;;)
            {
                std::vector<Eigen::Index> free;
                Eigen::VectorXd moved = Eigen::VectorXd::Zero(static_cast<Eigen::Index>(n));
                for (std::size_t j = 0; j < n; ++j)
                {
                    if (fixed[j])
                        moved(static_cast<Eigen::Index>(j)) = candidate[j] - params[j];
                    else
                        free.push_back(static_cast<Eigen::Index>(j));
                }
                if (free.empty())
                    return candidate;

                Eigen::VectorXd delta;
                if (free.size() == n)
                    delta = H.ldlt().solve(-g);
                else
                {
                    const Eigen::VectorXd rhs = -(g + H * moved);
                    delta = Eigen::MatrixXd(H(free, free)).ldlt().solve(Eigen::VectorXd(rhs(free)));
                }

                bool met_a_bound = false;
                for (std::size_t i = 0; i < free.size(); ++i)
                {
                    const auto j = static_cast<std::size_t>(free[i]);
                    const Real raw = params[j] + delta(static_cast<Eigen::Index>(i));
                    candidate[j] = clamp_to_bounds(raw, lower[j], upper[j]);
                    if (candidate[j] != raw && std::isfinite(raw))
                    {
                        fixed[j] = 1;
                        met_a_bound = true;
                    }
                }
                if (!met_a_bound)
                    return candidate;
            }
        }

    } // namespace

    CalibrationReport levenberg_marquardt(
        const ObjectiveFunction &objective,
        std::vector<Real> initial_params,
        const LevenbergMarquardtSettings &settings)
    {
        const auto start = std::chrono::steady_clock::now();

        check_stop(settings.stop);
        const std::size_t n = objective.num_params();
        const std::size_t m = objective.num_residuals();
        const std::vector<Real> lower = objective.lower_bounds();
        const std::vector<Real> upper = objective.upper_bounds();
        const std::vector<Real> w = objective.weights();

        std::vector<Real> params = clamp_params(std::move(initial_params), lower, upper);
        std::vector<Real> r = objective.residuals(params);
        Real cost = weighted_cost(r, w);

        Real lambda = settings.initial_lambda;
        bool converged = false;
        bool no_value = !std::isfinite(cost); // met by the current iteration
        std::size_t iterations_done = 0;

        // A start the objective cannot value has no slope to follow: it is
        // returned as it is, not converged.
        for (std::size_t iter = 0; std::isfinite(cost) && iter < settings.max_iterations; ++iter)
        {
            check_stop(settings.stop);
            ++iterations_done;
            no_value = false;

            Eigen::MatrixXd J;
            if (const std::vector<Real> analytic = objective.jacobian(params); !analytic.empty())
            {
                if (analytic.size() != m * n)
                    throw InvalidInput("levenberg_marquardt: jacobian() must return num_residuals() x num_params() "
                                       "values");
                J = Eigen::Map<const Eigen::Matrix<Real, Eigen::Dynamic, Eigen::Dynamic, Eigen::RowMajor>>(
                    analytic.data(), static_cast<Eigen::Index>(m), static_cast<Eigen::Index>(n));
            }
            else
                J = numerical_jacobian(objective, params, r, lower, upper, settings.fd_step,
                                       settings.central_differences, settings.jacobian_threads, no_value);

            Eigen::VectorXd rw(static_cast<Eigen::Index>(m));
            Eigen::MatrixXd Jw = J;
            for (std::size_t i = 0; i < m; ++i)
            {
                const Real sw = std::sqrt(w[i]);
                rw(static_cast<Eigen::Index>(i)) = sw * r[i];
                Jw.row(static_cast<Eigen::Index>(i)) *= sw;
            }

            const Eigen::MatrixXd JTJ = Jw.transpose() * Jw;
            const Eigen::VectorXd JTr = Jw.transpose() * rw;

            // A parameter on a bound that the descent direction would cross is
            // held there for this iteration; its gradient is not zero at the
            // constrained optimum, so convergence is read on the others
            // (first-order conditions of a box-constrained minimum).
            std::vector<char> held(n, 0);
            Real projected_gradient = 0.0;
            for (std::size_t j = 0; j < n; ++j)
            {
                const Real gj = JTr(static_cast<Eigen::Index>(j));
                held[j] = (params[j] <= lower[j] && gj > 0.0) || (params[j] >= upper[j] && gj < 0.0);
                if (!held[j])
                    projected_gradient = std::max(projected_gradient, std::abs(gj));
            }
            if (projected_gradient < settings.gradient_tol)
            {
                converged = !no_value;
                break;
            }

            Eigen::VectorXd diag = JTJ.diagonal();
            for (Eigen::Index j = 0; j < diag.size(); ++j)
                diag(j) = std::max(diag(j), Real(1e-15));

            bool step_accepted = false, settled = false;
            for (std::size_t retry = 0; retry < settings.max_lambda_retries && !step_accepted; ++retry)
            {
                if (retry > 0)
                    check_stop(settings.stop);
                Eigen::MatrixXd augmented = JTJ;
                for (Eigen::Index j = 0; j < augmented.rows(); ++j)
                    augmented(j, j) += lambda * diag(j);

                const std::vector<Real> candidate = step_in_the_box(augmented, JTr, params, lower, upper, held);
                Real step_inf = 0.0;
                for (std::size_t j = 0; j < n; ++j)
                    step_inf = std::max(step_inf, std::abs(candidate[j] - params[j]));

                const std::vector<Real> r_candidate = objective.residuals(candidate);
                const Real candidate_cost = weighted_cost(r_candidate, w);
                no_value = no_value || !std::isfinite(candidate_cost);

                if (candidate_cost < cost)
                {
                    const Real rel_decrease = (cost > 0.0) ? (cost - candidate_cost) / cost : 0.0;

                    params = candidate;
                    r = r_candidate;
                    cost = candidate_cost;
                    lambda *= settings.lambda_down;
                    step_accepted = true;

                    const Real params_inf = std::max(Real(1.0), max_abs(params));
                    if (step_inf < settings.step_tol * params_inf || rel_decrease < settings.cost_tol)
                        settled = true;
                }
                else
                {
                    lambda *= settings.lambda_up;
                }
            }

            // A step made small by the refusal of longer ones is no optimum.
            converged = settled && !no_value;
            if (!step_accepted || settled)
                break;
        }

        CalibrationReport report;
        report.params = params;
        report.iterations = iterations_done;
        report.converged = converged;
        report.met_no_value = no_value;

        Real sum_sq = 0.0;
        Real worst = 0.0;
        for (const Real ri : r)
        {
            sum_sq += ri * ri;
            worst = std::max(worst, std::abs(ri));
        }
        report.rmse = (m > 0) ? std::sqrt(sum_sq / static_cast<Real>(m)) : Real(0.0);
        report.worst_residual = worst;

        const auto end = std::chrono::steady_clock::now();
        report.wall_time_seconds = std::chrono::duration<double>(end - start).count();

        return report;
    }

    CalibrationReport multi_start_levenberg_marquardt(
        const ObjectiveFunction &objective,
        const std::vector<std::vector<Real>> &starts,
        const LevenbergMarquardtSettings &settings,
        const MultiStartSettings &multi)
    {
        if (starts.empty())
            throw InvalidInput("multi_start_levenberg_marquardt: no start");
        const auto t0 = std::chrono::steady_clock::now();
        const std::size_t threads = std::max<std::size_t>(1, multi.threads);

        // The starts are independent and the objective is read-only: they run
        // in parallel, at most `threads` at a time.
        auto run_all = [&](const std::vector<std::vector<Real>> &from,
                           const std::vector<LevenbergMarquardtSettings> &s)
        {
            std::vector<CalibrationReport> out(from.size());
            for (std::size_t first = 0; first < from.size(); first += threads)
            {
                std::vector<std::future<CalibrationReport>> runs;
                for (std::size_t i = first; i < std::min(from.size(), first + threads); ++i)
                    runs.push_back(std::async(std::launch::async, [&objective, si = s[i], start = from[i]]
                                              { return levenberg_marquardt(objective, start, si); }));
                for (std::size_t i = 0; i < runs.size(); ++i)
                    out[first + i] = runs[i].get();
            }
            return out;
        };

        LevenbergMarquardtSettings scout = settings;
        scout.max_iterations = std::min(settings.max_iterations, multi.scout_iterations);
        std::vector<CalibrationReport> scouted =
            run_all(starts, std::vector<LevenbergMarquardtSettings>(starts.size(), scout));
        std::vector<std::size_t> order(scouted.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b)
                         { return scouted[a].rmse < scouted[b].rmse; });

        // A finalist continues from its scouting's end with the iterations
        // left of the budget (a fresh lambda: a scouting leg that stopped on
        // a step it could not take gets another try); one whose scouting
        // converged or exhausted the budget keeps its report.
        std::vector<CalibrationReport> finals;
        std::vector<std::vector<Real>> resume;
        std::vector<LevenbergMarquardtSettings> resume_settings;
        std::vector<std::size_t> resumed_from;
        for (std::size_t k = 0; k < std::min(std::max<std::size_t>(1, multi.finalists), order.size()); ++k)
        {
            const CalibrationReport &s = scouted[order[k]];
            if (s.converged || s.iterations >= settings.max_iterations)
                finals.push_back(s);
            else
            {
                LevenbergMarquardtSettings rest = settings;
                rest.max_iterations = settings.max_iterations - s.iterations;
                resume.push_back(s.params);
                resume_settings.push_back(rest);
                resumed_from.push_back(order[k]);
            }
        }
        std::vector<CalibrationReport> continued = run_all(resume, resume_settings);
        for (std::size_t i = 0; i < continued.size(); ++i)
        {
            continued[i].iterations += scouted[resumed_from[i]].iterations;
            finals.push_back(std::move(continued[i]));
        }

        CalibrationReport best;
        Real best_rmse = std::numeric_limits<Real>::infinity();
        for (auto &report : finals)
            if (report.rmse < best_rmse || best.params.empty())
            {
                best_rmse = report.rmse;
                best = std::move(report);
            }
        best.wall_time_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return best;
    }

} // namespace quantModeling::calibration
