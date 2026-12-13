#ifndef MODELS_CREDIT_MERTON_STRUCTURAL_HPP
#define MODELS_CREDIT_MERTON_STRUCTURAL_HPP

#include "quantModeling/core/types.hpp"

namespace quantModeling
{

    /**
     * @brief Merton's (1974) structural model of a firm: assets V follow a
     *        geometric Brownian motion with volatility σ_V, the firm owes a
     *        single zero-coupon debt of face D at T, and defaults at T if
     *        V_T < D. Equity is then a call on the assets struck at D, and
     *        the debt is riskless debt minus a put.
     *
     * Everything here is risk-neutral (drift r): the default probability is
     * the Q-probability that prices the debt, not the real-world one Moody's
     * KMV maps to an "expected default frequency" (Crosbie & Bohn 2003).
     *
     * Known limitation, and the reason it is shown next to market spreads
     * rather than instead of them: with a continuous asset path and default
     * only at T, short-dated spreads tend to zero, far below observed ones
     * (Jones, Mason & Rosenfeld 1984; Eom, Helwege & Huang 2004).
     */
    struct MertonFirm
    {
        Real asset_value; ///< V_0
        Real asset_vol;   ///< σ_V, annualised
        Real debt_face;   ///< D, the default point
        Real rate;        ///< continuously compounded riskless rate

        void validate() const;

        /// d2 = (ln(V/D) + (r - σ²/2) T) / (σ √T): the distance to default,
        /// in standard deviations of ln V_T.
        Real distance_to_default(Time T) const;
        /// Q(V_T < D) = N(-d2).
        Real default_probability(Time T) const;
        /// E = V N(d1) - D e^{-rT} N(d2).
        Real equity_value(Time T) const;
        /// σ_E = N(d1) V σ_V / E (Itô on E(V)).
        Real equity_vol(Time T) const;
        /// B = V N(-d1) + D e^{-rT} N(d2) = V - E.
        Real debt_value(Time T) const;
        /// -ln(B / (D e^{-rT})) / T: the yield spread of the risky debt.
        Real credit_spread(Time T) const;
        /// E_Q[V_T | V_T < D] / D = V e^{rT} N(-d1) / (D N(-d2)): the
        /// recovery rate on default that the model implies.
        Real expected_recovery(Time T) const;
    };

    struct MertonCalibration
    {
        MertonFirm firm;
        int iterations = 0;
        bool converged = false;
        /// max(|E_model - E| / E, |σ_E model - σ_E| / σ_E) at the solution.
        Real relative_residual = 0.0;
    };

    /**
     * @brief Recover the unobservable (V_0, σ_V) from the observable equity
     *        value E and equity volatility σ_E — the two equations
     *          E = C(V, σ_V; D, r, T),   σ_E E = N(d1) V σ_V
     *        solved jointly by Newton's method with an analytic Jacobian and
     *        a step that keeps V and σ_V positive (Jones, Mason & Rosenfeld
     *        1984; Crosbie & Bohn 2003). Start: V = E + D e^{-rT},
     *        σ_V = σ_E E / V.
     *
     * @param horizon the debt maturity T of the calibration (1 year is the
     *        KMV convention).
     * @throws InvalidInput on non-positive inputs.
     */
    MertonCalibration calibrate_merton(Real equity_value, Real equity_vol, Real debt_face,
                                       Real rate, Time horizon = 1.0);

    /**
     * @brief Black & Cox's (1976) structural model: Merton's firm with a
     *        safety covenant. The bondholders take the firm over the first
     *        time its assets touch the boundary C e^{-γ (T - t)}, and at T the
     *        firm defaults if V_T < D. Default is a first passage: short-dated
     *        spreads no longer vanish, which is Merton's known bias.
     *
     * Assets follow dV = r V dt + σ_V V dW under Q, with no payout (a = 0 in
     * Black-Cox's notation), and default costs nothing: at the takeover the
     * bondholders receive the firm, worth the boundary. Equity is then a
     * down-and-out call on the assets, and the debt is V - E.
     *
     * Priced by the Reiner-Rubinstein closed form (engines/analytic/barrier.hpp)
     * through X_t = V_t e^{γ (T - t)}: in X the boundary is flat at C and X
     * has carry r - γ, a dividend yield γ (issue #530; checked against the
     * method-of-images oracle of tests/support/credit_oracle.hpp).
     *
     * Black-Cox section III's boundary, C = ρ D and γ = r (black_cox_covenant),
     * is ρ times the riskless value of the debt: a takeover leaves the
     * bondholders ρ of it. A boundary touched at time 0 (V e^{γT} <= C) is a
     * firm already taken over: no equity, debt V, survival 0.
     */
    struct BlackCoxFirm
    {
        Real asset_value;    ///< V_0
        Real asset_vol;      ///< σ_V, annualised
        Real debt_face;      ///< D, owed at T
        Real rate;           ///< continuously compounded riskless rate
        Real barrier;        ///< C, the boundary's level at T
        Real barrier_growth; ///< γ: the boundary is C e^{-γ (T - t)}

        void validate() const;

        /// Black-Cox eq. (7): Q(the boundary is not touched before T).
        Real survival_probability(Time T) const;
        /// 1 - Q(not touched before T and V_T >= D): default by the
        /// covenant or at maturity.
        Real default_probability(Time T) const;
        /// The down-and-out call on X struck at D, barrier C, carry r - γ.
        Real equity_value(Time T) const;
        /// σ_E = (∂E/∂V) V σ_V / E (Itô on E(V)); ∂E/∂V is the closed form's
        /// delta in X times e^{γT}.
        Real equity_vol(Time T) const;
        /// B = V - E.
        Real debt_value(Time T) const;
        /// -ln(B / (D e^{-rT})) / T. Negative when a flat boundary above
        /// D e^{-r(T - t)} hands the bondholders more than their claim.
        Real credit_spread(Time T) const;
    };

    /// Black-Cox section III's covenant: the boundary ratio × D e^{-r (T - t)}
    /// (C = ratio × D, γ = r), so a takeover recovers `ratio` of the debt's
    /// riskless value.
    BlackCoxFirm black_cox_covenant(Real asset_value, Real asset_vol, Real debt_face, Real rate, Real ratio);

    struct BlackCoxCalibration
    {
        BlackCoxFirm firm;
        int iterations = 0;
        bool converged = false;
        /// max(|E_model - E| / E, |σ_E model - σ_E| / σ_E) at the solution.
        Real relative_residual = 0.0;
    };

    /**
     * @brief (V_0, σ_V) of a Black-Cox firm from the observed equity value
     *        and equity volatility, as calibrate_merton does for Merton:
     *        E = E_BC(V, σ_V) and σ_E E = (∂E/∂V) V σ_V, by Newton's method
     *        from Merton's solution, the Jacobian by central differences, a
     *        step halved until it keeps σ_V > 0, the boundary below the
     *        assets and lowers the residual.
     *
     * The boundary is the covenant's (`barrier`, `barrier_growth`), fixed in
     * money terms while V moves: black_cox_covenant's C = ρ D does not
     * depend on V.
     *
     * @throws InvalidInput on non-positive inputs or a negative boundary.
     */
    BlackCoxCalibration calibrate_black_cox(Real equity_value, Real equity_vol, Real debt_face, Real rate,
                                            Real barrier, Real barrier_growth, Time horizon = 1.0);

} // namespace quantModeling

#endif
