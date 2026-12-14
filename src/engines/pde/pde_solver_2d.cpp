#include "quantModeling/engines/pde/pde_solver_2d.hpp"

#include "quantModeling/engines/pde/core/operator_1d.hpp"
#include "quantModeling/engines/pde/core/payoff.hpp"
#include "quantModeling/engines/pde/core/tridiagonal.hpp"
#include "quantModeling/gpu/pde_adi.hpp"

#include <algorithm>
#include <array>
#include <cmath>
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
                build_A2();
            }

            void set_drift(Real d)
            {
                if (d != drift_)
                    t_built_ = -1.0;
                drift_ = d;
            }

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
            }

            void apply0(const std::vector<Real> &u, std::vector<Real> &out) const
            {
                out.assign(u.size(), 0.0);
                if (model_.heston.rho == 0.0 || model_.heston.xi == 0.0)
                    return;
                for (std::size_t j = 1; j + 1 < nv_; ++j)
                {
                    const auto wv = d1_weights(vg_.x[j] - vg_.x[j - 1], vg_.x[j + 1] - vg_.x[j]);
                    for (std::size_t i = 1; i + 1 < nx_; ++i)
                    {
                        const auto wx = d1_weights(xg_.x[i] - xg_.x[i - 1], xg_.x[i + 1] - xg_.x[i]);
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
                    const auto wv = d1_weights(vg_.x[j] - vg_.x[j - 1], vg_.x[j + 1] - vg_.x[j]);
                    for (std::size_t i = 1; i + 1 < nx_; ++i)
                    {
                        const auto wx = d1_weights(xg_.x[i] - xg_.x[i - 1], xg_.x[i + 1] - xg_.x[i]);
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
                for (std::size_t j = 0; j < nv_; ++j)
                {
                    std::copy(rhs.begin() + nx_ * j, rhs.begin() + nx_ * (j + 1), line_in_.begin());
                    solver_.solve_shifted(transposed(L1_[j]), scale, line_in_, line_out_);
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
                    solver_.solve_shifted(transposed(L2_[i]), scale, line_in_, line_out_);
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
                    if ((dir_lo_ && i == 0) || (dir_hi_ && i + 1 == nx_))
                        L2_[i] = Tridiagonal(nv_); // the barrier keeps its rebate
                }
            }

            const PdeModel2D &model_;
            const Grid1D &xg_, &vg_;
            Time T_;
            bool spot_frame_, dir_lo_, dir_hi_;
            std::size_t nx_, nv_;
            std::vector<Tridiagonal> L1_, L2_;
            std::vector<Real> lev_, S_, mix_;
            Real drift_ = 0.0;
            Time t_built_ = -1.0;
            bool fixed_leverage_ = false;
            TridiagonalSolver solver_;
            std::vector<Real> line_in_, line_out_;
        };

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

    PdeSolution2D solve_pde_2d(const PdeProblem1D &problem, const PdeModel2D &model, const PdeSettings2D &settings)
    {
        const Time T = problem.maturity;
        if (!(T > 0.0))
            throw std::invalid_argument("solve_pde_2d: the maturity must be > 0");
        if (!problem.payoff)
            throw std::invalid_argument("solve_pde_2d: no payoff");
        if (settings.time_steps < 1 || settings.x_intervals < 8 || settings.v_intervals < 8)
            throw std::invalid_argument("solve_pde_2d: needs 8 cells in x and v and a step");
        const PdeKnockOut *ko = problem.knock_out ? &*problem.knock_out : nullptr;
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

        // ── Grids ───────────────────────────────────────────────────────
        const Real vref = std::max({h.v0, h.theta, Real(1e-4)});
        // The spot's vol is L sqrt(v): where the leverage exceeds 1 on the
        // body of the distribution, the domain widens by its largest value
        // there, and the nodes with it, so that the spacing stays the same
        // (#497). A leverage of at most 1 changes nothing.
        const Real sd0 = std::sqrt(vref * T);
        const Real lev_scale = leverage_scale(model, T, sd0);
        const Real sd = sd0 * lev_scale;
        std::vector<Real> x_kinks;
        for (Real K : problem.kinks)
            if (K > 0.0)
                x_kinks.push_back(std::log(K / GT));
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
        // The node density stays the leverage-free grid's (the same centers
        // and alpha): the cells grow with the length the density gives the
        // wider domain, J = sum_k alpha asinh((x - c_k) / alpha), so the
        // spacing is the same at every x and the extra nodes sit in the
        // extension.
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

        PdeSolution2D sol;
        sol.spot_frame = spot_frame;
        sol.xgrid = make_anchored_grid(lo, hi, centers, alpha, x_intervals, anchors, 0.0);
        const Real vmax = std::max(settings.v_max_factor * vref, settings.v_max_floor);
        const bool v0_on_node = h.v0 > 0.0 && h.v0 < vmax;
        sol.vgrid = make_anchored_grid(0.0, vmax, {0.0}, v_alpha(settings.v_concentration, vmax, h), settings.v_intervals, {},
                                       v0_on_node ? h.v0 : 1e-3 * vmax);
        const Grid1D &xg = sol.xgrid, &vg = sol.vgrid;
        const std::size_t nx = xg.size(), nv = vg.size(), N = nx * nv;
        const std::size_t i0 = xg.anchor, j0 = v0_on_node ? vg.anchor : 0;

        // ── Terminal values, the same on every v ─────────────────────────
        const auto g = [&](Real x)
        { return problem.payoff(GT * std::exp(x)); };
        std::vector<Real> line = cell_average_payoff(xg, g, x_kinks);
        if (cont_lo)
            line.front() = ko->rebate;
        if (cont_hi)
            line.back() = ko->rebate;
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
        const auto monitor = [&]()
        {
            for (std::size_t j = 0; j < nv; ++j)
                knock_out(xg, u, *ko, S0, nx * j, 1);
        };
        if (monitor_at_maturity)
            monitor();

        // ── ADI ───────────────────────────────────────────────────────
        std::vector<Real> F0u(N), F1u(N), F2u(N), Y0(N), Y1(N), Y2(N), tmp(N), rhs(N), F0y(N), F1y(N), F2y(N);
        const auto F_all = [&](const std::vector<Real> &w, std::vector<Real> &f0, std::vector<Real> &f1,
                               std::vector<Real> &f2)
        {
            A.apply0(w, f0);
            A.apply1(w, f1);
            A.apply2(w, f2);
        };
        // One step from tau to tau + dt; theta, the scheme. A1/A0 are built
        // at the step's start (tau) and end (tau + dt): Heston's do not
        // depend on time, an SLV leverage does.
        const auto step = [&](Time tau, Real dt, AdiScheme scheme, Real theta)
        {
            // A leverage is read at the step's midpoint (piecewise constant
            // in time between the breaks); Heston's operator is constant.
            const bool mid = static_cast<bool>(model.leverage);
            const Time t_old = mid ? T - tau - 0.5 * dt : T - tau, t_new = mid ? t_old : T - tau - dt;
            A.at(t_old);
            F_all(u, F0u, F1u, F2u);
            for (std::size_t k = 0; k < N; ++k)
                Y0[k] = u[k] + dt * (F0u[k] + F1u[k] + F2u[k] + (american ? lambda[k] : 0.0));
            A.at(t_new);
            for (std::size_t k = 0; k < N; ++k)
                rhs[k] = Y0[k] - theta * dt * F1u[k];
            A.solve1(-theta * dt, rhs, Y1);
            for (std::size_t k = 0; k < N; ++k)
                rhs[k] = Y1[k] - theta * dt * F2u[k];
            A.solve2(-theta * dt, rhs, Y2);
            if (scheme == AdiScheme::Douglas)
            {
                u = Y2;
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
            A.solve1(-theta * dt, rhs, Y1);
            for (std::size_t k = 0; k < N; ++k)
                rhs[k] = Y1[k] - theta * dt * (hv ? F2y[k] : F2u[k]);
            A.solve2(-theta * dt, rhs, u);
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

        const Real theta = scheme_theta(settings.scheme);
        Time tau = 0.0;
        bool restart = true;
        for (const Cut &c : merged)
        {
            const Time next = c.tau;
            const Real dlnF = spot_frame ? curve.carry(T - next, T - tau) : 0.0;
            if (spot_frame && next - tau < kJumpSegment)
            {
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
                        step(t0, 0.5 * dt, AdiScheme::Douglas, 1.0);
                        if (american)
                            exercise_split(t0 + 0.5 * dt, 0.5 * dt);
                        step(t0 + 0.5 * dt, 0.5 * dt, AdiScheme::Douglas, 1.0);
                        if (american)
                            exercise_split(t0 + dt, 0.5 * dt);
                    }
                    else
                    {
                        step(t0, dt, settings.scheme, theta);
                        if (american)
                            exercise_split(t0 + dt, dt);
                    }
                }
            }
            restart = c.exercise || c.monitor;
            if (c.monitor)
                monitor();
            if (c.exercise)
            {
                floor_at(next);
                for (std::size_t j = 0; j < nv; ++j)
                    for (std::size_t i = 0; i < nx; ++i)
                        u[i + nx * j] = std::max(u[i + nx * j], floor_line[i]);
            }
            tau = next;
        }

        // ── Read at (S0, v0): both on nodes ───────────────────────────────
        std::vector<Real> xline(u.begin() + nx * j0, u.begin() + nx * (j0 + 1));
        const NodeDerivatives d = derivatives_in_y(xg, xline, i0);
        sol.value = DF * u[i0 + nx * j0];
        sol.delta = DF * d.uy / S0;
        sol.gamma = DF * d.uyy / (S0 * S0);
        if (j0 > 0 && j0 + 1 < nv)
        {
            const auto w = d1_weights(vg.x[j0] - vg.x[j0 - 1], vg.x[j0 + 1] - vg.x[j0]);
            sol.dv0 = DF * (w[0] * u[i0 + nx * (j0 - 1)] + w[1] * u[i0 + nx * j0] + w[2] * u[i0 + nx * (j0 + 1)]);
        }
        return sol;
    }

    namespace
    {
        struct Grids2D
        {
            Grid1D xg, vg;
        };

        Grids2D forward_grids(const PdeModel2D &model, Time T, const SlvPdeSettings &st)
        {
            const auto &h = model.heston;
            const Real vref = std::max({h.v0, h.theta, Real(1e-4)});
            const Real sd = std::sqrt(vref * T);
            Grids2D g;
            g.xg = make_anchored_grid(-st.domain_stddevs * sd, st.domain_stddevs * sd, {0.0},
                                      st.x_concentration * sd, st.x_intervals, {}, 0.0);
            const Real vmax = std::max(st.v_max_factor * vref, st.v_max_floor);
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
        const Grids2D g = forward_grids(model, T, st);
        cal.xgrid = g.xg;
        cal.vgrid = g.vg;
        const Grid1D &xg = cal.xgrid, &vg = cal.vgrid;
        const std::size_t nx = xg.size(), nv = vg.size(), N = nx * nv;
        cal.anchor_x = xg.anchor;
        cal.anchor_v = vg.anchor;
        if (st.time_power == 1.0)
            cal.plan = forward_plan({T}, st.time_steps, st.rannacher_steps);
        else
        {
            // t_k = T (k/N)^power, the first and last `rannacher` steps
            // split into two implicit half steps each.
            const std::size_t n = std::max<std::size_t>(st.time_steps, 2 * st.rannacher_steps + 1);
            for (std::size_t k = 0; k < n; ++k)
            {
                const Time t0 = T * std::pow(static_cast<Real>(k) / static_cast<Real>(n), st.time_power);
                const Time t1 =
                    k + 1 == n ? T : T * std::pow(static_cast<Real>(k + 1) / static_cast<Real>(n), st.time_power);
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
        const Real vmax = std::max(settings.v_max_factor * vref, settings.v_max_floor);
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

} // namespace quantModeling::pde
