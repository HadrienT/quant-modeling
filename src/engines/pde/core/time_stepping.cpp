#include "quantModeling/engines/pde/core/time_stepping.hpp"

#include "quantModeling/engines/pde/core/adjoint.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quantModeling::pde
{
    namespace
    {
        void check(std::size_t steps, Time tau0, Time tau1, const MarchSettings &settings)
        {
            if (steps == 0)
                throw std::invalid_argument("march: needs at least one step");
            if (!(tau1 > tau0))
                throw std::invalid_argument("march: needs tau1 > tau0");
            if (settings.scheme == PdeScheme::Auto)
                throw std::invalid_argument("march: resolve PdeScheme::Auto before marching");
        }

        /// TR-BDF2's constants, gamma = 2 - sqrt(2).
        struct TrBdf2
        {
            Real gamma = 2.0 - std::sqrt(2.0);
            Real w_star = 1.0 / (gamma * (2.0 - gamma));
            Real w_old = (1.0 - gamma) * (1.0 - gamma) / (gamma * (2.0 - gamma));
            Real bdf = (1.0 - gamma) / (2.0 - gamma);
        };
    } // namespace

    void march(std::vector<Real> &u, Time tau0, Time tau1, std::size_t steps,
               const MarchSettings &settings, IOperatorProvider &L, bool smooth_start,
               IStepConstraint *constraint, MarchTape *tape)
    {
        check(steps, tau0, tau1, settings);

        const Real dt = (tau1 - tau0) / static_cast<Real>(steps);
        const std::size_t n = u.size();
        TridiagonalSolver solver;
        std::vector<Real> Lu(n), rhs(n), u_old(n);
        if (tape != nullptr)
        {
            tape->states.clear();
            tape->states.push_back(u);
        }

        // (I + scale L(tau)) x = rhs, x at tau, under the constraint if any.
        const auto solve = [&](Time tau, Real scale, const std::vector<Real> &b, std::vector<Real> &x)
        {
            if (constraint != nullptr)
                constraint->solve(L.at(tau), scale, b, x, tau);
            else
                solver.solve_shifted(L.at(tau), scale, b, x);
            if (tape != nullptr)
                tape->states.push_back(x);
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
                static const TrBdf2 c;
                const Real hg = c.gamma * h;
                u_old = u;
                L.at(tau).apply(u, Lu);
                for (std::size_t i = 0; i < n; ++i)
                    rhs[i] = u[i] + 0.5 * hg * Lu[i];
                solve(tau + hg, -0.5 * hg, rhs, u); // u = u*
                for (std::size_t i = 0; i < n; ++i)
                    rhs[i] = c.w_star * u[i] - c.w_old * u_old[i];
                solve(tau_next, -c.bdf * h, rhs, u);
            }
        }
    }

    void march_adjoint(std::vector<Real> &u_bar, Time tau0, Time tau1, std::size_t steps,
                       const MarchSettings &settings, IOperatorProvider &L, bool smooth_start,
                       IStepConstraint *constraint, const MarchTape &tape)
    {
        check(steps, tau0, tau1, settings);
        const bool cn = settings.scheme == PdeScheme::CrankNicolsonRannacher;
        const auto stages = [&](std::size_t k) -> std::size_t
        { return cn ? ((smooth_start && k < settings.rannacher_steps) ? 2 : 1) : 2; };
        std::size_t total = 1;
        for (std::size_t k = 0; k < steps; ++k)
            total += stages(k);
        if (tape.states.size() != total)
            throw std::invalid_argument("march_adjoint: the tape is not this march's");

        const Real dt = (tau1 - tau0) / static_cast<Real>(steps);
        const std::size_t n = u_bar.size();
        std::vector<Real> Lu(n), rhs(n), rhs_bar(n), tmp(n);
        Tridiagonal A_bar(n);
        const auto clear = [&]()
        {
            std::fill(A_bar.lower.begin(), A_bar.lower.end(), 0.0);
            std::fill(A_bar.diag.begin(), A_bar.diag.end(), 0.0);
            std::fill(A_bar.upper.begin(), A_bar.upper.end(), 0.0);
        };
        // The adjoint of solve(tau, scale, b, x): x_bar -> b_bar, and the
        // operator's adjoint handed over.
        const auto solve_adjoint = [&](Time tau, Real scale, const std::vector<Real> &b, const std::vector<Real> &x,
                                       const std::vector<Real> &x_bar, std::vector<Real> &b_bar)
        {
            clear();
            if (constraint != nullptr)
                constraint->solve_adjoint(L.at(tau), scale, b, x, tau, x_bar, b_bar, A_bar);
            else
                solve_shifted_adjoint(L.at(tau), scale, x, x_bar, b_bar, A_bar);
            L.adjoint(tau, A_bar);
        };
        // The adjoint of rhs = u + w L(tau) u: u_bar = rhs_bar + w L^T rhs_bar.
        const auto explicit_adjoint = [&](Time tau, Real w, const std::vector<Real> &u, const std::vector<Real> &r_bar,
                                          std::vector<Real> &out_bar)
        {
            clear();
            apply_adjoint(L.at(tau), w, u, r_bar, out_bar, A_bar);
            L.adjoint(tau, A_bar);
        };

        std::size_t cursor = total - 1; // the state the step being reversed produced last
        for (std::size_t k = steps; k-- > 0;)
        {
            const Time tau = tau0 + static_cast<Real>(k) * dt;
            const Time tau_next = (k + 1 == steps) ? tau1 : tau + dt;
            const Real h = tau_next - tau;
            const std::size_t m = stages(k);
            const std::vector<Real> &u_in = tape.states[cursor - m];

            if (cn && m == 2)
            {
                // Two implicit Euler half steps: u -> mid -> out.
                const std::vector<Real> &mid = tape.states[cursor - 1];
                const std::vector<Real> &out = tape.states[cursor];
                // The forward's own times: (tau + h/2) + h/2.
                solve_adjoint(tau + 0.5 * h + 0.5 * h, -0.5 * h, mid, out, u_bar, tmp);
                solve_adjoint(tau + 0.5 * h, -0.5 * h, u_in, mid, tmp, u_bar);
            }
            else if (cn)
            {
                const std::vector<Real> &out = tape.states[cursor];
                L.at(tau).apply(u_in, Lu);
                for (std::size_t i = 0; i < n; ++i)
                    rhs[i] = u_in[i] + 0.5 * h * Lu[i];
                solve_adjoint(tau_next, -0.5 * h, rhs, out, u_bar, rhs_bar);
                explicit_adjoint(tau, 0.5 * h, u_in, rhs_bar, u_bar);
            }
            else
            {
                static const TrBdf2 c;
                const Real hg = c.gamma * h;
                const std::vector<Real> &star = tape.states[cursor - 1];
                const std::vector<Real> &out = tape.states[cursor];
                // BDF2 stage: rhs2 = w* u* - w_old u_old.
                for (std::size_t i = 0; i < n; ++i)
                    rhs[i] = c.w_star * star[i] - c.w_old * u_in[i];
                solve_adjoint(tau_next, -c.bdf * h, rhs, out, u_bar, rhs_bar);
                std::vector<Real> star_bar(n), old_bar(n);
                for (std::size_t i = 0; i < n; ++i)
                {
                    star_bar[i] = c.w_star * rhs_bar[i];
                    old_bar[i] = -c.w_old * rhs_bar[i];
                }
                // Trapezoidal stage: rhs1 = u_old + hg/2 L(tau) u_old.
                L.at(tau).apply(u_in, Lu);
                for (std::size_t i = 0; i < n; ++i)
                    rhs[i] = u_in[i] + 0.5 * hg * Lu[i];
                solve_adjoint(tau + hg, -0.5 * hg, rhs, star, star_bar, rhs_bar);
                explicit_adjoint(tau, 0.5 * hg, u_in, rhs_bar, u_bar);
                for (std::size_t i = 0; i < n; ++i)
                    u_bar[i] += old_bar[i];
            }
            cursor -= m;
        }
    }

} // namespace quantModeling::pde
