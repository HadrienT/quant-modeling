#include "quantModeling/models/credit/merton_structural.hpp"

#include "quantModeling/engines/analytic/barrier.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{
    namespace
    {
        struct D12
        {
            Real d1, d2;
        };

        D12 d12(Real V, Real sigma, Real D, Real r, Time T)
        {
            const Real s = sigma * std::sqrt(T);
            const Real d1 = (std::log(V / D) + (r + 0.5 * sigma * sigma) * T) / s;
            return {d1, d1 - s};
        }

        void check_horizon(Time T)
        {
            if (!(T > 0.0))
                throw InvalidInput("Merton: maturity must be > 0");
        }
    } // namespace

    void MertonFirm::validate() const
    {
        if (!(asset_value > 0.0) || !(asset_vol > 0.0) || !(debt_face > 0.0))
            throw InvalidInput("MertonFirm: asset value, asset vol and debt must be > 0");
    }

    Real MertonFirm::distance_to_default(Time T) const
    {
        validate();
        check_horizon(T);
        return d12(asset_value, asset_vol, debt_face, rate, T).d2;
    }

    Real MertonFirm::default_probability(Time T) const
    {
        return norm_cdf(-distance_to_default(T));
    }

    Real MertonFirm::equity_value(Time T) const
    {
        validate();
        check_horizon(T);
        const auto [d1, d2] = d12(asset_value, asset_vol, debt_face, rate, T);
        return asset_value * norm_cdf(d1) - debt_face * std::exp(-rate * T) * norm_cdf(d2);
    }

    Real MertonFirm::equity_vol(Time T) const
    {
        const Real E = equity_value(T);
        const Real d1 = d12(asset_value, asset_vol, debt_face, rate, T).d1;
        return norm_cdf(d1) * asset_value * asset_vol / E;
    }

    Real MertonFirm::debt_value(Time T) const
    {
        validate();
        check_horizon(T);
        const auto [d1, d2] = d12(asset_value, asset_vol, debt_face, rate, T);
        return asset_value * norm_cdf(-d1) + debt_face * std::exp(-rate * T) * norm_cdf(d2);
    }

    Real MertonFirm::credit_spread(Time T) const
    {
        const Real B = debt_value(T);
        // -ln(B / (D e^{-rT})) / T, written so a spread of a fraction of a
        // basis point does not vanish in the subtraction of two logs.
        const Real ratio = B / (debt_face * std::exp(-rate * T));
        return -std::log1p(ratio - 1.0) / T;
    }

    Real MertonFirm::expected_recovery(Time T) const
    {
        validate();
        check_horizon(T);
        const auto [d1, d2] = d12(asset_value, asset_vol, debt_face, rate, T);
        const Real pd = norm_cdf(-d2);
        if (pd <= 0.0)
            return 1.0; // default has no mass: the limit V_T -> D.
        return asset_value * std::exp(rate * T) * norm_cdf(-d1) / (debt_face * pd);
    }

    MertonCalibration calibrate_merton(Real E, Real sigma_E, Real D, Real r, Time T)
    {
        if (!(E > 0.0) || !(sigma_E > 0.0) || !(D > 0.0))
            throw InvalidInput("calibrate_merton: equity value, equity vol and debt must be > 0");
        check_horizon(T);

        const Real sqrtT = std::sqrt(T);
        Real V = E + D * std::exp(-r * T);
        Real sigma = sigma_E * E / V;

        auto residuals = [&](Real v, Real s, Real &f1, Real &f2)
        {
            const auto [d1, d2] = d12(v, s, D, r, T);
            f1 = v * norm_cdf(d1) - D * std::exp(-r * T) * norm_cdf(d2) - E;
            f2 = norm_cdf(d1) * v * s - sigma_E * E;
        };
        auto relative = [&](Real f1, Real f2)
        { return std::max(std::fabs(f1) / E, std::fabs(f2) / (sigma_E * E)); };

        MertonCalibration out;
        Real f1 = 0.0, f2 = 0.0;
        residuals(V, sigma, f1, f2);
        for (out.iterations = 0; out.iterations < 100; ++out.iterations)
        {
            if (relative(f1, f2) < 1e-12)
            {
                out.converged = true;
                break;
            }
            const auto [d1, d2] = d12(V, sigma, D, r, T);
            const Real Nd1 = norm_cdf(d1), nd1 = norm_pdf(d1);
            // ∂E/∂V = N(d1), ∂E/∂σ = V φ(d1) √T (vega),
            // ∂(N(d1)Vσ)/∂V = σ N(d1) + φ(d1)/√T, ∂(N(d1)Vσ)/∂σ = V (N(d1) - φ(d1) d2).
            const Real j11 = Nd1, j12 = V * nd1 * sqrtT;
            const Real j21 = sigma * Nd1 + nd1 / sqrtT, j22 = V * (Nd1 - nd1 * d2);
            const Real det = j11 * j22 - j12 * j21;
            if (!(std::fabs(det) > 0.0))
                break;
            const Real dV = (j22 * f1 - j12 * f2) / det;
            const Real dS = (j11 * f2 - j21 * f1) / det;

            // Halve the step until it keeps V, σ positive and lowers the residual.
            Real step = 1.0;
            const Real before = relative(f1, f2);
            for (int k = 0; k < 40; ++k, step *= 0.5)
            {
                const Real V_new = V - step * dV, s_new = sigma - step * dS;
                if (V_new <= 0.0 || s_new <= 0.0)
                    continue;
                Real g1 = 0.0, g2 = 0.0;
                residuals(V_new, s_new, g1, g2);
                if (relative(g1, g2) < before || k == 39)
                {
                    V = V_new;
                    sigma = s_new;
                    f1 = g1;
                    f2 = g2;
                    break;
                }
            }
        }
        out.firm = MertonFirm{V, sigma, D, r};
        out.relative_residual = relative(f1, f2);
        out.converged = out.converged || out.relative_residual < 1e-10;
        return out;
    }

    // ── Black-Cox 1976 ───────────────────────────────────────────────────────

    namespace
    {
        void check_black_cox_horizon(Time T)
        {
            if (!(T > 0.0))
                throw InvalidInput("Black-Cox: maturity must be > 0");
        }

        /// X_0 = V e^{γT}: the assets in the units where the boundary is flat.
        Real flat_spot(const BlackCoxFirm &f, Time T)
        {
            return f.asset_value * std::exp(f.barrier_growth * T);
        }

        bool taken_over(const BlackCoxFirm &f, Time T)
        {
            return flat_spot(f, T) <= f.barrier;
        }

        /// The down-and-out call on X: strike D, barrier C, carry r - γ.
        BarrierClosedFormTerms equity_terms(const BlackCoxFirm &f, Time T)
        {
            BarrierClosedFormTerms t;
            t.type = BarrierType::DownAndOut;
            t.is_call = true;
            t.spot = flat_spot(f, T);
            t.strike = f.debt_face;
            t.barrier = f.barrier;
            t.rebate = 0.0;
            t.maturity = T;
            t.rate = f.rate;
            t.dividend = f.barrier_growth;
            t.vol = f.asset_vol;
            return t;
        }

        /// Q(X never at or below C on [0, T] and ln X_T > k), k >= ln C: the
        /// killed density of ln X_T by the method of images (the reflection
        /// of a drifted Brownian motion, drift ν = r - γ - σ²/2),
        ///   N((ln X_0 + νT - k) / s) - (C/X_0)^{2ν/σ²} N((2 ln C - ln X_0 + νT - k) / s).
        Real no_touch_above(const BlackCoxFirm &f, Time T, Real k)
        {
            const Real sigma = f.asset_vol;
            const Real lx0 = std::log(f.asset_value) + f.barrier_growth * T, lc = std::log(f.barrier);
            const Real nu = f.rate - f.barrier_growth - 0.5 * sigma * sigma;
            const Real s = sigma * std::sqrt(T);
            const Real image_weight = std::exp(2.0 * nu / (sigma * sigma) * (lc - lx0));
            return norm_cdf((lx0 + nu * T - k) / s) - image_weight * norm_cdf((2.0 * lc - lx0 + nu * T - k) / s);
        }
    } // namespace

    void BlackCoxFirm::validate() const
    {
        if (!(asset_value > 0.0) || !(asset_vol > 0.0) || !(debt_face > 0.0))
            throw InvalidInput("BlackCoxFirm: asset value, asset vol and debt must be > 0");
        if (!(barrier > 0.0) || !std::isfinite(barrier_growth))
            throw InvalidInput("BlackCoxFirm: the boundary must be > 0 (a firm with no covenant is MertonFirm) "
                               "and its growth finite");
    }

    Real BlackCoxFirm::survival_probability(Time T) const
    {
        validate();
        check_black_cox_horizon(T);
        if (taken_over(*this, T))
            return 0.0;
        return no_touch_above(*this, T, std::log(barrier));
    }

    Real BlackCoxFirm::default_probability(Time T) const
    {
        validate();
        check_black_cox_horizon(T);
        if (taken_over(*this, T))
            return 1.0;
        // Above max(D, C): not touched and repaid at T. With C >= D every
        // surviving path is repaid, and this is 1 - survival.
        return 1.0 - no_touch_above(*this, T, std::log(std::max(debt_face, barrier)));
    }

    Real BlackCoxFirm::equity_value(Time T) const
    {
        validate();
        check_black_cox_horizon(T);
        if (taken_over(*this, T))
            return 0.0;
        return reiner_rubinstein_barrier(equity_terms(*this, T));
    }

    Real BlackCoxFirm::equity_vol(Time T) const
    {
        const Real E = equity_value(T);
        if (!(E > 0.0))
            throw InvalidInput("BlackCoxFirm: no equity (the firm is at its boundary), no equity volatility");
        const PricingResult r = barrier_closed_form(equity_terms(*this, T), 0);
        const Real dE_dV = r.greeks.delta.value() * std::exp(barrier_growth * T);
        return dE_dV * asset_value * asset_vol / E;
    }

    Real BlackCoxFirm::debt_value(Time T) const
    {
        return asset_value - equity_value(T);
    }

    Real BlackCoxFirm::credit_spread(Time T) const
    {
        const Real ratio = debt_value(T) / (debt_face * std::exp(-rate * T));
        return -std::log1p(ratio - 1.0) / T;
    }

    BlackCoxFirm black_cox_covenant(Real V, Real sigma, Real D, Real r, Real ratio)
    {
        if (!(ratio > 0.0))
            throw InvalidInput("black_cox_covenant: the covenant ratio must be > 0");
        return BlackCoxFirm{V, sigma, D, r, ratio * D, r};
    }

    BlackCoxCalibration calibrate_black_cox(Real E, Real sigma_E, Real D, Real r, Real C, Real gamma, Time T)
    {
        if (!(E > 0.0) || !(sigma_E > 0.0) || !(D > 0.0))
            throw InvalidInput("calibrate_black_cox: equity value, equity vol and debt must be > 0");
        if (!(C > 0.0) || !std::isfinite(gamma))
            throw InvalidInput("calibrate_black_cox: the boundary must be > 0 and its growth finite");
        check_black_cox_horizon(T);

        // Merton's solution is the start: the covenant only lowers the
        // equity of a given firm, so its V is close and its σ_V a little low.
        const MertonCalibration start = calibrate_merton(E, sigma_E, D, r, T);
        Real V = start.firm.asset_value, sigma = start.firm.asset_vol;
        const Real growth = std::exp(gamma * T);
        // V e^{γT} > C: the assets must start above their boundary.
        if (V * growth <= C)
            V = 1.5 * C / growth;

        auto firm = [&](Real v, Real s)
        { return BlackCoxFirm{v, s, D, r, C, gamma}; };
        auto admissible = [&](Real v, Real s)
        { return v > 0.0 && s > 0.0 && v * growth > C; };
        auto residuals = [&](Real v, Real s, Real &f1, Real &f2)
        {
            const BlackCoxFirm f = firm(v, s);
            const Real Ev = f.equity_value(T);
            f1 = Ev - E;
            // σ_E E = (∂E/∂V) V σ_V; written as a product, it stays defined
            // where E_model is zero.
            f2 = Ev > 0.0 ? f.equity_vol(T) * Ev - sigma_E * E : -sigma_E * E;
        };
        auto relative = [&](Real f1, Real f2)
        { return std::max(std::fabs(f1) / E, std::fabs(f2) / (sigma_E * E)); };

        BlackCoxCalibration out;
        Real f1 = 0.0, f2 = 0.0;
        residuals(V, sigma, f1, f2);
        for (out.iterations = 0; out.iterations < 100; ++out.iterations)
        {
            if (relative(f1, f2) < 1e-12)
            {
                out.converged = true;
                break;
            }
            // Central differences, the step shrunk to stay admissible.
            Real hV = 1e-6 * V, hS = 1e-6 * sigma;
            while (!admissible(V - hV, sigma) && hV > 1e-14 * V)
                hV *= 0.5;
            Real a1 = 0.0, a2 = 0.0, b1 = 0.0, b2 = 0.0, c1 = 0.0, c2 = 0.0, d1 = 0.0, d2 = 0.0;
            residuals(V + hV, sigma, a1, a2);
            residuals(V - hV, sigma, b1, b2);
            residuals(V, sigma + hS, c1, c2);
            residuals(V, sigma - hS, d1, d2);
            const Real j11 = (a1 - b1) / (2.0 * hV), j21 = (a2 - b2) / (2.0 * hV);
            const Real j12 = (c1 - d1) / (2.0 * hS), j22 = (c2 - d2) / (2.0 * hS);
            const Real det = j11 * j22 - j12 * j21;
            if (!(std::fabs(det) > 0.0) || !std::isfinite(det))
                break;
            const Real dV = (j22 * f1 - j12 * f2) / det;
            const Real dS = (j11 * f2 - j21 * f1) / det;

            Real step = 1.0;
            const Real before = relative(f1, f2);
            bool moved = false;
            for (int k = 0; k < 40; ++k, step *= 0.5)
            {
                const Real V_new = V - step * dV, s_new = sigma - step * dS;
                if (!admissible(V_new, s_new))
                    continue;
                Real g1 = 0.0, g2 = 0.0;
                residuals(V_new, s_new, g1, g2);
                if (relative(g1, g2) < before)
                {
                    V = V_new;
                    sigma = s_new;
                    f1 = g1;
                    f2 = g2;
                    moved = true;
                    break;
                }
            }
            if (!moved)
                break; // no admissible step lowers the residual: the finite-difference floor
        }
        out.firm = firm(V, sigma);
        out.relative_residual = relative(f1, f2);
        out.converged = out.converged || out.relative_residual < 1e-10;
        return out;
    }

} // namespace quantModeling
