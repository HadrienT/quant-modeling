#ifndef MODELS_RATES_SMILE_MAP_HPP
#define MODELS_RATES_SMILE_MAP_HPP

#include "quantModeling/core/types.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

namespace quantModeling
{

    /// The market's smile at one strike, for one expiry.
    struct SmileQuote
    {
        Real strike;
        Real volatility; ///< Black, of the forward to the expiry
        Real skew;       ///< its derivative to the strike
    };

    /**
     * @brief Quotes read off a smile, for a SmileMap: strikes a quarter of a
     *        standard deviation apart around the forward, further apart in
     *        the wings, as far as the market's law has mass.
     * @param volatility the Black volatility at a strike.
     */
    std::vector<SmileQuote> sample_smile(const std::function<Real(Real)> &volatility, Real forward, Time expiry);

    /**
     * @brief The share the options of one expiry T are written on, as a
     *        function of the lognormal share a model simulates, so that every
     *        option of that expiry is worth its own implied volatility
     *        (blueprint/wp/23-xva.md, the smile between options, #173).
     *
     * A lognormal share S reprices one strike. Let G be the increasing
     * function that sends each quantile of S(T) to the same quantile of the
     * market's law at T, which the smile gives (Breeden & Litzenberger 1978):
     * G(S(T)) has the market's law, so E[(G(S(T)) - K)^+] is the market's
     * price at **every** K. It is the functional of a Markov-functional model
     * (Hunt, Kennedy & Pelsser 2000), the driver being the simulated share.
     *
     * **An option on G(S(T)) is a strip of options on S(T)**: G is linear by
     * piece, a payoff on it too, so its value at any date of any path is a sum
     * of Black prices at the model's own volatility. It is a conditional
     * expectation under the model: its discounted value is a martingale, two
     * options of one expiry keep the bounds of their payoffs on every path,
     * and call - put = forward.
     *
     * Before T the share seen by these options is the one their forward gives,
     * E[G(S(T)) | F_t] P_d(t, T) / P_f(t, T): expected_forward(). Two expiries
     * see two shares, equal today and close afterwards, not equal.
     *
     * G is kept as a function of S / F(0, T) in units of F(0, T): when the
     * forward moves, the smile moves with it, at fixed moneyness. When the
     * model's own volatility moves, every implied volatility moves in the same
     * proportion, and G with them: at() is the map then, Value::level the
     * derivative. (Holding G instead moves the implied volatilities by 1.05 to
     * 1.15 times as much on an index-like smile, up to 1.7 on a steep one.)
     */
    class SmileMap
    {
      public:
        /**
         * @param quotes    by increasing strike (sample_smile).
         * @param forward   F(0, T) in the model.
         * @param deviation the standard deviation of ln S(T) in the model.
         * @throws InvalidInput on fewer than five quotes, on quotes that are
         *         not volatilities, or when the market's probabilities do not
         *         decrease with the strike: a butterfly arbitrage. Beyond two
         *         standard deviations the wing is cut there instead, and what
         *         lies further is extrapolated: range() says where. Also when
         *         the points do not give the forward back, to 1 %.
         */
        SmileMap(const std::vector<SmileQuote> &quotes, Real forward, Time expiry, Real deviation);

        Time expiry() const { return expiry_; }

        /// The strikes, over F(0, T), between which the quotes were followed.
        /// Beyond them the map is linear, whatever the quotes said there.
        struct Range
        {
            Real low, high;
            /// Whether an arbitrage cut the quotes there.
            bool cut_low, cut_high;
        };
        const Range &range() const { return range_; }

        /// The standard deviation of ln S(T) in the model G was made for.
        Real deviation() const { return deviation_; }
        /// The map when that deviation is another: the quotes' volatilities
        /// have moved in proportion.
        /// @throws InvalidInput as the constructor: a rough smile accepted at
        /// one level can be refused at another.
        SmileMap at(Real deviation) const;

        /// A value and its derivatives to what it is read from.
        struct Value
        {
            Real value;
            Real forward;       ///< to F(t, T)
            Real deviation;     ///< to the deviation left
            Real forward_today; ///< to F(0, T), at a fixed F(t, T)
            Real level;         ///< to ln deviation(), all the rest fixed
        };

        /// Undiscounted, seen from t: E[(±(G - K))^+] given the simulated
        /// forward F(t, T) and the deviation it still has to accumulate, which
        /// may be 0 (the payoff at T).
        Value option(Real forward, Real deviation, Real forward_today, Real strike, bool call) const;
        /// E[G], the forward of the share these options are written on.
        Value expected_forward(Real forward, Real deviation, Real forward_today) const;

        /// G^{-1}(K): the simulated share at which a payoff struck at K
        /// changes side, what a digital is struck at. Can be <= 0 for a
        /// strike the share is never under.
        Real simulated_strike(Real strike, Real forward_today) const;

        std::size_t pieces() const { return g_.slope.size(); }

      private:
        /// The piece whose range holds y, and the x sent to y.
        struct Kink
        {
            std::size_t piece;
            Real x;
        };
        Kink kink(Real y) const;

        /// A quote, its strike over the forward and its deviation at T.
        struct Point
        {
            Real strike, deviation, skew;
            /// Where the market's law puts the strike, for volatilities `level`
            /// times the quoted ones; not a number when it gives no probability.
            Real quantile(Real level) const;
        };
        /// G(x[i]) = y[i], both over F(0, T); slope[i] is that of the piece
        /// below x[i], intercept[i] its value at 0; the last one is above
        /// all the points. The mean of G is the forward.
        struct Pieces
        {
            std::vector<Real> x, log_x, y, slope, intercept;
        };
        /// For volatilities and a deviation `level` times those given.
        Pieces fit(Real level) const;
        /// The pieces of the points kept, and how they move with the level.
        void set_pieces();

        Time expiry_;
        Real deviation_;
        Range range_{};
        std::vector<Point> points_;
        Pieces g_;
        /// The derivatives of slope and intercept to the level.
        std::vector<Real> slope_moves_, intercept_moves_;
    };

    /// `map` for a model of this deviation: itself, or SmileMap::at().
    std::shared_ptr<const SmileMap> smile_under(const std::shared_ptr<const SmileMap> &map, Real deviation);

    /**
     * @brief A function of a forward read off a SmileMap at one date, kept as a
     *        cubic on an even grid of ln F: what makes a strip of forty options
     *        cost one on every path.
     *
     * The strip is smooth on the scale of the deviation left, v: with eight
     * points per v the interpolation is within 1e-5 F v of it for an ordinary
     * smile. Off the grid,
     * and where v is so small that the grid would be long, it is evaluated
     * directly.
     */
    class SmileCurve
    {
      public:
        using Function = std::function<SmileMap::Value(Real forward)>;

        /// @param width ln F stays within it of ln(centre) on nearly every path.
        SmileCurve(Function f, Real centre, Real width, Real deviation);

        Real operator()(Real forward) const;

      private:
        Function f_;
        Real first_ = 0.0, step_ = 1.0;
        /// The value and its derivative to ln F times the step, per point.
        std::vector<Real> value_, slope_;
    };

} // namespace quantModeling

#endif
