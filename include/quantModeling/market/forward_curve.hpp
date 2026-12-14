#ifndef MARKET_FORWARD_CURVE_HPP
#define MARKET_FORWARD_CURVE_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/discount_curve.hpp"

#include <cstddef>
#include <utility>
#include <vector>

namespace quantModeling
{

    /**
     * @brief An equity forward curve: the spot, a discount curve and the
     *        forward F(t) on pillars (blueprint/wp/32-forward-curve.md).
     *
     * The one object every equity model reads for its carry and its
     * discounting, in place of a scalar rate and dividend yield.
     *
     *   y(t) = ln F(t) / S0, linear in t between pillars, from y(0) = 0 to
     *          the first pillar (a piecewise-constant carry rate), and the
     *          last segment's carry rate held flat past the last pillar.
     *   carry(t1, t2) = y(t2) − y(t1)              = ln F(t2) / F(t1)
     *   rate(t1, t2)  = ln DF(t1) − ln DF(t2)      (the integrated short rate)
     *   dividend(t1, t2) = rate − carry            (the integrated dividend
     *                                               yield, repo included)
     *
     * A discrete dividend is a jump in F: two pillars a short time apart
     * around the ex-date. The last two pillars must not be such a pair, since
     * their carry rate is extrapolated past the last one.
     *
     * The flat curve, built with flat(), keeps (r, q) and evaluates the same
     * expressions the models use with scalars: forward(t) = S0 e^{(r − q) t},
     * discount(t) = e^{−r t}, carry(t1, t2) = (r − q)(t2 − t1). A model may
     * keep its scalar path when is_flat(), which is how today's prices stay
     * bit for bit.
     */
    class ForwardCurve
    {
      public:
        /// The flat curve of a scalar rate and dividend yield.
        static ForwardCurve flat(Real spot, Real rate, Real dividend);

        /// Forwards on their own pillars, discounting on any curve.
        ForwardCurve(Real spot, DiscountCurve discount, std::vector<Time> times,
                     std::vector<Real> forwards);

        /// Forwards and discount factors on the same pillars (the market's
        /// expiries): the discount curve is log-linear between them with a
        /// flat forward rate outside, like the forwards.
        static ForwardCurve from_pillars(Real spot, std::vector<Time> times, std::vector<Real> forwards,
                                         std::vector<Real> discount_factors);

        Real spot() const { return spot_; }
        Real forward(Time t) const;
        Real discount(Time t) const { return discount_.discount(t); }

        /// ln F(t) / S0.
        Real log_forward(Time t) const;
        /// ln F(t2) / F(t1).
        Real carry(Time t1, Time t2) const;
        /// ln DF(t1) / DF(t2).
        Real rate(Time t1, Time t2) const;
        /// rate(t1, t2) − carry(t1, t2).
        Real dividend(Time t1, Time t2) const;

        /// The curve under parallel shifts of its rate and its dividend
        /// yield: DF(t) e^{−dr t} and F(t) e^{(dr − dq) t}, exact on the
        /// pillars and in a flat-forward extrapolation (a discount curve
        /// that holds its discount factor flat past its pillars shifts
        /// there by e^{−dr t_n} only). What a bumped rho is computed on.
        ForwardCurve shifted(Real rate_shift, Real dividend_shift) const;

        /**
         * @brief The same shifts with the cash dividends' amounts held fixed
         *        (#618), the desk's convention for rho: a curve built by
         *        cash_dividend_forward_curve is rebuilt at the shifted rate
         *        and dividend yield, the same ex-dates and amounts, so that
         *        F(t) = e^{(mu + dmu) t} (S0 - sum_{t_i <= t} D_i e^{-(mu + dmu) t_i})
         *        with mu = r - q and dmu = dr - dq. Any other curve has no
         *        cash amounts to hold: shifted().
         */
        ForwardCurve shifted_fixed_cash(Real rate_shift, Real dividend_shift) const;

