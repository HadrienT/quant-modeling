#ifndef QM_MARKET_FX_CONVENTIONS_HPP
#define QM_MARKET_FX_CONVENTIONS_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/sabr.hpp"

#include <functional>

namespace quantModeling
{

    /**
     * @file fx_conventions.hpp
     * @brief The conventions FX volatilities are quoted in (issue #524):
     *        delta types, at-the-money conventions, strikes from deltas and
     *        the market strangle / risk reversal to smile construction.
     *
     * Sources:
     * - Reiswich and Wystup 2010, "A guide to FX options quoting
     *   conventions", equations (10)-(17) (the four deltas), Exhibit 6 (the
     *   delta-neutral strikes) and Exhibit 7 (the premium-adjusted call
     *   delta's maximum);
     * - Clark 2011, "Foreign Exchange Option Pricing", sections 3.2 (deltas),
     *   3.5 (at the money), 3.6 (market strangle) and 3.7 (smile strangle and
     *   risk reversal: the calibration conditions (3.12), (3.13), (3.15));
     * - Reiswich and Wystup 2012, "FX volatility smile construction",
     *   section 3 (the simplified parabolic smile, in delta space).
     *
     * Conventions: the spot S is in domestic units per unit of foreign
     * currency, r_d and r_f are continuously compounded, prices are domestic
     * per unit of foreign notional (Garman-Kohlhagen on the forward
     * f = S e^{(r_d - r_f) tau}). Deltas are those of a call (> 0) or a put
     * (< 0), never their absolute value.
     */

    enum class FxDeltaType
    {
        SpotPips,              ///< e^{-r_f tau} phi N(phi d+): dV/dS
        ForwardPips,           ///< phi N(phi d+): dV/df in forward units
        SpotPremiumAdjusted,   ///< e^{-r_f tau} phi (K / f) N(phi d-): spot pips delta less V / S
        ForwardPremiumAdjusted ///< phi (K / f) N(phi d-)
    };

    enum class FxAtmConvention
    {
        Forward,          ///< ATMF: K = f
        DeltaNeutral,     ///< the straddle of zero delta of the quote's type: f e^{+s^2 tau / 2} (pips) or f e^{-s^2 tau / 2} (premium-adjusted)
        DeltaNeutralPips, ///< f e^{+s^2 tau / 2} whatever the delta type: what Reiswich-Wystup 2012 calibrate USDJPY with (their Table 4)
    };

    /// One FX market for one expiry.
    struct FxMarket
    {
        Real spot;
        Real rate_domestic;
        Real rate_foreign;
        Time maturity;

        Real df_domestic() const;
        Real df_foreign() const;
        /// Covered interest parity: f = S e^{-r_f tau} / e^{-r_d tau}.
        Real forward() const;
    };

    bool is_premium_adjusted(FxDeltaType type) noexcept;
    bool is_spot_delta(FxDeltaType type) noexcept;

    /// Garman-Kohlhagen price, domestic per unit of foreign notional.
    Real fx_vanilla_price(const FxMarket &m, Real strike, Real vol, bool is_call);

    /// The delta of the given type of a call or a put.
    Real fx_delta(const FxMarket &m, FxDeltaType type, Real strike, Real vol, bool is_call);

    /**
     * The strike whose delta of the given type is `delta` at the volatility
     * `vol` (a call delta > 0, a put delta < 0).
     *
     * Pips deltas: closed form, inverting N. Premium-adjusted: no closed
     * form; the put delta is monotone in the strike, the call delta is not
     * (it rises from 0 to a maximum, then falls), and the strike returned is
     * the one right of the maximum, the side the market uses (Reiswich-
     * Wystup 2010, Exhibit 7). A premium-adjusted call delta above that
     * maximum has no strike: InvalidInput.
     */
    Real fx_strike_from_delta(const FxMarket &m, FxDeltaType type, Real delta, Real vol, bool is_call);

    /// The strike at which the premium-adjusted call delta (spot or
    /// forward: the same strike) is largest, at `vol`.
    Real fx_premium_adjusted_call_max_strike(const FxMarket &m, Real vol);

    /// The at-the-money strike of a convention at the ATM volatility; the
    /// delta type matters for DeltaNeutral only.
    Real fx_atm_strike(const FxMarket &m, FxAtmConvention atm, FxDeltaType type, Real atm_vol);

    /**
     * The strike where the delta of the given type, computed with the smile's
     * own volatility at that strike, is `delta` (Clark 2011 equation (3.14)):
     * the fixed point K = strike_from_delta(delta, vol(K)), started at the
     * volatility of the forward. It converges when the smile is not so steep
     * that a change of vol moves the strike further than it came; otherwise
     * InvalidInput.
     */
    Real fx_smile_strike_from_delta(const FxMarket &m, FxDeltaType type, Real delta,
                                    const std::function<Real(Real)> &vol, bool is_call);

