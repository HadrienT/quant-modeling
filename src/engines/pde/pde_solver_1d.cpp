#include "quantModeling/engines/pde/pde_solver_1d.hpp"

#include "quantModeling/engines/pde/core/operator_1d.hpp"
#include "quantModeling/engines/pde/core/events.hpp"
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
        class ModelOperator final : public IOperatorProvider
        {
          public:
            ModelOperator(const IPdeModel1D &model, const Grid1D &grid, Time maturity, const Frame &frame,
                          bool dirichlet_lo, bool dirichlet_hi)
                : model_(model), grid_(grid), maturity_(maturity), frame_(frame), dirichlet_lo_(dirichlet_lo), dirichlet_hi_(dirichlet_hi), L_(grid.size()), xf_(grid.size())
            {
                coef_.resize(grid.size());
            }

            /// The frame's drift on the segment being marched.
            void set_drift(Real d)
            {
                if (d != drift_)
                    built_ = false;
                drift_ = d;
            }
            Real drift() const { return drift_; }

            const Tridiagonal &at(Time tau) override
            {
                // In the spot's frame the model's x moves with F(t), so only
                // an x-independent (flat) model may be cached.
                if (built_ && model_.time_homogeneous())
                    return L_;
                const Time t = std::max(maturity_ - tau, Time(0.0));
                const Real shift = frame_.log_forward_over_level(t);
                for (std::size_t i = 0; i < xf_.size(); ++i)
                    xf_[i] = grid_.x[i] - shift;
                model_.coefficients(t, xf_, coef_.a, coef_.b, coef_.c);
                if (drift_ != 0.0)
                    for (Real &b : coef_.b)
                        b += drift_;
                build_operator(grid_, coef_, L_);
                // A knock-out's barrier keeps its rebate: the row is frozen.
                const std::size_t n = L_.size();
                if (dirichlet_lo_)
                    L_.lower[0] = L_.diag[0] = L_.upper[0] = 0.0;
                if (dirichlet_hi_)
                    L_.lower[n - 1] = L_.diag[n - 1] = L_.upper[n - 1] = 0.0;
                built_ = true;
                return L_;
            }

          private:
            const IPdeModel1D &model_;
            const Grid1D &grid_;
            Time maturity_;
            Frame frame_;
            bool dirichlet_lo_, dirichlet_hi_;
            Coefficients1D coef_;
            Tridiagonal L_;
            std::vector<Real> xf_;
            Real drift_ = 0.0;
            bool built_ = false;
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
                : ex_(ex), frame_(frame), T_(T), method_(method), ey_(grid.size()), g_(grid.size())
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

            void solve(const Tridiagonal &A, Real scale, const std::vector<Real> &rhs, std::vector<Real> &x,
                       Time tau) override
            {
                const auto &g = floor(tau);
                if (method_ == LcpMethod::BrennanSchwartz)
                    lcp_.brennan_schwartz(A, scale, rhs, g, side_, x);
                else
                    lcp_.policy_iteration(A, scale, rhs, g, x);
            }

          private:
            const PdeExercise &ex_;
            Frame frame_;
            Time T_;
            LcpMethod method_;
            ExerciseSide side_ = ExerciseSide::Low;
            std::vector<Real> ey_, g_;
            Time tau_cached_ = -1.0;
            LcpSolver lcp_;
        };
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
        const PdeKnockOut *ko = problem.knock_out ? &*problem.knock_out : nullptr;
        if (ko != nullptr && problem.exercise)
            throw std::invalid_argument("solve_pde_1d: a knock-out with early exercise is not supported");
        if (ko != nullptr && !(ko->has_lower() || ko->has_upper()))
            throw std::invalid_argument("solve_pde_1d: a knock-out needs a barrier");
        if (ko != nullptr && ko->has_lower() && ko->has_upper() && !(ko->upper > ko->lower))
            throw std::invalid_argument("solve_pde_1d: the upper barrier must lie above the lower one");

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
        if (!frame.spot)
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
        };
        std::vector<Cut> cuts;
        if (exercise)
            for (Time d : problem.exercise->dates)
                if (d >= 0.0 && d < T)
                    cuts.push_back({T - d, true, true, false});
        if (ko != nullptr && !ko->continuous)
            for (Time d : ko->dates)
                if (d >= 0.0 && d <= T)
                    cuts.push_back({T - d, true, false, true});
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
        std::sort(cuts.begin(), cuts.end(), [](const Cut &a, const Cut &b)
                  { return a.tau < b.tau; });
        // Merge equal times (an event wins); a monitoring date at maturity
        // (tau = 0) is applied to the payoff at once.
        std::vector<Cut> merged;
        bool ko_at_maturity = false;
        for (const Cut &c : cuts)
        {
            if (c.tau <= 0.0)
            {
                ko_at_maturity = ko_at_maturity || c.monitor;
                continue;
            }
            if (!merged.empty() && merged.back().tau == c.tau)
            {
                merged.back().event = merged.back().event || c.event;
                merged.back().exercise = merged.back().exercise || c.exercise;
                merged.back().monitor = merged.back().monitor || c.monitor;
                merged.back().dividend = std::max(merged.back().dividend, c.dividend);
            }
            else
                merged.push_back(c);
        }
        if (ko_at_maturity)
            knock_out(sol.grid, sol.u, *ko, S0);

        IStepConstraint *every_step = (exercise && problem.exercise->continuous) ? &*exercise : nullptr;
        MarchSettings march_settings = settings.march;
        if (march_settings.scheme == PdeScheme::Auto)
            march_settings.scheme = every_step != nullptr ? PdeScheme::TrBdf2 : PdeScheme::CrankNicolsonRannacher;
        sol.scheme = march_settings.scheme;
        Time tau = 0.0;
        bool restart = true; // after the payoff and after every event
        const bool dated = ko_at_maturity || std::any_of(merged.begin(), merged.end(), [](const Cut &c)
                                                         { return c.event; });
        for (const Cut &c : merged)
        {
            const Time next = c.tau;
            const Time t_hi = T - tau, t_lo = T - next;
            const Real dlnF = frame.spot ? curve.carry(t_lo, t_hi) : 0.0;
            if (c.dividend >= 0)
            {
                // A cash dividend (the forward's jump, in the forward's
                // frame): the spot drops by F(t-) - F(t+), whatever its
                // level. The few seconds of the jump are not marched.
                const CashJump &jump = cash_jumps[static_cast<std::size_t>(c.dividend)];
                cash_dividend_values(sol.grid, sol.u, curve.forward(jump.before), curve.forward(jump.after));
                // An American may be exercised just before the drop.
                if (exercise && problem.exercise->continuous)
                    exercise->project(sol.u, next);
            }
            else if (frame.spot && next - tau < kJumpSegment)
            {
                // A jump of the forward (a proportional dividend): the spot
                // moves by F(t+)/F(t-), the values with it.
                shift_values(sol.grid, sol.u, dlnF, ko);
            }
            else
            {
                L.set_drift(dlnF / (next - tau));
                auto steps = std::max<std::size_t>(
                    1, static_cast<std::size_t>(std::lround(static_cast<Real>(settings.time_steps) * (next - tau) / T)));
                // An interval that starts at a date (or at maturity, before
                // the first one) gets its floor of steps.
                if (dated && restart)
                    steps = std::max({steps, settings.min_steps_per_event_interval,
                                      static_cast<std::size_t>(std::lround(settings.event_steps_per_cell *
                                                                           static_cast<Real>(settings.space_intervals)))});
                // Crank-Nicolson restarts after every event (§4.4): the floor
                // or the knock-out leaves a kink, as the payoff does.
                march(sol.u, tau, next, steps, march_settings, L, restart, every_step);
            }
            restart = c.event;
            if (c.monitor)
                knock_out(sol.grid, sol.u, *ko, S0);
            if (c.exercise)
                exercise->project(sol.u, next);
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
        return sol;
    }

} // namespace quantModeling::pde
