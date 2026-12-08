#include "quantModeling/engines/pde/core/payoff.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace quantModeling::pde
{
    namespace
    {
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
    } // namespace

    std::vector<Real> cell_average_payoff(const Grid1D &grid, const std::function<Real(Real)> &g,
                                          const std::vector<Real> &x_kinks)
    {
        const auto &x = grid.x;
        const std::size_t n = x.size();
        const auto y = [](Real xx)
        { return std::exp(xx); };
        std::vector<Real> u(n);
        std::vector<Real> cuts;
        for (std::size_t i = 0; i < n; ++i)
        {
            const Real l = (i == 0) ? x[0] : 0.5 * (x[i - 1] + x[i]);
            const Real r = (i + 1 == n) ? x[n - 1] : 0.5 * (x[i] + x[i + 1]);
            cuts.clear();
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

} // namespace quantModeling::pde
