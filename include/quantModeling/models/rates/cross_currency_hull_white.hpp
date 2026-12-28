#ifndef MODELS_RATES_CROSS_CURRENCY_HULL_WHITE_HPP
#define MODELS_RATES_CROSS_CURRENCY_HULL_WHITE_HPP

#include "quantModeling/models/base.hpp"
#include "quantModeling/models/rates/hull_white_curve.hpp"
#include "quantModeling/models/rates/spot_volatility.hpp"

#include <array>
#include <string>
#include <vector>

namespace quantModeling
{

    /**
     * @brief Two currencies: a Hull-White short rate in each and a lognormal
     *        exchange rate, the three driven by correlated Brownian motions
     *        (blueprint/wp/23-xva.md §14.15, lot X10; Brigo & Mercurio 2006,
     *        §14.3; Piterbarg 2006).
     *
     * Under the domestic risk-neutral measure, with S the price of one unit
     * of foreign currency in domestic currency:
     *
     *   dx_d = (y_d(t) − a_d x_d) dt + σ_d dW_d
     *   dx_f = (y_f(t) − a_f x_f − ρ_fS σ_f σ_S) dt + σ_f dW_f
     *   dS/S = (r_d − r_f) dt + σ_S dW_S
     *
     * x = r − f(0, ·) in each currency, as in HullWhiteCurveModel. The term
     * −ρ_fS σ_f σ_S is the quanto drift: the foreign rate is seen from the
     * domestic measure.
     *
     * **What is simulated is not the spot.** Its drift is the difference of
     * two stochastic rates, whose integral would have to be simulated too.
     * The forward exchange rate to a date T*,
     *
     *   F(t, T*) = S(t) P_f(t, T*) / P_d(t, T*),
     *
     * is a martingale under the domestic T*-forward measure, with a
     * deterministic volatility:
     *
     *   dF/F = σ_S dW_S − σ_f G_f(t, T*) dW_f + σ_d G_d(t, T*) dW_d.
     *
     * The state (x_d, x_f, z), z = ln(F(t, T*) / F(0, T*)), is therefore
     * Gaussian and Markov under that measure: its transitions are exact,
     * and the spot is read back from it, both bonds being closed forms of
     * the rates' states. No time-discretisation error, as in the
     * one-currency engine (ADR-X1).
     *
     * σ_S is a number, or a known function of time constant by period
     * (SpotVolatility): every integral is then split where it changes, and
     * all of the above stays exact.
     */
    class CrossCurrencyHullWhiteModel final : public IModel
    {
      public:
        /// Instantaneous correlations of the three Brownian motions.
        struct Correlations
        {
            Real domestic_foreign = 0.0;
            Real domestic_fx = 0.0;
            Real foreign_fx = 0.0;
        };

        /**
         * @param spot          domestic units per unit of foreign currency.
         * @param fx_volatility σ_S, the volatility of the spot: a number,
         *        or one per period.
         * @throws InvalidInput unless spot > 0, σ_S > 0 and the correlation
         *         matrix is positive definite.
         */
        CrossCurrencyHullWhiteModel(HullWhiteCurveModel domestic, HullWhiteCurveModel foreign,
                                    Real spot, SpotVolatility fx_volatility, Correlations correlations);

        const HullWhiteCurveModel &domestic() const { return domestic_; }
        const HullWhiteCurveModel &foreign() const { return foreign_; }
        Real spot() const { return spot_; }
        /// σ_S when it is constant.
        /// @throws InvalidInput when it is not: a formula written for one
        ///         number has no meaning then.
        Real fx_volatility() const;
        const SpotVolatility &spot_volatility() const { return fx_volatility_; }
        const Correlations &correlations() const { return rho_; }

        /// F(0, T) = S(0) P_f(0, T) / P_d(0, T): covered interest parity.
        Real forward_fx(Time T) const;

        /// The spot at t from the state: F(0, T*) e^z P_d(t, T*) / P_f(t, T*).
        Real spot_at(Time t, Time numeraire_maturity, Real x_domestic, Real x_foreign, Real z) const;

        /**
         * @brief The Black volatility of an FX option expiring at T: the
         *        root of the average variance of F(·, T) over [0, T]. Above
         *        σ_S as soon as the rates move: the forward carries the
         *        volatility of both bonds. What σ_S is calibrated through.
         */
        Real fx_implied_volatility(Time T) const;

        /**
         * @brief The variance the forward exchange rate to T still has to
         *        accumulate from t: ∫_t^T σ_F(u; T)² du, deterministic. The
         *        Black variance of an option expiring at T seen from t, on
         *        every path — what makes that option a closed form of the
         *        state at each date of the exposure grid.
         * @throws InvalidInput unless 0 <= t <= T.
         */
        Real forward_variance(Time t, Time T) const;

        /**
         * @brief What paying the spot of a date late is worth: with the spot
         *        read at `fixing` and paid at `payment`,
         *
         *   E_t^{payment}[S(fixing)] = F(t, fixing) exp(C(t)),
         *   C(t) = −∫_t^fixing σ_d (G_d(u, payment) − G_d(u, fixing))
         *            (ρ_dS σ_S − ρ_df σ_f G_f(u, fixing) + σ_d G_d(u, fixing)) du:
         *
         * F(·, fixing) is a martingale under the forward measure of
         * `fixing`, and C is its covariance with the density of the one of
         * `payment` (Girsanov). Deterministic; 0 when the two dates are one.
         * @throws InvalidInput unless 0 <= t <= fixing <= payment.
         */
        Real late_payment_convexity(Time t, Time fixing, Time payment) const;

