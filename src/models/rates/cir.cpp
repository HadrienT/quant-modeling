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
        // degrees of freedom. ShortRateSimModel steps it exactly too (#605).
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

    // ── Exact transition and conditional discount (#605) ──────────────────

    Real CIRModel::exact_step(Real r, Time dt, Real z) const
    {
        if (!(dt > 0.0))
            return r;
        const Real s2 = sigma_ * sigma_;
        const Real c = s2 * -std::expm1(-a_ * dt) / (4.0 * a_);
        const Real d = 4.0 * a_ * b_ / s2;
        const Real lambda = std::max(r, Real(0.0)) * std::exp(-a_ * dt) / c;
        return c * noncentral_chi2_quantile_from_normal(z, d, lambda);
    }

    namespace
    {
        /// Taylor coefficients in U = u² of u coth u and u / sinh u, from
        /// the Bernoulli numbers: u coth u = sum 2^2n B_2n U^n / (2n)!,
        /// u / sinh u = sum (2 - 2^2n) B_2n U^n / (2n)!. Radius pi² in U.
        struct CothSinhSeries
        {
            static constexpr int N = 21;
            Real psi[N], phi[N];
            CothSinhSeries()
            {
                const Real B[N] = {1.0,
                                   1.0 / 6.0,
                                   -1.0 / 30.0,
                                   1.0 / 42.0,
                                   -1.0 / 30.0,
                                   5.0 / 66.0,
                                   -691.0 / 2730.0,
                                   7.0 / 6.0,
                                   -3617.0 / 510.0,
                                   43867.0 / 798.0,
                                   -174611.0 / 330.0,
                                   854513.0 / 138.0,
                                   -236364091.0 / 2730.0,
                                   8553103.0 / 6.0,
                                   -23749461029.0 / 870.0,
                                   8615841276005.0 / 14322.0,
                                   -7709321041217.0 / 510.0,
                                   2577687858367.0 / 6.0,
                                   -26315271553053477373.0 / 1919190.0,
                                   2929993913841559.0 / 6.0,
                                   -261082718496449122051.0 / 13530.0};
                Real p2 = 1.0, fact = 1.0; // 2^2n and (2n)!
                for (int n = 0; n < N; ++n)
                {
                    if (n > 0)
                    {
                        p2 *= 4.0;
                        fact *= (2.0 * n - 1.0) * (2.0 * n);
                    }
                    psi[n] = p2 * B[n] / fact;
                    phi[n] = (2.0 - p2) * B[n] / fact;
                }
            }
        };

        /// f(u_hi) - f(u_lo) for f = sum coef_n U^n, from U_hi - U_lo = dU
        /// given exactly: U_hi^n - U_lo^n by e_{n+1} = U_hi e_n + U_lo^n dU.
        Real series_difference(const Real *coef, int n_terms, Real U_hi, Real U_lo, Real dU)
        {
            Real e = dU, lo_pow = 1.0, sum = 0.0; // e_1 = dU, U_lo^0
            for (int n = 1; n < n_terms; ++n)
            {
                const Real add = coef[n] * e;
                sum += add;
                if (std::abs(add) <= 1e-18 * std::abs(sum))
                    break;
                lo_pow *= U_lo;
                e = U_hi * e + lo_pow * dU;
            }
            return sum;
        }
    } // namespace

    Real CIRModel::log_conditional_discount(Real r_s, Real r_t, Time dt) const
    {
        if (!(dt > 0.0))
            return 0.0;
        static const CothSinhSeries series;
        const Real s2 = sigma_ * sigma_, g = gamma();
        const Real ua = 0.5 * a_ * dt, ug = 0.5 * g * dt;
        const Real Ua = ua * ua, Ug = ug * ug, dU = 0.5 * s2 * dt * dt; // Ug - Ua, exactly
        Real phi_a, phi_g, dphi, dpsi;
        if (ug < 1.0)
        {
            phi_a = 1.0, phi_g = 1.0;
            Real pa = 1.0, pg = 1.0;
            for (int n = 1; n < CothSinhSeries::N; ++n)
            {
                pa *= Ua, pg *= Ug;
                phi_a += series.phi[n] * pa;
                phi_g += series.phi[n] * pg;
            }
            dphi = series_difference(series.phi, CothSinhSeries::N, Ug, Ua, dU);
            dpsi = series_difference(series.psi, CothSinhSeries::N, Ug, Ua, dU);
        }
        else
        {
            phi_a = ua / std::sinh(ua), phi_g = ug / std::sinh(ug);
            dphi = phi_g - phi_a;
            dpsi = ug / std::tanh(ug) - ua / std::tanh(ua);
        }
        const Real rs = std::max(r_s, Real(0.0)), rt = std::max(r_t, Real(0.0));
        const Real nu = 2.0 * a_ * b_ / s2 - 1.0;
        const Real log_ratio = std::log1p(dphi / phi_a); // ln phi_g / phi_a
        Real out = log_ratio - (rs + rt) * 2.0 / (s2 * dt) * dpsi;
        const Real K = 4.0 * std::sqrt(rs * rt) / (s2 * dt);
        if (K > 0.0) // ln I_nu(K phi_g) - ln I_nu(K phi_a), each of order K, without forming them
            out += log_bessel_i_ratio(nu, K * phi_a, log_ratio);
        else // I_nu(K x) ~ (K x / 2)^nu / Gamma(nu + 1) as K -> 0
            out += nu * log_ratio;
        return out;
    }

} // namespace quantModeling
