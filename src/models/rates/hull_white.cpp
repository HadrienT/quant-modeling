#include "quantModeling/models/rates/hull_white.hpp"
#include "quantModeling/models/rates/vasicek_series.hpp"

#include <cmath>

namespace quantModeling
{

    HullWhiteModel::HullWhiteModel(Real a, Real sigma, Real r0, Real theta)
        : a_(a), sigma_(sigma), r0_(r0), theta_(theta)
    {
        if (a_ <= 0.0)
            throw InvalidInput("HullWhiteModel: mean reversion a must be > 0");
        if (sigma_ <= 0.0)
            throw InvalidInput("HullWhiteModel: volatility sigma must be > 0");
    }

    // ── B(τ) = (1 − e^{−aτ}) / a  (same as Vasicek) ────────────────────────

    Real HullWhiteModel::B(Real tau) const
    {
        if (tau <= 0.0)
            return 0.0;
        return tau * vasicek_series::phi(a_ * tau);
    }

    // ── ln A(τ):  Vasicek's with b = θ/a ────────────────────────────────────
    //
    //   ln A(τ) = (θ/a)(B(τ) − τ) − σ² τ³ g2(aτ) / 2 = θ τ² c1(aτ) − σ² τ³ g2(aτ) / 2,
    //
    // stable as a → 0, where it tends to −θτ²/2 + σ²τ³/6 (#516).

    Real HullWhiteModel::lnA(Real tau) const
    {
        const Real x = a_ * tau;
        return theta_ * tau * tau * vasicek_series::c1(x) - 0.5 * sigma_ * sigma_ * tau * tau * tau * vasicek_series::g2(x);
    }

    // ── P(0, T) ──────────────────────────────────────────────────────────────

    Real HullWhiteModel::zcb_price(Time T) const
    {
        return zcb_price(0.0, T, r0_);
    }

    // ── P(t, T | r_t) ───────────────────────────────────────────────────────

    Real HullWhiteModel::zcb_price(Time t, Time T, Real r_t) const
    {
        if (T <= t)
            return 1.0;
        const Real tau = T - t;
        return std::exp(lnA(tau) - B(tau) * r_t);
    }

    // ── Bond option (same algebra as Vasicek with b ← θ/a) ──────────────────

    Real HullWhiteModel::bond_option_price(bool is_call, Real K,
                                           Time T_option, Time T_bond) const
    {
        check_bond_option_terms("HullWhiteModel", K, T_option, T_bond);
        const Real P0S = zcb_price(T_bond);
        const Real P0T = zcb_price(T_option);
        return gaussian_bond_option_price(is_call, K, T_option, T_bond, P0T, P0S, a_, sigma_);
    }

    // ── Euler step ───────────────────────────────────────────────────────────
    //
    //   r(t+dt) = r(t) + (θ − a·r(t)) dt + σ dW

    Real HullWhiteModel::euler_step(Real r, Real /*t*/, Real dt, Real dW) const
    {
        return r + (theta_ - a_ * r) * dt + sigma_ * dW;
    }

} // namespace quantModeling
