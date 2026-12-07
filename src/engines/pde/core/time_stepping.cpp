#include "quantModeling/engines/pde/core/time_stepping.hpp"

#include <cmath>
#include <stdexcept>

namespace quantModeling::pde
{
    void march(std::vector<Real> &u, Time tau0, Time tau1, std::size_t steps,
               const MarchSettings &settings, IOperatorProvider &L, bool smooth_start,
               IStepConstraint *constraint)
    {
        if (steps == 0)
            throw std::invalid_argument("march: needs at least one step");
        if (!(tau1 > tau0))
            throw std::invalid_argument("march: needs tau1 > tau0");
        if (settings.scheme == PdeScheme::Auto)
            throw std::invalid_argument("march: resolve PdeScheme::Auto before marching");

        const Real dt = (tau1 - tau0) / static_cast<Real>(steps);
        const std::size_t n = u.size();
        TridiagonalSolver solver;
        std::vector<Real> Lu(n), rhs(n), u_old(n);

        // (I + scale L(tau)) x = rhs, x at tau, under the constraint if any.
        const auto solve = [&](Time tau, Real scale, const std::vector<Real> &b, std::vector<Real> &x)
        {
            if (constraint != nullptr)
                constraint->solve(L.at(tau), scale, b, x, tau);
            else
                solver.solve_shifted(L.at(tau), scale, b, x);
        };
        // (I - dt L(tau + dt)) u = u: one implicit Euler step.
        const auto implicit_euler = [&](Time tau, Real h)
        { solve(tau + h, -h, u, u); };

        for (std::size_t k = 0; k < steps; ++k)
        {
            const Time tau = tau0 + static_cast<Real>(k) * dt;
            const Time tau_next = (k + 1 == steps) ? tau1 : tau + dt;
            const Real h = tau_next - tau;

            if (settings.scheme == PdeScheme::CrankNicolsonRannacher)
            {
                if (smooth_start && k < settings.rannacher_steps)
                {
                    implicit_euler(tau, 0.5 * h);
                    implicit_euler(tau + 0.5 * h, 0.5 * h);
                    continue;
                }
                // (I - h/2 L(tau+h)) u_new = (I + h/2 L(tau)) u
                L.at(tau).apply(u, Lu);
                for (std::size_t i = 0; i < n; ++i)
                    rhs[i] = u[i] + 0.5 * h * Lu[i];
                solve(tau_next, -0.5 * h, rhs, u);
            }
            else
            {
                // TR-BDF2, gamma = 2 - sqrt(2): a trapezoidal stage to
                // tau + gamma h, then BDF2 on (u, u*, u_new).
                static const Real gamma = 2.0 - std::sqrt(2.0);
                const Real hg = gamma * h;
                u_old = u;
                L.at(tau).apply(u, Lu);
                for (std::size_t i = 0; i < n; ++i)
                    rhs[i] = u[i] + 0.5 * hg * Lu[i];
                solve(tau + hg, -0.5 * hg, rhs, u); // u = u*
                const Real w_star = 1.0 / (gamma * (2.0 - gamma));
                const Real w_old = (1.0 - gamma) * (1.0 - gamma) / (gamma * (2.0 - gamma));
                for (std::size_t i = 0; i < n; ++i)
                    rhs[i] = w_star * u[i] - w_old * u_old[i];
                solve(tau_next, -(1.0 - gamma) / (2.0 - gamma) * h, rhs, u);
            }
        }
    }

} // namespace quantModeling::pde
