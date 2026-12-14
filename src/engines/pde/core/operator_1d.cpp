#include "quantModeling/engines/pde/core/operator_1d.hpp"

#include <cmath>
#include <stdexcept>

namespace quantModeling::pde
{
    namespace
    {
        constexpr Real kUpwindPeclet = 1e3;
    }

    void build_operator(const Grid1D &grid, const Coefficients1D &coef, Tridiagonal &L)
    {
        const std::size_t n = grid.size();
        if (n < 3)
            throw std::invalid_argument("build_operator: needs at least 3 nodes");
        if (L.size() != n)
            L = Tridiagonal(n);
        const auto &x = grid.x;

        for (std::size_t i = 1; i + 1 < n; ++i)
        {
            const Real h0 = x[i] - x[i - 1];
            const Real h1 = x[i + 1] - x[i];
            const Real s = 2.0 / (h0 + h1);
            // Diffusion with its convexity correction, in y = e^x.
            const Real up = coef.a[i] * s / std::expm1(h1);
            const Real dn = coef.a[i] * s / -std::expm1(-h0);
            // Residual drift, central.
            const Real bm = -h1 / (h0 * (h0 + h1));
            const Real b0 = (h1 - h0) / (h0 * h1);
            const Real bp = h0 / (h1 * (h0 + h1));
            Real lo = dn + coef.b[i] * bm, hi = up + coef.b[i] * bp;
            Real di = -(up + dn) + coef.b[i] * b0;
            // Cell Peclet number |b| h / 2a. Central differences lose their
            // positive weights from Pe ~ 1 but stay accurate well beyond, and
            // upwinding is first order, so it takes over only past
            // kUpwindPeclet. Measured on the barriers of #593 (3200 cells):
            // at 1e3 every price equals the central scheme's down to vol
            // 1e-4, within 2e-7 of the closed form; at 1e4 the continuous
            // down-and-out at vol 1e-5 already breaks down.
            const Real pe = std::abs(coef.b[i]) * 0.5 * (h0 + h1) / (2.0 * coef.a[i]);
            if ((lo < 0.0 || hi < 0.0) && !(pe <= kUpwindPeclet))
            {
                // Drift-dominated cell (a vol near 0, #593): the drift is
                // upwinded, as a one-sided slope in y. That slope is exact for
                // u linear in y, so 1 and e^x stay annihilated exactly.
                lo = dn + (coef.b[i] < 0.0 ? -coef.b[i] / -std::expm1(-h0) : 0.0);
                hi = up + (coef.b[i] > 0.0 ? coef.b[i] / std::expm1(h1) : 0.0);
                di = -(lo + hi);
            }
            L.lower[i] = lo;
            L.diag[i] = di + coef.c[i];
            L.upper[i] = hi;
        }

        // Linear in S: the diffusion term vanishes; b u_x one-sided, c u.
        const Real h_lo = x[1] - x[0];
        L.lower[0] = 0.0;
        L.diag[0] = -coef.b[0] / h_lo + coef.c[0];
        L.upper[0] = coef.b[0] / h_lo;

        const Real h_hi = x[n - 1] - x[n - 2];
        L.lower[n - 1] = -coef.b[n - 1] / h_hi;
        L.diag[n - 1] = coef.b[n - 1] / h_hi + coef.c[n - 1];
        L.upper[n - 1] = 0.0;
    }

    void build_operator_adjoint(const Grid1D &grid, const Coefficients1D &coef, const Tridiagonal &L_bar,
                                Coefficients1D &coef_bar)
    {
        const std::size_t n = grid.size();
        if (n < 3)
            throw std::invalid_argument("build_operator_adjoint: needs at least 3 nodes");
        coef_bar.resize(n);
        const auto &x = grid.x;
        for (std::size_t i = 1; i + 1 < n; ++i)
        {
            const Real h0 = x[i] - x[i - 1];
            const Real h1 = x[i + 1] - x[i];
            const Real s = 2.0 / (h0 + h1);
            const Real ku = s / std::expm1(h1), kd = s / -std::expm1(-h0); // up = a ku, dn = a kd
            const Real up = coef.a[i] * ku;
            const Real dn = coef.a[i] * kd;
            const Real bm = -h1 / (h0 * (h0 + h1));
            const Real b0 = (h1 - h0) / (h0 * h1);
            const Real bp = h0 / (h1 * (h0 + h1));
            const Real lo = dn + coef.b[i] * bm, hi = up + coef.b[i] * bp;
            const Real pe = std::abs(coef.b[i]) * 0.5 * (h0 + h1) / (2.0 * coef.a[i]);
            const Real lb = L_bar.lower[i], db = L_bar.diag[i], ub = L_bar.upper[i];
            coef_bar.c[i] = db;
            if ((lo < 0.0 || hi < 0.0) && !(pe <= kUpwindPeclet))
            {
                // lo = dn + [b < 0] (-b) / -expm1(-h0), hi = up + [b > 0] b / expm1(h1),
                // diag = -(lo + hi) + c.
                const Real lt = lb - db, ut = ub - db;
                coef_bar.a[i] = lt * kd + ut * ku;
                coef_bar.b[i] = (coef.b[i] < 0.0 ? -lt / -std::expm1(-h0) : 0.0) +
                                (coef.b[i] > 0.0 ? ut / std::expm1(h1) : 0.0);
                continue;
            }
            coef_bar.a[i] = lb * kd + ub * ku - db * (ku + kd);
            coef_bar.b[i] = lb * bm + ub * bp + db * b0;
        }
        const Real h_lo = x[1] - x[0];
        coef_bar.a[0] = 0.0;
        coef_bar.b[0] = (-L_bar.diag[0] + L_bar.upper[0]) / h_lo;
        coef_bar.c[0] = L_bar.diag[0];
        const Real h_hi = x[n - 1] - x[n - 2];
        coef_bar.a[n - 1] = 0.0;
        coef_bar.b[n - 1] = (-L_bar.lower[n - 1] + L_bar.diag[n - 1]) / h_hi;
        coef_bar.c[n - 1] = L_bar.diag[n - 1];
    }

    NodeDerivatives derivatives_in_y(const Grid1D &grid, const std::vector<Real> &u, std::size_t i)
    {
        if (i == 0 || i + 1 >= grid.size())
            throw std::invalid_argument("derivatives_in_y: needs an interior node");
        const auto &x = grid.x;
        const Real yi = std::exp(x[i]);
        const Real dy0 = -yi * std::expm1(x[i - 1] - x[i]); // y_i - y_{i-1}
        const Real dy1 = yi * std::expm1(x[i + 1] - x[i]);  // y_{i+1} - y_i
        const Real s0 = (u[i] - u[i - 1]) / dy0;
        const Real s1 = (u[i + 1] - u[i]) / dy1;
        NodeDerivatives d;
        d.uy = (dy1 * s0 + dy0 * s1) / (dy0 + dy1);
        d.uyy = 2.0 * (s1 - s0) / (dy0 + dy1);
        return d;
    }

} // namespace quantModeling::pde
