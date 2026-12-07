#include "quantModeling/engines/pde/pde_solver_2d.hpp"

#include "quantModeling/engines/pde/core/operator_1d.hpp"
#include "quantModeling/engines/pde/core/payoff.hpp"
#include "quantModeling/engines/pde/core/tridiagonal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace quantModeling::pde
{
    namespace
    {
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
                if (t == t_built_ || (!model_.leverage && t_built_ >= 0.0 && !time_dependent_coefficients()))
                    return;
                t_built_ = t;
                const Real G = spot_frame_ ? model_.curve.spot() : model_.curve.forward(std::max(t, Time(0.0)));
                for (std::size_t i = 0; i < nx_; ++i)
                    S_[i] = G * std::exp(xg_.x[i]);
                if (model_.leverage)
                    model_.leverage(std::max(t, Time(0.0)), S_, lev_);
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
            TridiagonalSolver solver_;
            std::vector<Real> line_in_, line_out_;
        };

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
        const Real sd = std::sqrt(vref * T);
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
        lo -= settings.domain_stddevs * sd;
        hi += settings.domain_stddevs * sd;
        if (cont_lo)
            lo = xlb;
        if (cont_hi)
            hi = xhb;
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

        PdeSolution2D sol;
        sol.spot_frame = spot_frame;
        sol.xgrid = make_anchored_grid(lo, hi, centers, settings.x_concentration * sd, settings.x_intervals, anchors,
                                       0.0);
        const Real vmax = std::max(settings.v_max_factor * vref, settings.v_max_floor);
        const bool v0_on_node = h.v0 > 0.0 && h.v0 < vmax;
        sol.vgrid = make_anchored_grid(0.0, vmax, {0.0}, settings.v_concentration * vmax, settings.v_intervals, {},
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

} // namespace quantModeling::pde
