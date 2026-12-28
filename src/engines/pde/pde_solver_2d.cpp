#include "quantModeling/engines/pde/pde_solver_2d.hpp"

#include "quantModeling/engines/pde/core/operator_1d.hpp"
#include "quantModeling/engines/pde/core/payoff.hpp"
#include "quantModeling/engines/pde/core/tridiagonal.hpp"
#include "quantModeling/engines/pde/core/events.hpp"
#include "quantModeling/gpu/pde_adi.hpp"
#include "quantModeling/models/equity/path_steps.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace quantModeling::pde
{
    namespace
    {
        /// The v grid's sinh alpha: v_concentration * v_max, tightened by
        /// min(1, nu)^(3/2) with nu = 2 kappa theta / xi^2 the Feller ratio
        /// (#498). Below Feller the density is singular at v = 0 and the
        /// default grid converged at first order in v: on BENCHOP-SLV's
        /// Heston (nu = 0.22, so alpha ~ V / 4850) the ATM call's error at the
        /// default grid fell from 2.9e-4 to 7.5e-5, its order back to second.
        /// The factor is continuous in the parameters, so calibrations do
        /// not jump at nu = 1, and above it nothing moves.
        Real v_alpha(Real concentration, Real vmax, const HestonParams &h)
        {
            const Real nu = 2.0 * h.kappa * h.theta / (h.xi * h.xi);
            const Real tighten = nu < 1.0 ? nu * std::sqrt(nu) : 1.0;
            return concentration * vmax * tighten;
        }

        /// Central first-derivative weights at an interior node of a
        /// non-uniform grid: (u_{i-1}, u_i, u_{i+1}).
        std::array<Real, 3> d1_weights(Real h0, Real h1)
        {
            return {-h1 / (h0 * (h0 + h1)), (h1 - h0) / (h0 * h1), h0 / (h1 * (h0 + h1))};
        }

        /// The split operator A = A0 + A1 + A2 on the (x, v) grid, index
        /// i + nx j. A2 does not depend on time; A1 and A0 do through the
        /// leverage and, in the spot's frame, the drift: rebuilt per time.
        class SplitOperator
        {
          public:
            SplitOperator(const PdeModel2D &model, const Grid1D &xg, const Grid1D &vg, Time T, bool spot_frame,
                          bool dir_lo, bool dir_hi)
                : model_(model), xg_(xg), vg_(vg), T_(T), spot_frame_(spot_frame), dir_lo_(dir_lo), dir_hi_(dir_hi), nx_(xg.size()), nv_(vg.size()), L1_(nv_, Tridiagonal(nx_)), L2_(nx_, Tridiagonal(nv_)), lev_(nx_, 1.0), S_(nx_), mix_(nx_ * nv_, 0.0)
            {
                // The mixed term's central weights, once.
                wx_.assign(nx_, {0.0, 0.0, 0.0});
                wv_.assign(nv_, {0.0, 0.0, 0.0});
                for (std::size_t i = 1; i + 1 < nx_; ++i)
                    wx_[i] = d1_weights(xg_.x[i] - xg_.x[i - 1], xg_.x[i + 1] - xg_.x[i]);
                for (std::size_t j = 1; j + 1 < nv_; ++j)
                    wv_[j] = d1_weights(vg_.x[j] - vg_.x[j - 1], vg_.x[j + 1] - vg_.x[j]);
                build_A2();
            }

            void set_drift(Real d)
            {
                if (d != drift_)
                    t_built_ = -1.0;
                drift_ = d;
            }

            Real drift() const { return drift_; }

            /// Builds A1 and A0 at calendar time t (cached).
            void at(Time t)
            {
                if (fixed_leverage_)
                    return;
                if (t == t_built_ || (!model_.leverage && t_built_ >= 0.0 && !time_dependent_coefficients()))
                    return;
                t_built_ = t;
                const Real G = spot_frame_ ? model_.curve.spot() : model_.curve.forward(std::max(t, Time(0.0)));
                for (std::size_t i = 0; i < nx_; ++i)
                    S_[i] = G * std::exp(xg_.x[i]);
                if (model_.leverage)
                    model_.leverage(std::max(t, Time(0.0)), S_, lev_);
                rebuild();
            }

            void rebuild()
            {
                Coefficients1D coef;
                coef.resize(nx_);
                for (std::size_t j = 0; j < nv_; ++j)
                {
                    const Real v = vg_.x[j];
                    for (std::size_t i = 0; i < nx_; ++i)
                    {
                        coef.a[i] = 0.5 * lev_[i] * lev_[i] * v;
                        coef.b[i] = drift_;
                    }
                    build_operator(xg_, coef, L1_[j]);
                    if (dir_lo_)
                        L1_[j].lower[0] = L1_[j].diag[0] = L1_[j].upper[0] = 0.0;
                    if (dir_hi_)
                        L1_[j].lower[nx_ - 1] = L1_[j].diag[nx_ - 1] = L1_[j].upper[nx_ - 1] = 0.0;
                }
                const auto &h = model_.heston;
                for (std::size_t j = 1; j + 1 < nv_; ++j)
                    for (std::size_t i = 1; i + 1 < nx_; ++i)
                        mix_[i + nx_ * j] = h.rho * h.xi * lev_[i] * vg_.x[j];
                l1t_stale_ = true;
            }

            void apply0(const std::vector<Real> &u, std::vector<Real> &out) const
            {
                out.assign(u.size(), 0.0);
                if (model_.heston.rho == 0.0 || model_.heston.xi == 0.0)
                    return;
                for (std::size_t j = 1; j + 1 < nv_; ++j)
                {
                    const auto &wv = wv_[j];
                    for (std::size_t i = 1; i + 1 < nx_; ++i)
                    {
                        const auto &wx = wx_[i];
                        Real s = 0.0;
                        for (int l = -1; l <= 1; ++l)
                            for (int k = -1; k <= 1; ++k)
                                s += wv[l + 1] * wx[k + 1] * u[(i + k) + nx_ * (j + l)];
                        out[i + nx_ * j] = mix_[i + nx_ * j] * s;
                    }
                }
            }

            void apply1(const std::vector<Real> &u, std::vector<Real> &out) const
            {
                out.resize(u.size());
                for (std::size_t j = 0; j < nv_; ++j)
                {
                    const Tridiagonal &A = L1_[j];
                    const Real *row = &u[nx_ * j];
                    Real *o = &out[nx_ * j];
                    o[0] = A.diag[0] * row[0] + A.upper[0] * row[1];
                    for (std::size_t i = 1; i + 1 < nx_; ++i)
                        o[i] = A.lower[i] * row[i - 1] + A.diag[i] * row[i] + A.upper[i] * row[i + 1];
                    o[nx_ - 1] = A.lower[nx_ - 1] * row[nx_ - 2] + A.diag[nx_ - 1] * row[nx_ - 1];
                }
            }

            void apply2(const std::vector<Real> &u, std::vector<Real> &out) const
            {
                out.resize(u.size());
                for (std::size_t i = 0; i < nx_; ++i)
                {
                    const Tridiagonal &A = L2_[i];
                    const auto at = [&](std::size_t j)
                    { return u[i + nx_ * j]; };
                    out[i] = A.diag[0] * at(0) + A.upper[0] * at(1);
                    for (std::size_t j = 1; j + 1 < nv_; ++j)
                        out[i + nx_ * j] = A.lower[j] * at(j - 1) + A.diag[j] * at(j) + A.upper[j] * at(j + 1);
                    out[i + nx_ * (nv_ - 1)] = A.lower[nv_ - 1] * at(nv_ - 2) + A.diag[nv_ - 1] * at(nv_ - 1);
                }
            }

            /// (I + scale A1) x = rhs, line by line.
            void solve1(Real scale, const std::vector<Real> &rhs, std::vector<Real> &x)
            {
                x.resize(rhs.size());
                line_in_.resize(nx_);
                for (std::size_t j = 0; j < nv_; ++j)
                {
                    std::copy(rhs.begin() + nx_ * j, rhs.begin() + nx_ * (j + 1), line_in_.begin());
                    solver_.solve_shifted(L1_[j], scale, line_in_, line_out_);
                    std::copy(line_out_.begin(), line_out_.end(), x.begin() + nx_ * j);
                }
            }

            void solve2(Real scale, const std::vector<Real> &rhs, std::vector<Real> &x)
            {
                x.resize(rhs.size());
                line_in_.resize(nv_);
                for (std::size_t i = 0; i < nx_; ++i)
                {
                    for (std::size_t j = 0; j < nv_; ++j)
                        line_in_[j] = rhs[i + nx_ * j];
                    solver_.solve_shifted(L2_[i], scale, line_in_, line_out_);
                    for (std::size_t j = 0; j < nv_; ++j)
                        x[i + nx_ * j] = line_out_[j];
                }
            }

            // ── Transposes, for the forward (Fokker-Planck) solve ──────────

            void apply0T(const std::vector<Real> &p, std::vector<Real> &out) const
            {
                out.assign(p.size(), 0.0);
                if (model_.heston.rho == 0.0 || model_.heston.xi == 0.0)
                    return;
                for (std::size_t j = 1; j + 1 < nv_; ++j)
                {
                    const auto &wv = wv_[j];
                    for (std::size_t i = 1; i + 1 < nx_; ++i)
                    {
                        const auto &wx = wx_[i];
                        const Real c = mix_[i + nx_ * j] * p[i + nx_ * j];
                        if (c == 0.0)
                            continue;
                        for (int l = -1; l <= 1; ++l)
                            for (int k = -1; k <= 1; ++k)
                                out[(i + k) + nx_ * (j + l)] += c * wv[l + 1] * wx[k + 1];
                    }
                }
            }

            void apply1T(const std::vector<Real> &p, std::vector<Real> &out) const
            {
                out.assign(p.size(), 0.0);
                for (std::size_t j = 0; j < nv_; ++j)
                {
                    const Tridiagonal &A = L1_[j];
                    for (std::size_t i = 0; i < nx_; ++i)
                    {
                        const Real pi = p[i + nx_ * j];
                        if (i > 0)
                            out[i - 1 + nx_ * j] += A.lower[i] * pi;
                        out[i + nx_ * j] += A.diag[i] * pi;
                        if (i + 1 < nx_)
                            out[i + 1 + nx_ * j] += A.upper[i] * pi;
                    }
                }
            }

            void apply2T(const std::vector<Real> &p, std::vector<Real> &out) const
            {
                out.assign(p.size(), 0.0);
                for (std::size_t i = 0; i < nx_; ++i)
                {
                    const Tridiagonal &A = L2_[i];
                    for (std::size_t j = 0; j < nv_; ++j)
                    {
                        const Real pj = p[i + nx_ * j];
                        if (j > 0)
                            out[i + nx_ * (j - 1)] += A.lower[j] * pj;
                        out[i + nx_ * j] += A.diag[j] * pj;
                        if (j + 1 < nv_)
                            out[i + nx_ * (j + 1)] += A.upper[j] * pj;
                    }
                }
            }

            /// (I + scale A1)^T x = rhs.
            void solve1T(Real scale, const std::vector<Real> &rhs, std::vector<Real> &x)
            {
                x.resize(rhs.size());
                line_in_.resize(nx_);
                if (l1t_stale_)
                {
                    L1T_.resize(nv_, Tridiagonal(nx_));
                    for (std::size_t j = 0; j < nv_; ++j)
                        transpose_into(L1_[j], L1T_[j]);
                    l1t_stale_ = false;
                }
                for (std::size_t j = 0; j < nv_; ++j)
                {
                    std::copy(rhs.begin() + nx_ * j, rhs.begin() + nx_ * (j + 1), line_in_.begin());
                    solver_.solve_shifted(L1T_[j], scale, line_in_, line_out_);
                    std::copy(line_out_.begin(), line_out_.end(), x.begin() + nx_ * j);
                }
            }

            void solve2T(Real scale, const std::vector<Real> &rhs, std::vector<Real> &x)
            {
                x.resize(rhs.size());
                line_in_.resize(nv_);
                for (std::size_t i = 0; i < nx_; ++i)
                {
                    for (std::size_t j = 0; j < nv_; ++j)
                        line_in_[j] = rhs[i + nx_ * j];
                    solver_.solve_shifted(L2T_[i], scale, line_in_, line_out_);
                    for (std::size_t j = 0; j < nv_; ++j)
                        x[i + nx_ * j] = line_out_[j];
                }
            }

            /// Replaces the leverage by `lev` on the x nodes (calibration):
            /// A1 and A0 rebuilt with it, whatever the model's hook says.
            void set_leverage(const std::vector<Real> &lev)
            {
                lev_ = lev;
                fixed_leverage_ = true;
                rebuild();
            }

            /// The operator as the GPU batch takes it (gpu/pde_adi.hpp).
            void export_to(gpu::AdiOperator2D &o) const
            {
                o.nx = nx_;
                o.nv = nv_;
                const std::size_t N = nx_ * nv_;
                o.l1_lo.resize(N), o.l1_di.resize(N), o.l1_up.resize(N);
                o.l2_lo.resize(N), o.l2_di.resize(N), o.l2_up.resize(N);
                for (std::size_t j = 0; j < nv_; ++j)
                    for (std::size_t i = 0; i < nx_; ++i)
                    {
                        o.l1_lo[j * nx_ + i] = L1_[j].lower[i];
                        o.l1_di[j * nx_ + i] = L1_[j].diag[i];
                        o.l1_up[j * nx_ + i] = L1_[j].upper[i];
                        o.l2_lo[i * nv_ + j] = L2_[i].lower[j];
                        o.l2_di[i * nv_ + j] = L2_[i].diag[j];
                        o.l2_up[i * nv_ + j] = L2_[i].upper[j];
                    }
                const bool mixed = !(model_.heston.rho == 0.0 || model_.heston.xi == 0.0);
                o.mix.assign(N, 0.0);
                if (mixed)
                    o.mix = mix_;
                o.wx.assign(3 * nx_, 0.0);
                o.wv.assign(3 * nv_, 0.0);
                for (std::size_t i = 1; i + 1 < nx_; ++i)
                {
                    const auto w = d1_weights(xg_.x[i] - xg_.x[i - 1], xg_.x[i + 1] - xg_.x[i]);
                    std::copy(w.begin(), w.end(), o.wx.begin() + 3 * i);
                }
                for (std::size_t j = 1; j + 1 < nv_; ++j)
                {
                    const auto w = d1_weights(vg_.x[j] - vg_.x[j - 1], vg_.x[j + 1] - vg_.x[j]);
                    std::copy(w.begin(), w.end(), o.wv.begin() + 3 * j);
                }
            }

            // ── The adjoint (#614) ─────────────────────────────────────────
            // Each routine reverses one use of an operator: the input's
            // adjoint is accumulated (w_bar +=), and so is the operator's
            // (A_bar += out_bar w^T on its stencil), until flush_adjoint
            // turns the latter into parameter sensitivities.

            /// Starts the accumulation; `track_A1` whether A1's adjoint is
            /// wanted (it holds no Heston parameter: only the leverage and,
            /// in the spot's frame, the drift).
            void begin_adjoint(bool track_A1)
            {
                track_A1_ = track_A1;
                A1b_.assign(track_A1 ? nv_ : 0, Tridiagonal(nx_));
                A2b_ = Tridiagonal(nv_);
                mixb_.assign(nx_ * nv_, 0.0);
            }

            /// out = A0 w reversed.
            void apply0_adjoint(const std::vector<Real> &w, const std::vector<Real> &ob, std::vector<Real> &wb)
            {
                for (std::size_t j = 1; j + 1 < nv_; ++j)
                {
                    const auto &wv = wv_[j];
                    for (std::size_t i = 1; i + 1 < nx_; ++i)
                    {
                        const std::size_t k = i + nx_ * j;
                        const Real o = ob[k];
                        if (o == 0.0)
                            continue;
                        const auto &wx = wx_[i];
                        const Real c = mix_[k] * o;
                        Real sum = 0.0;
                        for (int l = -1; l <= 1; ++l)
                            for (int m = -1; m <= 1; ++m)
                            {
                                const std::size_t q = (i + m) + nx_ * (j + l);
                                const Real wt = wv[l + 1] * wx[m + 1];
                                sum += wt * w[q];
                                wb[q] += c * wt;
                            }
                        mixb_[k] += o * sum;
                    }
                }
            }

            /// out = A1 w reversed.
            void apply1_adjoint(const std::vector<Real> &w, const std::vector<Real> &ob, std::vector<Real> &wb)
            {
                for (std::size_t j = 0; j < nv_; ++j)
                {
                    const Tridiagonal &A = L1_[j];
                    const Real *row = &w[nx_ * j];
                    const Real *o = &ob[nx_ * j];
                    Real *b = &wb[nx_ * j];
                    for (std::size_t i = 0; i < nx_; ++i)
                    {
                        if (i > 0)
                            b[i - 1] += A.lower[i] * o[i];
                        b[i] += A.diag[i] * o[i];
                        if (i + 1 < nx_)
                            b[i + 1] += A.upper[i] * o[i];
                    }
                    if (track_A1_)
                        accumulate_line(A1b_[j], 1.0, o, row, 1, 1, nx_);
                }
            }

            /// out = A2 w reversed. Every line but a Dirichlet one holds the
            /// same matrix: walked row by row, contiguous in x.
            void apply2_adjoint(const std::vector<Real> &w, const std::vector<Real> &ob, std::vector<Real> &wb)
            {
                const std::size_t i_lo = dir_lo_ ? 1 : 0, i_hi = dir_hi_ ? nx_ - 1 : nx_;
                const Tridiagonal &A = L2_[i_lo];
                for (std::size_t j = 0; j < nv_; ++j)
                {
                    const Real *o = &ob[nx_ * j];
                    const Real *x = &w[nx_ * j];
                    Real *b = &wb[nx_ * j];
                    Real lo = 0.0, di = 0.0, up = 0.0;
                    for (std::size_t i = i_lo; i < i_hi; ++i)
                    {
                        const Real oi = o[i];
                        if (j > 0)
                        {
                            b[i - nx_] += A.lower[j] * oi;
                            lo += oi * x[i - nx_];
                        }
                        b[i] += A.diag[j] * oi;
                        di += oi * x[i];
                        if (j + 1 < nv_)
                        {
                            b[i + nx_] += A.upper[j] * oi;
                            up += oi * x[i + nx_];
                        }
                    }
                    A2b_.lower[j] += lo;
                    A2b_.diag[j] += di;
                    A2b_.upper[j] += up;
                }
            }

            /// A2_bar += weight o x^T, every line but a Dirichlet one.
            void accumulate_A2(Real weight, const std::vector<Real> &o, const std::vector<Real> &x)
            {
                const std::size_t i_lo = dir_lo_ ? 1 : 0, i_hi = dir_hi_ ? nx_ - 1 : nx_;
                for (std::size_t j = 0; j < nv_; ++j)
                {
                    const Real *oj = &o[nx_ * j];
                    const Real *xj = &x[nx_ * j];
                    Real lo = 0.0, di = 0.0, up = 0.0;
                    for (std::size_t i = i_lo; i < i_hi; ++i)
                    {
                        if (j > 0)
                            lo += oj[i] * xj[i - nx_];
                        di += oj[i] * xj[i];
                        if (j + 1 < nv_)
                            up += oj[i] * xj[i + nx_];
                    }
                    A2b_.lower[j] += weight * lo;
                    A2b_.diag[j] += weight * di;
                    A2b_.upper[j] += weight * up;
                }
            }

            /// x = (I - th A1)^{-1} r reversed: rb = (I - th A1)^{-T} xb
            /// (overwritten), A1_bar += th rb x^T.
            void solve1_adjoint(Real th, const std::vector<Real> &x, const std::vector<Real> &xb,
                                std::vector<Real> &rb)
            {
                solve1T(-th, xb, rb);
                if (track_A1_)
                    for (std::size_t j = 0; j < nv_; ++j)
                        accumulate_line(A1b_[j], th, &rb[nx_ * j], &x[nx_ * j], 1, 1, nx_);
            }

            void solve2_adjoint(Real th, const std::vector<Real> &x, const std::vector<Real> &xb,
                                std::vector<Real> &rb)
            {
                solve2T(-th, xb, rb);
                accumulate_A2(th, rb, x);
            }

            /// The A1 and A0 adjoints accumulated since the last flush, on
            /// the operator as now built, into dV/dL at the x nodes
            /// (lev_bar, accumulated), dV/d drift, dV/d rho and dV/d xi;
            /// the accumulators are zeroed.
            void flush_adjoint(std::vector<Real> &lev_bar, Real &drift_bar, Real &rho_bar, Real &xi_bar)
            {
                const auto &h = model_.heston;
                lev_bar.resize(nx_, 0.0);
                if (track_A1_)
                {
                    Coefficients1D coef, cb;
                    coef.resize(nx_);
                    for (std::size_t j = 0; j < nv_; ++j)
                    {
                        Tridiagonal &B = A1b_[j];
                        // A Dirichlet row is a constant, not the operator's.
                        if (dir_lo_)
                            B.lower[0] = B.diag[0] = B.upper[0] = 0.0;
                        if (dir_hi_)
                            B.lower[nx_ - 1] = B.diag[nx_ - 1] = B.upper[nx_ - 1] = 0.0;
                        const Real v = vg_.x[j];
                        for (std::size_t i = 0; i < nx_; ++i)
                        {
                            coef.a[i] = 0.5 * lev_[i] * lev_[i] * v;
                            coef.b[i] = drift_;
                        }
                        build_operator_adjoint(xg_, coef, B, cb);
                        for (std::size_t i = 0; i < nx_; ++i)
                        {
                            lev_bar[i] += cb.a[i] * lev_[i] * v;
                            drift_bar += cb.b[i];
                        }
                        B = Tridiagonal(nx_);
                    }
                }
                for (std::size_t j = 1; j + 1 < nv_; ++j)
                    for (std::size_t i = 1; i + 1 < nx_; ++i)
                    {
                        Real &m = mixb_[i + nx_ * j];
                        const Real v = vg_.x[j];
                        rho_bar += m * h.xi * lev_[i] * v;
                        xi_bar += m * h.rho * lev_[i] * v;
                        lev_bar[i] += m * h.rho * h.xi * v;
                        m = 0.0;
                    }
            }

            /// The A2 adjoint accumulated so far into dV/d(kappa, theta, xi),
            /// the upwinding branches as build_A2 took them.
            void A2_adjoint(Real &kappa_bar, Real &theta_bar, Real &xi_bar) const
            {
                const auto &h = model_.heston;
                const auto &v = vg_.x;
                const Tridiagonal &B = A2b_;
                // v = 0: kappa theta (U_1 - U_0) / h1.
                {
                    const Real h1 = v[1] - v[0];
                    const Real s = (B.upper[0] - B.diag[0]) / h1;
                    kappa_bar += s * h.theta;
                    theta_bar += s * h.kappa;
                }
                for (std::size_t j = 1; j + 1 < nv_; ++j)
                {
                    const Real h0 = v[j] - v[j - 1], h1 = v[j + 1] - v[j];
                    const Real diff = 0.5 * h.xi * h.xi * v[j], ddiff = h.xi * v[j]; // d diff / d xi
                    const Real drift = h.kappa * (h.theta - v[j]);
                    const Real dk = h.theta - v[j], dt = h.kappa; // d drift / d kappa, d theta
                    const Real dm = 2.0 * diff / (h0 * (h0 + h1)), dp = 2.0 * diff / (h1 * (h0 + h1));
                    const Real ddm = 2.0 * ddiff / (h0 * (h0 + h1)), ddp = 2.0 * ddiff / (h1 * (h0 + h1));
                    const auto w = d1_weights(h0, h1);
                    const Real lo = dm + drift * w[0], up = dp + drift * w[2];
                    // d(lo, di, up)/d drift, and d/d xi through the diffusion.
                    Real glo, gdi, gup;
                    if (lo < 0.0 || up < 0.0)
                    {
                        glo = drift < 0.0 ? -1.0 / h0 : 0.0;
                        gup = drift > 0.0 ? 1.0 / h1 : 0.0;
                        gdi = -(glo + gup);
                    }
                    else
                    {
                        glo = w[0];
                        gup = w[2];
                        gdi = w[1];
                    }
                    const Real g = B.lower[j] * glo + B.diag[j] * gdi + B.upper[j] * gup;
                    kappa_bar += g * dk;
                    theta_bar += g * dt;
                    xi_bar += B.lower[j] * ddm + B.upper[j] * ddp - B.diag[j] * (ddm + ddp);
                }
                {
                    const std::size_t m = nv_ - 1;
                    const Real h0 = v[m] - v[m - 1];
                    xi_bar += (B.lower[m] - B.diag[m]) * 2.0 * h.xi * v[m] / (h0 * h0);
                }
            }

            /// L on the x nodes and the spots it was read at.
            const std::vector<Real> &leverage_nodes() const { return lev_; }
            const std::vector<Real> &spots() const { return S_; }

            /// Tm = A^T, Tm already sized as A.
            static void transpose_into(const Tridiagonal &A, Tridiagonal &Tm)
            {
                const std::size_t n = A.size();
                for (std::size_t i = 0; i < n; ++i)
                {
                    Tm.diag[i] = A.diag[i];
                    Tm.lower[i] = i > 0 ? A.upper[i - 1] : 0.0;
                    Tm.upper[i] = i + 1 < n ? A.lower[i + 1] : 0.0;
                }
            }

            static Tridiagonal transposed(const Tridiagonal &A)
            {
                const std::size_t n = A.size();
                Tridiagonal Tm(n);
                for (std::size_t i = 0; i < n; ++i)
                {
                    Tm.diag[i] = A.diag[i];
                    if (i > 0)
                        Tm.lower[i] = A.upper[i - 1];
                    if (i + 1 < n)
                        Tm.upper[i] = A.lower[i + 1];
                }
                return Tm;
            }

          private:
            bool time_dependent_coefficients() const { return false; }

            /// B += weight o x^T on the three diagonals of a line of n
            /// entries, o and x read `so` and `sx` apart.
            static void accumulate_line(Tridiagonal &B, Real weight, const Real *o, const Real *x, std::size_t so,
                                        std::size_t sx, std::size_t n)
            {
                for (std::size_t k = 0; k < n; ++k)
                {
                    const Real ok = weight * o[k * so];
                    if (ok == 0.0)
                        continue;
                    if (k > 0)
                        B.lower[k] += ok * x[(k - 1) * sx];
                    B.diag[k] += ok * x[k * sx];
                    if (k + 1 < n)
                        B.upper[k] += ok * x[(k + 1) * sx];
                }
            }

            void build_A2()
            {
                const auto &h = model_.heston;
                const auto &v = vg_.x;
                Tridiagonal A(nv_);
                // v = 0: the PDE itself, kappa theta U_v, forward difference.
                {
                    const Real h1 = v[1] - v[0];
                    A.diag[0] = -h.kappa * h.theta / h1;
                    A.upper[0] = h.kappa * h.theta / h1;
                }
                for (std::size_t j = 1; j + 1 < nv_; ++j)
                {
                    const Real h0 = v[j] - v[j - 1], h1 = v[j + 1] - v[j];
                    const Real diff = 0.5 * h.xi * h.xi * v[j];
                    const Real drift = h.kappa * (h.theta - v[j]);
                    const Real dm = 2.0 * diff / (h0 * (h0 + h1)), dp = 2.0 * diff / (h1 * (h0 + h1));
                    const auto w = d1_weights(h0, h1);
                    Real lo = dm + drift * w[0], up = dp + drift * w[2];
                    Real di = -(dm + dp) + drift * w[1];
                    if (lo < 0.0 || up < 0.0)
                    {
                        // Upwind the drift: monotone where central is not.
                        lo = dm + (drift < 0.0 ? -drift / h0 : 0.0);
                        up = dp + (drift > 0.0 ? drift / h1 : 0.0);
                        di = -(lo + up);
                    }
                    A.lower[j] = lo;
                    A.diag[j] = di;
                    A.upper[j] = up;
                }
                // v_max: U_v = 0, U_vv by the mirrored ghost node.
                {
                    const std::size_t m = nv_ - 1;
                    const Real h0 = v[m] - v[m - 1];
                    const Real diff = 0.5 * h.xi * h.xi * v[m];
                    A.lower[m] = 2.0 * diff / (h0 * h0);
                    A.diag[m] = -2.0 * diff / (h0 * h0);
                }
                for (std::size_t i = 0; i < nx_; ++i)
                {
                    L2_[i] = A;
                    if (dirichlet_line(i))
                        L2_[i] = Tridiagonal(nv_); // the barrier keeps its rebate
                }
                L2T_.resize(nx_);
                for (std::size_t i = 0; i < nx_; ++i)
                    L2T_[i] = transposed(L2_[i]);
            }

            bool dirichlet_line(std::size_t i) const { return (dir_lo_ && i == 0) || (dir_hi_ && i + 1 == nx_); }

            const PdeModel2D &model_;
            const Grid1D &xg_, &vg_;
            Time T_;
            bool spot_frame_, dir_lo_, dir_hi_;
            std::size_t nx_, nv_;
            std::vector<Tridiagonal> L1_, L2_, L1T_, L2T_;
            std::vector<std::array<Real, 3>> wx_, wv_;
            // The adjoint's accumulators (#614): dV/dA1 per v line, dV/dA2
            // summed over the x lines (the same matrix on each), dV/d mix.
            std::vector<Tridiagonal> A1b_;
            Tridiagonal A2b_;
            std::vector<Real> mixb_;
            bool track_A1_ = false;
            bool l1t_stale_ = true;
            std::vector<Real> rb_line_;
            std::vector<Real> lev_, S_, mix_;
            Real drift_ = 0.0;
            Time t_built_ = -1.0;
            bool fixed_leverage_ = false;
            TridiagonalSolver solver_;
            std::vector<Real> line_in_, line_out_;
        };

        /// The forward's jumps (proportional dividends: two pillars less
        /// than kJumpSegment apart, WP 33 §4.6), each as its left time.
        /// A leverage reads S = F(t) e^x, so on a fixed x it jumps with F
        /// there: the time grids end a step on each (#708).
        std::vector<Time> forward_jumps(const ForwardCurve &curve)
        {
            std::vector<Time> out;
            const std::vector<Time> &t = curve.pillar_times();
            for (std::size_t j = 0; j + 1 < t.size(); ++j)
                if (t[j] > 0.0 && t[j + 1] - t[j] < kJumpSegment)
                    out.push_back(t[j]);
            return out;
        }

        /// The largest leverage on the body of the distribution, F(t)
        /// e^{-sd}, F(t), F(t) e^{+sd} at t = 0, T/2 and T, floored at 1
        /// (#497): the factor the x domain widens by.
        Real leverage_scale(const PdeModel2D &model, Time T, Real sd)
        {
            if (!model.leverage)
                return 1.0;
            Real m = 1.0;
            std::vector<Real> S(3), L(3);
            for (const Time t : {Time(0.0), 0.5 * T, T})
            {
                const Real F = model.curve.forward(t);
                S = {F * std::exp(-sd), F, F * std::exp(sd)};
                model.leverage(t, S, L);
                for (Real l : L)
                    if (std::isfinite(l))
                        m = std::max(m, l);
            }
            return m;
        }

        Real scheme_theta(AdiScheme s)
        {
            switch (s)
            {
                case AdiScheme::ModifiedCraigSneyd:
                    return 1.0 / 3.0;
                case AdiScheme::HundsdorferVerwer:
                    return 0.5 + std::sqrt(3.0) / 6.0;
                default:
                    return 0.5;
            }
        }
    } // namespace

    PdeSolution2D solve_pde_2d(const PdeProblem1D &problem, const PdeModel2D &model, const PdeSettings2D &settings,
                               PdeSensitivities2D *sensitivities, const PdeGrid2D *frozen_grid)
    {
        const Time T = problem.maturity;
        if (!(T > 0.0))
            throw std::invalid_argument("solve_pde_2d: the maturity must be > 0");
        if (!problem.payoff)
            throw std::invalid_argument("solve_pde_2d: no payoff");
        if (settings.time_steps < 1 || settings.x_intervals < 8 || settings.v_intervals < 8)
            throw std::invalid_argument("solve_pde_2d: needs 8 cells in x and v and a step");
        const PdeKnockOut *ko = problem.knock_out ? &*problem.knock_out : nullptr;
        if (ko != nullptr && !ko->rebates.empty())
            throw std::invalid_argument("solve_pde_2d: one rebate per date is for the 1D PDE");
        if (ko != nullptr && problem.exercise)
            throw std::invalid_argument("solve_pde_2d: a knock-out with early exercise is not supported");
        if (!problem.cash_dividend_times.empty())
            throw std::invalid_argument("solve_pde_2d: cash dividends are not supported (proportional ones are, "
                                        "as jumps of the forward curve)");
        const auto &h = model.heston;
        if (!(h.kappa >= 0.0 && h.theta >= 0.0 && h.xi >= 0.0 && h.v0 >= 0.0 && std::abs(h.rho) <= 1.0))
            throw std::invalid_argument("solve_pde_2d: invalid Heston parameters");

        const ForwardCurve &curve = model.curve;
        const Real S0 = curve.spot();
        const Real FT = curve.forward(T);
        const Real DF = curve.discount(T);
        const bool spot_frame = ko != nullptr;
        const Real GT = spot_frame ? S0 : FT;
        const bool cont_lo = ko != nullptr && ko->continuous && ko->has_lower();
        const bool cont_hi = ko != nullptr && ko->continuous && ko->has_upper();
        const Real xlb = (ko && ko->has_lower()) ? std::log(ko->lower / S0) : 0.0;
        const Real xhb = (ko && ko->has_upper()) ? std::log(ko->upper / S0) : 0.0;
        if ((cont_lo && !(xlb < 0.0)) || (cont_hi && !(xhb > 0.0)))
            throw std::invalid_argument("solve_pde_2d: the spot must lie strictly between continuous barriers");

        std::vector<Real> x_kinks;
        for (Real K : problem.kinks)
            if (K > 0.0)
                x_kinks.push_back(std::log(K / GT));

        PdeSolution2D sol;
        sol.spot_frame = spot_frame;
        std::size_t j0 = 0;
        if (frozen_grid != nullptr)
        {
            sol.xgrid = frozen_grid->x;
            sol.vgrid = frozen_grid->v;
            if (sol.xgrid.size() < 3 || sol.vgrid.size() < 3)
                throw std::invalid_argument("solve_pde_2d: a frozen grid needs 3 nodes in x and v");
            j0 = sol.vgrid.anchor;
        }
        else
        {
            // ── Grids ───────────────────────────────────────────────────
            const Real vref = std::max({h.v0, h.theta, Real(1e-4)});
            // The spot's vol is L sqrt(v): where the leverage exceeds 1 on
            // the body of the distribution, the domain widens by its largest
            // value there, and the nodes with it, so that the spacing stays
            // the same (#497). A leverage of at most 1 changes nothing.
            const Real sd0 = std::sqrt(vref * T);
            const Real lev_scale = leverage_scale(model, T, sd0);
            const Real sd = sd0 * lev_scale;
            Real lo = 0.0, hi = 0.0;
            if (spot_frame)
            {
                lo = std::min(lo, std::log(FT / S0));
                hi = std::max(hi, std::log(FT / S0));
            }
            for (Real xk : x_kinks)
                lo = std::min(lo, xk), hi = std::max(hi, xk);
            std::vector<Real> anchors;
            if (ko != nullptr && !ko->continuous)
            {
                if (ko->has_lower())
                    anchors.push_back(xlb), lo = std::min(lo, xlb);
                if (ko->has_upper())
                    anchors.push_back(xhb), hi = std::max(hi, xhb);
            }
            const Real lo_body = lo, hi_body = hi;
            const auto ends = [&](Real s)
            {
                return std::pair<Real, Real>{cont_lo ? xlb : lo_body - settings.domain_stddevs * s,
                                             cont_hi ? xhb : hi_body + settings.domain_stddevs * s};
            };
            std::tie(lo, hi) = ends(sd);
            std::vector<Real> centers;
            for (Real xk : x_kinks)
                if (xk > lo && xk < hi)
                    centers.push_back(xk);
            if (ko != nullptr && ko->has_lower())
                centers.push_back(xlb);
            if (ko != nullptr && ko->has_upper())
                centers.push_back(xhb);
            if (centers.empty())
                centers.push_back(0.0);
            // The node density stays the leverage-free grid's (the same
            // centers and alpha): the cells grow with the length the density
            // gives the wider domain, J = sum_k alpha asinh((x - c_k) /
            // alpha), so the spacing is the same at every x and the extra
            // nodes sit in the extension.
            const Real alpha = settings.x_concentration * sd0;
            std::size_t x_intervals = settings.x_intervals;
            if (lev_scale > 1.0)
            {
                const auto J = [&](Real x)
                {
                    Real s = 0.0;
                    for (Real c : centers)
                        s += alpha * std::asinh((x - c) / alpha);
                    return s;
                };
                const auto [lo0, hi0] = ends(sd0);
                x_intervals = static_cast<std::size_t>(
                    std::lround(static_cast<Real>(x_intervals) * (J(hi) - J(lo)) / (J(hi0) - J(lo0))));
            }
            sol.xgrid = make_anchored_grid(lo, hi, centers, alpha, x_intervals, anchors, 0.0);
            const Real vmax = std::max({settings.v_max_factor * vref, settings.v_max_floor,
                                        heston_variance_tail_bound(h, T, settings.v_max_tail)});
            const bool v0_on_node = h.v0 > 0.0 && h.v0 < vmax;
            sol.vgrid = make_anchored_grid(0.0, vmax, {0.0}, v_alpha(settings.v_concentration, vmax, h),
                                           settings.v_intervals, {}, v0_on_node ? h.v0 : 1e-3 * vmax);
            j0 = v0_on_node ? sol.vgrid.anchor : 0;
        }
        const Grid1D &xg = sol.xgrid, &vg = sol.vgrid;
        const std::size_t nx = xg.size(), nv = vg.size(), N = nx * nv;
        const std::size_t i0 = xg.anchor;

        // ── Terminal values, the same on every v ─────────────────────────
        const auto terminal_line = [&](Real G, const std::vector<Real> &kinks)
        {
            const auto g = [&](Real x)
            { return problem.payoff(G * std::exp(x)); };
            std::vector<Real> line = cell_average_payoff(xg, g, kinks);
            if (cont_lo)
                line.front() = ko->rebate;
            if (cont_hi)
                line.back() = ko->rebate;
            return line;
        };
        const std::vector<Real> line = terminal_line(GT, x_kinks);
        std::vector<Real> &u = sol.u;
        u.resize(N);
        for (std::size_t j = 0; j < nv; ++j)
            std::copy(line.begin(), line.end(), u.begin() + nx * j);

        SplitOperator A(model, xg, vg, T, spot_frame, cont_lo, cont_hi);

        // ── Early exercise: the floor in units of U ────────────────────
        std::vector<Real> floor_line(nx), lambda;
        const bool american = problem.exercise && problem.exercise->continuous;
        const auto floor_at = [&](Time tau)
        {
            const Time t = std::max(T - tau, Time(0.0));
            const Real G = spot_frame ? S0 : curve.forward(t);
            const Real scale = curve.discount(t) / curve.discount(T);
            for (std::size_t i = 0; i < nx; ++i)
                floor_line[i] = scale * problem.exercise->value(G * std::exp(xg.x[i]));
        };
        if (problem.exercise && !problem.exercise->value)
            throw std::invalid_argument("solve_pde_2d: an exercise right needs its value");
        if (american)
            lambda.assign(N, 0.0);

        // ── Time grid: events, and in the spot frame the curve's pillars ──
        struct Cut
        {
            Time tau;
            bool exercise = false, monitor = false;
        };
        std::vector<Cut> cuts;
        if (problem.exercise && !american)
            for (Time d : problem.exercise->dates)
                if (d >= 0.0 && d < T)
                    cuts.push_back({T - d, true, false});
        if (ko != nullptr && !ko->continuous)
            for (Time d : ko->dates)
                if (d >= 0.0 && d <= T)
                    cuts.push_back({T - d, false, true});
        if (spot_frame)
            for (Time p : curve.pillar_times())
                if (p > 0.0 && p < T)
                    cuts.push_back({T - p});
        for (Time b : model.breaks)
            if (b > 0.0 && b < T)
                cuts.push_back({T - b});
        // In the forward's frame a leverage reads S = F(t) e^x, which jumps
        // at each proportional dividend: a step across the ex-date read one
        // side's leverage, taken at its midpoint, for the whole step: the
        // error stuck near 2e-4 on a call from 100 to 400 steps, set by
        // where the date fell in its step (#708, SLVPDE.AProportional-
        // DividendKeepsSecondOrderInTime: order 2.11 once cut). The
        // operator after the cut (t above the jump's left time) reads F
        // past the jump from its first midpoint on. The values themselves
        // do not jump in this frame: no damping restart (Rannacher's
        // half steps answer a non-smooth payoff, Giles & Carter 2006).
        if (model.leverage && !spot_frame)
            for (Time d : forward_jumps(curve))
                if (d < T)
                    cuts.push_back({T - d});
        cuts.push_back({T});
        std::sort(cuts.begin(), cuts.end(), [](const Cut &a, const Cut &b)
                  { return a.tau < b.tau; });
        std::vector<Cut> merged;
        bool monitor_at_maturity = false;
        for (const Cut &c : cuts)
        {
            if (c.tau <= 0.0)
            {
                monitor_at_maturity = monitor_at_maturity || c.monitor;
                continue;
            }
            if (!merged.empty() && merged.back().tau == c.tau)
            {
                merged.back().exercise = merged.back().exercise || c.exercise;
                merged.back().monitor = merged.back().monitor || c.monitor;
            }
            else
                merged.push_back(c);
        }

        // What the adjoint sweep replays, in order (#614): the values
        // before each step (and the exercise multiplier), each event.
        struct Record
        {
            enum Kind
            {
                Step,
                Shift,
                Monitor,
                Project
            } kind = Step;
            Time tau = 0.0; ///< a step's start, an event's time to maturity
            Real dt = 0.0, theta = 0.0, drift = 0.0, dlnF = 0.0;
            AdiScheme scheme = AdiScheme::Douglas;
            std::size_t segment = 0;
            std::vector<Real> u, lambda;
            /// A step's stages and output, kept while the tape is small
            /// enough (replayed from u otherwise).
            bool staged = false;
            std::vector<Real> y1, y2, z1, out;
        };
        std::vector<Record> tape;
        const bool taping = sensitivities != nullptr;
        // Keeping a step's stages saves its replay in the sweep, about a
        // quarter of the adjoint's cost, for four more vectors a step.
        constexpr std::size_t kStageBudget = std::size_t(256) << 20; // bytes
        std::size_t staged_bytes = 0;
        std::size_t segment = 0;

        const auto monitor = [&]()
        {
            for (std::size_t j = 0; j < nv; ++j)
                knock_out(xg, u, *ko, S0, nx * j, 1);
            if (taping)
            {
                Record r;
                r.kind = Record::Monitor;
                tape.push_back(std::move(r));
            }
        };
        if (monitor_at_maturity)
            monitor();

        // ── ADI ───────────────────────────────────────────────────────
        std::vector<Real> F0u(N), F1u(N), F2u(N), Y0(N), Y1(N), Y2(N), Z1(N), tmp(N), rhs(N), F0y(N), F1y(N),
            F2y(N);
        const auto F_all = [&](const std::vector<Real> &w, std::vector<Real> &f0, std::vector<Real> &f1,
                               std::vector<Real> &f2)
        {
            A.apply0(w, f0);
            A.apply1(w, f1);
            A.apply2(w, f2);
        };
        // The leverage's time in a step from tau to tau + dt: its midpoint
        // (piecewise constant in time between the breaks); Heston's operator
        // is constant.
        const auto operator_time = [&](Time tau, Real dt)
        { return model.leverage ? T - tau - 0.5 * dt : T - tau; };
        // One step of w from tau to tau + dt; theta, the scheme; lam, the
        // exercise multiplier. Leaves Y1, Y2 and (but for Douglas) Z1, the
        // stages the adjoint reads.
        const auto step = [&](std::vector<Real> &w, Time tau, Real dt, AdiScheme scheme, Real theta,
                              const std::vector<Real> *lam)
        {
            A.at(operator_time(tau, dt));
            F_all(w, F0u, F1u, F2u);
            for (std::size_t k = 0; k < N; ++k)
                Y0[k] = w[k] + dt * (F0u[k] + F1u[k] + F2u[k] + (lam != nullptr ? (*lam)[k] : 0.0));
            for (std::size_t k = 0; k < N; ++k)
                rhs[k] = Y0[k] - theta * dt * F1u[k];
            A.solve1(-theta * dt, rhs, Y1);
            for (std::size_t k = 0; k < N; ++k)
                rhs[k] = Y1[k] - theta * dt * F2u[k];
            A.solve2(-theta * dt, rhs, Y2);
            if (scheme == AdiScheme::Douglas)
            {
                w = Y2;
                return;
            }
            F_all(Y2, F0y, F1y, F2y);
            const bool hv = scheme == AdiScheme::HundsdorferVerwer;
            for (std::size_t k = 0; k < N; ++k)
            {
                Real y = Y0[k];
                if (scheme == AdiScheme::CraigSneyd)
                    y += 0.5 * dt * (F0y[k] - F0u[k]);
                else if (scheme == AdiScheme::ModifiedCraigSneyd)
                    y += theta * dt * (F0y[k] - F0u[k]) +
                         (0.5 - theta) * dt * ((F0y[k] + F1y[k] + F2y[k]) - (F0u[k] + F1u[k] + F2u[k]));
                else // HV
                    y += 0.5 * dt * ((F0y[k] + F1y[k] + F2y[k]) - (F0u[k] + F1u[k] + F2u[k]));
                tmp[k] = y;
            }
            for (std::size_t k = 0; k < N; ++k)
                rhs[k] = tmp[k] - theta * dt * (hv ? F1y[k] : F1u[k]);
            A.solve1(-theta * dt, rhs, Z1);
            for (std::size_t k = 0; k < N; ++k)
                rhs[k] = Z1[k] - theta * dt * (hv ? F2y[k] : F2u[k]);
            A.solve2(-theta * dt, rhs, w);
        };
        // Ikonen-Toivanen after a step to tau: U = max(U~ - dt lambda, g),
        // lambda = max(0, lambda + (g - U~) / dt).
        const auto exercise_split = [&](Time tau, Real dt)
        {
            floor_at(tau);
            for (std::size_t j = 0; j < nv; ++j)
                for (std::size_t i = 0; i < nx; ++i)
                {
                    const std::size_t k = i + nx * j;
                    const Real ut = u[k], gk = floor_line[i];
                    u[k] = std::max(ut - dt * lambda[k], gk);
                    lambda[k] = std::max(Real(0.0), lambda[k] + (gk - ut) / dt);
                }
        };
        // A step and, for an American, the split after it.
        const auto advance = [&](Time tau, Real dt, AdiScheme scheme, Real theta)
        {
            if (!taping)
            {
                step(u, tau, dt, scheme, theta, american ? &lambda : nullptr);
                if (american)
                    exercise_split(tau + dt, dt);
                return;
            }
            Record r;
            r.tau = tau;
            r.dt = dt;
            r.theta = theta;
            r.scheme = scheme;
            r.drift = A.drift();
            r.segment = segment;
            r.u = u;
            if (american)
                r.lambda = lambda;
            step(u, tau, dt, scheme, theta, american ? &lambda : nullptr);
            const std::size_t bytes = (scheme == AdiScheme::Douglas ? 3 : 4) * N * sizeof(Real);
            if (staged_bytes + bytes <= kStageBudget)
            {
                staged_bytes += bytes;
                r.staged = true;
                r.y1 = Y1;
                if (scheme != AdiScheme::Douglas)
                {
                    r.y2 = Y2;
                    r.z1 = Z1;
                }
                r.out = u;
            }
            tape.push_back(std::move(r));
            if (american)
                exercise_split(tau + dt, dt);
        };

        const Real theta = scheme_theta(settings.scheme);
        Time tau = 0.0;
        bool restart = true;
        std::vector<std::pair<Time, Time>> segments; // (t_hi, t_lo) of each
        for (const Cut &c : merged)
        {
            const Time next = c.tau;
            const Real dlnF = spot_frame ? curve.carry(T - next, T - tau) : 0.0;
            segment = segments.size();
            segments.push_back({T - tau, T - next});
            if (spot_frame && next - tau < kJumpSegment)
            {
                if (taping)
                {
                    Record r;
                    r.kind = Record::Shift;
                    r.dlnF = dlnF;
                    r.segment = segment;
                    r.u = u;
                    tape.push_back(std::move(r));
                }
                for (std::size_t j = 0; j < nv; ++j)
                    shift_values(xg, u, dlnF, ko, nx * j, 1);
            }
            else
            {
                A.set_drift(dlnF / (next - tau));
                const auto steps = std::max<std::size_t>(
                    1, static_cast<std::size_t>(
                           std::lround(static_cast<Real>(settings.time_steps) * (next - tau) / T)));
                const Real dt = (next - tau) / static_cast<Real>(steps);
                for (std::size_t s = 0; s < steps; ++s)
                {
                    const Time t0 = tau + static_cast<Real>(s) * dt;
                    if (restart && s < settings.damping_steps)
                    {
                        advance(t0, 0.5 * dt, AdiScheme::Douglas, 1.0);
                        advance(t0 + 0.5 * dt, 0.5 * dt, AdiScheme::Douglas, 1.0);
                    }
                    else
                        advance(t0, dt, settings.scheme, theta);
                }
            }
            restart = c.exercise || c.monitor;
            if (c.monitor)
                monitor();
            if (c.exercise)
            {
                if (taping)
                {
                    Record r;
                    r.kind = Record::Project;
                    r.tau = next;
                    r.u = u;
                    tape.push_back(std::move(r));
                }
                floor_at(next);
                for (std::size_t j = 0; j < nv; ++j)
                    for (std::size_t i = 0; i < nx; ++i)
                        u[i + nx * j] = std::max(u[i + nx * j], floor_line[i]);
            }
            tau = next;
        }

        // ── Read at (S0, v0): x on a node, v by the quadratic through the
        // v anchor and its neighbours (the node itself when v0 is on it) ──
        std::array<Real, 3> lw{0.0, 1.0, 0.0}, dlw{0.0, 0.0, 0.0};
        const bool v_interior = j0 > 0 && j0 + 1 < nv;
        if (v_interior)
        {
            const Real a = vg.x[j0 - 1], b = vg.x[j0], c = vg.x[j0 + 1], v = h.v0;
            dlw = d1_weights(b - a, c - b);
            if (frozen_grid != nullptr && v != b)
            {
                lw = {(v - b) * (v - c) / ((a - b) * (a - c)), (v - a) * (v - c) / ((b - a) * (b - c)),
                      (v - a) * (v - b) / ((c - a) * (c - b))};
                dlw = {((v - b) + (v - c)) / ((a - b) * (a - c)), ((v - a) + (v - c)) / ((b - a) * (b - c)),
                       ((v - a) + (v - b)) / ((c - a) * (c - b))};
            }
        }
        const auto at_v0 = [&](std::size_t i, const std::array<Real, 3> &wts)
        {
            if (!v_interior)
                return wts[1] * u[i + nx * j0];
            return wts[0] * u[i + nx * (j0 - 1)] + wts[1] * u[i + nx * j0] + wts[2] * u[i + nx * (j0 + 1)];
        };
        std::vector<Real> xline(u.begin() + nx * j0, u.begin() + nx * (j0 + 1));
        const NodeDerivatives d = derivatives_in_y(xg, xline, i0);
        sol.value = DF * at_v0(i0, lw);
        sol.delta = DF * d.uy / S0;
        sol.gamma = DF * d.uyy / (S0 * S0);
        if (v_interior)
            sol.dv0 = DF * at_v0(i0, dlw);
        if (!taping)
            return sol;

        // ── The adjoint sweep (#614): dV/du from V = DF U(x0, v0) back to
        // the payoff, every step reversed on the same grids ──
        PdeSensitivities2D &sens = *sensitivities;
        sens.v0 += sol.dv0;
        sens.add_log_discount(T, sol.value);
        std::vector<Real> ub(N, 0.0), lb(american ? N : 0, 0.0);
        if (v_interior)
            for (int l = -1; l <= 1; ++l)
                ub[i0 + nx * (j0 + l)] = DF * lw[static_cast<std::size_t>(l + 1)];
        else
            ub[i0 + nx * j0] = DF;

        // The forward's values the curve's sensitivities are read at.
        const Real eps = 1e-6;
        std::vector<Real> gb(nx), lev_bar(nx), Sx(nx), Lu(nx), Ld(nx);
        // dV/d floor (on each x node) into the curve: g = DF(t)/DF(T)
        // value(G e^x), the slope by a central difference in ln S of 1e-6
        // (exact on a payoff linear in S, which an exercised node's is).
        const auto floor_adjoint = [&](Time tau_e)
        {
            floor_at(tau_e);
            const Time t = std::max(T - tau_e, Time(0.0));
            Real dg = 0.0;
            for (std::size_t i = 0; i < nx; ++i)
                dg += gb[i] * floor_line[i];
            sens.add_log_discount(t, dg);
            sens.add_log_discount(T, -dg);
            if (!spot_frame)
            {
                const Real G = curve.forward(t);
                const Real scale = curve.discount(t) / curve.discount(T);
                Real df = 0.0;
                for (std::size_t i = 0; i < nx; ++i)
                    if (gb[i] != 0.0)
                    {
                        const Real S = G * std::exp(xg.x[i]);
                        df += gb[i] * scale *
                              (problem.exercise->value(S * std::exp(eps)) - problem.exercise->value(S * std::exp(-eps))) /
                              (2.0 * eps);
                    }
                sens.add_log_forward(t, df);
            }
            std::fill(gb.begin(), gb.end(), 0.0);
        };

        // The operator's adjoint is flushed into parameters when the
        // operator changes: each step with a leverage, each segment without.
        A.begin_adjoint(static_cast<bool>(model.leverage) || spot_frame);
        bool pending = false;
        std::size_t key_segment = 0;
        Time key_time = 0.0;
        const auto flush = [&]()
        {
            if (!pending)
                return;
            pending = false;
            std::fill(lev_bar.begin(), lev_bar.end(), 0.0);
            Real drift_bar = 0.0;
            A.flush_adjoint(lev_bar, drift_bar, sens.rho, sens.xi);
            if (spot_frame && drift_bar != 0.0)
            {
                // drift = (ln F(t_hi) - ln F(t_lo)) / (t_hi - t_lo).
                const auto [t_hi, t_lo] = segments[key_segment];
                const Real per = drift_bar / (t_hi - t_lo);
                sens.add_log_forward(t_hi, per);
                sens.add_log_forward(t_lo, -per);
            }
            if (!model.leverage)
                return;
            if (model.leverage_adjoint)
                model.leverage_adjoint(key_time, A.spots(), lev_bar, sens.leverage);
            if (!spot_frame)
            {
                // L(t, F(t) e^x): dL/d ln F(t) = dL/d ln S.
                for (std::size_t i = 0; i < nx; ++i)
                    Sx[i] = A.spots()[i] * std::exp(eps);
                model.leverage(key_time, Sx, Lu);
                for (std::size_t i = 0; i < nx; ++i)
                    Sx[i] = A.spots()[i] * std::exp(-eps);
                model.leverage(key_time, Sx, Ld);
                Real dF = 0.0;
                for (std::size_t i = 0; i < nx; ++i)
                    dF += lev_bar[i] * (Lu[i] - Ld[i]) / (2.0 * eps);
                sens.add_log_forward(key_time, dF);
            }
        };

        std::vector<Real> w(N), Y0b(N), Y1b(N), Y2b(N), Zb(N), Z1b(N), r(N), f0b(N), f1b(N), f2b(N), g0b(N),
            g1b(N), g2b(N), lineb(nx), lineo(nx);
        for (std::size_t n = tape.size(); n-- > 0;)
        {
            Record &rec = tape[n];
            if (rec.kind == Record::Project)
            {
                floor_at(rec.tau);
                for (std::size_t k = 0; k < N; ++k)
                    if (rec.u[k] < floor_line[k % nx])
                    {
                        gb[k % nx] += ub[k];
                        ub[k] = 0.0;
                    }
                floor_adjoint(rec.tau);
                continue;
            }
            if (rec.kind == Record::Monitor)
            {
                for (std::size_t j = 0; j < nv; ++j)
                {
                    std::copy(ub.begin() + nx * j, ub.begin() + nx * (j + 1), lineb.begin());
                    knock_out_adjoint(xg, lineb, *ko, S0);
                    std::copy(lineb.begin(), lineb.end(), ub.begin() + nx * j);
                }
                continue;
            }
            if (rec.kind == Record::Shift)
            {
                Real c_bar = 0.0;
                for (std::size_t j = 0; j < nv; ++j)
                {
                    std::copy(rec.u.begin() + nx * j, rec.u.begin() + nx * (j + 1), lineo.begin());
                    std::copy(ub.begin() + nx * j, ub.begin() + nx * (j + 1), lineb.begin());
                    shift_values_adjoint(xg, lineo, rec.dlnF, ko, lineb, c_bar);
                    std::copy(lineb.begin(), lineb.end(), ub.begin() + nx * j);
                }
                const auto [t_hi, t_lo] = segments[rec.segment];
                sens.add_log_forward(t_hi, c_bar);
                sens.add_log_forward(t_lo, -c_bar);
                continue;
            }

            // A step, and the split after it. The operator first: flushed
            // if it is about to change, then rebuilt and the step replayed.
            const Time t_op = operator_time(rec.tau, rec.dt);
            if (pending && (rec.segment != key_segment || (model.leverage && t_op != key_time)))
                flush();
            pending = true;
            key_segment = rec.segment;
            key_time = t_op;
            A.set_drift(rec.drift);
            if (rec.staged)
                A.at(t_op);
            else
            {
                w = rec.u;
                step(w, rec.tau, rec.dt, rec.scheme, rec.theta, american ? &rec.lambda : nullptr);
            }
            const bool douglas = rec.scheme == AdiScheme::Douglas;
            const std::vector<Real> &y1 = rec.staged ? rec.y1 : Y1;
            const std::vector<Real> &y2 = rec.staged ? (douglas ? rec.out : rec.y2) : Y2;
            const std::vector<Real> &z1 = rec.staged ? rec.z1 : Z1;
            const std::vector<Real> &out = rec.staged ? rec.out : w;
            const Real dt = rec.dt, th = rec.theta * rec.dt;

            if (american)
            {
                // u = max(w - dt lambda, g), lambda' = max(0, lambda + (g - w)/dt),
                // each on the branch it took; lb holds dV/d lambda'.
                floor_at(rec.tau + dt);
                for (std::size_t k = 0; k < N; ++k)
                {
                    const std::size_t i = k % nx;
                    const Real lo = rec.lambda[k], gk = floor_line[i], wk = out[k];
                    Real wb = 0.0, lob = 0.0;
                    if (!(wk - dt * lo < gk))
                    {
                        wb += ub[k];
                        lob -= dt * ub[k];
                    }
                    else
                        gb[i] += ub[k];
                    if (Real(0.0) < lo + (gk - wk) / dt)
                    {
                        lob += lb[k];
                        gb[i] += lb[k] / dt;
                        wb -= lb[k] / dt;
                    }
                    ub[k] = wb;
                    lb[k] = lob;
                }
                floor_adjoint(rec.tau + dt);
            }

            // The step reversed: ub holds dV/d(its output).
            std::fill(f0b.begin(), f0b.end(), 0.0);
            std::fill(f1b.begin(), f1b.end(), 0.0);
            std::fill(f2b.begin(), f2b.end(), 0.0);
            std::fill(Y0b.begin(), Y0b.end(), 0.0);
            if (!douglas)
            {
                const bool hv = rec.scheme == AdiScheme::HundsdorferVerwer;
                const Real c0 = rec.scheme == AdiScheme::CraigSneyd           ? 0.5 * dt
                                : rec.scheme == AdiScheme::ModifiedCraigSneyd ? th
                                                                              : 0.0;
                const Real cA = rec.scheme == AdiScheme::CraigSneyd           ? 0.0
                                : rec.scheme == AdiScheme::ModifiedCraigSneyd ? (0.5 - rec.theta) * dt
                                                                              : 0.5 * dt;
                std::fill(g0b.begin(), g0b.end(), 0.0);
                std::fill(g1b.begin(), g1b.end(), 0.0);
                std::fill(g2b.begin(), g2b.end(), 0.0);
                // u' = P2 (Z1 - th F2(.)), the output w.
                A.solve2_adjoint(th, out, ub, Z1b);
                std::vector<Real> &F2b_ = hv ? g2b : f2b;
                for (std::size_t k = 0; k < N; ++k)
                    F2b_[k] -= th * Z1b[k];
                // Z1 = P1 (Z - th F1(.)).
                A.solve1_adjoint(th, z1, Z1b, Zb);
                std::vector<Real> &F1b_ = hv ? g1b : f1b;
                for (std::size_t k = 0; k < N; ++k)
                    F1b_[k] -= th * Zb[k];
                // Z = Y0 + c0 (F0y - F0u) + cA (sum Fy - sum Fu).
                for (std::size_t k = 0; k < N; ++k)
                {
                    const Real z = Zb[k];
                    Y0b[k] += z;
                    g0b[k] += (c0 + cA) * z;
                    g1b[k] += cA * z;
                    g2b[k] += cA * z;
                    f0b[k] -= (c0 + cA) * z;
                    f1b[k] -= cA * z;
                    f2b[k] -= cA * z;
                }
                // Fy = A Y2.
                std::fill(Y2b.begin(), Y2b.end(), 0.0);
                A.apply0_adjoint(y2, g0b, Y2b);
                A.apply1_adjoint(y2, g1b, Y2b);
                A.apply2_adjoint(y2, g2b, Y2b);
            }
            else
                Y2b = ub;
            // Y2 = P2 (Y1 - th F2u), Y1 = P1 (Y0 - th F1u).
            A.solve2_adjoint(th, y2, Y2b, Y1b);
            for (std::size_t k = 0; k < N; ++k)
                f2b[k] -= th * Y1b[k];
            A.solve1_adjoint(th, y1, Y1b, r);
            for (std::size_t k = 0; k < N; ++k)
            {
                Y0b[k] += r[k];
                f1b[k] -= th * r[k];
            }
            // Y0 = u + dt (F0u + F1u + F2u + lambda).
            for (std::size_t k = 0; k < N; ++k)
            {
                ub[k] = Y0b[k];
                f0b[k] += dt * Y0b[k];
                f1b[k] += dt * Y0b[k];
                f2b[k] += dt * Y0b[k];
            }
            if (american)
                for (std::size_t k = 0; k < N; ++k)
                    lb[k] += dt * Y0b[k];
            A.apply0_adjoint(rec.u, f0b, ub);
            A.apply1_adjoint(rec.u, f1b, ub);
            A.apply2_adjoint(rec.u, f2b, ub);
            rec = Record();
        }
        flush();
        A.A2_adjoint(sens.kappa, sens.theta, sens.xi);

        if (!spot_frame)
        {
            // The payoff reads S = F(T) e^x: its sensitivity to ln F(T) by a
            // central difference of the cell averages, the kinks moving with
            // it (exact on a payoff linear in S).
            const Real hT = 1e-6;
            std::vector<Real> kinks_up(x_kinks), kinks_dn(x_kinks);
            for (Real &k : kinks_up)
                k -= hT;
            for (Real &k : kinks_dn)
                k += hT;
            const std::vector<Real> up = terminal_line(GT * std::exp(hT), kinks_up);
            const std::vector<Real> dn = terminal_line(GT * std::exp(-hT), kinks_dn);
            Real dT = 0.0;
            for (std::size_t k = 0; k < N; ++k)
                dT += ub[k] * (up[k % nx] - dn[k % nx]) / (2.0 * hT);
            sens.add_log_forward(T, dT);
        }
        return sol;
    }

    namespace
    {
        struct Grids2D
        {
            Grid1D xg, vg;
        };

        /// The calibrated spot's vol is the local vol (E[L^2 v | S] =
        /// sigma_loc^2): its largest ratio to sqrt(vref) on the body of the
        /// distribution, F(t) e^{-sd}, F(t), F(t) e^{+sd} at t = 0, T/2 and T,
        /// floored at 1 -- the backward solve's leverage_scale (#497) with
        /// the leverage the calibration is about to find (#631).
        Real local_vol_scale(const PdeModel2D &model, const IVolatility *local_vol, Time T, Real sd, Real vref)
        {
            if (local_vol == nullptr)
                return 1.0;
            Real m = 1.0;
            for (const Time t : {Time(0.0), 0.5 * T, T})
            {
                const Real F = model.curve.forward(t);
                for (const Real S : {F * std::exp(-sd), F, F * std::exp(sd)})
                {
                    const Real r = local_vol->value(S, t) / std::sqrt(vref);
                    if (std::isfinite(r))
                        m = std::max(m, r);
                }
            }
            return m;
        }

        Grids2D forward_grids(const PdeModel2D &model, Time T, const IVolatility *local_vol, const SlvPdeSettings &st)
        {
            const auto &h = model.heston;
            const Real vref = std::max({h.v0, h.theta, Real(1e-4)});
            const Real sd0 = std::sqrt(vref * T);
            // Where the local vol exceeds sqrt(vref) on the body, the domain
            // widens by that factor and the nodes with it, at the same
            // density (alpha and the centre kept), as the backward solve
            // does (#497). Without it a steep surface piles the density on
            // the boundary nodes: 1.6 % of the mass on the three outer nodes
            // at 3 years on SPY's Heston and a 1 / S skew (#631).
            const Real scale = local_vol_scale(model, local_vol, T, sd0, vref);
            const Real sd = sd0 * scale;
            const Real alpha = st.x_concentration * sd0;
            std::size_t x_intervals = st.x_intervals;
            if (scale > 1.0)
            {
                const auto J = [&](Real x)
                { return alpha * std::asinh(x / alpha); };
                x_intervals = static_cast<std::size_t>(std::lround(
                    static_cast<Real>(x_intervals) * J(st.domain_stddevs * sd) / J(st.domain_stddevs * sd0)));
            }
            Grids2D g;
            g.xg = make_anchored_grid(-st.domain_stddevs * sd, st.domain_stddevs * sd, {0.0}, alpha, x_intervals, {},
                                      0.0);
            const Real vmax =
                std::max({st.v_max_factor * vref, st.v_max_floor, heston_variance_tail_bound(h, T, st.v_max_tail)});
            if (!(h.v0 > 0.0 && h.v0 < vmax))
                throw std::invalid_argument("solve_forward_2d: needs 0 < v0 < v_max");
            g.vg = make_anchored_grid(0.0, vmax, {0.0}, v_alpha(st.v_concentration, vmax, h), st.v_intervals, {}, h.v0);
            return g;
        }

        /// One backward Douglas step u <- M u, the operator built.
        void douglas_backward(SplitOperator &A, std::vector<Real> &u, Real h, Real theta, std::vector<Real> &f0,
                              std::vector<Real> &f1, std::vector<Real> &f2, std::vector<Real> &w)
        {
            const std::size_t N = u.size();
            A.apply0(u, f0);
            A.apply1(u, f1);
            A.apply2(u, f2);
            for (std::size_t k = 0; k < N; ++k)
                w[k] = u[k] + h * (f0[k] + f1[k] + f2[k]) - theta * h * f1[k];
            A.solve1(-theta * h, w, w);
            for (std::size_t k = 0; k < N; ++k)
                w[k] -= theta * h * f2[k];
            A.solve2(-theta * h, w, u);
        }

        /// One forward step p <- M^T p.
        void douglas_forward(SplitOperator &A, std::vector<Real> &p, Real h, Real theta, std::vector<Real> &q,
                             std::vector<Real> &r, std::vector<Real> &f0, std::vector<Real> &f1,
                             std::vector<Real> &f2, std::vector<Real> &g2)
        {
            const std::size_t N = p.size();
            A.solve2T(-theta * h, p, q); // q = P2^T p
            A.solve1T(-theta * h, q, r); // r = P1^T q
            A.apply0T(r, f0);
            A.apply1T(r, f1);
            A.apply2T(r, f2);
            A.apply2T(q, g2);
            for (std::size_t k = 0; k < N; ++k)
                p[k] = r[k] + h * (f0[k] + f1[k] + f2[k]) - theta * h * f1[k] - theta * h * g2[k];
        }

        /// One backward modified Craig-Sneyd step u <- M u (no early
        /// exercise), the operator built:
        ///   Y0 = (I + hA) u, Y1 = P1 (Y0 - th A1 u), Y2 = P2 (Y1 - th A2 u),
        ///   Z0 = Y0 + C (Y2 - u), C = th A0 + (1/2 - th) h A,
        ///   Z1 = P1 (Z0 - th A1 u), u <- P2 (Z1 - th A2 u),
        /// P_k = (I - th A_k)^-1, th = theta h.
        struct McsWork
        {
            std::vector<Real> a, b, c, d, e, f, g, w, y0, y2;
            void resize(std::size_t N)
            {
                for (auto *v : {&a, &b, &c, &d, &e, &f, &g, &w, &y0, &y2})
                    v->assign(N, 0.0);
            }
        };

        void mcs_backward(SplitOperator &A, std::vector<Real> &u, Real h, Real theta, McsWork &W)
        {
            const std::size_t N = u.size();
            const Real th = theta * h;
            A.apply0(u, W.a);
            A.apply1(u, W.b);
            A.apply2(u, W.c);
            for (std::size_t k = 0; k < N; ++k)
                W.y0[k] = u[k] + h * (W.a[k] + W.b[k] + W.c[k]);
            for (std::size_t k = 0; k < N; ++k)
                W.w[k] = W.y0[k] - th * W.b[k];
            A.solve1(-th, W.w, W.w);
            for (std::size_t k = 0; k < N; ++k)
                W.w[k] -= th * W.c[k];
            A.solve2(-th, W.w, W.y2);
            for (std::size_t k = 0; k < N; ++k)
                W.d[k] = W.y2[k] - u[k];
            A.apply0(W.d, W.e);
            A.apply1(W.d, W.f);
            A.apply2(W.d, W.g);
            for (std::size_t k = 0; k < N; ++k)
                W.w[k] = W.y0[k] + th * W.e[k] + (0.5 - theta) * h * (W.e[k] + W.f[k] + W.g[k]) - th * W.b[k];
            A.solve1(-th, W.w, W.w);
            for (std::size_t k = 0; k < N; ++k)
                W.w[k] -= th * W.c[k];
            A.solve2(-th, W.w, u);
        }

        /// Its transpose, p <- M^T p, by reverse accumulation through the
        /// stages above.
        void mcs_forward(SplitOperator &A, std::vector<Real> &p, Real h, Real theta, McsWork &W)
        {
            const std::size_t N = p.size();
            const Real th = theta * h;
            std::vector<Real> &bu = W.y0, &by0 = W.y2;
            std::fill(bu.begin(), bu.end(), 0.0);
            // u <- P2 (Z1 - th A2 u)
            A.solve2T(-th, p, W.a); // a = P2^T p = bar Z1
            A.apply2T(W.a, W.w);
            for (std::size_t k = 0; k < N; ++k)
                bu[k] -= th * W.w[k];
            // Z1 = P1 (Z0 - th A1 u)
            A.solve1T(-th, W.a, W.b); // b = bar Z0
            A.apply1T(W.b, W.w);
            for (std::size_t k = 0; k < N; ++k)
                bu[k] -= th * W.w[k];
            // Z0 = Y0 + C (Y2 - u): bar Y0 = b, bar Y2 = C^T b, bar u -= C^T b
            A.apply0T(W.b, W.e);
            A.apply1T(W.b, W.f);
            A.apply2T(W.b, W.g);
            for (std::size_t k = 0; k < N; ++k)
            {
                W.c[k] = th * W.e[k] + (0.5 - theta) * h * (W.e[k] + W.f[k] + W.g[k]); // C^T b = bar Y2
                bu[k] -= W.c[k];
                by0[k] = W.b[k];
            }
            // Y2 = P2 (Y1 - th A2 u)
            A.solve2T(-th, W.c, W.d); // d = bar Y1
            A.apply2T(W.d, W.w);
            for (std::size_t k = 0; k < N; ++k)
                bu[k] -= th * W.w[k];
            // Y1 = P1 (Y0 - th A1 u)
            A.solve1T(-th, W.d, W.e); // e = P1^T bar Y1
            A.apply1T(W.e, W.w);
            for (std::size_t k = 0; k < N; ++k)
            {
                bu[k] -= th * W.w[k];
                by0[k] += W.e[k];
            }
            // Y0 = (I + hA) u
            A.apply0T(by0, W.e);
            A.apply1T(by0, W.f);
            A.apply2T(by0, W.g);
            for (std::size_t k = 0; k < N; ++k)
                p[k] = bu[k] + by0[k] + h * (W.e[k] + W.f[k] + W.g[k]);
        }
    } // namespace

    SlvPdeCalibration solve_forward_2d(const PdeModel2D &model, Time T, const IVolatility *local_vol,
                                       const SlvPdeSettings &st)
    {
        if (!(T > 0.0))
            throw std::invalid_argument("solve_forward_2d: T must be > 0");
        SlvPdeCalibration cal;
        const Grids2D g = forward_grids(model, T, local_vol, st);
        cal.xgrid = g.xg;
        cal.vgrid = g.vg;
        const Grid1D &xg = cal.xgrid, &vg = cal.vgrid;
        const std::size_t nx = xg.size(), nv = vg.size(), N = nx * nv;
        cal.anchor_x = xg.anchor;
        cal.anchor_v = vg.anchor;
        // The local vol's jumps in time (a GridLocalVol's expiries, two
        // columns 1e-9 apart from dupire_from_svi, and the forward's jumps
        // it reads S through): a step ends on each, so that the vol a step
        // reads at its midpoint is one side's. A step across a jump read
        // one side's vol for the whole step: first order in time, an
        // erratic 0.1 % on a call (#693).
        std::vector<Time> jumps;
        if (local_vol != nullptr)
            for (const auto &jump : LocalVolPdeModel1D(model.curve, *local_vol).time_jumps())
                jumps.push_back(jump.first);
        else if (model.leverage)
            jumps = forward_jumps(model.curve); // a fixed leverage reads S too (#708)
        if (st.time_power == 1.0)
            cal.plan = forward_plan({T}, st.time_steps, st.rannacher_steps, jumps);
        else
        {
            // t_k = T (k/N)^power, the first and last `rannacher` steps
            // split into two implicit half steps each.
            const std::size_t n0 = std::max<std::size_t>(st.time_steps, 2 * st.rannacher_steps + 1);
            std::vector<Time> nodes(n0 + 1);
            for (std::size_t k = 0; k <= n0; ++k)
                nodes[k] = k == n0 ? T : T * std::pow(static_cast<Real>(k) / static_cast<Real>(n0), st.time_power);
            land_on_jumps(nodes, jumps);
            const std::size_t n = nodes.size() - 1;
            for (std::size_t k = 0; k < n; ++k)
            {
                const Time t0 = nodes[k], t1 = nodes[k + 1];
                if (k < st.rannacher_steps || k + st.rannacher_steps >= n)
                {
                    const Time mid = 0.5 * (t0 + t1);
                    cal.plan.push_back({t0, mid, 1.0});
                    cal.plan.push_back({mid, t1, 1.0});
                }
                else
                    cal.plan.push_back({t0, t1, 0.5});
            }
        }

        if (local_vol != nullptr && st.max_diffusion_number > 0.0)
        {
            // #678: a step's leverage is read off the density at its start
            // and held through it, an explicit coupling (a lower E[v | x]
            // raises L, which diffuses the high-v mass out of the node
            // faster, which lowers E[v | x] further) that is stable only
            // while h sigma_loc^2 / (2 dx^2) stays bounded. Each step past
            // the bound becomes equal substeps of the same theta, each with
            // its own leverage: refining x alone then refines t with it.
            std::vector<PdeStep> refined;
            refined.reserve(cal.plan.size());
            for (const PdeStep &step : cal.plan)
            {
                const Time tm = 0.5 * (step.t0 + step.t1);
                const Real F = model.curve.forward(tm);
                Real rate = 0.0; // max over the nodes of sigma^2 / (2 dx- dx+)
                for (std::size_t i = 1; i + 1 < nx; ++i)
                {
                    const Real sig = local_vol->value(F * std::exp(xg.x[i]), tm);
                    if (std::isfinite(sig))
                        rate = std::max(rate, 0.5 * sig * sig / ((xg.x[i] - xg.x[i - 1]) * (xg.x[i + 1] - xg.x[i])));
                }
                const Real h = step.t1 - step.t0, z = h * rate;
                const std::size_t n_sub =
                    z > st.max_diffusion_number ? static_cast<std::size_t>(std::ceil(z / st.max_diffusion_number)) : 1;
                for (std::size_t k = 0; k < n_sub; ++k)
                {
                    const Time a = step.t0 + h * static_cast<Real>(k) / static_cast<Real>(n_sub);
                    const Time b = k + 1 == n_sub ? step.t1
                                                  : step.t0 + h * static_cast<Real>(k + 1) / static_cast<Real>(n_sub);
                    refined.push_back({a, b, step.theta});
                }
            }
            cal.plan = std::move(refined);
        }

        PdeModel2D frozen = model;
        frozen.leverage = nullptr; // the leverage is set step by step
        SplitOperator A(frozen, xg, vg, T, false, false, false);
        std::vector<Real> &p = cal.p;
        p.assign(N, 0.0);
        p[cal.anchor_x + nx * cal.anchor_v] = 1.0;
        std::vector<Real> q(N), r(N), f0(N), f1(N), f2(N), g2(N), lev(nx, 1.0), S(nx);
        McsWork mw;
        mw.resize(N);
        const Real eps_share = st.mass_regularisation;
        Real clamped = 0.0;
        for (const PdeStep &step : cal.plan)
        {
            const Time tm = 0.5 * (step.t0 + step.t1);
            const Real F = model.curve.forward(tm);
            for (std::size_t i = 0; i < nx; ++i)
                S[i] = F * std::exp(xg.x[i]);
            const auto leverage_from = [&](const std::vector<Real> &pp, bool count)
            {
                // E[v | x_i] from the masses pp, regularised toward the mean.
                Real total = 0.0, vbar = 0.0, mmax = 0.0;
                std::vector<Real> m(nx, 0.0), mv(nx, 0.0);
                for (std::size_t j = 0; j < nv; ++j)
                    for (std::size_t i = 0; i < nx; ++i)
                    {
                        const Real pk = std::max(pp[i + nx * j], Real(0.0));
                        m[i] += pk;
                        mv[i] += pk * vg.x[j];
                    }
                for (std::size_t i = 0; i < nx; ++i)
                {
                    total += m[i];
                    vbar += mv[i];
                    mmax = std::max(mmax, m[i]);
                }
                vbar = total > 0.0 ? vbar / total : model.heston.v0;
                const Real eps = eps_share * mmax;
                Real step_clamped = 0.0;
                for (std::size_t i = 0; i < nx; ++i)
                {
                    const Real ev = std::max((mv[i] + eps * vbar) / (m[i] + eps), Real(1e-10));
                    const Real sig = local_vol->value(S[i], tm);
                    Real L = sig / std::sqrt(ev);
                    if (L < st.leverage_floor || L > st.leverage_cap)
                    {
                        L = std::clamp(L, st.leverage_floor, st.leverage_cap);
                        step_clamped += m[i];
                    }
                    lev[i] = L;
                }
                if (count)
                    clamped += step_clamped;
            };
            const Real theta = step.theta >= 1.0 ? 1.0 : st.douglas_theta;
            if (local_vol != nullptr)
            {
                leverage_from(p, st.corrector_iterations == 0);
                if (st.corrector_iterations > 0)
                {
                    const std::vector<Real> p0 = p;
                    std::vector<Real> mid(N);
                    for (std::size_t it = 0; it < st.corrector_iterations; ++it)
                    {
                        p = p0;
                        A.set_leverage(lev);
                        if (st.scheme == AdiScheme::ModifiedCraigSneyd && step.theta < 1.0)
                            mcs_forward(A, p, step.t1 - step.t0, 1.0 / 3.0, mw);
                        else
                            douglas_forward(A, p, step.t1 - step.t0, theta, q, r, f0, f1, f2, g2);
                        for (std::size_t k = 0; k < N; ++k)
                            mid[k] = 0.5 * (p0[k] + p[k]);
                        leverage_from(mid, it + 1 == st.corrector_iterations);
                    }
                    p = p0;
                }
            }
            else if (model.leverage)
                model.leverage(tm, S, lev);
            cal.leverage.push_back(lev);
            cal.theta.push_back(theta);
            const bool mcs = st.scheme == AdiScheme::ModifiedCraigSneyd && step.theta < 1.0;
            cal.mcs.push_back(mcs);
            A.set_leverage(lev);
            if (mcs)
                mcs_forward(A, p, step.t1 - step.t0, 1.0 / 3.0, mw);
            else
                douglas_forward(A, p, step.t1 - step.t0, theta, q, r, f0, f1, f2, g2);
        }
        cal.mass = 0.0;
        cal.forward_ratio = 0.0;
        for (std::size_t j = 0; j < nv; ++j)
            for (std::size_t i = 0; i < nx; ++i)
            {
                cal.mass += p[i + nx * j];
                cal.forward_ratio += p[i + nx * j] * std::exp(xg.x[i]);
            }
        cal.clamped_mass = clamped / static_cast<Real>(cal.plan.size());
        return cal;
    }

    std::vector<Real> backward_on_plan_2d(const PdeModel2D &model, const SlvPdeCalibration &cal, Time T,
                                          std::vector<Real> u)
    {
        const Grid1D &xg = cal.xgrid, &vg = cal.vgrid;
        const std::size_t N = xg.size() * vg.size();
        if (u.size() != N)
            throw std::invalid_argument("backward_on_plan_2d: u_T must be on the grid");
        PdeModel2D frozen = model;
        frozen.leverage = nullptr;
        SplitOperator A(frozen, xg, vg, T, false, false, false);
        std::vector<Real> f0(N), f1(N), f2(N), w(N);
        McsWork mw;
        mw.resize(N);
        for (std::size_t n = cal.plan.size(); n-- > 0;)
        {
            const PdeStep &step = cal.plan[n];
            if (step.t1 > T)
                continue;
            A.set_leverage(cal.leverage[n]);
            if (cal.mcs[n])
                mcs_backward(A, u, step.t1 - step.t0, 1.0 / 3.0, mw);
            else
                douglas_backward(A, u, step.t1 - step.t0, cal.theta[n], f0, f1, f2, w);
        }
        return u;
    }

    PdeStrip2D solve_pde_2d_strip(const PdeModel2D &model, Time T, const std::vector<Real> &strikes, bool is_call,
                                  const PdeSettings2D &settings, bool on_gpu, int device)
    {
        if (!(T > 0.0) || strikes.empty())
            throw std::invalid_argument("solve_pde_2d_strip: needs T > 0 and strikes");
        if (model.leverage)
            throw std::invalid_argument("solve_pde_2d_strip: a constant operator only (no leverage)");
        const auto &h = model.heston;
        const Real FT = model.curve.forward(T), DF = model.curve.discount(T);
        const Real vref = std::max({h.v0, h.theta, Real(1e-4)});
        const Real sd = std::sqrt(vref * T);
        Real lo = 0.0, hi = 0.0;
        std::vector<Real> xk;
        for (Real K : strikes)
        {
            if (!(K > 0.0))
                throw std::invalid_argument("solve_pde_2d_strip: strikes must be > 0");
            xk.push_back(std::log(K / FT));
            lo = std::min(lo, xk.back());
            hi = std::max(hi, xk.back());
        }
        PdeStrip2D out;
        out.on_gpu = on_gpu;
        out.xgrid = make_anchored_grid(lo - settings.domain_stddevs * sd, hi + settings.domain_stddevs * sd, {0.0},
                                       settings.x_concentration * sd, settings.x_intervals, {}, 0.0);
        const Real vmax = std::max({settings.v_max_factor * vref, settings.v_max_floor,
                                    heston_variance_tail_bound(h, T, settings.v_max_tail)});
        if (!(h.v0 > 0.0 && h.v0 < vmax))
            throw std::invalid_argument("solve_pde_2d_strip: needs 0 < v0 < v_max");
        out.vgrid = make_anchored_grid(0.0, vmax, {0.0}, v_alpha(settings.v_concentration, vmax, h), settings.v_intervals, {},
                                       h.v0);
        const Grid1D &xg = out.xgrid, &vg = out.vgrid;
        const std::size_t nx = xg.size(), nv = vg.size(), N = nx * nv, B = strikes.size();
        SplitOperator A(model, xg, vg, T, false, false, false);
        A.at(T);

        // The plan: damping half steps (Douglas, theta 1), then modified
        // Craig-Sneyd, as solve_pde_2d marches a product without events.
        std::vector<gpu::AdiStep> plan;
        const Real dt = T / static_cast<Real>(std::max<std::size_t>(settings.time_steps, 1));
        for (std::size_t k = 0; k < std::max<std::size_t>(settings.time_steps, 1); ++k)
        {
            if (k < settings.damping_steps)
            {
                plan.push_back({0.5 * dt, true, 1.0});
                plan.push_back({0.5 * dt, true, 1.0});
            }
            else
                plan.push_back({dt, false, 1.0 / 3.0});
        }

        // Terminal values, problem b at b + B k.
        std::vector<Real> u(B * N);
        for (std::size_t b = 0; b < B; ++b)
        {
            const Real K = strikes[b];
            const auto g = [&](Real x)
            { return std::max(is_call ? FT * std::exp(x) - K : K - FT * std::exp(x), Real(0.0)); };
            const std::vector<Real> line = cell_average_payoff(xg, g, {xk[b]});
            for (std::size_t j = 0; j < nv; ++j)
                for (std::size_t i = 0; i < nx; ++i)
                    u[b + B * (i + nx * j)] = line[i];
        }

        if (on_gpu)
        {
            gpu::AdiOperator2D op;
            A.export_to(op);
            gpu::adi_backward_batch(op, plan, u, B, device);
        }
        else
        {
            std::vector<Real> one(N), f0(N), f1(N), f2(N), w(N);
            McsWork mw;
            mw.resize(N);
            for (std::size_t b = 0; b < B; ++b)
            {
                for (std::size_t k = 0; k < N; ++k)
                    one[k] = u[b + B * k];
                for (const gpu::AdiStep &st : plan)
                {
                    if (st.douglas)
                        douglas_backward(A, one, st.dt, st.theta, f0, f1, f2, w);
                    else
                        mcs_backward(A, one, st.dt, st.theta, mw);
                }
                for (std::size_t k = 0; k < N; ++k)
                    u[b + B * k] = one[k];
            }
        }
        out.values.resize(B);
        const std::size_t k0 = xg.anchor + nx * vg.anchor;
        for (std::size_t b = 0; b < B; ++b)
            out.values[b] = DF * u[b + B * k0];
        return out;
    }

    Real heston_variance_tail_bound(const HestonParams &h, Time T, Real tail)
    {
        if (!(tail > 0.0 && tail < 1.0) || !(h.xi > 0.0) || !(T > 0.0))
            return 0.0;
        const Real log_inv_tail = -std::log(tail);
        const Real d2 = 2.0 * h.kappa * h.theta / (h.xi * h.xi); // half the degrees of freedom
        Real bound = 0.0;
        for (int k = 0; k < 8; ++k)
        {
            const Time t = T * std::ldexp(1.0, -k);
            // (1 - e^{-kappa t}) / kappa, t at kappa = 0.
            const Real g = std::abs(h.kappa * t) > 1e-12 ? -std::expm1(-h.kappa * t) / h.kappa : t;
            const Real c = 0.25 * h.xi * h.xi * g;
            const Real m0 = h.v0 * std::exp(-h.kappa * t);
            // x at u = s / (2 c), s in (0, 1): 2 c (ln MGF + ln(1/tail)) / s.
            const auto level = [&](Real s)
            { return 2.0 * c * (-d2 * std::log1p(-s) + s * m0 / (2.0 * c * (1.0 - s)) + log_inv_tail) / s; };
            Real a = 0.0, b = 1.0;
            const Real phi = 0.5 * (std::sqrt(5.0) - 1.0);
            Real x1 = b - phi * (b - a), x2 = a + phi * (b - a);
            Real f1 = level(x1), f2 = level(x2);
            for (int it = 0; it < 80; ++it)
            {
                if (f1 < f2)
                {
                    b = x2;
                    x2 = x1;
                    f2 = f1;
                    x1 = b - phi * (b - a);
                    f1 = level(x1);
                }
                else
                {
                    a = x1;
                    x1 = x2;
                    f1 = f2;
                    x2 = a + phi * (b - a);
                    f2 = level(x2);
                }
            }
            const Real x = std::min(f1, f2);
            if (std::isfinite(x))
                bound = std::max(bound, x);
        }
        return bound;
    }

    void PdeSensitivities2D::add(const PdeSensitivities2D &o, Real weight)
    {
        v0 += weight * o.v0;
        kappa += weight * o.kappa;
        theta += weight * o.theta;
        xi += weight * o.xi;
        rho += weight * o.rho;
        log_forward_time += weight * o.log_forward_time;
        log_discount_time += weight * o.log_discount_time;
        if (leverage.size() < o.leverage.size())
            leverage.resize(o.leverage.size(), 0.0);
        for (std::size_t i = 0; i < o.leverage.size(); ++i)
            leverage[i] += weight * o.leverage[i];
    }

    void set_staircase_leverage(PdeModel2D &model, std::vector<Real> K, std::vector<Real> T, std::vector<Real> L)
    {
        if (K.size() < 2 || T.size() < 2 || L.size() != K.size() * T.size())
            throw std::invalid_argument("set_staircase_leverage: L must be K x T, two nodes each at least");
        struct Grid
        {
            std::vector<Real> K, T, L;
            mc::GridView<Real> view() const
            {
                mc::GridView<Real> g;
                g.K = K.data();
                g.nK = static_cast<int>(K.size());
                g.T_grid = T.data();
                g.nT = static_cast<int>(T.size());
                g.v = L.data();
                return g;
            }
        };
        auto grid = std::make_shared<const Grid>(Grid{std::move(K), std::move(T), std::move(L)});
        model.breaks = grid->T;
        model.leverage = [grid](Time t, const std::vector<Real> &S, std::vector<Real> &out)
        {
            const mc::GridView<Real> g = grid->view();
            for (std::size_t i = 0; i < S.size(); ++i)
                out[i] = mc::leverage_staircase(g, S[i], t);
        };
        // leverage_staircase: max((1 - w) L(i0, j) + w L(i1, j), 1e-4), w
        // linear in S between the strikes (flat beyond), j the column of the
        // last time node before t.
        model.leverage_adjoint = [grid](Time t, const std::vector<Real> &S, const std::vector<Real> &L_bar,
                                        std::vector<Real> &params)
        {
            const mc::GridView<Real> g = grid->view();
            const std::size_t nT = grid->T.size();
            params.resize(grid->L.size(), 0.0);
            const double tc = std::clamp(t, g.T_grid[0], g.T_grid[g.nT - 1]);
            const int j = mc::lower_index(g.T_grid, g.nT, tc);
            const std::size_t jcol = static_cast<std::size_t>(j > 0 ? j - 1 : 0);
            for (std::size_t i = 0; i < S.size(); ++i)
            {
                if (L_bar[i] == 0.0)
                    continue;
                int a = 0, b = 0;
                const Real wK = g.strike_weight(S[i], a, b);
                const Real lev = (1.0 - wK) * g.at(a, static_cast<int>(jcol)) + wK * g.at(b, static_cast<int>(jcol));
                if (!(lev > 1e-4))
                    continue;
                params[static_cast<std::size_t>(a) * nT + jcol] += (1.0 - wK) * L_bar[i];
                params[static_cast<std::size_t>(b) * nT + jcol] += wK * L_bar[i];
            }
        };
    }

} // namespace quantModeling::pde