    /// One expiry's quotes: ATM volatility, risk reversal and broker (quoted)
    /// strangle at one delta, with the pair's delta and ATM conventions.
    struct FxSmileQuote
    {
        Real atm_vol;
        Real risk_reversal;   ///< sigma_call - sigma_put at +-delta, on the smile
        Real broker_strangle; ///< sigma_25-S-Q: the market strangle is priced at atm_vol + this
        Real delta = 0.25;
        FxDeltaType delta_type = FxDeltaType::SpotPips;
        FxAtmConvention atm = FxAtmConvention::DeltaNeutral;
    };

    /// The market (broker) strangle: one volatility, the strikes of delta
    /// +-delta at that volatility, and the price of the pair (Reiswich-Wystup
    /// 2012 equations (4)-(8), Clark 2011 (3.9)-(3.10)).
    struct FxMarketStrangle
    {
        Real vol;
        Real call_strike;
        Real put_strike;
        Real price;
    };

    FxMarketStrangle fx_market_strangle(const FxMarket &m, const FxSmileQuote &q);

    /// What a calibrated smile gives back at the quoted points.
    struct FxSmileReport
    {
        Real atm_strike = 0.0;
        Real call_strike = 0.0; ///< smile strike of delta +delta (equation (3.14))
        Real put_strike = 0.0;  ///< smile strike of delta -delta
        Real call_vol = 0.0;
        Real put_vol = 0.0;
        Real smile_strangle = 0.0; ///< (call_vol + put_vol) / 2 - atm_vol (Clark (3.16))
        FxMarketStrangle market_strangle{};
        Real market_strangle_smile_price = 0.0; ///< the market strangle's strikes at the smile's vols
        /// Largest of |vol(K_ATM) - atm_vol|, |call_vol - put_vol - RR| and
        /// the strangle price error over the strangle's vega: vol units.
        Real max_residual = 0.0;
        int iterations = 0;
    };

    /**
     * Reiswich-Wystup 2012's simplified parabolic smile, a parabola in the
     * call delta of the quote's type centred on the ATM delta:
     *
     *   sigma(D) = atm_vol + c1 (D - D_ATM) + c2 (D - D_ATM)^2,
     *
     * with c1, c2 chosen so that the call of delta +delta has vol
     * atm_vol + RR / 2 + smile_strangle and the put of delta -delta (call
     * delta a - delta, a the call-put delta gap at that put's strike)
     * atm_vol - RR / 2 + smile_strangle: ATM and risk reversal hold by
     * construction, the smile strangle is the one free parameter.
     */
    class FxParabolicSmile
    {
      public:
        FxParabolicSmile(const FxMarket &m, const FxSmileQuote &q, Real smile_strangle);

        Real vol_at_call_delta(Real call_delta) const;
        /// sigma(K): the fixed point sigma = sigma(D_call(K, sigma)), found
        /// by bisection; InvalidInput when the parabola has no positive one.
        Real vol(Real strike) const;

        Real smile_strangle() const { return sigma_s_; }
        Real atm_delta() const { return delta_atm_; }
        Real a() const { return a_; }
        Real c1() const { return c1_; }
        Real c2() const { return c2_; }

      private:
        FxMarket m_;
        FxSmileQuote q_;
        Real sigma_s_;
        Real delta_atm_ = 0.0;
        Real a_ = 0.0;
        Real c1_ = 0.0;
        Real c2_ = 0.0;
    };

    struct FxParabolicCalibration
    {
        FxParabolicSmile smile;
        FxSmileReport report;
    };

    /// The smile strangle for which the parabolic smile prices the market
    /// strangle at its market price (Reiswich-Wystup 2012, condition (9)).
    FxParabolicCalibration calibrate_fx_parabolic_smile(const FxMarket &m, const FxSmileQuote &q);

    struct FxSabrCalibration
    {
        SABRParams params; ///< beta = 1
        FxSmileReport report;
    };

    /**
     * Clark 2011 section 3.7 with Hagan's lognormal SABR (beta = 1, his
     * section 3.10.1) as the smile: alpha, rho, nu solve the three
     * conditions (3.12) ATM, (3.13) market strangle and (3.15) risk
     * reversal, by Newton's method on a finite-difference Jacobian.
     * InvalidInput if it does not converge.
     */
    FxSabrCalibration calibrate_fx_sabr_smile(const FxMarket &m, const FxSmileQuote &q);

} // namespace quantModeling

#endif // QM_MARKET_FX_CONVENTIONS_HPP
