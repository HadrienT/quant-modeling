#include "quantModeling/models/rates/cir.hpp"

#include "quantModeling/utils/special_functions.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{

    CIRModel::CIRModel(Real a, Real b, Real sigma, Real r0)
        : a_(a), b_(b), sigma_(sigma), r0_(r0)
    {
        if (a_ <= 0.0)
            throw InvalidInput("CIRModel: mean reversion a must be > 0");
        if (b_ <= 0.0)
            throw InvalidInput("CIRModel: long-term rate b must be > 0");
        if (sigma_ <= 0.0)
            throw InvalidInput("CIRModel: volatility sigma must be > 0");
        if (r0_ < 0.0)
            throw InvalidInput("CIRModel: initial rate r0 must be >= 0");
        // 2ab < sigma^2 (Feller violated) is allowed (#544): r reaches 0 and
        // reflects instantly, and the closed forms stay exact, the bond
        // options through the non-central chi-square at k = 4ab / sigma^2 < 2
        // degrees of freedom. Only the Euler step is unreliable there, and
        // ShortRateSimModel refuses it.
    }

    bool CIRModel::feller_satisfied() const
    {
        return 2.0 * a_ * b_ >= sigma_ * sigma_;
    }

    // ── γ = √(a² + 2σ²) ─────────────────────────────────────────────────────

    Real CIRModel::gamma() const
    {
        return std::sqrt(a_ * a_ + 2.0 * sigma_ * sigma_);
    }

    // ── B(τ) = 2(e^{γτ} − 1) / ((γ + a)(e^{γτ} − 1) + 2γ) ─────────────────
    //
    // e^{γτ} − 1 by expm1, which keeps B's digits at short τ.

    Real CIRModel::B(Real tau) const
    {
        if (tau <= 0.0)
            return 0.0;
        const Real g = gamma();
        const Real em1 = std::expm1(g * tau);
        return 2.0 * em1 / ((g + a_) * em1 + 2.0 * g);
    }

    // ── A(τ) = [2γ e^{(a+γ)τ/2} / ((γ+a)(e^{γτ}−1) + 2γ)]^{2ab/σ²} ───────
    //
    // In the log domain, ln A = (2ab/σ²) [(a+γ)τ/2 − log1p((γ+a)(e^{γτ}−1)/(2γ))]
    // (#594): pow of the bracket multiplies the bracket's few-ulp error by the
    // exponent 2ab/σ² (22 at Hull-White 1990's parameters), which put 2e-15 on
    // P(0, T) and 2.4e-14 on the bond option's r̄, then 2.5e-13 on a cap.

    Real CIRModel::log_A(Real tau) const
    {
        if (tau <= 0.0)
            return 0.0;
        const Real g = gamma();
        const Real exponent = 2.0 * a_ * b_ / (sigma_ * sigma_);
        return exponent * ((a_ + g) * tau * 0.5 - std::log1p((g + a_) * std::expm1(g * tau) / (2.0 * g)));
    }

    Real CIRModel::A(Real tau) const
    {
        return std::exp(log_A(tau));
    }

    // ── European option on a zero-coupon bond (CIR 1985) ────────────────────
    //
    //   Call = P(0,S) χ²(2r̄(ρ+ψ+B); k, 2ρ²r0 e^{γT}/(ρ+ψ+B))
    //        − K P(0,T) χ²(2r̄(ρ+ψ); k, 2ρ²r0 e^{γT}/(ρ+ψ))
    //
    // with ρ = 2γ / (σ²(e^{γT} − 1)), ψ = (a + γ)/σ², k = 4ab/σ², B = B(S − T)
    // and r̄ = (ln A(S − T) − ln K) / B, the rate at T below which the bond is worth
    // more than K (Brigo & Mercurio 2006 eq. 3.78). The put is the same with
    // the complementary distribution functions. Whichever of the two is the
    // smaller is computed directly and the other follows by parity, so that a
    // deep in-the-money option does not lose its digits in 1 − CDF.

    Real CIRModel::bond_option_price(bool is_call, Real K, Time T_option, Time T_bond) const
    {
        check_bond_option_terms("CIRModel", K, T_option, T_bond);
        const Real P0T = zcb_price(T_option);
        const Real P0S = zcb_price(T_bond);
        const Real tau = T_bond - T_option;
        const Real logAtau = log_A(tau), Btau = B(tau);
        if (!(std::log(K) < logAtau)) // P(T, S) = A e^{−B r} <= A <= K: the call is worthless
            return is_call ? 0.0 : K * P0T - P0S;

        const Real g = gamma(), s2 = sigma_ * sigma_;
        const Real rho = 2.0 * g / (s2 * std::expm1(g * T_option));
        const Real psi = (a_ + g) / s2;
        const Real rbar = (logAtau - std::log(K)) / Btau;
        const Real k = 4.0 * a_ * b_ / s2;
        const Real c = 2.0 * rho * rho * r0_ * std::exp(g * T_option);
        const Real x1 = 2.0 * rbar * (rho + psi + Btau), l1 = c / (rho + psi + Btau);
        const Real x2 = 2.0 * rbar * (rho + psi), l2 = c / (rho + psi);

        // Each side from its own distribution functions, each to full
        // relative precision; the smaller one carries the fewer cancelled digits.
        const Real call = P0S * noncentral_chi2_cdf(x1, k, l1) - K * P0T * noncentral_chi2_cdf(x2, k, l2);
        const Real put = K * P0T * noncentral_chi2_ccdf(x2, k, l2) - P0S * noncentral_chi2_ccdf(x1, k, l1);
        if (call <= put)
            return is_call ? call : call - P0S + K * P0T;
        return is_call ? put + P0S - K * P0T : put;
    }

    // ── P(0, T) ──────────────────────────────────────────────────────────────

    Real CIRModel::zcb_price(Time T) const
    {
        return zcb_price(0.0, T, r0_);
    }

    // ── P(t, T | r_t) = A(τ) · exp(−B(τ) · r_t) ────────────────────────────

    Real CIRModel::zcb_price(Time t, Time T, Real r_t) const
    {
        if (T <= t)
            return 1.0;
        const Real tau = T - t;
        return std::exp(log_A(tau) - B(tau) * r_t);
    }

    // ── Euler step with reflection ───────────────────────────────────────────
    //
    //   r(t+dt) = |r(t) + a(b − r(t)) dt + σ √r(t) dW|
    //   Reflection keeps r ≥ 0.

    Real CIRModel::euler_step(Real r, Real /*t*/, Real dt, Real dW) const
    {
        const Real r_pos = std::max(r, 0.0);
        const Real next = r_pos + a_ * (b_ - r_pos) * dt + sigma_ * std::sqrt(r_pos) * dW;
        return std::abs(next); // reflection at zero
    }

} // namespace quantModeling
