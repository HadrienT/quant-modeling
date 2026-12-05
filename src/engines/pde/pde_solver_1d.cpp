#include "quantModeling/engines/pde/pde_solver_1d.hpp"

#include "quantModeling/engines/pde/core/operator_1d.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace quantModeling::pde
{
    namespace
    {
        /// L(tau) from the model's coefficients at t = T - tau; built once
        /// when the model is time-homogeneous.
        class ModelOperator final : public IOperatorProvider
        {
          public:
            ModelOperator(const IPdeModel1D &model, const Grid1D &grid, Time maturity)
                : model_(model), grid_(grid), maturity_(maturity), L_(grid.size())
            {
                coef_.resize(grid.size());
            }

            const Tridiagonal &at(Time tau) override
            {
                if (built_ && model_.time_homogeneous())
                    return L_;
                const Time t = std::max(maturity_ - tau, Time(0.0));
                model_.coefficients(t, grid_.x, coef_.a, coef_.b, coef_.c);
                build_operator(grid_, coef_, L_);
                built_ = true;
                return L_;
            }

          private:
            const IPdeModel1D &model_;
            const Grid1D &grid_;
            Time maturity_;
            Coefficients1D coef_;
            Tridiagonal L_;
            bool built_ = false;
        };

        /// Integral of f over [l, r] by 4-point Gauss-Legendre.
        template <class F>
        Real gauss4(const F &f, Real l, Real r)
        {
            static constexpr std::array<Real, 4> nodes = {-0.8611363115940526, -0.3399810435848563,
                                                          0.3399810435848563, 0.8611363115940526};
            static constexpr std::array<Real, 4> weights = {0.3478548451374538, 0.6521451548625461,
                                                            0.6521451548625461, 0.3478548451374538};
            const Real mid = 0.5 * (l + r), half = 0.5 * (r - l);
            Real s = 0.0;
            for (std::size_t k = 0; k < 4; ++k)
                s += weights[k] * f(mid + half * nodes[k]);
            return s * half;
        }

        /// The payoff on the nodes. A cell that holds a kink takes the
        /// payoff's cell average (Pooley, Vetzal & Forsyth 2003), corrected
        /// so that it stays exact for any payoff linear in S:
        ///   u_i = avg(g) + (y_i - avg(y)) (g(r) - g(l)) / (y_r - y_l),
        /// y = e^x, both averages by the same quadrature split at the kinks.
        /// Without the correction, C - P would miss the forward by O(h^2) in
        /// that one cell; with it, parity holds to rounding.
        std::vector<Real> terminal_values(const Grid1D &grid, const PdeProblem1D &problem, Real FT,
                                          const std::vector<Real> &x_kinks)
        {
            const auto &x = grid.x;
            const std::size_t n = x.size();
            const auto g = [&](Real xx)
            { return problem.payoff(FT * std::exp(xx)); };
            const auto y = [](Real xx)
            { return std::exp(xx); };
            std::vector<Real> u(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                const Real l = (i == 0) ? x[0] : 0.5 * (x[i - 1] + x[i]);
                const Real r = (i + 1 == n) ? x[n - 1] : 0.5 * (x[i] + x[i + 1]);
                std::vector<Real> cuts;
                for (Real k : x_kinks)
                    if (k > l && k < r)
                        cuts.push_back(k);
                if (cuts.empty() || !(r > l))
                {
                    u[i] = g(x[i]);
                    continue;
                }
                std::sort(cuts.begin(), cuts.end());
                Real int_g = 0.0, int_y = 0.0, from = l;
                for (Real c : cuts)
                {
                    int_g += gauss4(g, from, c);
                    int_y += gauss4(y, from, c);
                    from = c;
                }
                int_g += gauss4(g, from, r);
                int_y += gauss4(y, from, r);
                const Real slope = (g(r) - g(l)) / (y(r) - y(l));
                u[i] = int_g / (r - l) + (y(x[i]) - int_y / (r - l)) * slope;
            }
            return u;
        }
    } // namespace

    PdeSolution1D solve_pde_1d(const PdeProblem1D &problem, const IPdeModel1D &model,
                               const PdeSettings1D &settings)
    {
        const Time T = problem.maturity;
        if (!(T > 0.0))
            throw std::invalid_argument("solve_pde_1d: the maturity must be > 0");
        if (!problem.payoff)
            throw std::invalid_argument("solve_pde_1d: no payoff");
        if (settings.time_steps < 1)
            throw std::invalid_argument("solve_pde_1d: needs at least one time step");

        const ForwardCurve &curve = model.forward_curve();
        const Real S0 = curve.spot();
        const Real FT = curve.forward(T);
        const Real DF = curve.discount(T);

        // Domain: the spot (x = 0) and every kink, widened by k standard
        // deviations of x at maturity (Kangro & Nicolaides 2000).
        const Real sd = std::max(model.reference_vol(T), Real(1e-4)) * std::sqrt(T);
        std::vector<Real> x_kinks;
        for (Real K : problem.kinks)
            if (K > 0.0)
                x_kinks.push_back(std::log(K / FT));
        Real lo = 0.0, hi = 0.0;
        for (Real xk : x_kinks)
        {
            lo = std::min(lo, xk);
            hi = std::max(hi, xk);
        }
        lo -= settings.domain_stddevs * sd;
        hi += settings.domain_stddevs * sd;
        const Real center = x_kinks.empty() ? 0.0 : x_kinks.front();

        PdeSolution1D sol;
        sol.grid = make_sinh_grid(lo, hi, center, settings.concentration * sd,
                                  settings.space_intervals, 0.0);
        sol.u = terminal_values(sol.grid, problem, FT, x_kinks);

        ModelOperator L(model, sol.grid, T);
        march(sol.u, 0.0, T, settings.time_steps, settings.march, L);

        // Read at the spot node, x = 0, so y = e^x = S/S0 = 1 there:
        // V = DF U, dV/dS = DF U_y / S0, d2V/dS2 = DF U_yy / S0^2, and at
        // fixed S, dV/dt = DF (r0 U - (L U) - mu0 U_x), with U_x = y U_y and
        // mu0 = d ln F/dt at 0.
        const std::size_t j = sol.grid.anchor;
        const NodeDerivatives d = derivatives_in_y(sol.grid, sol.u, j);
        const Real U = sol.u[j];
        sol.value = DF * U;
        sol.delta = DF * d.uy / S0;
        sol.gamma = DF * d.uyy / (S0 * S0);

        const Tridiagonal &L0 = L.at(T);
        const Real LU = L0.lower[j] * sol.u[j - 1] + L0.diag[j] * U + L0.upper[j] * sol.u[j + 1];
        const Time eps = std::min(T, Time(1e-4));
        const Real r0 = curve.rate(0.0, eps) / eps;
        const Real mu0 = curve.carry(0.0, eps) / eps;
        sol.theta = DF * (r0 * U - LU - mu0 * d.uy);
        return sol;
    }

} // namespace quantModeling::pde
