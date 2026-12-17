#include "quantModeling/engines/pde/pde_forward_1d.hpp"

#include "quantModeling/engines/pde/core/operator_1d.hpp"
#include "quantModeling/engines/pde/core/payoff.hpp"
#include "quantModeling/engines/pde/core/tridiagonal.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quantModeling::pde
{
    namespace
    {
        /// L(t) on the grid, cached when the model is time-homogeneous.
        class CalendarOperator
        {
          public:
            CalendarOperator(const IPdeModel1D &model, const Grid1D &grid)
                : model_(model), grid_(grid), L_(grid.size())
            {
                coef_.resize(grid.size());
            }

            const Tridiagonal &at(Time t)
            {
                if (built_ && (model_.time_homogeneous() || t == t_))
                    return L_;
                model_.coefficients(std::max(t, Time(0.0)), grid_.x, coef_.a, coef_.b, coef_.c);
                build_operator(grid_, coef_, L_);
                built_ = true;
                t_ = t;
                return L_;
            }

          private:
            const IPdeModel1D &model_;
            const Grid1D &grid_;
            Coefficients1D coef_;
            Tridiagonal L_;
            Time t_ = -1.0;
            bool built_ = false;
        };

        /// The times the model is read at on either side of the plan's
        /// nodes (#693): a node on a jump of the coefficients (within
        /// kJumpSegment of its left time, land_on_jumps) is read at the
        /// jump's left time by the step that ends there and at its right
        /// time by the step that starts there; any other time as itself.
        class JumpSides
        {
          public:
            JumpSides(const IPdeModel1D &model, const std::vector<PdeStep> &plan)
            {
                for (const auto &[left, right] : model.time_jumps())
                {
                    const PdeStep *near = nullptr;
                    for (const PdeStep &s : plan)
                        if (std::abs(s.t1 - left) < kJumpSegment &&
                            (near == nullptr || std::abs(s.t1 - left) < std::abs(near->t1 - left)))
                            near = &s;
                    if (near == nullptr)
                        continue;
                    const Time node = near->t1;
                    const auto it = std::find_if(sides_.begin(), sides_.end(), [&](const Side &x)
                                                 { return x.node == node; });
                    if (it == sides_.end())
                        sides_.push_back({node, left, right});
                    else
                    {
                        it->left = std::min(it->left, left);
                        it->right = std::max(it->right, right);
                    }
                }
            }

            Time start(Time t) const
            {
                for (const Side &x : sides_)
                    if (x.node == t)
                        return x.right;
                return t;
            }

            Time end(Time t) const
            {
                for (const Side &x : sides_)
                    if (x.node == t)
                        return x.left;
                return t;
            }

          private:
            struct Side
            {
                Time node, left, right;
            };
            std::vector<Side> sides_;
        };

        Tridiagonal transposed(const Tridiagonal &A)
        {
            const std::size_t n = A.size();
            Tridiagonal T(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                T.diag[i] = A.diag[i];
                if (i > 0)
                    T.lower[i] = A.upper[i - 1];
                if (i + 1 < n)
                    T.upper[i] = A.lower[i + 1];
            }
            return T;
        }
    } // namespace

    void land_on_jumps(std::vector<Time> &nodes, std::vector<Time> jumps)
    {
        if (nodes.size() < 2)
            return;
        std::sort(jumps.begin(), jumps.end());
        // Nodes already on a jump, which stay where they are.
        std::vector<char> moved(nodes.size(), 0);
        moved.front() = moved.back() = 1;
        for (Time j : jumps)
        {
            if (!(j > nodes.front() && j < nodes.back()))
                continue;
            // a = nodes[i] <= j < nodes[i + 1] = b.
            const std::size_t i =
                static_cast<std::size_t>(std::upper_bound(nodes.begin(), nodes.end(), j) - nodes.begin()) - 1;
            const std::size_t b = i + 1;
            if ((moved[i] && j - nodes[i] < kJumpSegment) || (moved[b] && nodes[b] - j < kJumpSegment))
                continue;
            const bool a_free = !moved[i], b_free = !moved[b];
            std::size_t k;
            if (a_free && (!b_free || j - nodes[i] <= nodes[b] - j))
                k = i;
            else if (b_free)
                k = b;
            else
            {
                nodes.insert(nodes.begin() + static_cast<std::ptrdiff_t>(b), j);
                moved.insert(moved.begin() + static_cast<std::ptrdiff_t>(b), 1);
                continue;
            }
            nodes[k] = j;
            moved[k] = 1;
        }
    }

    std::vector<PdeStep> forward_plan(const std::vector<Time> &maturities, std::size_t steps, std::size_t rannacher,
                                      const std::vector<Time> &jumps)
    {
        std::vector<Time> ends = maturities;
        std::sort(ends.begin(), ends.end());
        ends.erase(std::unique(ends.begin(), ends.end()), ends.end());
        if (ends.empty() || !(ends.front() > 0.0))
            throw std::invalid_argument("forward_plan: needs positive maturities");
        const Time T = ends.back();
        std::vector<PdeStep> plan;
        Time start = 0.0;
        for (std::size_t s = 0; s < ends.size(); ++s)
        {
            const Time end = ends[s];
            const std::size_t n = std::max<std::size_t>(
                2 * rannacher + 1,
                static_cast<std::size_t>(std::lround(static_cast<Real>(steps) * (end - start) / T)));
            const Time h = (end - start) / static_cast<Real>(n);
            std::vector<Time> nodes(n + 1);
            for (std::size_t k = 0; k <= n; ++k)
                nodes[k] = k == n ? end : start + static_cast<Real>(k) * h;
            // The coefficients' jumps inside the segment (#693).
            land_on_jumps(nodes, jumps);
            const std::size_t m = nodes.size() - 1;
            for (std::size_t k = 0; k < m; ++k)
            {
                const Time t0 = nodes[k], t1 = nodes[k + 1];
                // Implicit half steps after the Dirac (first segment) and
                // before each maturity (a payoff's kink, backward).
                const bool smooth = (s == 0 && k < rannacher) || (k + rannacher >= m);
                if (smooth)
                {
                    const Time mid = 0.5 * (t0 + t1);
                    plan.push_back({t0, mid, 1.0});
                    plan.push_back({mid, t1, 1.0});
                }
                else
                    plan.push_back({t0, t1, 0.5});
            }
            start = end;
        }
        return plan;
    }

    Real PdeForwardSolution::mass(std::size_t k) const
    {
        Real s = 0.0;
        for (Real v : p.at(k))
            s += v;
        return s;
    }

    Real PdeForwardSolution::forward_ratio(std::size_t k) const
    {
        Real s = 0.0;
        for (std::size_t i = 0; i < grid.size(); ++i)
            s += p.at(k)[i] * std::exp(grid.x[i]);
        return s;
    }

    PdeForwardSolution solve_forward_1d(const IPdeModel1D &model, std::vector<Time> maturities,
                                        const PdeForwardSettings &settings)
    {
        std::sort(maturities.begin(), maturities.end());
        maturities.erase(std::unique(maturities.begin(), maturities.end()), maturities.end());
        if (maturities.empty() || !(maturities.front() > 0.0))
            throw std::invalid_argument("solve_forward_1d: needs positive maturities");
        if (settings.time_steps < 1 || settings.space_intervals < 4)
            throw std::invalid_argument("solve_forward_1d: needs 4 cells and a step at least");
        const Time T = maturities.back();

        PdeForwardSolution sol;
        sol.maturities = maturities;
        Real lo, hi;
        const Real sd = std::max(model.reference_vol(T), Real(1e-4)) * std::sqrt(T);
        if (settings.domain)
        {
            lo = settings.domain->first;
            hi = settings.domain->second;
            if (!(lo < 0.0 && hi > 0.0))
                throw std::invalid_argument("solve_forward_1d: the domain must hold the spot, x = 0");
        }
        else
        {
            lo = -settings.domain_stddevs * sd;
            hi = settings.domain_stddevs * sd;
        }
        sol.grid = make_sinh_grid(lo, hi, 0.0, settings.alpha ? *settings.alpha : settings.concentration * sd,
                                  settings.space_intervals, 0.0);
        std::vector<Time> jumps;
        for (const auto &jump : model.time_jumps())
            jumps.push_back(jump.first);
        sol.plan = forward_plan(maturities, settings.time_steps, settings.rannacher_steps, jumps);
        const JumpSides sides(model, sol.plan);

        const std::size_t n = sol.grid.size();
        std::vector<Real> p(n, 0.0), y(n), Bp(n);
        p[sol.grid.anchor] = 1.0;
        CalendarOperator L(model, sol.grid);
        TridiagonalSolver solver;
        std::size_t next = 0;
        for (const PdeStep &st : sol.plan)
        {
            const Real h = st.t1 - st.t0;
            // y = A^-T p, A = I - theta h L(t0)
            const Tridiagonal At = transposed(L.at(sides.start(st.t0)));
            solver.solve_shifted(At, -st.theta * h, p, y);
            // p = B^T y, B = I + (1 - theta) h L(t1)
            if (st.theta < 1.0)
            {
                const Tridiagonal Bt = transposed(L.at(sides.end(st.t1)));
                Bt.apply(y, Bp);
                for (std::size_t i = 0; i < n; ++i)
                    p[i] = y[i] + (1.0 - st.theta) * h * Bp[i];
            }
            else
                p = y;
            while (next < maturities.size() && st.t1 == maturities[next])
            {
                sol.p.push_back(p);
                ++next;
            }
        }
        if (sol.p.size() != maturities.size())
            throw std::logic_error("solve_forward_1d: a maturity was not landed on");
        return sol;
    }

    std::vector<Real> solve_backward_on_plan(const IPdeModel1D &model, const Grid1D &grid,
                                             const std::vector<PdeStep> &plan, Time T, std::vector<Real> u)
    {
        const std::size_t n = grid.size();
        if (u.size() != n)
            throw std::invalid_argument("solve_backward_on_plan: u_T must be on the grid");
        CalendarOperator L(model, grid);
        const JumpSides sides(model, plan);
        TridiagonalSolver solver;
        std::vector<Real> Bu(n), rhs(n);
        bool found = false;
        for (auto it = plan.rbegin(); it != plan.rend(); ++it)
        {
            if (!found)
            {
                if (it->t1 != T)
                    continue;
                found = true;
            }
            const Real h = it->t1 - it->t0;
            if (it->theta < 1.0)
            {
                L.at(sides.end(it->t1)).apply(u, Bu);
                for (std::size_t i = 0; i < n; ++i)
                    rhs[i] = u[i] + (1.0 - it->theta) * h * Bu[i];
            }
            else
                rhs = u;
            solver.solve_shifted(L.at(sides.start(it->t0)), -it->theta * h, rhs, u);
        }
        if (!found)
            throw std::invalid_argument("solve_backward_on_plan: T is not a step end of the plan");
        return u;
    }

    std::vector<Real> forward_calls(const PdeForwardSolution &sol, const IPdeModel1D &model, std::size_t k,
                                    const std::vector<Real> &strikes)
    {
        const Time T = sol.maturities.at(k);
        const Real F = model.forward_curve().forward(T);
        std::vector<Real> out;
        out.reserve(strikes.size());
        for (Real K : strikes)
        {
            if (!(K > 0.0))
                throw std::invalid_argument("forward_calls: strikes must be > 0");
            const Real xk = std::log(K / F);
            const auto g = [F, K](Real x)
            { return std::max(F * std::exp(x) - K, Real(0.0)); };
            const std::vector<Real> u = cell_average_payoff(sol.grid, g, {xk});
            Real c = 0.0;
            for (std::size_t i = 0; i < u.size(); ++i)
                c += sol.p[k][i] * u[i];
            out.push_back(c);
        }
        return out;
    }

} // namespace quantModeling::pde