        /**
         * @brief The exact Gaussian transition of (x_d, x_f, z) from s to t
         *        under the domestic T*-forward measure:
         *
         *   x_d(t) = decay[0] x_d(s) + drift[0] + ξ_0
         *   x_f(t) = decay[1] x_f(s) + drift[1] + ξ_1
         *   z(t)   =            z(s) + drift[2] + ξ_2
         *
         * ξ = L Z, Z three independent standard normals, L lower triangular
         * (`cholesky`, row by row). The first row is the one-currency
         * model's own transition: the domestic rate moves exactly as it does
         * alone.
         */
        struct Transition
        {
            std::array<Real, 2> decay;
            std::array<Real, 3> drift;
            std::array<std::array<Real, 3>, 3> cholesky;
        };
        Transition transition(Time s, Time t, Time numeraire_maturity) const;

        std::string model_name() const noexcept override { return "CrossCurrencyHullWhiteModel"; }

      private:
        /// σ_F(u)² for the forward to T, where the spot has the volatility
        /// `s`: the squared norm of its volatility.
        Real forward_variance_rate(Time u, Time T, Real s) const;
        /// ∫_from^to σ_F(u; T)² du, split where σ_S changes.
        Real forward_variance_between(Time from, Time to, Time T) const;

        HullWhiteCurveModel domestic_;
        HullWhiteCurveModel foreign_;
        Real spot_;
        SpotVolatility fx_volatility_;
        Correlations rho_;
    };

    /**
     * @brief The spot volatility σ_S for which the model's Black volatility
     *        at `expiry` is the market's (fx_implied_volatility). The Black
     *        variance is a quadratic in σ_S — σ_S² T, a cross term through
     *        the correlations of the spot with each rate, and what the two
     *        bonds add — solved exactly.
     *
     * Only the mean reversions and volatilities of the two rate models are
     * read, not their curves.
     *
     * @throws InvalidInput when no positive σ_S gives that volatility: the
     *         rates alone already move the forward more than the market
     *         says.
     */
    Real calibrated_fx_volatility(const HullWhiteCurveModel &domestic, const HullWhiteCurveModel &foreign,
                                  const CrossCurrencyHullWhiteModel::Correlations &correlations,
                                  Time expiry, Real market_volatility);

    /// An at-the-money option quote: the Black volatility of the forward to
    /// `expiry`.
    struct SpotVolatilityQuote
    {
        Time expiry;
        Real volatility;
    };

    struct SpotVolatilityFit
    {
        /// One period per quote fitted, ending at its expiry.
        SpotVolatility volatility;
        /// The quotes it reprices.
        std::vector<SpotVolatilityQuote> fitted;
        /// A quote no volatility of the spot reprices, given the quotes
        /// before it: from the expiry before to its own, the forward would
        /// have to gain a variance the two rates alone exceed.
        struct LeftOut
        {
            SpotVolatilityQuote quote;
            /// The lowest market volatility this expiry could have had.
            Real lowest;
        };
        std::vector<LeftOut> left_out;
    };

    /**
     * @brief σ_S constant by period, fitted expiry by expiry: on
     *        (T_{i-1}, T_i] it is what gives the option of T_i its market
     *        volatility, those of the earlier periods being known.
     *
     * The Black variance of T_i is that of the forward **to T_i**, whose
     * bonds are not those of the forward to T_{i-1}: the part accumulated
     * until T_{i-1} is integrated again for it. What the last period adds is
     * a quadratic in its σ_S, solved exactly. One quote gives
     * calibrated_fx_volatility(), to the bit.
     *
     * A quote that would need a period without a positive σ_S is not
     * clipped: it is left out and reported, and the next period starts at
     * the last expiry fitted.
     *
     * @param quotes by increasing expiry.
     * @throws InvalidInput on quotes that are not volatilities or not in
     *         order, or when none can be fitted.
     */
    SpotVolatilityFit fit_spot_volatility(const HullWhiteCurveModel &domestic,
                                          const HullWhiteCurveModel &foreign,
                                          const CrossCurrencyHullWhiteModel::Correlations &correlations,
                                          const std::vector<SpotVolatilityQuote> &quotes);

    /// The same when every quote must be repriced.
    /// @throws InvalidInput naming the first expiry that cannot be.
    SpotVolatility calibrated_spot_volatility(const HullWhiteCurveModel &domestic,
                                              const HullWhiteCurveModel &foreign,
                                              const CrossCurrencyHullWhiteModel::Correlations &correlations,
                                              const std::vector<SpotVolatilityQuote> &quotes);

    /**
     * @brief An asset that pays a known continuous yield, seen as a foreign
     *        currency (blueprint/wp/23-xva.md §14.16, lot X14): its price is
     *        the "exchange rate", its yield the "foreign rate". Holding the
     *        asset is holding that currency, and the forward price is
     *        covered interest parity, S e^{-qT} / P_d(0, T).
     *
     * The yield does not move: the foreign rate's volatility is set to
     * kDeterministicRateVolatility, small enough to change no digit that is
     * printed, because the rate model takes σ > 0. What is left is a
     * lognormal asset under a Hull-White rate, correlated with it.
     *
     * @param rate_asset_correlation correlation of the domestic rate's and
     *        the asset's Brownian motions.
     */
    CrossCurrencyHullWhiteModel make_asset_model(HullWhiteCurveModel domestic, Real spot,
                                                 Real dividend_yield, SpotVolatility volatility,
                                                 Real rate_asset_correlation);

    /// σ of the rate that stands for a known yield (make_asset_model).
    inline constexpr Real kDeterministicRateVolatility = 1e-10;

} // namespace quantModeling

#endif
