#include "quantModeling/engines/pde/core/events.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace quantModeling::pde
{
    void shift_values(const Grid1D &grid, std::vector<Real> &u, Real c, const PdeKnockOut *ko, std::size_t offset,
                      std::size_t stride)
    {
        const auto &x = grid.x;
        const std::size_t n = x.size();
        std::vector<Real> old(n);
        for (std::size_t i = 0; i < n; ++i)
            old[i] = u[offset + i * stride];
        const bool dir_lo = ko != nullptr && ko->continuous && ko->has_lower();
        const bool dir_hi = ko != nullptr && ko->continuous && ko->has_upper();
        std::size_t k = 0;
        for (std::size_t i = 0; i < n; ++i)
        {
            Real &ui = u[offset + i * stride];
            const Real xs = x[i] + c;
            if ((xs < x[0] && dir_lo) || (xs > x[n - 1] && dir_hi))
            {
                ui = ko->rebate;
                continue;
            }
            if ((dir_lo && i == 0) || (dir_hi && i + 1 == n))
                continue; // the barrier itself keeps its rebate
            while (k + 2 < n && x[k + 1] < xs)
                ++k;
            while (k > 0 && x[k] > xs)
                --k;
            const Real y0 = std::exp(x[k]), y1 = std::exp(x[k + 1]), ys = std::exp(xs);
            const Real w = (ys - y0) / (y1 - y0);
            ui = old[k] + w * (old[k + 1] - old[k]);
        }
    }

    void shift_values_adjoint(const Grid1D &grid, const std::vector<Real> &old, Real c, const PdeKnockOut *ko,
                              std::vector<Real> &u_bar, Real &c_bar)
    {
        const auto &x = grid.x;
        const std::size_t n = x.size();
        const bool dir_lo = ko != nullptr && ko->continuous && ko->has_lower();
        const bool dir_hi = ko != nullptr && ko->continuous && ko->has_upper();
        std::vector<Real> out(n, 0.0);
        std::size_t k = 0;
        for (std::size_t i = 0; i < n; ++i)
        {
            const Real ub = u_bar[i];
            const Real xs = x[i] + c;
            if ((xs < x[0] && dir_lo) || (xs > x[n - 1] && dir_hi))
                continue; // the rebate
            if ((dir_lo && i == 0) || (dir_hi && i + 1 == n))
            {
                out[i] += ub; // kept as it was
                continue;
            }
            while (k + 2 < n && x[k + 1] < xs)
                ++k;
            while (k > 0 && x[k] > xs)
                --k;
            const Real y0 = std::exp(x[k]), y1 = std::exp(x[k + 1]), ys = std::exp(xs);
            const Real w = (ys - y0) / (y1 - y0);
            out[k] += (1.0 - w) * ub;
            out[k + 1] += w * ub;
            c_bar += ub * (old[k + 1] - old[k]) * ys / (y1 - y0);
        }
        u_bar = std::move(out);
    }

    void knock_out_adjoint(const Grid1D &grid, std::vector<Real> &u_bar, const PdeKnockOut &ko, Real S0)
    {
        const Real xl = ko.has_lower() ? std::log(ko.lower / S0) : -std::numeric_limits<Real>::infinity();
        const Real xu = ko.has_upper() ? std::log(ko.upper / S0) : std::numeric_limits<Real>::infinity();
        for (std::size_t i = 0; i < grid.size(); ++i)
        {
            const Real xi = grid.x[i];
            if (xi < xl || xi > xu)
                u_bar[i] = 0.0;
            else if (xi == xl || xi == xu)
                u_bar[i] *= 0.5;
        }
    }

    namespace
    {
        /// The interpolation of a cash dividend's jump at ys (in y = e^x):
        /// the weights of the nodes first, first + 1, ... and their slopes
        /// d w / d ys. Cubic (Lagrange on four nodes around ys) inside the
        /// grid, so that the interpolation error, which adds up over the
        /// nodes and the ex-dates, is fourth order in the cell and the
        /// scheme's own second order shows (#613); linear on the end cells
        /// and beyond them (the lines extended, exact on the linear-in-S
        /// tails).
        struct JumpStencil
        {
            std::size_t first = 0;
            int size = 2;
            Real w[4] = {0.0, 0.0, 0.0, 0.0};
            Real dw[4] = {0.0, 0.0, 0.0, 0.0};
        };

        /// `k` the cell searched so far (moved forward as ys grows), `y`
        /// the grid's e^x.
        JumpStencil jump_stencil(const std::vector<Real> &y, Real ys, std::size_t &k)
        {
            const std::size_t n = y.size();
            while (k + 2 < n && y[k + 1] < ys)
                ++k;
            JumpStencil st;
            if (k >= 1 && k + 2 < n && ys >= y[k])
            {
                st.first = k - 1;
                st.size = 4;
                const Real *p = &y[k - 1];
                for (int j = 0; j < 4; ++j)
                {
                    Real num = 1.0, den = 1.0, dnum = 0.0;
                    for (int m = 0; m < 4; ++m)
                    {
                        if (m == j)
                            continue;
                        // d/dys of prod (ys - p_m): the product rule.
                        dnum = dnum * (ys - p[m]) + num;
                        num *= ys - p[m];
                        den *= p[j] - p[m];
                    }
                    st.w[j] = num / den;
                    st.dw[j] = dnum / den;
                }
                return st;
            }
            st.first = k;
            const Real h = y[k + 1] - y[k];
            const Real w = (ys - y[k]) / h;
            st.w[0] = 1.0 - w;
            st.w[1] = w;
            st.dw[0] = -1.0 / h;
            st.dw[1] = 1.0 / h;
            return st;
        }
    } // namespace

    void cash_dividend_values(const Grid1D &grid, std::vector<Real> &u, Real forward_before, Real forward_after)
    {
        const auto &x = grid.x;
        const std::size_t n = x.size();
        if (n < 2 || u.size() != n)
            throw std::invalid_argument("cash_dividend_values: the values must lie on the grid");
        if (!(forward_before > 0.0) || !(forward_after > 0.0))
            throw std::invalid_argument("cash_dividend_values: the forwards must be > 0");
        const std::vector<Real> old = u;
        std::vector<Real> y(n);
        for (std::size_t i = 0; i < n; ++i)
            y[i] = std::exp(x[i]);
        const Real D = forward_before - forward_after;
        std::size_t k = 0;
        for (std::size_t i = 0; i < n; ++i)
        {
            // The spot after the drop, in units of the forward after it.
            const Real ys = std::max(forward_before * y[i] - D, Real(0.0)) / forward_after;
            const JumpStencil st = jump_stencil(y, ys, k);
            Real v = 0.0;
            for (int j = 0; j < st.size; ++j)
                v += st.w[j] * old[st.first + static_cast<std::size_t>(j)];
            u[i] = v;
        }
    }

    void cash_dividend_values_adjoint(const Grid1D &grid, const std::vector<Real> &old, Real forward_before,
                                      Real forward_after, std::vector<Real> &u_bar, Real &lnF_before_bar,
                                      Real &lnF_after_bar)
    {
        const auto &x = grid.x;
        const std::size_t n = x.size();
        std::vector<Real> y(n);
        for (std::size_t i = 0; i < n; ++i)
            y[i] = std::exp(x[i]);
        const Real D = forward_before - forward_after;
        std::vector<Real> out(n, 0.0);
        std::size_t k = 0;
        for (std::size_t i = 0; i < n; ++i)
        {
            // cash_dividend_values's own arithmetic, then its transpose.
            const Real arg = forward_before * y[i] - D;
            const Real ys = std::max(arg, Real(0.0)) / forward_after;
            const JumpStencil st = jump_stencil(y, ys, k);
            const Real ub = u_bar[i];
            Real slope = 0.0;
            for (int j = 0; j < st.size; ++j)
            {
                const std::size_t m = st.first + static_cast<std::size_t>(j);
                out[m] += st.w[j] * ub;
                slope += st.dw[j] * old[m];
            }
            // ys = F- (e^x - 1) / F+ + 1 while the spot stays positive.
            if (arg < 0.0)
                continue;
            const Real ys_bar = ub * slope;
            const Real d = forward_before * (y[i] - 1.0) / forward_after;
            lnF_before_bar += ys_bar * d;
            lnF_after_bar -= ys_bar * d;
        }
        u_bar = std::move(out);
    }

    void knock_out(const Grid1D &grid, std::vector<Real> &u, const PdeKnockOut &ko, Real S0, std::size_t offset,
                   std::size_t stride)
    {
        const Real xl = ko.has_lower() ? std::log(ko.lower / S0) : -std::numeric_limits<Real>::infinity();
        const Real xu = ko.has_upper() ? std::log(ko.upper / S0) : std::numeric_limits<Real>::infinity();
        for (std::size_t i = 0; i < grid.size(); ++i)
        {
            Real &ui = u[offset + i * stride];
            const Real xi = grid.x[i];
            if (xi < xl || xi > xu)
                ui = ko.rebate;
            else if (xi == xl || xi == xu)
                ui = 0.5 * (ui + ko.rebate);
        }
    }

} // namespace quantModeling::pde
