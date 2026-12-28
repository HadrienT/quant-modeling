#ifndef PRICERS_PNL_EXPLAIN_HPP
#define PRICERS_PNL_EXPLAIN_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/smile_factors.hpp"
#include "quantModeling/market/smile_nodes.hpp"
#include "quantModeling/pricers/book_valuation.hpp"

#include <map>
#include <string>
#include <variant>
#include <vector>

/**
 * @file
 * @brief The P&L of a book from one close to the next, explained by the
 *        sensitivities of the first close and the moves of a few risk factors
 *        (blueprint/wp/40-exotic-desk.md).
 *
 * The book is held still: it is the hypothetical P&L of the Basel framework
 * (MAR32), without the day's trades, fees, or the funding of the premiums.
 *
 *     actual      = value at the close - value at the open, each position
 *                   revalued in full at its own mark on both dates
 *     explained   = the terms of PnlTerms: a second-order expansion at the
 *                   open, along the moves of the risk factors
 *     unexplained = actual - explained, never spread over the other terms
 *
 * The risk factors of an underlying are its spot, its zero rate to each
 * expiry, its dividend yield, and its vol surface reduced to a few numbers per
 * pillar maturity: a level, a skew and a curvature (market/smile_factors.hpp),
 * or the vols at fixed moneynesses (market/smile_nodes.hpp). The
 * position's own mark sets the greeks of the open; its move enters the actual
 * P&L only, never the explained one.
 *
 * Orchestration only: every price comes from value_book.
 */
namespace quantModeling::book
{
    /// The vol surface of an underlying as the explain follows it.
    using VolFactors = std::variant<SmileFactorCurve, SmileNodeCurve>;

    struct ExplainRequest
    {
        /// The same positions, in any order, on the two dates: `open` is the
        /// earlier close, where the sensitivities are taken, `close` the later
        /// one. Expiries are years from each date, so they must be shorter by
        /// `elapsed` at the close. Grids and scenarios are ignored; the
        /// settings are those of `open`.
        Request open;
        Request close;
        /// Years between the two dates.
        Time elapsed = 0.0;
        /// The vol factors of each underlying that has options, on both dates,
        /// of the same kind, on the same pillars and nodes.
        std::map<std::string, VolFactors> open_factors;
        std::map<std::string, VolFactors> close_factors;
    };

    /// The explained P&L, in dollars.
    struct PnlTerms
    {
        Real theta = 0.0; ///< dV/dt x elapsed, at fixed spot, vol and rates
        /// delta x dS and 1/2 gamma dS^2, where dS is the move of the spot plus
        /// the cash dividends that went ex in between: they were already
        /// out of the open's forwards.
        Real delta = 0.0;
        Real gamma = 0.0;
        /// Vega x the move of the vol at the position's strike, cut in four:
        /// the strike moving along the open's smile as the spot and the time to
        /// expiry move, then the moves of the factors. On nodes: the level is
        /// the vol at the forward, the skew the slope there, and the curvature
        /// all the rest of the smile's move.
        Real vega_roll = 0.0;
        Real vega_level = 0.0;
        Real vega_skew = 0.0;
        Real vega_curvature = 0.0;
        Real vanna = 0.0; ///< d2V/dSdsigma x dS x dsigma
        Real volga = 0.0; ///< 1/2 d2V/dsigma2 x dsigma^2
        Real rate = 0.0;  ///< dV/dr x the move of the zero rate to expiry
        /// dV/dq x the move of the dividend yield, plus the change of value at
        /// the open of a cash schedule announced or revised by the close. A
        /// dividend of the open due by the close counts as paid: if it was
        /// postponed instead, this term cancels what `delta` then shows.
        Real dividend = 0.0;

        Real total() const;
        PnlTerms &operator+=(const PnlTerms &o);
    };

    struct PnlExplain
    {
        Real value_open = 0.0, value_close = 0.0;
        Real actual = 0.0;
        PnlTerms terms;
        Real explained = 0.0;
        Real unexplained = 0.0;
        /// The part of `unexplained` that comes from the marks: the vega, vanna
        /// and volga terms at the move of the position's own implied vol, less
        /// the same terms at the move the factors see. The rest of it is what
        /// the expansion leaves out: third order, and the cross terms of time
        /// and rates.
        Real unexplained_marks = 0.0;
    };

    struct PositionExplain
    {
        std::string key, underlying;
        PnlExplain pnl;
        /// The implied vol of the position's own marks (0 for a future), and
        /// the move of the vol at its strike as the factors see it. Beyond the
        /// quotes the factors were fitted on, that is a parabola extrapolated:
        /// far enough it means nothing, and what it adds shows in
        /// `unexplained_marks`.
        Real vol_open = 0.0, vol_close = 0.0;
        Real factor_vol_move = 0.0;
    };

    struct UnderlyingExplain
    {
        std::string key;
        /// The move of the spot, and the dividends that went ex.
        Real spot_move = 0.0, dividends_paid = 0.0;
        PnlExplain pnl;
    };

    struct ExplainResult
    {
        std::vector<PositionExplain> positions;     ///< in the open's order
        std::vector<UnderlyingExplain> underlyings; ///< sorted by key
        PnlExplain total;
    };

    /// @throws InvalidInput when the two books differ, when a position expires
    ///         by the close (its settlement is not a mark), when a factor is
    ///         missing, or when value_book refuses: a book is explained whole
    ///         or not at all.
    ExplainResult explain_pnl(const ExplainRequest &request);
} // namespace quantModeling::book

#endif