        /**
         * @brief d ln F(t) / d mu at dmu = 0 under shifted_fixed_cash, for a
         *        shift dmu of the carry rate mu = r - q (dr or -dq): t for a
         *        curve without cash dividends, and on a cash-dividend curve
         *        t + sum_{t_i <= t} t_i D_i e^{-mu t_i} / (S0 - sum_{t_i <= t}
         *        D_i e^{-mu t_i}) on the pillars, interpolated between them
         *        and extrapolated as log_forward() is, so that it is the
         *        exact derivative of the curve's own forward(t). What a PDE
         *        adjoint's rho books on each use of a forward.
         */
        Real carry_sensitivity(Time t) const;

        /// Whether the curve holds cash dividends (cash_dividend_forward_curve
        /// with at least one ex-date).
        bool has_cash_dividends() const { return !cash_times_.empty(); }

        bool is_flat() const { return flat_; }
        /// The scalars of a flat curve (zero otherwise).
        Real flat_rate() const { return flat_rate_; }
        Real flat_dividend() const { return flat_dividend_; }

        const DiscountCurve &discount_curve() const { return discount_; }
        /// The forward pillars (empty for a flat curve).
        const std::vector<Time> &pillar_times() const { return times_; }
        /// ln F(t_i) / S0 on the pillars.
        const std::vector<Real> &pillar_log_forwards() const { return log_fwd_; }

        /// log_forward(t) as a linear combination of the pillars' log
        /// forwards, Σ weight · y(t_index), extrapolation included (empty for
        /// t ≤ 0 or a flat curve). What the risks per forward pillar need
        /// (WP 32 F3), as DiscountCurve::log_discount_weights does for rho.
        void log_forward_weights(Time t, std::vector<std::pair<std::size_t, Real>> &weights) const;

      private:
        ForwardCurve(Real spot, Real rate, Real dividend);

        Real spot_ = 0.0;
        DiscountCurve discount_;
        std::vector<Time> times_;
        std::vector<Real> log_fwd_;
        bool flat_ = false;
        Real flat_rate_ = 0.0;
        Real flat_dividend_ = 0.0;
        // What cash_dividend_forward_curve built the curve from (#618): the
        // flat rate and dividend yield, the ex-dates and amounts, the
        // horizon, and d ln F / d mu on each pillar. Empty otherwise.
        Real cash_rate_ = 0.0;
        Real cash_dividend_ = 0.0;
        std::vector<Time> cash_times_;
        std::vector<Real> cash_amounts_;
        Time cash_horizon_ = 0.0;
        std::vector<Real> carry_sens_;

        friend ForwardCurve cash_dividend_forward_curve(Real spot, Real rate, Real dividend,
                                                        const std::vector<Time> &times,
                                                        const std::vector<Real> &amounts, Time horizon);
    };

    /// The gap between a cash dividend's two pillars (years, about a third
    /// of a second): short enough that the carry over it is below 1e-9 of
    /// the forward, far shorter than the PDE's jump threshold.
    inline constexpr Time kCashDividendGap = 1e-8;

    /**
     * @brief The forward curve of a flat rate and dividend yield with cash
     *        dividends (#566): F(t) = e^{(r - q) t} (S0 - sum_{t_i <= t}
     *        D_i e^{-(r - q) t_i}), each ex-date a jump of the forward, two
     *        pillars kCashDividendGap apart (the first, at t_i, cum
     *        dividend), and a last pillar a year past `horizon` and the last
     *        ex-date so that the carry extrapolates flat. Discounting is the
     *        flat rate. Exact between the pillars: ln F is linear there.
     *
     * @param times    ex-dates in years, > 0 and strictly increasing, at least
     *                 two gaps apart.
     * @param amounts  the cash amounts, >= 0; the forward must stay > 0.
     */
    ForwardCurve cash_dividend_forward_curve(Real spot, Real rate, Real dividend, const std::vector<Time> &times,
                                             const std::vector<Real> &amounts, Time horizon);

} // namespace quantModeling

#endif
