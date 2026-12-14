#ifndef QM_MODELS_HYBRID_HESTON_HULL_WHITE_SIM_MODEL_HPP
#define QM_MODELS_HYBRID_HESTON_HULL_WHITE_SIM_MODEL_HPP

#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/models/hybrid/hull_white_equity_sim_model.hpp" // detail::gauss_legendre
#include "quantModeling/models/rates/hull_white_curve.hpp"
#include "quantModeling/models/simulation_model.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{

    /// The three correlations of Heston-Hull-White: equity-variance (Heston's
    /// rho), equity-short rate and variance-short rate.
    struct HestonHullWhiteCorrelations
    {
        Real spot_variance = 0.0; ///< rho_{S,v}
        Real spot_rate = 0.0;     ///< rho_{S,r}
        Real variance_rate = 0.0; ///< rho_{v,r}
    };

    /**
     * @brief Heston stochastic volatility under curve-fitted Hull-White
     *        rates, for scripts (issue #519; Grzelak & Oosterlee, "On the
     *        Heston model with stochastic interest rates", SIAM J. Financial
     *        Math. 2, 2011, eq. 2.1, with the full correlation matrix):
     *
     *   dS / S = (r − q) dt + √v dW_S
     *   dv     = κ (θ − v) dt + ξ √v dW_v
     *   r(t)   = f(0, t) + x(t),  dx = (y(t) − a x) dt + σ_r dW_r  (HullWhiteCurveModel)
     *   d⟨W_S, W_v⟩ = ρ_{S,v} dt,  d⟨W_S, W_r⟩ = ρ_{S,r} dt,  d⟨W_v, W_r⟩ = ρ_{v,r} dt
     *
     * under the risk-neutral measure, numeraire B(t) = exp(∫ r) = exp(∫ x) / P(0, t).
     *
     * One step s → t (at most max_dt; the product's dates are steps' ends)
     * draws five normals (z_v, z_r⊥, z_⊥, z_x, z_I):
     *
     *  - The rates, exactly. (ΔW_r, x(t), ∫_s^t x) is Gaussian given x(s);
     *    its 3 × 3 covariance (moments by Gauss-Legendre at init, as
     *    HullWhiteEquitySimModel's) is factored with ΔW_r first, and
     *    ΔW_r / √dt = ρ_{v,r} z_v + √(1 − ρ_{v,r}²) z_r⊥ is a standard normal:
     *    whatever the correlations, the short rate and its integral have the
     *    exact Hull-White law, on any grid, and today's curve is repriced.
     *  - The variance by Andersen's QE (path_steps.hpp's qe_variance_step,
     *    J. Comput. Finance 11(3), 2008), driven by z_v. Its draw is
     *    moment-matched, not exact: QE's own error.
     *  - The equity: ln S' = ln S + ∫_s^t r − q dt + Andersen's martingale-
     *    corrected log-step at r = 0, its part correlated with v read from
     *    V' − V, its independent part, of variance K₃V + K₄V', split along
     *    W_S = ρ_{S,v} W_v + β W_r⊥ + γ W_⊥, β = (ρ_{S,r} − ρ_{S,v} ρ_{v,r}) /
     *    √(1 − ρ_{v,r}²), γ² = 1 − ρ_{S,v}² − β² (the correlation matrix
     *    must be positive semi-definite), as below.
     *
     * Exact parts: ∫ r enters the spot and the numeraire identically, so
     * S / B = S0 e^{−qt} × a product of steps whose conditional mean is one
     * -- given (V, V'), the spot's independent part is a Gaussian independent
     * of the variance draw, of Andersen's variance, so his correction K₀*
     * holds for the drawn law of V' -- the discounted spot is a martingale on
     * the grid (deflated_spot_mean), except on a step where the correction's
     * condition fails (ρ_{S,v} > 0 and a long step, as in heston_qe.cpp).
     * Zero-coupon bonds, df() and the numeraire are exact. With ξ → 0
     * (v ≡ θ = v0) and ρ_{S,v} = 0 the step is the exact Black-Scholes-Hull-
     * White one on any grid: the equity's covariance with x(t) and ∫x flows
     * through ΔW_r. With ρ_{S,v} ≠ 0 Andersen's trapezoid for ∫v, read
     * through (V' − V) / ξ, leaves an O((κ dt)²) error a step even then. With
     * σ_r → 0 it is Heston by QE.
     *
     * The spot's part independent of v, given (V, V'):
     *   β ∫√v dW_r⊥ + γ ∫√v dW_⊥ ≈ √dt (β m₁ z_r⊥ + √(β² (m₂ − m₁²) + γ² m₂) z_⊥),
     * m₂ = (V + V')/2 and m₁ = (√V + √V')/2 the trapezoids of ∫v / dt and
     * ∫√v / dt: its variance is Andersen's (1 − ρ_{S,v}²) m₂ dt, and its
     * covariance with ΔW_r⊥ the trapezoid of β ∫√v du.
     *
     * Discretisation error, all of it in the equity-variance step:
     *  - QE's moment matching of V' and its trapezoid for ∫v (Andersen
     *    §3.2.4, the "heston" script model's QE error): first order in dt
     *    when Feller's condition holds (testHestonHullWhite.cpp measures the
     *    log-log slope against the exact price);
     *  - the equity-rates cross term's trapezoid for ∫√v du, above;
     *  - the variance-rates coupling through the Gaussian copula of z_v: the
     *    covariance of V' with ΔW_r is that of the monotone map z_v → V' with
     *    a correlated normal, ρ_{v,r} ξ √V dt to first order on QE's quadratic
     *    branch only. Near v = 0 (the exponential branch, and m₁ far from
     *    ∫√v / dt) both cross terms are off by O(1) on the steps that start
     *    below ~ξ² dt, so with Feller's condition badly violated their error
     *    vanishes slower than dt: BENCHOP-SLV problem 3's parameters (2κθ/ξ²
     *    = 0.04) with ρ_{S,r} = −0.5, ρ_{v,r} = 0.5 moved the at-the-money
     *    call by 0.13, then 0.09, per quartering of dt from 0.625 to 0.039
     *    (2^20 paths, 2026-12-13), against 0.01 for its ρ_{S,r} = ρ_{v,r} = 0
     *    version.
     * With ρ_{S,r} = ρ_{v,r} = 0 only QE's own error remains (BENCHOP-SLV
     * problem 3, reproduced within the noise).
     *
     * Prices only (T = Real): QE has no adjoint form (its branch switch and
     * the atom at 0 make the pathwise derivatives discontinuous), so this
     * model has no parameters to differentiate. CPU only: describe_device
     * declines and the GPU route says so.
     */
    class HestonHullWhiteSimModel final : public ISimulationModel<Real>
    {
      public:
        HestonHullWhiteSimModel(Real s0, Real q, const mc::HestonParamsT<double> &heston, HullWhiteCurveModel rates,
                                HestonHullWhiteCorrelations corr, Time max_dt = 1.0 / 52.0)
            : s0_(s0), q_(q), heston_(heston), rates_(std::move(rates)), max_dt_(max_dt)
        {
            if (!(s0_ > 0.0))
                throw InvalidInput("heston_hull_white: the spot must be > 0");
            if (!(heston_.v0 >= 0.0))
                throw InvalidInput("heston_hull_white: v0 must be >= 0");
            if (!(heston_.kappa > 0.0) || !(heston_.theta > 0.0) || !(heston_.xi > 0.0))
                throw InvalidInput("heston_hull_white: kappa, theta and xi must be > 0");
            if (!(max_dt_ > 0.0))
                throw InvalidInput("heston_hull_white: max_dt must be > 0");
            const Real rsv = corr.spot_variance, rsr = corr.spot_rate, rvr = corr.variance_rate;
            for (const Real c : {rsv, rsr, rvr})
                if (!(c >= -1.0 && c <= 1.0))
                    throw InvalidInput("heston_hull_white: every correlation must lie in [-1, 1]");
            heston_.rho = rsv;
            constexpr double tol = 1e-12;
            s_vr_ = std::sqrt(std::max(0.0, 1.0 - rvr * rvr));
            double beta = 0.0;
            if (s_vr_ > tol)
                beta = (rsr - rsv * rvr) / s_vr_;
            else if (std::abs(rsr - rsv * rvr) > tol)
                throw InvalidInput("heston_hull_white: with |rho_{v,r}| = 1, rho_{S,r} must equal "
                                   "rho_{S,v} rho_{v,r}");
            const double gamma2 = 1.0 - rsv * rsv - beta * beta;
            if (gamma2 < -tol)
                throw InvalidInput("heston_hull_white: the correlation matrix of (S, v, r) is not positive "
                                   "semi-definite");
            rho_vr_ = rvr;
            beta_ = beta;
            gamma2_ = std::max(0.0, gamma2);
        }

        const HullWhiteCurveModel &rates() const { return rates_; }

        std::size_t n_underlyings() const override { return 1; }

        void init(const TimeLine &product_timeline, const std::vector<SampleDef> &defline) override
        {
            refuse_bridge_survivals(defline, "HestonHullWhiteSimModel"); // lastStep*: the simulated payoff
            refuse_knock_outs(defline, "HestonHullWhiteSimModel");
            timeline_ = canonical_timeline(product_timeline);
            defline_ = defline;
            sim_timeline_ = add_monitoring_steps(timeline_, max_dt_);
            event_index_of_step_ = event_index_of_step(sim_timeline_, timeline_);
            today_event_ = !timeline_.empty() && timeline_.front() <= TIMELINE_EPS;

            const Real a = rates_.mean_reversion(), sr = rates_.sigma();
            const auto y_unit = [a](double v)
            { return -std::expm1(-2.0 * a * v) / (2.0 * a); };
            steps_.clear();
            steps_.reserve(sim_timeline_.size());
            Time s = 0.0;
            for (const Time t : sim_timeline_)
            {
                Step st;
                st.dt = t - s;
                st.sqdt = std::sqrt(st.dt);
                st.log_p = std::log(rates_.discount().discount(t));
                st.y = sr * sr * y_unit(t);
                const auto G = [&](double v)
                { return rates_.G(v, t); };
                const auto E = [&](double v)
                { return std::exp(-a * (t - v)); };
                st.decay = E(s);
                st.G_step = rates_.G(s, t);
                st.mean_x = sr * sr * detail::gauss_legendre([&](double v)
                                                             { return E(v) * y_unit(v); }, s, t);
                st.mean_I = sr * sr * detail::gauss_legendre([&](double v)
                                                             { return y_unit(v) * G(v); }, s, t);
                // Covariance of (ΔW_r, x(t) − E, ∫x − E) at σ_r = 1, factored
                // with ΔW_r first: x and ∫x given the Brownian increment.
                const double Cww = st.dt, Cwx = st.G_step, Cwi = detail::gauss_legendre(G, s, t);
                const double Cxx = detail::gauss_legendre([&](double v)
                                                          { return E(v) * E(v); }, s, t);
                const double Cxi = detail::gauss_legendre([&](double v)
                                                          { return E(v) * G(v); }, s, t);
                const double Cii = detail::gauss_legendre([&](double v)
                                                          { return G(v) * G(v); }, s, t);
                const double l00 = std::sqrt(Cww);
                const double l10 = Cwx / l00, l20 = Cwi / l00;
                const double l11 = std::sqrt(std::max(0.0, Cxx - l10 * l10));
                const double l21 = l11 > 0.0 ? (Cxi - l20 * l10) / l11 : 0.0;
                const double l22 = std::sqrt(std::max(0.0, Cii - l20 * l20 - l21 * l21));
                st.x_w = sr * l10;
                st.x_x = sr * l11;
                st.i_w = sr * l20;
                st.i_x = sr * l21;
                st.i_i = sr * l22;
                steps_.push_back(st);
                s = t;
            }
            // The maturities each event's df() and forwards read: log P(0, m) and G(t, m).
            events_.assign(timeline_.size(), {});
            for (std::size_t e = 0; e < timeline_.size(); ++e)
            {
                const Time t = timeline_[e];
                for (const Time m : defline_[e].discount_mats)
                    events_[e].discounts.push_back({log_discount(m), rates_.G(t, m)});
                for (const Time m : defline_[e].forward_mats)
                    events_[e].forwards.push_back({log_discount(m), rates_.G(t, m)});
            }
        }

        const TimeLine &sim_timeline() const override { return sim_timeline_; }
        std::size_t sim_dim() const override { return kDraws * sim_timeline_.size(); }

        /// Brownian increments: the variance's, the rate's part independent
        /// of it, the spot's own; then x and ∫x given the rate's increment.
        BrownianLayout brownian_layout() const override { return BrownianLayout{sim_timeline_, 3, kDraws}; }

        void generate_path(std::span<const double> gaussians, Scenario<Real> &path) const override
        {
            if (today_event_)
                write_event(0, 0.0, s0_, heston_.v0, 0.0, 0.0, 0.0, 0.0, path);
            double x = 0.0, I = 0.0, log_s = 0.0, v = heston_.v0, log_p_prev = 0.0;
            for (std::size_t k = 0; k < steps_.size(); ++k)
            {
                const Step &st = steps_[k];
                const double *z = gaussians.data() + kDraws * k;
                const double z_v = z[0], z_rp = z[1], z_o = z[2], z_x = z[3], z_i = z[4];
                const double z_w = rho_vr_ * z_v + s_vr_ * z_rp; // ΔW_r / √dt
                const double I_step = x * st.G_step + st.mean_I + st.i_w * z_w + st.i_x * z_x + st.i_i * z_i;
                x = x * st.decay + st.mean_x + st.x_w * z_w + st.x_x * z_x;
                I += I_step;
                const double v_start = v;
                double mean = 0.0, sd = 0.0; // sd² = (1 − ρ_{S,v}²) dt m2, rebuilt below
                mc::qe_variance_step(heston_, 1.0, 0.0, q_, v, st.dt, z_v, mean, sd);
                // The spot's part independent of v, β ∫√v dW_r⊥ + γ ∫√v dW_⊥, given
                // (V, V'): trapezoids m2 ≈ ∫v / dt and m1 ≈ ∫√v / dt, the first
                // one Andersen's; Gaussian of variance (β² + γ²) m2 dt = sd².
                const double m2 = 0.5 * (v_start + v);
                const double m1 = 0.5 * (std::sqrt(v_start) + std::sqrt(v));
                const double own = std::sqrt(std::max(0.0, beta_ * beta_ * (m2 - m1 * m1) + gamma2_ * m2));
                log_s += (log_p_prev - st.log_p) + I_step + mean + st.sqdt * (beta_ * m1 * z_rp + own * z_o);
                log_p_prev = st.log_p;

                const std::ptrdiff_t e = event_index_of_step_[k];
                if (e >= 0)
                    write_event(static_cast<std::size_t>(e), sim_timeline_[k], s0_ * std::exp(log_s), v, x, I,
                                st.log_p, st.y, path);
            }
        }

        std::unique_ptr<ISimulationModel<Real>> clone() const override
        {
            return std::make_unique<HestonHullWhiteSimModel>(*this);
        }

        /// S / B = S0 e^{−qt} × a martingale on the grid (see the class comment).
        bool deflated_spot_mean(std::size_t asset, Time t, Real &mean) const override
        {
            if (asset != 0)
                return false;
            mean = s0_ * std::exp(-q_ * t);
            return true;
        }

        const std::vector<Real *> &parameters() const override { return no_params_; }
        const std::vector<std::string> &parameter_labels() const override { return no_labels_; }

      private:
        static constexpr std::size_t kDraws = 5;

        struct Step
        {
            double dt = 0.0, sqdt = 0.0, log_p = 0.0, y = 0.0;
            double decay = 1.0, G_step = 0.0, mean_x = 0.0, mean_I = 0.0;
            double x_w = 0.0, x_x = 0.0, i_w = 0.0, i_x = 0.0, i_i = 0.0;
        };
        struct Maturity
        {
            double log_p = 0.0; ///< log P(0, maturity)
            double G = 0.0;     ///< G(t, maturity)
        };
        struct EventMats
        {
            std::vector<Maturity> discounts, forwards;
        };

        double log_discount(Time t) const { return t > 0.0 ? std::log(rates_.discount().discount(t)) : 0.0; }

        void write_event(std::size_t e, Time t, double S, double v, double x, double I, double log_p, double y,
                         Scenario<Real> &path) const
        {
            Sample<Real> &smp = path[e];
            const SampleDef &def = defline_[e];
            smp.spots.assign(1, S);
            smp.numeraire = std::exp(I - log_p);
            if (def.inst_vol)
                smp.inst_vol = std::sqrt(std::max(v, 0.0));
            // lastStep*(): no closed form over the last step here, so the
            // slot is the payoff of the simulated spot (as HullWhiteEquitySimModel).
            if (!def.monitors.empty())
                mc::fill_last_step(def, smp, S, 0.0);
            // P(t, m | x) = P(0, m) / P(0, t) exp(−G x − ½ G² y(t))
            const auto zcb = [&](const Maturity &m)
            { return std::exp(m.log_p - log_p - m.G * x - 0.5 * m.G * m.G * y); };
            const EventMats &mats = events_[e];
            smp.discounts.resize(mats.discounts.size());
            for (std::size_t k = 0; k < mats.discounts.size(); ++k)
                smp.discounts[k] = zcb(mats.discounts[k]);
            smp.forwards.resize(mats.forwards.size());
            for (std::size_t k = 0; k < mats.forwards.size(); ++k)
                smp.forwards[k] = S * std::exp(-q_ * (def.forward_mats[k] - t)) / zcb(mats.forwards[k]);
        }

        Real s0_, q_;
        mc::HestonParamsT<double> heston_;
        HullWhiteCurveModel rates_;
        Time max_dt_;
        double rho_vr_ = 0.0, s_vr_ = 1.0; ///< ΔW_r = ρ_{v,r} z_v + s_vr z_r⊥
        double beta_ = 0.0, gamma2_ = 0.0; ///< W_S = ρ_{S,v} W_v + β W_r⊥ + γ W_⊥

        TimeLine timeline_, sim_timeline_;
        std::vector<SampleDef> defline_;
        std::vector<std::ptrdiff_t> event_index_of_step_;
        bool today_event_ = false;
        std::vector<Step> steps_;
        std::vector<EventMats> events_;
        std::vector<Real *> no_params_;
        std::vector<std::string> no_labels_;
    };

} // namespace quantModeling

#endif // QM_MODELS_HYBRID_HESTON_HULL_WHITE_SIM_MODEL_HPP
