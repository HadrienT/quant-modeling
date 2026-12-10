#include "quantModeling/models/rates/vasicek.hpp"
#include "quantModeling/models/rates/vasicek_series.hpp"

#include <cmath>

namespace quantModeling
{

    VasicekModel::VasicekModel(Real a, Real b, Real sigma, Real r0)
        : a_(a), b_(b), sigma_(sigma), r0_(r0)
    {
        if (a_ <= 0.0)
            throw InvalidInput("VasicekModel: mean reversion a must be > 0");
        if (sigma_ <= 0.0)
            throw InvalidInput("VasicekModel: volatility sigma must be > 0");
    }

    // ── B(τ) = (1 − e^{−aτ}) / a ────────────────────────────────────────────

    Real VasicekModel::B(Real tau) const
    {
        if (tau <= 0.0)
            return 0.0;
        return tau * vasicek_series::phi(a_ * tau);
    }

    // ── ln A(τ) ──────────────────────────────────────────────────────────────
    //
    //   ln A(τ) = (B(τ) − τ) · (a²b − σ²/2) / a²  −  σ² B(τ)² / (4a)
    //           = b (B(τ) − τ) − σ² τ³ g2(aτ) / 2
    //
    // The second form, by series below aτ = 1, keeps every digit as a → 0,
    // where the first cancels two terms of size σ²τ²/(4a) (#516).

    Real VasicekModel::lnA(Real tau) const
    {
        return vasicek_series::vasicek_ln_a(a_, b_, sigma_, tau);
    }

    // ── P(0, T) ──────────────────────────────────────────────────────────────

    Real VasicekModel::zcb_price(Time T) const
    {
        return zcb_price(0.0, T, r0_);
    }

    // ── P(t, T | r_t) = A(τ) · exp(−B(τ) · r_t),  τ = T − t ────────────────

    Real VasicekModel::zcb_price(Time t, Time T, Real r_t) const
    {
        if (T <= t)
            return 1.0;
        const Real tau = T - t;
        return std::exp(lnA(tau) - B(tau) * r_t);
    }

    // ── Bond option ──────────────────────────────────────────────────────────
    //
    //   σ_p = (σ/a)(1 − e^{−a(S−T)}) · √((1 − e^{−2aT}) / (2a))
    //   h   = (1/σ_p) ln(P(0,S) / (K P(0,T)))  +  σ_p / 2
    //
    //   Call = P(0,S) N(h) − K P(0,T) N(h − σ_p)
    //   Put  = K P(0,T) N(−h + σ_p) − P(0,S) N(−h)

    Real VasicekModel::bond_option_price(bool is_call, Real K,
                                         Time T_option, Time T_bond) const
    {
        check_bond_option_terms("VasicekModel", K, T_option, T_bond);
        const Real P0S = zcb_price(T_bond);
        const Real P0T = zcb_price(T_option);
        return gaussian_bond_option_price(is_call, K, T_option, T_bond, P0T, P0S, a_, sigma_);
    }

    // ── Euler step ───────────────────────────────────────────────────────────
    //
    //   r(t+dt) = r(t) + a(b − r(t)) dt + σ dW

    Real VasicekModel::euler_step(Real r, Real /*t*/, Real dt, Real dW) const
    {
        return r + a_ * (b_ - r) * dt + sigma_ * dW;
    }

} // namespace quantModeling
