#include "quantModeling/engines/pde/pde_solver_1d.hpp"

#include "quantModeling/engines/pde/core/adjoint.hpp"
#include "quantModeling/engines/pde/core/events.hpp"
#include "quantModeling/engines/pde/core/operator_1d.hpp"
#include "quantModeling/engines/pde/core/payoff.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace quantModeling::pde
{
    namespace
    {
        /// The grid's frame G(t): x = ln(S/G(t)). The forward, F(t), or the
        /// spot, S0 (a knock-out, whose barrier then stands still).
        struct Frame
        {
            const ForwardCurve &curve;
            bool spot;

            Real level(Time t) const { return spot ? curve.spot() : curve.forward(t); }
            /// ln F(t)/G(t): what turns a node of the frame into ln(S/F(t)).
            Real log_forward_over_level(Time t) const { return spot ? curve.log_forward(t) : 0.0; }
        };

        /// L(tau) from the model's coefficients at t = T - tau; built once
        /// when the model is time-homogeneous and the frame's drift does not
        /// change. In the spot's frame the model sees x - ln(F(t)/S0) and the
        /// operator gains the drift d = d ln F/dt of the current segment.
        /// The last two operators are kept: a march asks for each time twice
        /// in a row (the end of a step is the start of the next), and so does
        /// its adjoint, which turns the adjoints of the uses of one time into
        /// sensitivities once.
        class ModelOperator final : public IOperatorProvider
        {
          public:
            ModelOperator(const IPdeModel1D &model, const Grid1D &grid, Time maturity, const Frame &frame,
                          bool dirichlet_lo, bool dirichlet_hi)
                : model_(model), grid_(grid), maturity_(maturity), frame_(frame), dirichlet_lo_(dirichlet_lo), dirichlet_hi_(dirichlet_hi), xf_(grid.size())
            {
                for (Slot &slot : slots_)
                {
                    slot.L = Tridiagonal(grid.size());
                    slot.coef.resize(grid.size());
                }
            }

            /// The frame's drift on the segment being marched.
            void set_drift(Real d)
            {
                if (d != drift_)
                    slots_[0].valid = slots_[1].valid = false;
                drift_ = d;
            }
            Real drift() const { return drift_; }

            /// The coefficients' jumps in time, (left, right) as
            /// IPdeModel1D::time_jumps gives them, each left time a cut of
            /// the time grid (#686).
            void set_jumps(std::vector<std::pair<Time, Time>> jumps) { jumps_ = std::move(jumps); }

            /// The segment being marched, as calendar times t_lo < t_hi: one
            /// that starts at a jump's left time reads the coefficients at
            /// its right time there, their limit from inside the segment.
            void set_segment(Time t_lo, Time t_hi)
            {
                seg_lo_ = t_lo;
                seg_hi_ = t_hi;
            }

            /// The time the model is read at for tau: t = T - tau, or a
            /// jump's right time at the start of the segment after it.
            Time model_time(Time tau) const
            {
                const Time t = std::max(maturity_ - tau, Time(0.0));
                const Time tol = 1e-12 * std::max(Time(1.0), maturity_);
                for (const auto &[left, right] : jumps_)
                    if (std::abs(t - left) <= tol && std::abs(seg_lo_ - left) <= tol && seg_hi_ > left + tol)
                        return right;
                return t;
            }

            const Tridiagonal &at(Time tau) override { return at_time(model_time(tau)); }

            const Tridiagonal &at_time(Time t)
            {
                // In the spot's frame the model's x moves with F(t), so only
                // an x-independent (flat) model may be cached.
                if (model_.time_homogeneous() && slots_[0].valid)
                    return slots_[0].L;
                for (Slot &slot : slots_)
                    if (slot.valid && slot.t == t)
                        return slot.L;
                Slot &slot = slots_[victim_];
                victim_ = 1 - victim_;
                const Real shift = frame_.log_forward_over_level(t);
                for (std::size_t i = 0; i < xf_.size(); ++i)
                    xf_[i] = grid_.x[i] - shift;
                model_.coefficients(t, xf_, slot.coef.a, slot.coef.b, slot.coef.c);
                if (drift_ != 0.0)
                    for (Real &b : slot.coef.b)
                        b += drift_;
                build_operator(grid_, slot.coef, slot.L);
                // A knock-out's barrier keeps its rebate: the row is frozen.
                const std::size_t n = slot.L.size();
                if (dirichlet_lo_)
                    slot.L.lower[0] = slot.L.diag[0] = slot.L.upper[0] = 0.0;
                if (dirichlet_hi_)
                    slot.L.lower[n - 1] = slot.L.diag[n - 1] = slot.L.upper[n - 1] = 0.0;
                slot.t = t;
                slot.valid = true;
                if (model_.time_homogeneous() && &slot != &slots_[0])
                {
                    slots_[0] = slot;
                    return slots_[0].L;
                }
                return slot.L;
            }

            /// Where the adjoint's sensitivities go (issue #568).
            void set_sensitivities(PdeSensitivities1D *sens) { sens_ = sens; }

            void adjoint(Time tau, const Tridiagonal &L_bar) override
            {
                const std::size_t n = L_bar.size();
                if (acc_.size() != n)
                    acc_ = Tridiagonal(n);
                // A cached operator is one matrix for the whole segment, and
                // one time's uses come in a row: their adjoints add up, and
                // are turned into sensitivities once.
                const Time t = model_time(tau);
                if (pending_ && t != acc_t_ && !model_.time_homogeneous())
                    flush();
                for (std::size_t i = 0; i < n; ++i)
                {
                    acc_.lower[i] += L_bar.lower[i];
                    acc_.diag[i] += L_bar.diag[i];
                    acc_.upper[i] += L_bar.upper[i];
                }
                acc_t_ = t;
                pending_ = true;
            }

            /// Turns the adjoint accumulated so far into sensitivities.
            void flush()
            {
                if (!pending_)
                    return;
                pending_ = false;
                const std::size_t n = acc_.size();
                // A knock-out's frozen rows depend on nothing.
                if (dirichlet_lo_)
                    acc_.lower[0] = acc_.diag[0] = acc_.upper[0] = 0.0;
                if (dirichlet_hi_)
                    acc_.lower[n - 1] = acc_.diag[n - 1] = acc_.upper[n - 1] = 0.0;
                // The coefficients L(tau) was built from (the build's own).
                at_time(acc_t_);
                const Slot *slot = &slots_[0];
                if (!model_.time_homogeneous())
                    slot = (slots_[0].valid && slots_[0].t == acc_t_) ? &slots_[0] : &slots_[1];
                const Time t = acc_t_;
                const Real shift = frame_.log_forward_over_level(t);
                for (std::size_t i = 0; i < xf_.size(); ++i)
                    xf_[i] = grid_.x[i] - shift;
                build_operator_adjoint(grid_, slot->coef, acc_, coef_bar_);
                for (Real b : coef_bar_.b)
                    drift_bar_ += b;
                const Real shift_bar = model_.coefficients_adjoint(t, xf_, coef_bar_, *sens_);
                // S = F(t) e^x in the forward's frame; in the spot's the
                // model's x moves with F(t) and S does not.
                if (!frame_.spot)
                    sens_->add_log_forward(frame_.curve, t, shift_bar);
                std::fill(acc_.lower.begin(), acc_.lower.end(), 0.0);
                std::fill(acc_.diag.begin(), acc_.diag.end(), 0.0);
                std::fill(acc_.upper.begin(), acc_.upper.end(), 0.0);
            }

            /// dV/d(the frame's drift) since the last call.
            Real take_drift_bar()
            {
                const Real d = drift_bar_;
                drift_bar_ = 0.0;
                return d;
            }

          private:
            struct Slot
            {
                Tridiagonal L;
                Coefficients1D coef;
                Time t = 0.0; ///< the model's time (model_time)
                bool valid = false;
            };
            const IPdeModel1D &model_;
            const Grid1D &grid_;
            Time maturity_;
            Frame frame_;
            bool dirichlet_lo_, dirichlet_hi_;
            Slot slots_[2];
            int victim_ = 0;
            std::vector<Real> xf_;
            std::vector<std::pair<Time, Time>> jumps_;
            Time seg_lo_ = 0.0, seg_hi_ = 0.0;
            Real drift_ = 0.0;
            // The adjoint's state.
            PdeSensitivities1D *sens_ = nullptr;
            Tridiagonal acc_;
            Coefficients1D coef_bar_;
            Time acc_t_ = 0.0;
            bool pending_ = false;
            Real drift_bar_ = 0.0;
        };

        std::vector<Real> terminal_values(const Grid1D &grid, const PdeProblem1D &problem, Real GT,
                                          const std::vector<Real> &x_kinks)
        {
            const auto g = [&](Real xx)
            { return problem.payoff(GT * std::exp(xx)); };
            return cell_average_payoff(grid, g, x_kinks);
        }

        /// Early exercise on the grid: the floor g(t, x) in units of U,
        /// value(F(t) e^x) / P(t, T) with P(t, T) = DF(T) / DF(t). An
        /// exercise reads the spot as F(t) e^x, so it sees the forward's
        /// jumps (a proportional dividend) on the right side of the ex-date.
        class ExerciseConstraint final : public IStepConstraint
        {
          public:
            ExerciseConstraint(const PdeExercise &ex, const Grid1D &grid, const Frame &frame, Time T,
                               LcpMethod method)
                : ex_(ex), frame_(frame), T_(T), method_(method), x_(grid.x), ey_(grid.size()), g_(grid.size())
            {
                for (std::size_t i = 0; i < grid.size(); ++i)
                    ey_[i] = std::exp(grid.x[i]);
                if (method_ == LcpMethod::Auto)
                {
                    // Brennan-Schwartz needs one exercise boundary: take it
                    // when the exercise value is monotone over the grid.
                    const auto &g = floor(0.0);
                    bool up = true, down = true;
                    for (std::size_t i = 1; i < g.size(); ++i)
                    {
                        up = up && g[i] >= g[i - 1];
                        down = down && g[i] <= g[i - 1];
                    }
                    method_ = (up || down) ? LcpMethod::BrennanSchwartz : LcpMethod::PolicyIteration;
                    side_ = down ? ExerciseSide::Low : ExerciseSide::High;
                }
                else if (method_ == LcpMethod::BrennanSchwartz)
                {
                    const auto &g = floor(0.0);
                    side_ = g.front() > g.back() ? ExerciseSide::Low : ExerciseSide::High;
                }
            }

            /// The floor at time to maturity tau.
            const std::vector<Real> &floor(Time tau)
            {
                if (tau == tau_cached_)
                    return g_;
                const Time t = std::max(T_ - tau, Time(0.0));
                const Real F = frame_.level(t);
                const Real scale = frame_.curve.discount(t) / frame_.curve.discount(T_);
                for (std::size_t i = 0; i < ey_.size(); ++i)
                    g_[i] = scale * ex_.value(F * ey_[i]);
                tau_cached_ = tau;
                return g_;
            }

            void project(std::vector<Real> &u, Time tau)
            {
                const auto &g = floor(tau);
                for (std::size_t i = 0; i < u.size(); ++i)
                    u[i] = std::max(u[i], g[i]);
            }

            /// The projection at a cash dividend's ex-date, just before the
            /// drop (#613): u = g + max(u - g, 0), and on the two nodes
            /// around each crossing of u and g the mean of max(u - g, 0)
            /// over the node's dual cell instead, u - g linear between the
            /// nodes. The floor leaves a kink there, wherever it falls in
            /// its cell, and the next march starts from it: on the nodes
            /// alone its position in the cell made the error's constant
            /// change with the grid, which threw the discretisation bias off
            /// (Pooley, Vetzal & Forsyth 2003 smooth a payoff's kink the
            /// same way). Away from a crossing it is the plain projection.
            void project_smoothed(std::vector<Real> &u, Time tau)
            {
                const auto &g = floor(tau);
                const std::size_t n = u.size();
                d_.resize(n);
                for (std::size_t i = 0; i < n; ++i)
                    d_[i] = u[i] - g[i];
                for (std::size_t i = 0; i < n; ++i)
                {
                    if (const auto c = crossing(i))
                        u[i] = g[i] + c->mean;
                    else
                        u[i] = g[i] + std::max(d_[i], Real(0.0));
                }
            }

            /// The adjoint of project_smoothed: `before` the values it was
            /// applied to; u_bar holds dV/du after it on entry, before it on
            /// return.
            void project_smoothed_adjoint(const std::vector<Real> &before, std::vector<Real> &u_bar, Time tau)
            {
                const std::vector<Real> &g = floor(tau);
                const std::size_t n = u_bar.size();
                d_.resize(n);
                for (std::size_t i = 0; i < n; ++i)
                    d_[i] = before[i] - g[i];
                std::vector<Real> d_bar(n, 0.0);
                g_bar_.assign(n, 0.0);
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Real ob = u_bar[i];
                    g_bar_[i] += ob;
                    if (const auto c = crossing(i))
                    {
                        d_bar[i - 1] += ob * c->dm[0];
                        d_bar[i] += ob * c->dm[1];
                        d_bar[i + 1] += ob * c->dm[2];
                    }
                    else if (d_[i] > 0.0)
                        d_bar[i] += ob;
                }
                for (std::size_t i = 0; i < n; ++i)
                {
                    u_bar[i] = d_bar[i];
                    g_bar_[i] -= d_bar[i];
                }
                floor_adjoint(tau, g_bar_);
            }

            void solve(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs, std::vector<Real> &x,
                       Time tau) override
            {
                const auto &g = floor(tau);
                if (method_ == LcpMethod::BrennanSchwartz)
                    lcp_.brennan_schwartz(A, scale, rhs, g, side_, x);
                else
                    lcp_.policy_iteration(A, scale, rhs, g, x);
            }

            void set_sensitivities(PdeSensitivities1D *sens) { sens_ = sens; }

            void solve_adjoint(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs,
                               const std::vector<Real> &x, Time tau, const std::vector<Real> &x_bar,
                               std::vector<Real> &rhs_bar, Tridiagonal &A_bar) override
            {
                const std::vector<Real> g = floor(tau);
                if (method_ == LcpMethod::BrennanSchwartz)
                    brennan_schwartz_adjoint(A, scale, rhs, g, side_, x, x_bar, rhs_bar, A_bar, g_bar_);
                else
                    policy_iteration_adjoint(A, scale, rhs, g, x, x_bar, rhs_bar, A_bar, g_bar_);
                floor_adjoint(tau, g_bar_);
            }

            /// The adjoint of the projection u = max(u, g(tau)): `before`
            /// the values it was applied to.
            void project_adjoint(const std::vector<Real> &before, std::vector<Real> &u_bar, Time tau)
            {
                const std::vector<Real> &g = floor(tau);
                g_bar_.assign(u_bar.size(), 0.0);
                for (std::size_t i = 0; i < u_bar.size(); ++i)
                    if (before[i] < g[i])
                    {
                        g_bar_[i] = u_bar[i];
                        u_bar[i] = 0.0;
                    }
                floor_adjoint(tau, g_bar_);
            }

          private:
            /// The dual cell's mean of max(d, 0) at node i of d_ = u - g,
            /// and its derivatives in d_[i - 1], d_[i], d_[i + 1]; none
            /// unless d_ changes sign next to the node.
            struct Crossing
            {
                Real mean;
                Real dm[3];
            };

            std::optional<Crossing> crossing(std::size_t i) const
            {
                const std::size_t n = d_.size();
                if (i == 0 || i + 1 == n)
                    return std::nullopt;
                const bool up = d_[i] > 0.0;
                if ((d_[i - 1] > 0.0) == up && (d_[i + 1] > 0.0) == up)
                    return std::nullopt;
                // The mean of max(l, 0) over an interval where l is linear
                // from p to q, and its derivatives in p and q.
                struct Part
                {
                    Real mean, dp, dq;
                };
                const auto positive = [](Real p, Real q)
                {
                    if (p >= 0.0 && q >= 0.0)
                        return Part{0.5 * (p + q), 0.5, 0.5};
                    if (p <= 0.0 && q <= 0.0)
                        return Part{0.0, 0.0, 0.0};
                    // hi^2 / (2 (hi - lo)), hi > 0 > lo.
                    const Real hi = std::max(p, q), lo = std::min(p, q), w = hi - lo;
                    const Real dhi = hi * (hi - 2.0 * lo) / (2.0 * w * w), dlo = hi * hi / (2.0 * w * w);
                    return p > q ? Part{0.5 * hi * hi / w, dhi, dlo} : Part{0.5 * hi * hi / w, dlo, dhi};
                };
                const Real a = 0.5 * (x_[i] - x_[i - 1]), b = 0.5 * (x_[i + 1] - x_[i]);
                const Part left = positive(0.5 * (d_[i - 1] + d_[i]), d_[i]);
                const Part right = positive(d_[i], 0.5 * (d_[i] + d_[i + 1]));
                const Real wl = a / (a + b), wr = b / (a + b);
                Crossing c;
                c.mean = wl * left.mean + wr * right.mean;
                c.dm[0] = wl * 0.5 * left.dp;
                c.dm[1] = wl * (0.5 * left.dp + left.dq) + wr * (right.dp + 0.5 * right.dq);
                c.dm[2] = wr * 0.5 * right.dq;
                return c;
            }

            /// g = DF(t) / DF(T) value(F(t) e^x): ln DF(t), ln DF(T) and, in
            /// the forward's frame, ln F(t) through the exercise value's
            /// slope (a central difference of 1e-6 in ln S: exact on a
            /// payoff linear in S, which an exercised node's is).
            void floor_adjoint(Time tau, const std::vector<Real> &g_bar)
            {
                const std::vector<Real> &g = floor(tau);
                const Time t = std::max(T_ - tau, Time(0.0));
                Real dg = 0.0;
                for (std::size_t i = 0; i < g.size(); ++i)
                    dg += g_bar[i] * g[i];
                sens_->add_log_discount(t, dg);
                sens_->add_log_discount(T_, -dg);
                if (frame_.spot)
                    return;
                const Real F = frame_.level(t);
                const Real scale = frame_.curve.discount(t) / frame_.curve.discount(T_);
                const Real eps = 1e-6, up = std::exp(eps), dn = std::exp(-eps);
                Real df = 0.0;
                for (std::size_t i = 0; i < g.size(); ++i)
                {
                    if (g_bar[i] == 0.0)
                        continue;
                    const Real S = F * ey_[i];
                    df += g_bar[i] * scale * (ex_.value(S * up) - ex_.value(S * dn)) / (2.0 * eps);
                }
                sens_->add_log_forward(frame_.curve, t, df);
            }

          private:
            const PdeExercise &ex_;
            Frame frame_;
            Time T_;
            LcpMethod method_;
            ExerciseSide side_ = ExerciseSide::Low;
            std::vector<Real> x_, ey_, g_;
            std::vector<Real> d_; // u - g at a smoothed projection
            Time tau_cached_ = -1.0;
            LcpSolver lcp_;
            PdeSensitivities1D *sens_ = nullptr;
            std::vector<Real> g_bar_;
        };
    } // namespace

    PdeSolution1D solve_pde_1d(const PdeProblem1D &problem, const IPdeModel1D &model,
                               const PdeSettings1D &settings, PdeSensitivities1D *sensitivities,
                               const Grid1D *frozen_grid)
    {
        const Time T = problem.maturity;
        if (!(T > 0.0))
            throw std::invalid_argument("solve_pde_1d: the maturity must be > 0");
        if (!problem.payoff)
            throw std::invalid_argument("solve_pde_1d: no payoff");
        if (settings.time_steps < 1)
            throw std::invalid_argument("solve_pde_1d: needs at least one time step");
        const PdeKnockOut *ko = problem.knock_out ? &*problem.knock_out : nullptr;
        if (ko != nullptr && problem.exercise)
            throw std::invalid_argument("solve_pde_1d: a knock-out with early exercise is not supported");
        if (ko != nullptr && !(ko->has_lower() || ko->has_upper()))
            throw std::invalid_argument("solve_pde_1d: a knock-out needs a barrier");
        if (ko != nullptr && ko->has_lower() && ko->has_upper() && !(ko->upper > ko->lower))
            throw std::invalid_argument("solve_pde_1d: the upper barrier must lie above the lower one");
        if (ko != nullptr && !ko->rebates.empty() && (ko->continuous || ko->rebates.size() != ko->dates.size()))
            throw std::invalid_argument("solve_pde_1d: a knock-out takes one rebate per monitoring date");

        const ForwardCurve &curve = model.forward_curve();
        // Each cash dividend's jump on the curve: the pillars (t-, t+) just
        // before and after its ex-date.
        struct CashJump
        {
            Time before, after;
        };
        std::vector<CashJump> cash_jumps;
        if (!problem.cash_dividend_times.empty())
        {
            if (ko != nullptr)
                throw std::invalid_argument("solve_pde_1d: cash dividends with a knock-out are not supported");
            const auto &pillars = curve.pillar_times();
            for (Time td : problem.cash_dividend_times)
            {
                if (!(td > 0.0) || !(td < T))
                    continue; // paid already, or after maturity
                std::size_t i = 0;
                for (std::size_t j = 1; j < pillars.size(); ++j)
                    if (std::abs(pillars[j] - td) < std::abs(pillars[i] - td))
                        i = j;
                if (pillars.size() < 2 || i + 1 >= pillars.size() || !(std::abs(pillars[i] - td) <= 1e-9) ||
                    !(pillars[i + 1] - pillars[i] < kJumpSegment))
                    throw std::invalid_argument(
                        "solve_pde_1d: a cash dividend needs its jump on the forward curve, two pillars less "
                        "than kJumpSegment apart, the first at the ex-date");
                if (!(pillars[i + 1] < T))
                    throw std::invalid_argument("solve_pde_1d: a cash dividend's jump must end before maturity");
                cash_jumps.push_back({pillars[i], pillars[i + 1]});
            }
        }
        const Real S0 = curve.spot();
        const Real FT = curve.forward(T);
        const Real DF = curve.discount(T);
        const Frame frame{curve, ko != nullptr};
        const Real GT = frame.level(T);
        const bool cont_lo = ko != nullptr && ko->continuous && ko->has_lower();
        const bool cont_hi = ko != nullptr && ko->continuous && ko->has_upper();
        const Real x_lo_barrier = (ko && ko->has_lower()) ? std::log(ko->lower / S0) : 0.0;
        const Real x_hi_barrier = (ko && ko->has_upper()) ? std::log(ko->upper / S0) : 0.0;
        if ((cont_lo && !(x_lo_barrier < 0.0)) || (cont_hi && !(x_hi_barrier > 0.0)))
            throw std::invalid_argument("solve_pde_1d: the spot must lie strictly between continuous barriers");

        // Domain: the spot, the forward and every kink, widened by k standard
        // deviations of x at maturity (Kangro & Nicolaides 2000); a
        // continuous barrier is an end.
        const Real sd = std::max(model.reference_vol(T), Real(1e-4)) * std::sqrt(T);
        std::vector<Real> x_kinks;
        for (Real K : problem.kinks)
            if (K > 0.0)
                x_kinks.push_back(std::log(K / GT));
        Real lo = 0.0, hi = 0.0;
        if (frame.spot)
        {
            lo = std::min(lo, std::log(FT / S0));
            hi = std::max(hi, std::log(FT / S0));
        }
        for (Real xk : x_kinks)
        {
            lo = std::min(lo, xk);
            hi = std::max(hi, xk);
        }
        std::vector<Real> anchors; // discrete barriers sit on nodes
        if (ko != nullptr && !ko->continuous)
        {
            if (ko->has_lower())
                anchors.push_back(x_lo_barrier), lo = std::min(lo, x_lo_barrier);
            if (ko->has_upper())
                anchors.push_back(x_hi_barrier), hi = std::max(hi, x_hi_barrier);
        }
        lo -= settings.domain_stddevs * sd;
        hi += settings.domain_stddevs * sd;
        if (cont_lo)
            lo = x_lo_barrier;
        if (cont_hi)
            hi = x_hi_barrier;

        PdeSolution1D sol;
        sol.spot_frame = frame.spot;
        if (frozen_grid != nullptr)
        {
            if (frozen_grid->size() < 3 || frozen_grid->anchor == 0 || frozen_grid->anchor + 1 >= frozen_grid->size() ||
                frozen_grid->x[frozen_grid->anchor] != 0.0)
                throw std::invalid_argument("solve_pde_1d: a frozen grid needs its spot on an interior node at x = 0");
            sol.grid = *frozen_grid;
        }
        else if (!frame.spot)
        {
            const Real center = x_kinks.empty() ? 0.0 : x_kinks.front();
            sol.grid = make_sinh_grid(lo, hi, center, settings.concentration * sd, settings.space_intervals, 0.0);
        }
        else
        {
            // Concentrated at the strikes and the barriers: a barrier's
            // value jumps (discrete) or kinks (continuous) there.
            std::vector<Real> centers;
            for (Real xk : x_kinks)
                if (xk > lo && xk < hi)
                    centers.push_back(xk);
            if (ko->has_lower())
                centers.push_back(x_lo_barrier);
            if (ko->has_upper())
                centers.push_back(x_hi_barrier);
            // A discretely monitored barrier knocks the solution out on
            // every date, a jump whose smoothing spans sigma sqrt(T/m), not
            // sigma sqrt(T): the grid concentrates harder there (#489).
            const bool discrete = !anchors.empty();
            const Real alpha =
                settings.concentration * sd * (discrete ? settings.discrete_barrier_concentration : 1.0);
            sol.grid = make_anchored_grid(lo, hi, centers, alpha, settings.space_intervals, anchors, 0.0);
        }
        sol.u = terminal_values(sol.grid, problem, GT, x_kinks);
        if (cont_lo)
            sol.u.front() = ko->rebate;
        if (cont_hi)
            sol.u.back() = ko->rebate;

        ModelOperator L(model, sol.grid, T, frame, cont_lo, cont_hi);
        std::optional<ExerciseConstraint> exercise;
        if (problem.exercise)
        {
            if (!problem.exercise->value)
                throw std::invalid_argument("solve_pde_1d: an exercise right needs its value");
            exercise.emplace(*problem.exercise, sol.grid, frame, T, settings.lcp);
        }

        // The time grid lands on every event (Bermudan and monitoring dates)
        // and, in the spot's frame, on every pillar of the curve, so that the
        // drift is constant on each segment. Times to maturity, increasing.
        struct Cut
        {
            Time tau;
            bool event;
            bool exercise = false;
            bool monitor = false;
            /// The cut at a cash dividend's ex-date (index in cash_jumps):
            /// the segment that ends here is the jump, applied at once.
            int dividend = -1;
            Real rebate = 0.0; ///< of a monitoring date
        };
        std::vector<Cut> cuts;
        if (exercise)
            for (Time d : problem.exercise->dates)
                if (d >= 0.0 && d < T)
                    cuts.push_back({T - d, true, true, false});
        if (ko != nullptr && !ko->continuous)
            for (std::size_t k = 0; k < ko->dates.size(); ++k)
                if (const Time d = ko->dates[k]; d >= 0.0 && d <= T)
                    cuts.push_back({T - d, true, false, true, -1, ko->rebates.empty() ? ko->rebate : ko->rebates[k]});
        // The projection of one date.
        const auto knock_out_on = [&](const Cut &c)
        {
            PdeKnockOut dated = *ko;
            dated.rebate = c.rebate;
            knock_out(sol.grid, sol.u, dated, S0);
        };
        if (frame.spot)
            for (Time p : curve.pillar_times())
                if (p > 0.0 && p < T)
                    cuts.push_back({T - p, false});
        for (std::size_t k = 0; k < cash_jumps.size(); ++k)
        {
            cuts.push_back({T - cash_jumps[k].after, false});
            cuts.push_back({T - cash_jumps[k].before, true, false, false, static_cast<int>(k)});
        }
        cuts.push_back({T, false});
        // The coefficients' jumps in time (a local-vol grid's expiries): the
        // grid lands on each, and ModelOperator reads the segment after it
        // at the jump's right limit (#686). A jump closer than kJumpSegment
        // to a cut already there (an exercise date on the expiry) is moved
        // onto it: no segment that short, which the spot's frame would take
        // for a dividend and which would take the floor of steps meant for
        // the interval after the date.
        {
            const std::size_t n_cuts = cuts.size();
            std::vector<std::pair<Time, Time>> jumps;
            for (const auto &[left, right] : model.time_jumps())
            {
                if (!(left > 0.0 && left < T))
                    continue;
                Time tau_j = T - left;
                const auto near = std::find_if(cuts.begin(), cuts.begin() + static_cast<std::ptrdiff_t>(n_cuts),
                                               [&](const Cut &c)
                                               { return std::abs(c.tau - tau_j) < kJumpSegment; });
                if (near != cuts.begin() + static_cast<std::ptrdiff_t>(n_cuts))
                    tau_j = near->tau;
                else
                    cuts.push_back({tau_j, false});
                jumps.push_back({T - tau_j, right});
            }
            L.set_jumps(std::move(jumps));
        }
        std::sort(cuts.begin(), cuts.end(), [](const Cut &a, const Cut &b)
                  { return a.tau < b.tau; });
        // Merge equal times (an event wins); a monitoring date at maturity
        // (tau = 0) is applied to the payoff at once.
        std::vector<Cut> merged;
        std::optional<Cut> ko_at_maturity;
        for (const Cut &c : cuts)
        {
            if (c.tau <= 0.0)
            {
                if (c.monitor)
                    ko_at_maturity = c;
                continue;
            }
            if (!merged.empty() && merged.back().tau == c.tau)
            {
                merged.back().event = merged.back().event || c.event;
                merged.back().exercise = merged.back().exercise || c.exercise;
                if (c.monitor)
                {
                    merged.back().monitor = true;
                    merged.back().rebate = c.rebate;
                }
                merged.back().dividend = std::max(merged.back().dividend, c.dividend);
            }
            else
                merged.push_back(c);
        }
        if (ko_at_maturity)
            knock_out_on(*ko_at_maturity);

        IStepConstraint *every_step = (exercise && problem.exercise->continuous) ? &*exercise : nullptr;
        MarchSettings march_settings = settings.march;
        if (march_settings.scheme == PdeScheme::Auto)
            march_settings.scheme = every_step != nullptr ? PdeScheme::TrBdf2 : PdeScheme::CrankNicolsonRannacher;
        sol.scheme = march_settings.scheme;
        Time tau = 0.0;
        bool restart = true;              // after the payoff and after every event
        bool after_exercise_only = false; // the last event an exercise date alone
        const bool dated = ko_at_maturity.has_value() || std::any_of(merged.begin(), merged.end(), [](const Cut &c)
                                                                     { return c.event; });
        // What the adjoint sweep replays, segment by segment (issue #568).
        struct Segment
        {
            Time tau0 = 0.0, tau1 = 0.0;
            Real dlnF = 0.0;
            bool jump = false;
            std::size_t steps = 0;
            bool restart = false;
            Real drift = 0.0;
            MarchTape tape;
            std::vector<Real> before; // the values before the jump or the projection
            bool monitor = false, exercise = false;
            int dividend = -1;                // a cash dividend's jump (index in cash_jumps)
            std::vector<Real> cash_before;    // the values the jump was applied to
            std::vector<Real> cash_projected; // and the American floor after it
        };
        std::vector<Segment> segments;
        if (sensitivities != nullptr)
            segments.reserve(merged.size());
        for (const Cut &c : merged)
        {
            const Time next = c.tau;
            const Time t_hi = T - tau, t_lo = T - next;
            const Real dlnF = frame.spot ? curve.carry(t_lo, t_hi) : 0.0;
            Segment *rec = nullptr;
            if (sensitivities != nullptr)
            {
                segments.emplace_back();
                rec = &segments.back();
                rec->tau0 = tau;
                rec->tau1 = next;
                rec->dlnF = dlnF;
                rec->monitor = c.monitor;
                rec->exercise = c.exercise;
            }
            if (c.dividend >= 0)
            {
                // A cash dividend (the forward's jump, in the forward's
                // frame): the spot drops by F(t-) - F(t+), whatever its
                // level. The few seconds of the jump are not marched.
                const CashJump &jump = cash_jumps[static_cast<std::size_t>(c.dividend)];
                if (rec != nullptr)
                {
                    rec->dividend = c.dividend;
                    rec->cash_before = sol.u;
                }
                cash_dividend_values(sol.grid, sol.u, curve.forward(jump.before), curve.forward(jump.after));
                // An American may be exercised just before the drop: the
                // floor, its kink smoothed (#613).
                if (exercise && problem.exercise->continuous)
                {
                    if (rec != nullptr)
                        rec->cash_projected = sol.u;
                    exercise->project_smoothed(sol.u, next);
                }
            }
            else if (frame.spot && next - tau < kJumpSegment)
            {
                // A jump of the forward (a proportional dividend): the spot
                // moves by F(t+)/F(t-), the values with it.
                if (rec != nullptr)
                {
                    rec->jump = true;
                    rec->before = sol.u;
                }
                shift_values(sol.grid, sol.u, dlnF, ko);
            }
            else
            {
                L.set_drift(dlnF / (next - tau));
                L.set_segment(t_lo, t_hi);
                auto steps = std::max<std::size_t>(
                    1, static_cast<std::size_t>(std::lround(static_cast<Real>(settings.time_steps) * (next - tau) / T)));
                // An interval that starts at a date (or at maturity, before
                // the first one) gets its floor of steps; after an exercise
                // date that is nothing else, the exercise's own (#686).
                if (dated && restart)
                {
                    const std::size_t floor = after_exercise_only ? settings.min_steps_per_exercise_interval
                                                                  : settings.min_steps_per_event_interval;
                    const Real per_cell =
                        after_exercise_only ? settings.exercise_steps_per_cell : settings.event_steps_per_cell;
                    steps = std::max({steps, floor,
                                      static_cast<std::size_t>(std::lround(
                                          per_cell * static_cast<Real>(settings.space_intervals)))});
                }
                // Crank-Nicolson restarts after every event (§4.4): the floor
                // or the knock-out leaves a kink, as the payoff does.
                if (rec != nullptr)
                {
                    rec->steps = steps;
                    rec->restart = restart;
                    rec->drift = L.drift();
                }
                march(sol.u, tau, next, steps, march_settings, L, restart, every_step,
                      rec != nullptr ? &rec->tape : nullptr);
            }
            restart = c.event;
            after_exercise_only = c.exercise && !c.monitor && c.dividend < 0;
            if (c.monitor)
                knock_out_on(c);
            if (c.exercise)
            {
                if (rec != nullptr)
                    rec->before = sol.u;
                exercise->project(sol.u, next);
            }
            tau = next;
        }

        // Read at the spot node, x = 0, so y = e^x = S/S0 = 1 there:
        // V = DF U, dV/dS = DF U_y / S0, d2V/dS2 = DF U_yy / S0^2, and at
        // fixed S, dV/dt = DF (r0 U - (L U) - (mu0 - d) U_x), with
        // U_x = y U_y, mu0 = d ln F/dt at 0 and d the frame's drift there
        // (L includes it).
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
        sol.theta = DF * (r0 * U - LU - (mu0 - L.drift()) * d.uy);
        if (sensitivities == nullptr)
            return sol;

        // The adjoint sweep (issue #568): dV/du from V = DF(T) U[j] back to
        // the payoff, every step reversed, the grid frozen.
        PdeSensitivities1D &sens = *sensitivities;
        L.set_sensitivities(&sens);
        if (exercise)
            exercise->set_sensitivities(&sens);
        sens.add_log_discount(T, sol.value);
        std::vector<Real> u_bar(sol.u.size(), 0.0);
        u_bar[j] = DF;
        for (std::size_t k = segments.size(); k-- > 0;)
        {
            Segment &seg = segments[k];
            const Time t_hi = T - seg.tau0, t_lo = T - seg.tau1;
            if (seg.exercise)
                exercise->project_adjoint(seg.before, u_bar, seg.tau1);
            if (seg.monitor)
                knock_out_adjoint(sol.grid, u_bar, *ko, S0);
            if (seg.dividend >= 0)
            {
                // The cash dividend's jump, then the floor taken before it
                // (applied after it), reversed.
                const CashJump &jump = cash_jumps[static_cast<std::size_t>(seg.dividend)];
                if (!seg.cash_projected.empty())
                    exercise->project_smoothed_adjoint(seg.cash_projected, u_bar, seg.tau1);
                Real before_bar = 0.0, after_bar = 0.0;
                cash_dividend_values_adjoint(sol.grid, seg.cash_before, curve.forward(jump.before),
                                             curve.forward(jump.after), u_bar, before_bar, after_bar);
                sens.add_log_forward(curve, jump.before, before_bar);
                sens.add_log_forward(curve, jump.after, after_bar);
                continue;
            }
            if (seg.jump)
            {
                Real c_bar = 0.0;
                shift_values_adjoint(sol.grid, seg.before, seg.dlnF, ko, u_bar, c_bar);
                sens.add_log_forward(curve, t_hi, c_bar);
                sens.add_log_forward(curve, t_lo, -c_bar);
                continue;
            }
            L.set_drift(seg.drift);
            L.set_segment(t_lo, t_hi);
            march_adjoint(u_bar, seg.tau0, seg.tau1, seg.steps, march_settings, L, seg.restart, every_step,
                          seg.tape);
            L.flush();
            const Real drift_bar = L.take_drift_bar();
            if (frame.spot)
            {
                // drift = (ln F(t_hi) - ln F(t_lo)) / (tau1 - tau0).
                const Real per = drift_bar / (seg.tau1 - seg.tau0);
                sens.add_log_forward(curve, t_hi, per);
                sens.add_log_forward(curve, t_lo, -per);
            }
            seg.tape.states.clear();
        }
        if (ko_at_maturity)
            knock_out_adjoint(sol.grid, u_bar, *ko, S0);
        if (cont_lo)
            u_bar.front() = 0.0;
        if (cont_hi)
            u_bar.back() = 0.0;
        if (!frame.spot)
        {
            // The payoff reads S = F(T) e^x: its sensitivity to ln F(T) by a
            // central difference of the cell averages, the kinks moving with
            // it (no solve; exact on a payoff linear in S).
            const Real h = 1e-6;
            std::vector<Real> kinks_up(x_kinks), kinks_dn(x_kinks);
            for (Real &k : kinks_up)
                k -= h;
            for (Real &k : kinks_dn)
                k += h;
            const std::vector<Real> up = terminal_values(sol.grid, problem, GT * std::exp(h), kinks_up);
            const std::vector<Real> dn = terminal_values(sol.grid, problem, GT * std::exp(-h), kinks_dn);
            Real dT = 0.0;
            for (std::size_t i = 0; i < u_bar.size(); ++i)
                dT += u_bar[i] * (up[i] - dn[i]) / (2.0 * h);
            sens.add_log_forward(curve, T, dT);
        }
        return sol;
    }

} // namespace quantModeling::pde
