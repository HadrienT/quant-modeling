#ifndef QM_MODELS_HYBRID_HULL_WHITE_EQUITY_SIM_MODEL_HPP
#define QM_MODELS_HYBRID_HULL_WHITE_EQUITY_SIM_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/last_step.hpp"
#include "quantModeling/models/rates/hull_white_curve.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/dual.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{

    namespace detail
    {
        /// ∫_a^b f by 20-point Gauss-Legendre: exact to rounding for the
        /// smooth exponentials the Hull-White step moments are made of. f
        /// returns a double, or a dual number to differentiate the integral.
        template <class F>
        auto gauss_legendre(F f, double a, double b)
        {
            static constexpr std::array<double, 10> x{
                0.0765265211334973, 0.2277858511416451, 0.3737060887154195, 0.5108670019508271,
                0.6360536807265150, 0.7463319064601508, 0.8391169718222188, 0.9122344282513259,
                0.9639719272779138, 0.9931285991850949};
            static constexpr std::array<double, 10> w{
                0.1527533871307258, 0.1491729864726037, 0.1420961093183820, 0.1316886384491766,
                0.1181945319615184, 0.1019301198172404, 0.0832767415767048, 0.0626720483341091,
                0.0406014298003869, 0.0176140071391521};
            const double m = 0.5 * (a + b), h = 0.5 * (b - a);
            decltype(f(a)) s(0.0);
            for (std::size_t i = 0; i < x.size(); ++i)
                s += w[i] * (f(m - h * x[i]) + f(m + h * x[i]));
            return h * s;
        }
    } // namespace detail

    /**
     * @brief The directions in which the curve of a Hull-White hybrid is
     *        differentiated: the pillar zero rates move as
     *        z_j += Σ_k basis[j · K + k] θ_k (row-major, pillars × factors),
     *        and each θ_k, at 0, is a model parameter.
     *
     * The basis is the caller's: the identity gives the risks to the zero
     * rates; the bootstrap's Jacobian dz/dq gives those to the par quotes
     * the curve was built from (a bucketed DV01), each with a Monte-Carlo
     * error of its own -- a map applied after the run would need the
     * covariance of the risks, which the engine does not report. Empty: one
     * factor, "curve_parallel", moving every zero rate (or the flat rate)
     * by the same amount.
     *
     * A factor can also move the mean reversion and σ_r: a = a0 + Σ_k
     * mean_reversion[k] θ_k, σ_r = σ0 + Σ_k sigma[k] θ_k (issue #320). With a
     * calibration's implicit-function map dθ/dx in those columns, the risk
     * to a factor is that to a quote with the calibration followed: a
     * swaption vol (no curve column, the map's (da, dσ)/dvol), or a par
     * swap rate whose move the calibration follows (dz/dq and the map's
     * (da, dσ)/dq). Empty: 0 for every factor.
     */
    struct CurveFactors
    {
        std::vector<double> basis;
        std::vector<std::string> labels;
        std::vector<double> mean_reversion;
        std::vector<double> sigma;
        /// Also report the risk to the mean reversion itself, "mean_reversion"
        /// (implied by a non-zero mean_reversion column).
        bool mean_reversion_risk = false;
    };

    /// The factors with their defaults (one parallel factor when none is
    /// given) for a curve of `pillars` pillars, or InvalidInput.
    inline CurveFactors checked_curve_factors(CurveFactors factors, std::size_t pillars)
    {
        if (factors.labels.empty())
        {
            factors.labels = {"curve_parallel"};
            factors.basis.assign(pillars, 1.0);
        }
        else if (factors.basis.size() != pillars * factors.labels.size() || pillars == 0)
            throw InvalidInput("hull_white: the curve factors need one row per pillar and one column per label");
        const std::size_t K = factors.labels.size();
        if ((!factors.mean_reversion.empty() && factors.mean_reversion.size() != K) ||
            (!factors.sigma.empty() && factors.sigma.size() != K))
            throw InvalidInput("hull_white: the factors' mean-reversion and sigma moves need one entry per label");
        factors.mean_reversion.resize(K, 0.0);
        factors.sigma.resize(K, 0.0);
        for (std::size_t k = 0; k < K; ++k)
            if (factors.mean_reversion[k] != 0.0)
                factors.mean_reversion_risk = true;
        return factors;
    }

    /// A date's log P(0, t) = c − Σ_k θ_k g_k, θ_k the factors' moves.
    struct CurvePoint
    {
        double c = 0.0;
        std::vector<double> g;
    };

    /// `factors`: checked_curve_factors'.
    inline CurvePoint curve_point(const DiscountCurve &curve, const CurveFactors &factors, Time t)
    {
        CurvePoint p;
        p.c = t > 0.0 ? std::log(curve.discount(t)) : 0.0;
        const std::size_t K = factors.labels.size();
        p.g.assign(K, 0.0);
        if (t <= 0.0)
            return p;
        const std::vector<Time> &pillars = curve.pillar_times();
        if (pillars.empty()) // a flat rate: the parallel factor moves it
        {
            p.g[0] = t;
            return p;
        }
        // log DF_j = −z_j t_j, so ∂ log P(0, t) / ∂ z_j = −w_j t_j
        std::vector<std::pair<std::size_t, Real>> w;
        curve.log_discount_weights(t, w);
        for (const auto &[j, wj] : w)
            for (std::size_t k = 0; k < K; ++k)
                p.g[k] += wj * pillars[j] * factors.basis[j * K + k];
        return p;
    }

    /**
     * @brief An equity under stochastic Hull-White rates, for scripts
     *        (issue #86: equity-rates hybrids; blueprint/wp/21-rates.md §6).
     *
     *   r(t) = f(0, t) + x(t),  dx = (y(t) − a x) dt + σ_r dW_r   (HullWhiteCurveModel)
     *   dS / S = (r − q) dt + σ_S dW_S,  d⟨W_r, W_S⟩ = ρ dt
     *
     * The numeraire is the bank account B(t) = exp(∫ r) = exp(∫ x) / P(0, t).
     * Between two event dates, (x(t), ∫ x, W_S increment) is Gaussian given
     * x(s): the step draws three normals and applies the exact 3 × 3
     * covariance (moments by Gauss-Legendre at init), so the simulation has
     * no discretisation bias and needs no step between event dates.
     * log S(t) = log S0 − log P(0, t) + ∫ x − (q + σ_S²/2) t + σ_S W_S(t):
     * S / B is S0 e^{−qt} times an exponential martingale, today's curve is
     * repriced exactly, and df(T) in a script reads P(t, T | x(t)).
     *
     * A carry term structure (issue 635): `carry`, when given, is a
     * deterministic dividend-and-repo curve C(t) = exp(−∫_0^t q_c), a
     * DiscountCurve whose "discount factors" are the carry's. The equity's
     * drift is then r − q − q_c(t): log S(t) above loses −ln C(t) on top of
     * q t, S / B = S0 e^{−qt} C(t) × the same martingale, exact on any grid
     * (C enters at the event dates only), and the forward of maturity m
     * read at t is S e^{−q (m − t)} C(m) / C(t) / P(t, m | x). The scalar q
     * stays the parallel shift the "div" risk differentiates; without a
     * curve the model is the flat-q one, bit for bit.
     *
     * A script that ignores spot() is a pure rates product: a Bermudan
     * swaption written with df() and exercise() (tests/testHybrid.cpp checks
     * it against the Hull-White lattice).
     *
     * Differentiable parameters: spot, dividend yield, equity vol, σ_r
     * ("rate_vol") and the curve's factors (CurveFactors), ρ held; the mean
     * reversion ("mean_reversion", last) only when the factors ask for it.
     * a enters the step's moments non-linearly: with its risk on, init also
     * tabulates each moment's derivative in a (forward-mode duals through
     * the same quadrature and Cholesky factor), and the path reads the
     * moment at a + δa as m + δa m', δa a parameter at 0 -- the derivative
     * in a is exact, and the price's bits are those of the moments alone.
     * With it off, the path is the one without δa. With a fixed, the step's moments scale exactly:
     * the drifts of x and ∫x and y(t) as σ_r², the rates rows of the
     * Cholesky factor as σ_r, the equity row not at all -- so they are
     * computed once at σ_r = 1 and scaled on the path. The curve enters only
     * through log P(0, ·) at known dates, linear in the pillars' log
     * discount factors (DiscountCurve::log_discount_weights): log P(0, t) =
     * c(t) − Σ_k θ_k g_k(t), g_k tabulated at init.
     */
    template <class T = Real>
    class HullWhiteEquitySimModel final : public ISimulationModel<T>
    {
      public:
        HullWhiteEquitySimModel(T s0, T q, T sigma_s, HullWhiteCurveModel rates, Real rho,
                                CurveFactors factors = {}, std::optional<DiscountCurve> carry = std::nullopt)
            : s0_(s0), q_(q), sigma_s_(sigma_s), sigma_r_(T(rates.sigma())), rates_(std::move(rates)), rho_(rho), carry_(std::move(carry))
        {
            if (!(rho_ >= -1.0 && rho_ <= 1.0))
                throw InvalidInput("hull_white: the equity-rates correlation must lie in [-1, 1]");
            factors = checked_curve_factors(std::move(factors), rates_.discount().pillar_times().size());
            const std::size_t K = factors.labels.size();
            factors_ = std::move(factors);
            a_risk_ = factors_.mean_reversion_risk;
            theta_.assign(K, T(0.0));
            labels_ = {"spot", "div", "vol", "rate_vol"};
            labels_.insert(labels_.end(), factors_.labels.begin(), factors_.labels.end());
            if (a_risk_)
                labels_.push_back("mean_reversion");
            set_param_pointers();
        }

        HullWhiteEquitySimModel(const HullWhiteEquitySimModel &o)
            : s0_(o.s0_), q_(o.q_), sigma_s_(o.sigma_s_), sigma_r_(o.sigma_r_), a_shift_(o.a_shift_), sigma_moved_(o.sigma_moved_), a_moved_(o.a_moved_), rates_(o.rates_), rho_(o.rho_), carry_(o.carry_), factors_(o.factors_), a_risk_(o.a_risk_), theta_(o.theta_), labels_(o.labels_), timeline_(o.timeline_), defline_(o.defline_), steps_(o.steps_), sim_dim_(o.sim_dim_)
        {
            set_param_pointers();
        }

        const HullWhiteCurveModel &rates() const { return rates_; }

        std::size_t n_underlyings() const override { return 1; }

        void init(const TimeLine &product_timeline, const std::vector<SampleDef> &defline) override
        {
            refuse_bridge_survivals(defline, "HullWhiteEquitySimModel"); // lastStep*: generate_path
            refuse_knock_outs(defline, "HullWhiteEquitySimModel");
            timeline_ = canonical_timeline(product_timeline);
            defline_ = defline;
            steps_.clear();
            sim_dim_ = 0;
            const Real a = rates_.mean_reversion();
            // y(v) at σ_r = 1
            const auto y_unit = [a](double v)
            { return -std::expm1(-2.0 * a * v) / (2.0 * a); };
            Time s = 0.0;
            for (const Time t : timeline_)
            {
                Step st;
                st.t = t;
                st.at = point(t);
                st.log_c = log_carry(t);
                st.y_unit = y_unit(t);
                st.draws = t > TIMELINE_EPS;
                if (st.draws)
                {
                    const auto G = [&](double v)
                    { return rates_.G(v, t); };
                    const auto E = [&](double v)
                    { return std::exp(-a * (t - v)); };
                    st.decay = E(s);
                    st.G_step = rates_.G(s, t);
                    st.mean_x = detail::gauss_legendre([&](double v)
                                                       { return E(v) * y_unit(v); }, s, t);
                    st.mean_I = detail::gauss_legendre([&](double v)
                                                       { return y_unit(v) * G(v); }, s, t);
                    // Covariance of (x(t) − E, ∫x − E, W_S(t) − W_S(s)) at σ_r = 1.
                    double C[3][3];
                    C[0][0] = detail::gauss_legendre([&](double v)
                                                     { return E(v) * E(v); }, s, t);
                    C[1][1] = detail::gauss_legendre([&](double v)
                                                     { return G(v) * G(v); }, s, t);
                    C[0][1] = C[1][0] = detail::gauss_legendre([&](double v)
                                                               { return E(v) * G(v); }, s, t);
                    C[0][2] = C[2][0] = rho_ * st.G_step;
                    C[1][2] = C[2][1] = rho_ * detail::gauss_legendre(G, s, t);
                    C[2][2] = t - s;
                    cholesky(C, st.L);
                    st.dt = t - s;
                    sim_dim_ += 3;
                    if (a_risk_)
                        differentiate_in_a(s, st);
                }
                if (a_risk_)
                    st.d_y_unit = unit_moments_da(t).y_unit.d[0];
                for (const Time m : defline[steps_.size()].discount_mats)
                    st.discounts.push_back({point(m), rates_.G(t, m), a_risk_ ? G_da(t, m) : 0.0});
                for (const Time m : defline[steps_.size()].forward_mats)
                    st.forwards.push_back({point(m), rates_.G(t, m), a_risk_ ? G_da(t, m) : 0.0, log_carry(m) - st.log_c});
                steps_.push_back(std::move(st));
                s = t;
            }
            // σ_r and δa as the factors move them (at 0: σ0 and 0), recorded
            // here, before the paths: each path's adjoint then reaches σ_r
            // as it would without the factors, summed in the same order.
            sigma_moved_ = sigma_r_;
            a_moved_ = a_shift_;
            for (std::size_t k = 0; k < theta_.size(); ++k)
            {
                if (factors_.sigma[k] != 0.0)
                    sigma_moved_ = sigma_moved_ + theta_[k] * factors_.sigma[k];
                if (factors_.mean_reversion[k] != 0.0)
                    a_moved_ = a_moved_ + theta_[k] * factors_.mean_reversion[k];
            }
        }

        const TimeLine &sim_timeline() const override { return timeline_; }
        std::size_t sim_dim() const override { return sim_dim_; }

        void generate_path(std::span<const double> gaussians, Scenario<T> &path) const override
        {
            if (a_risk_)
                simulate<true>(gaussians, path);
            else
                simulate<false>(gaussians, path);
        }

        std::unique_ptr<ISimulationModel<T>> clone() const override
        {
            return std::make_unique<HullWhiteEquitySimModel<T>>(*this);
        }

        /// S / B = S0 e^{−qt} C(t) × an exponential martingale.
        bool deflated_spot_mean(std::size_t, Time t, Real &mean) const override
        {
            mean = to_double(s0_) * std::exp(-to_double(q_) * t + log_carry(t));
            return true;
        }

        const std::vector<T *> &parameters() const override { return params_; }
        const std::vector<std::string> &parameter_labels() const override { return labels_; }

      private:
        /// WithA: the moments read at a + δa to first order (a's risk on).
        template <bool WithA>
        void simulate(std::span<const double> gaussians, Scenario<T> &path) const
        {
            using std::exp;
            const T sr = sigma_moved_, sr2 = sr * sr;
            [[maybe_unused]] const T &da = a_moved_;
            // A moment at a + δa: m + δa m' (without a's risk, m itself)
            const auto at_a = [&](double m, double dm)
            {
                if constexpr (WithA)
                    return T(m) + da * dm;
                else
                    return m;
            };
            T x(0.0), I(0.0), log_s(0.0), log_p_prev(0.0);
            double log_c_prev = 0.0;
            std::size_t g = 0;
            for (std::size_t i = 0; i < steps_.size(); ++i)
            {
                const Step &st = steps_[i];
                const T log_p = log_discount(st.at);
                if (st.draws)
                {
                    const double z0 = gaussians[g], z1 = gaussians[g + 1], z2 = gaussians[g + 2];
                    g += 3;
                    const auto L = [&](int r, int c)
                    { return at_a(st.L[r][c], st.dL[r][c]); };
                    const T e0 = sr * (L(0, 0) * z0);
                    const T e1 = sr * (L(1, 0) * z0 + L(1, 1) * z1);
                    const auto w = L(2, 0) * z0 + L(2, 1) * z1 + L(2, 2) * z2;
                    const T I_step = x * at_a(st.G_step, st.d_G_step) + sr2 * at_a(st.mean_I, st.d_mean_I) + e1;
                    x = x * at_a(st.decay, st.d_decay) + sr2 * at_a(st.mean_x, st.d_mean_x) + e0;
                    I = I + I_step;
                    log_s = log_s + (log_p_prev - log_p + I_step) - (q_ + 0.5 * sigma_s_ * sigma_s_) * st.dt +
                            sigma_s_ * w;
                    if (carry_) // −∫_s^t q_c: deterministic, exact on the grid
                        log_s = log_s + (st.log_c - log_c_prev);
                }
                log_c_prev = st.log_c;
                log_p_prev = log_p;
                const T S = s0_ * exp(log_s);
                Sample<T> &smp = path[i];
                smp.spots.assign(1, S);
                smp.numeraire = exp(I - log_p);
                // lastStep*() (WP 27 §8 rung 1): this model has no closed form
                // over its last step, so the slot is the payoff of the simulated
                // spot -- an unbiased estimate of that expectation, the hard
                // payoff the primitive replaces (issue #363: the library's
                // digital reads lastStepDigital under every model).
                if (!defline_[i].monitors.empty())
                    mc::fill_last_step(defline_[i], smp, S, T(0.0));
                if (defline_[i].inst_vol) // the spot's own, not its forward's
                    smp.inst_vol = sigma_s_;
                const T half_y = 0.5 * sr2 * at_a(st.y_unit, st.d_y_unit);
                // P(t, m | x) = P(0, m) / P(0, t) exp(−G x − ½ G² y(t))
                const auto zcb = [&](const Maturity &m)
                {
                    const auto G = at_a(m.G, m.dG);
                    return exp(log_discount(m.at) - log_p - G * x - G * G * half_y);
                };
                smp.discounts.resize(st.discounts.size());
                for (std::size_t k = 0; k < st.discounts.size(); ++k)
                    smp.discounts[k] = zcb(st.discounts[k]);
                smp.forwards.resize(st.forwards.size());
                for (std::size_t k = 0; k < st.forwards.size(); ++k)
                {
                    const Time mat = defline_[i].forward_mats[k];
                    if (carry_)
                        smp.forwards[k] = S * exp(st.forwards[k].log_c - q_ * (mat - st.t)) / zcb(st.forwards[k]);
                    else
                        smp.forwards[k] = S * exp(-q_ * (mat - st.t)) / zcb(st.forwards[k]);
                }
            }
        }

        using Point = CurvePoint;
        struct Maturity
        {
            Point at;
            double G = 0.0;     ///< G(t, maturity)
            double dG = 0.0;    ///< ∂G/∂a (a's risk on)
            double log_c = 0.0; ///< ln C(maturity) − ln C(t): the carry to the forward's maturity
        };
        struct Step
        {
            Time t = 0.0;
            bool draws = false;
            double dt = 0.0, decay = 1.0, G_step = 0.0, mean_x = 0.0, mean_I = 0.0, y_unit = 0.0;
            double log_c = 0.0; ///< ln C(t), 0 without a carry curve
            double L[3][3] = {};
            /// ∂/∂a of the moments above (a's risk on; 0 otherwise).
            double d_decay = 0.0, d_G_step = 0.0, d_mean_x = 0.0, d_mean_I = 0.0, d_y_unit = 0.0;
            double dL[3][3] = {};
            Point at;
            std::vector<Maturity> discounts, forwards;
        };

        Point point(Time t) const { return curve_point(rates_.discount(), factors_, t); }

        /// ln C(t) = −∫_0^t q_c, 0 without a carry curve.
        double log_carry(Time t) const { return carry_ && t > 0.0 ? std::log(carry_->discount(t)) : 0.0; }

        T log_discount(const Point &p) const
        {
            T v(p.c);
            for (std::size_t k = 0; k < p.g.size(); ++k)
                if (p.g[k] != 0.0)
                    v = v - theta_[k] * p.g[k];
            return v;
        }

        /// Lower Cholesky factor of a 3 × 3 covariance, a zero column where a
        /// pivot vanishes (|ρ| = 1, or no equity leg): semidefinite is fine.
        /// S: double, or a dual number to differentiate the factor.
        template <class S>
        static void cholesky(const S C[3][3], S L[3][3])
        {
            using std::sqrt;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j <= i; ++j)
                {
                    S s = C[i][j];
                    for (int k = 0; k < j; ++k)
                        s -= L[i][k] * L[j][k];
                    if (i == j)
                        L[i][i] = s > 1e-300 ? sqrt(s) : S(0.0);
                    else
                        L[i][j] = L[j][j] > 0.0 ? s / L[j][j] : S(0.0);
                }
        }

        // ── ∂/∂a of the step's moments: the same formulas on a dual a ──────
        using DualA = dual::Dual<1>;

        DualA dual_a() const { return DualA::variable(rates_.mean_reversion(), 0); }

        /// G(u, v) = (1 − e^{−a(v−u)}) / a, and its derivative in a.
        double G_da(Time u, Time v) const
        {
            const DualA a = dual_a();
            return (-expm1(-a * (v - u)) / a).d[0];
        }

        struct UnitMomentsDa
        {
            DualA y_unit;
        };
        /// y(v) at σ_r = 1, on a dual a.
        UnitMomentsDa unit_moments_da(Time v) const
        {
            const DualA a = dual_a();
            return {-expm1(-2.0 * a * v) / (2.0 * a)};
        }

        /// The step from s to st.t's moments on a dual a: their derivatives
        /// into st.d_* (init's formulas, term by term).
        void differentiate_in_a(Time s, Step &st) const
        {
            const DualA a = dual_a();
            const Time t = st.t;
            const auto y_unit = [&](double v)
            { return -expm1(-2.0 * a * v) / (2.0 * a); };
            const auto G = [&](double v)
            { return -expm1(-a * (t - v)) / a; };
            const auto E = [&](double v)
            { return exp(-a * (t - v)); };
            st.d_decay = E(s).d[0];
            st.d_G_step = G(s).d[0];
            st.d_mean_x = detail::gauss_legendre([&](double v)
                                                 { return E(v) * y_unit(v); }, s, t)
                              .d[0];
            st.d_mean_I = detail::gauss_legendre([&](double v)
                                                 { return y_unit(v) * G(v); }, s, t)
                              .d[0];
            DualA C[3][3], L[3][3];
            C[0][0] = detail::gauss_legendre([&](double v)
                                             { return E(v) * E(v); }, s, t);
            C[1][1] = detail::gauss_legendre([&](double v)
                                             { return G(v) * G(v); }, s, t);
            C[0][1] = C[1][0] = detail::gauss_legendre([&](double v)
                                                       { return E(v) * G(v); }, s, t);
            C[0][2] = C[2][0] = rho_ * G(s);
            C[1][2] = C[2][1] = rho_ * detail::gauss_legendre(G, s, t);
            C[2][2] = DualA(t - s);
            cholesky(C, L);
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    st.dL[i][j] = L[i][j].d[0];
        }

        void set_param_pointers()
        {
            params_ = {&s0_, &q_, &sigma_s_, &sigma_r_};
            for (T &t : theta_)
                params_.push_back(&t);
            if (a_risk_)
                params_.push_back(&a_shift_);
        }

        T s0_{}, q_{}, sigma_s_{}, sigma_r_{};
        /// δa: the mean reversion's move, at 0 (a parameter when a_risk_).
        T a_shift_{0.0};
        /// σ_r and δa with the factors' moves (init).
        T sigma_moved_{}, a_moved_{};
        HullWhiteCurveModel rates_;
        Real rho_ = 0.0;
        std::optional<DiscountCurve> carry_;
        CurveFactors factors_;
        bool a_risk_ = false;
        std::vector<T> theta_;
        std::vector<std::string> labels_;
        TimeLine timeline_;
        std::vector<SampleDef> defline_;
        std::vector<Step> steps_;
        std::size_t sim_dim_ = 0;
        std::vector<T *> params_;
    };

} // namespace quantModeling

#endif // QM_MODELS_HYBRID_HULL_WHITE_EQUITY_SIM_MODEL_HPP
