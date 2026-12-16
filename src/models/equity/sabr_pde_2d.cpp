#include "quantModeling/models/equity/sabr_pde_2d.hpp"

#include "quantModeling/engines/pde/core/grid.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace quantModeling
{
    namespace
    {
        using pde::Grid1D;

        /// Central first-derivative weights at an interior node of a
        /// non-uniform grid: (u_{i-1}, u_i, u_{i+1}).
        std::array<Real, 3> d1_weights(Real h0, Real h1)
        {
            return {-h1 / (h0 * (h0 + h1)), (h1 - h0) / (h0 * h1), h0 / (h1 * (h0 + h1))};
        }

        /// Central second-derivative weights.
        std::array<Real, 3> d2_weights(Real h0, Real h1)
        {
            return {2.0 / (h0 * (h0 + h1)), -2.0 / (h0 * h1), 2.0 / (h1 * (h0 + h1))};
        }

        /// Thomas's elimination of I + s A, A tridiagonal, kept to solve
        /// many right-hand sides: x_i = d_i - cp_i x_{i+1}, d_i = (r_i - a_i
        /// d_{i-1}) ib_i.
        struct Factor
        {
            std::vector<Real> a, cp, ib;
        };

        void factor(const Real *lo, const Real *di, const Real *up, Real s, std::size_t n, Real *a, Real *cp,
                    Real *ib)
        {
            Real b = 1.0 + s * di[0];
            a[0] = 0.0;
            ib[0] = 1.0 / b;
            cp[0] = s * up[0] * ib[0];
            for (std::size_t i = 1; i < n; ++i)
            {
                a[i] = s * lo[i];
                b = 1.0 + s * di[i] - a[i] * cp[i - 1];
                ib[i] = 1.0 / b;
                cp[i] = (i + 1 < n ? s * up[i] : 0.0) * ib[i];
            }
        }

        /// The SABR operator A = A0 + A1 + A2 on the (F, ln alpha) grid,
        /// index i + nx j.
        class SabrOperator
        {
          public:
            SabrOperator(const Grid1D &xg, const Grid1D &yg, const SABRParams &p)
                : nx_(xg.size()), ny_(yg.size()), x_(xg.x), y_(yg.x), l1_(3 * nx_, 0.0), l2_(3 * ny_, 0.0), e2y_(ny_), mix_(nx_ * ny_, 0.0), wx_(3 * nx_, 0.0), wy_(3 * ny_, 0.0)
            {
                // A1 = e^(2y) L1, L1 = (1/2) x^(2 beta) d_xx; rows 0 and nx-1
                // stay zero (Dirichlet).
                for (std::size_t i = 1; i + 1 < nx_; ++i)
                {
                    const auto w = d2_weights(x_[i] - x_[i - 1], x_[i + 1] - x_[i]);
                    const Real c = 0.5 * std::pow(x_[i], 2.0 * p.beta);
                    for (int k = 0; k < 3; ++k)
                        l1_[3 * i + static_cast<std::size_t>(k)] = c * w[static_cast<std::size_t>(k)];
                    const auto w1 = d1_weights(x_[i] - x_[i - 1], x_[i + 1] - x_[i]);
                    for (int k = 0; k < 3; ++k)
                        wx_[3 * i + static_cast<std::size_t>(k)] = w1[static_cast<std::size_t>(k)];
                }
                // A2 = (1/2) nu^2 (d_yy - d_y), u_y = 0 at both ends.
                const Real hn = 0.5 * p.nu * p.nu;
                for (std::size_t j = 0; j < ny_; ++j)
                {
                    e2y_[j] = std::exp(2.0 * y_[j]);
                    if (j == 0 || j + 1 == ny_)
                    {
                        const Real h = j == 0 ? y_[1] - y_[0] : y_[j] - y_[j - 1];
                        const Real c = 2.0 * hn / (h * h);
                        if (j == 0)
                        {
                            l2_[0 + 1] = -c;
                            l2_[0 + 2] = c;
                        }
                        else
                        {
                            l2_[3 * j + 0] = c;
                            l2_[3 * j + 1] = -c;
                        }
                        continue;
                    }
                    const Real h0 = y_[j] - y_[j - 1], h1 = y_[j + 1] - y_[j];
                    const auto w2 = d2_weights(h0, h1);
                    const auto w1 = d1_weights(h0, h1);
                    for (std::size_t k = 0; k < 3; ++k)
                    {
                        l2_[3 * j + k] = hn * (w2[k] - w1[k]);
                        wy_[3 * j + k] = w1[k];
                    }
                }
                // A0 = rho nu e^y x^beta d_xy on the interior.
                if (p.rho != 0.0 && p.nu != 0.0)
                    for (std::size_t j = 1; j + 1 < ny_; ++j)
                        for (std::size_t i = 1; i + 1 < nx_; ++i)
                            mix_[i + nx_ * j] = p.rho * p.nu * std::exp(y_[j]) * std::pow(x_[i], p.beta);
                has_mix_ = p.rho != 0.0 && p.nu != 0.0;
                for (auto &d : dx_)
                    d.assign(nx_, 0.0);
                x1_.cp.resize(nx_ * ny_);
                x1_.ib.resize(nx_ * ny_);
                x1_.a.resize(nx_ * ny_);
                y2_.cp.resize(ny_);
                y2_.ib.resize(ny_);
                y2_.a.resize(ny_);
            }

            std::size_t size() const noexcept { return nx_ * ny_; }

            void apply0(const std::vector<Real> &u, std::vector<Real> &out) const
            {
                std::fill(out.begin(), out.end(), 0.0);
                if (!has_mix_)
                    return;
                // Each row's x-derivative once, kept for the three rows that
                // read it (it was computed three times: the same expression,
                // so the same bits; #632, 2.6x less time in this operator).
                Real *dm = dx_[0].data(), *d0 = dx_[1].data(), *dp = dx_[2].data();
                row_dx(&u[0], dm);
                row_dx(&u[nx_], d0);
                for (std::size_t j = 1; j + 1 < ny_; ++j)
                {
                    row_dx(&u[nx_ * (j + 1)], dp);
                    const Real *wy = &wy_[3 * j];
                    const Real *mix = &mix_[nx_ * j];
                    Real *o = &out[nx_ * j];
                    for (std::size_t i = 1; i + 1 < nx_; ++i)
                        o[i] = mix[i] * (wy[0] * dm[i] + wy[1] * d0[i] + wy[2] * dp[i]);
                    Real *t = dm;
                    dm = d0;
                    d0 = dp;
                    dp = t;
                }
            }

            void apply1(const std::vector<Real> &u, std::vector<Real> &out) const
            {
                for (std::size_t j = 0; j < ny_; ++j)
                {
                    const Real e = e2y_[j];
                    const Real *row = &u[nx_ * j];
                    Real *o = &out[nx_ * j];
                    o[0] = 0.0;
                    o[nx_ - 1] = 0.0;
                    for (std::size_t i = 1; i + 1 < nx_; ++i)
                        o[i] = e * (l1_[3 * i] * row[i - 1] + l1_[3 * i + 1] * row[i] + l1_[3 * i + 2] * row[i + 1]);
                }
            }

            void apply2(const std::vector<Real> &u, std::vector<Real> &out) const
            {
                for (std::size_t j = 0; j < ny_; ++j)
                {
                    const Real lo = l2_[3 * j], di = l2_[3 * j + 1], up = l2_[3 * j + 2];
                    const Real *u0 = &u[nx_ * j];
                    const Real *um = j > 0 ? &u[nx_ * (j - 1)] : u0;
                    const Real *upr = j + 1 < ny_ ? &u[nx_ * (j + 1)] : u0;
                    Real *o = &out[nx_ * j];
                    for (std::size_t i = 0; i < nx_; ++i)
                        o[i] = lo * um[i] + di * u0[i] + up * upr[i];
                }
            }

            /// Factors I - th A1 (every x-line) and I - th A2 for a step
            /// weight th = theta dt; cached on th.
            void prepare(Real th)
            {
                if (th == th_)
                    return;
                th_ = th;
                std::vector<Real> lo(nx_), di(nx_), up(nx_);
                for (std::size_t i = 0; i < nx_; ++i)
                {
                    lo[i] = l1_[3 * i];
                    di[i] = l1_[3 * i + 1];
                    up[i] = l1_[3 * i + 2];
                }
                for (std::size_t j = 0; j < ny_; ++j)
                    factor(lo.data(), di.data(), up.data(), -th * e2y_[j], nx_, &x1_.a[nx_ * j], &x1_.cp[nx_ * j],
                           &x1_.ib[nx_ * j]);
                std::vector<Real> lo2(ny_), di2(ny_), up2(ny_);
                for (std::size_t j = 0; j < ny_; ++j)
                {
                    lo2[j] = l2_[3 * j];
                    di2[j] = l2_[3 * j + 1];
                    up2[j] = l2_[3 * j + 2];
                }
                factor(lo2.data(), di2.data(), up2.data(), -th, ny_, y2_.a.data(), y2_.cp.data(), y2_.ib.data());
            }

            /// x = (I - th A1)^-1 r, in place. Thomas's sweeps are one chain
            /// of dependent multiply-adds along a line, so the lines go four
            /// at a time: the same operations on each line (the same bits),
            /// four independent chains in flight (#632: 2.9x less time in
            /// this solve, the largest share of a step).
            void solve1(std::vector<Real> &r) const
            {
                constexpr std::size_t G = 4;
                std::size_t j = 0;
                for (; j + G <= ny_; j += G)
                {
                    Real *v[G];
                    const Real *a[G], *cp[G], *ib[G];
                    for (std::size_t g = 0; g < G; ++g)
                    {
                        v[g] = &r[nx_ * (j + g)];
                        a[g] = &x1_.a[nx_ * (j + g)];
                        cp[g] = &x1_.cp[nx_ * (j + g)];
                        ib[g] = &x1_.ib[nx_ * (j + g)];
                        v[g][0] *= ib[g][0];
                    }
                    for (std::size_t i = 1; i < nx_; ++i)
                        for (std::size_t g = 0; g < G; ++g)
                            v[g][i] = (v[g][i] - a[g][i] * v[g][i - 1]) * ib[g][i];
                    for (std::size_t i = nx_ - 1; i-- > 0;)
                        for (std::size_t g = 0; g < G; ++g)
                            v[g][i] -= cp[g][i] * v[g][i + 1];
                }
                for (; j < ny_; ++j)
                {
                    Real *v = &r[nx_ * j];
                    const Real *a = &x1_.a[nx_ * j], *cp = &x1_.cp[nx_ * j], *ib = &x1_.ib[nx_ * j];
                    v[0] *= ib[0];
                    for (std::size_t i = 1; i < nx_; ++i)
                        v[i] = (v[i] - a[i] * v[i - 1]) * ib[i];
                    for (std::size_t i = nx_ - 1; i-- > 0;)
                        v[i] -= cp[i] * v[i + 1];
                }
            }

            /// x = (I - th A2)^-1 r, in place, every y-line at once.
            void solve2(std::vector<Real> &r) const
            {
                {
                    const Real ib = y2_.ib[0];
                    for (std::size_t i = 0; i < nx_; ++i)
                        r[i] *= ib;
                }
                for (std::size_t j = 1; j < ny_; ++j)
                {
                    const Real a = y2_.a[j], ib = y2_.ib[j];
                    Real *v = &r[nx_ * j];
                    const Real *vm = &r[nx_ * (j - 1)];
                    for (std::size_t i = 0; i < nx_; ++i)
                        v[i] = (v[i] - a * vm[i]) * ib;
                }
                for (std::size_t j = ny_ - 1; j-- > 0;)
                {
                    const Real cp = y2_.cp[j];
                    Real *v = &r[nx_ * j];
                    const Real *vp = &r[nx_ * (j + 1)];
                    for (std::size_t i = 0; i < nx_; ++i)
                        v[i] -= cp * vp[i];
                }
            }

          private:
            /// The central x-derivative of one row at the interior nodes.
            void row_dx(const Real *row, Real *d) const
            {
                for (std::size_t i = 1; i + 1 < nx_; ++i)
                {
                    const Real *wx = &wx_[3 * i];
                    d[i] = wx[0] * row[i - 1] + wx[1] * row[i] + wx[2] * row[i + 1];
                }
            }

            std::size_t nx_, ny_;
            const std::vector<Real> &x_, &y_;
            std::vector<Real> l1_, l2_, e2y_, mix_, wx_, wy_;
            bool has_mix_ = false;
            Factor x1_, y2_;
            Real th_ = -1.0;
            mutable std::array<std::vector<Real>, 3> dx_;
        };

        struct Workspace
        {
            std::vector<Real> f0, f1, f2, y0, g0, g1, g2, g3;
            explicit Workspace(std::size_t n)
                : f0(n), f1(n), f2(n), y0(n), g0(n), g1(n), g2(n), g3(n) {}
        };

        /// One backward step u <- u(tau + dt): Douglas (mcs = false) or
        /// modified Craig-Sneyd, weight theta (in 't Hout & Foulon 2010,
        /// eqs. (2.4) and (2.6)).
        void adi_step(SabrOperator &A, std::vector<Real> &u, Real dt, Real theta, bool mcs, Workspace &w)
        {
            const std::size_t N = u.size();
            const Real th = theta * dt;
            A.prepare(th);
            A.apply0(u, w.f0);
            A.apply1(u, w.f1);
            A.apply2(u, w.f2);
            // Y1 = P1 (Y0 - th F1 u), Y2 = P2 (Y1 - th F2 u). The passes
            // over the grid are fused where they were consecutive, each
            // node's operations in their former order (the same bits).
            std::vector<Real> &y = w.g0;
            for (std::size_t k = 0; k < N; ++k)
            {
                w.y0[k] = u[k] + dt * (w.f0[k] + w.f1[k] + w.f2[k]);
                y[k] = w.y0[k] - th * w.f1[k];
            }
            A.solve1(y);
            for (std::size_t k = 0; k < N; ++k)
                y[k] -= th * w.f2[k];
            A.solve2(y);
            if (!mcs)
            {
                u.swap(y);
                return;
            }
            // Z0 = Y0 + th (F0 Y2 - F0 u) + (1/2 - theta) dt (F Y2 - F u)
            A.apply0(y, w.g1);
            const Real c = (0.5 - theta) * dt;
            if (c != 0.0)
            {
                A.apply1(y, w.g2);
                A.apply2(y, w.g3);
                for (std::size_t k = 0; k < N; ++k)
                {
                    Real z = w.y0[k];
                    z += c * (w.g1[k] + w.g2[k] - w.f0[k] - w.f1[k] - w.f2[k]);
                    z += c * w.g3[k];
                    z += th * (w.g1[k] - w.f0[k]) - th * w.f1[k];
                    w.y0[k] = z;
                }
            }
            else
                for (std::size_t k = 0; k < N; ++k)
                    w.y0[k] += th * (w.g1[k] - w.f0[k]) - th * w.f1[k];
            A.solve1(w.y0);
            for (std::size_t k = 0; k < N; ++k)
                w.y0[k] -= th * w.f2[k];
            A.solve2(w.y0);
            u.swap(w.y0);
        }

        Real price_one(Real F0, Real T, const SABRParams &p, Real K, const SABRPDE2DSettings &st)
        {
            const Real nsT = p.nu * std::sqrt(T);
            const Real y0 = std::log(p.alpha);
            const Real yw = std::max(st.y_stddevs * nsT, Real(0.05));
            const Real ylo = y0 - 0.5 * p.nu * p.nu * T - yw, yhi = y0 + yw;
            const Real Fref = std::max(F0, K);
            // The forward's normal move over T at alpha0.
            const Real move = p.alpha * std::pow(Fref, p.beta) * std::sqrt(T);
            const Real Fmax =
                Fref + std::min(st.f_max_ratio * Fref, st.f_stddevs * move * std::exp(st.f_vol_stddevs * nsT));

            // Nodes gather at the strike (the payoff's kink), at the forward
            // (where the price is read) and at 0, where the absorbed mass
            // leaves. Without the center at 0, BENCHOP set II (F0 = 0.07,
            // much of the mass absorbed by T = 10) was off by +1.1e-5 at
            // the money at the default grid instead of -2.9e-6, the error
            // falling by 2.4 per doubling instead of 4.
            std::vector<Real> centers{K, 0.0};
            if (F0 != K)
                centers.push_back(F0);
            const Grid1D xg =
                pde::make_anchored_grid(0.0, Fmax, centers, st.x_concentration * std::min(K, move), st.x_intervals, {K}, F0);
            const Grid1D yg = pde::make_anchored_grid(ylo, yhi, {y0}, std::max(st.y_concentration * nsT, Real(0.05)),
                                                      st.y_intervals, {}, y0);
            const std::size_t nx = xg.size(), ny = yg.size();

            std::vector<Real> u(nx * ny);
            for (std::size_t j = 0; j < ny; ++j)
                for (std::size_t i = 0; i < nx; ++i)
                    u[i + nx * j] = std::max(xg.x[i] - K, Real(0.0));

            SabrOperator A(xg, yg, p);
            Workspace w(nx * ny);
            const Real dt = T / static_cast<Real>(st.time_steps);
            for (std::size_t n = 0; n < st.time_steps; ++n)
            {
                if (n < st.damping_steps)
                {
                    adi_step(A, u, 0.5 * dt, 1.0, false, w);
                    adi_step(A, u, 0.5 * dt, 1.0, false, w);
                }
                else
                    adi_step(A, u, dt, 1.0 / 3.0, true, w);
            }
            return u[xg.anchor + nx * yg.anchor];
        }
    } // namespace

    SABRPDEResult sabr_pde_2d_prices(Real forward, Real ttm, const SABRParams &params, const std::vector<Real> &strikes,
                                     const SABRPDE2DSettings &settings)
    {
        if (!(forward > 0.0 && ttm > 0.0))
            throw std::invalid_argument("sabr_pde_2d_prices: needs forward > 0 and ttm > 0");
        if (!(params.alpha > 0.0 && params.beta >= 0.0 && params.beta <= 1.0 && params.nu >= 0.0 &&
              std::abs(params.rho) < 1.0))
            throw std::invalid_argument("sabr_pde_2d_prices: needs alpha > 0, beta in [0, 1], nu >= 0, |rho| < 1");
        if (settings.x_intervals < 8 || settings.y_intervals < 8 || settings.time_steps < 1)
            throw std::invalid_argument("sabr_pde_2d_prices: needs 8 cells in x and y and a step");
        SABRPDEResult r;
        r.strikes = strikes;
        r.call_prices.reserve(strikes.size());
        for (const Real K : strikes)
        {
            if (!(K > 0.0))
                throw std::invalid_argument("sabr_pde_2d_prices: strikes must be > 0");
            r.call_prices.push_back(price_one(forward, ttm, params, K, settings));
        }
        return r;
    }

} // namespace quantModeling
