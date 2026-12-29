#ifndef PRICERS_AUTOCALL_NOTE_HPP
#define PRICERS_AUTOCALL_NOTE_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/grid.hpp"
#include "quantModeling/market/smile_nodes.hpp"
#include "quantModeling/models/volatility.hpp"
#include "quantModeling/pricers/pnl_explain.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

/**
 * @file
 * @brief Autocallable notes on one underlying: their value on a surface of
 *        smile nodes, and their P&L from one close to the next explained with
 *        the terms of explain_pnl (blueprint/wp/40-exotic-desk.md, section 13).
 *
 * The note is recalled on the first observation date where the spot is at or
 * above the recall level, and then pays the notional plus the coupon times the
 * number of periods elapsed. Never recalled, it pays at the last date the
 * notional if the spot is at or above the protection level, the notional
 * times spot / initial below it.
 *
 * Orchestration only: the local vol that reprices the nodes comes from
 * calibrate_andreasen_huge, the value from the 1D PDE.
 */
namespace quantModeling::book
{
    struct AutocallNote
    {
        std::string key;
        Real initial = 0.0;    ///< the spot of the issue
        Real recall = 1.0;     ///< of the initial spot
        Real protection = 0.7; ///< of the initial spot, below the recall level
        Real coupon = 0.0;     ///< of the notional, per period elapsed
        std::size_t past = 0;  ///< observations gone by without a recall
        /// Years to the observations left, increasing; the last one ends it.
        std::vector<Time> observations;
        Real notional = 100.0; ///< < 0: sold

        /// What the last date pays when the note is not recalled, and what a
        /// recall on the i-th observation left pays. Amounts, sign included.
        Real redemption(Real spot) const;
        Real recalled(std::size_t i) const;
    };

    /// The zero rate and dividend yield to each listed expiry. The
    /// first is held before them, the last forward rate after.
    struct NoteCurve
    {
        std::vector<Time> times;
        std::vector<Real> rates, dividends;
    };

    struct NoteMarket
    {
        Real spot = 0.0;
        NoteCurve curve;
        SmileNodeCurve vols;
    };

    struct NoteSettings
    {
        /// The local vol's levels per expiry and their smoothing. Doubling the levels
        /// moves the value by 0.01 % of the notional, the vega to a level or a
        /// tilt of one pillar by 1 to 2 %; the vega to a single node is not
        /// settled (-0.68 and -0.40), so it is not a hedge ratio.
        std::size_t levels = 12;
        Real smoothing = 0.2;
        int space_steps = 400;
        int time_steps = 200;
    };

    /// The local vol that reprices a surface of nodes. It depends on neither the spot
    /// nor the curve: a function of ln(K / F(T)) and T.
    class NoteModel
    {
      public:
        explicit NoteModel(const SmileNodeCurve &vols, const NoteSettings &settings = {});
        ~NoteModel();
        NoteModel(NoteModel &&) noexcept;
        NoteModel &operator=(NoteModel &&) noexcept;

        Real value(const AutocallNote &note, Real spot, const NoteCurve &curve) const;
        /// The same on a grid laid for another valuation at the same spot, so
        /// that a difference between two surfaces holds no error of the
        /// grid. An empty grid is laid, and kept in `grid` for the next.
        Real value(const AutocallNote &note, Real spot, const NoteCurve &curve, pde::Grid1D &grid) const;
        /// The root mean square error of the fit, in vol, its worst expiry. A strike
        /// counts by its vega, in the fit as here: past the last quote the nodes are
        /// extrapolated, and a vol there may be one no local vol gives.
        Real fit_error() const;

      private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };

    /// The coupon that gives the note this value (the value is linear in it).
    /// @throws InvalidInput when no recall can pay one.
    Real fair_coupon(AutocallNote note, const NoteMarket &market, Real value, const NoteSettings &settings = {});

    /// What a move of every node vol together does to a note.
    struct NoteVolShift
    {
        Real vega = 0.0; ///< per unit of vol, from the values `shift` higher and lower
        Real bend = 0.0; ///< the higher value plus the lower less twice the value
    };

    /// The check of explain_notes' vegas, on the grid they are taken on: the vegas to the
    /// nodes add up to this one, and the bend is next to nothing, unless
    /// the fit of the local vol goes from one solution to another in between.
    std::vector<NoteVolShift> note_vol_shift(const std::vector<AutocallNote> &notes, const NoteMarket &market,
                                             Real shift = 0.001, const NoteSettings &settings = {});

    struct NoteExplain
    {
        std::string key;
        PnlExplain pnl; ///< value_close holds the cash of a note that ended
        /// On an observation day: the value at the closing spot, the vols per
        /// strike and the rates still the open's, less what theta, delta and
        /// gamma say; and for a note that ends, less the other terms too, which
        /// have no object left. In pnl.explained, not in pnl.terms.
        Real event = 0.0;
        Real cash = 0.0;
        bool ended = false;
        /// At the open, per unit: delta and gamma at a fixed vol per strike,
        /// and the vega to each node, [pillar][node].
        Real delta = 0.0, gamma = 0.0;
        std::vector<std::vector<Real>> vega;
    };

    /**
     * @brief The P&L of notes between two closes, in the terms of explain_pnl.
     *
     * The nodes are at fixed moneynesses, the terms at a fixed vol per strike
     * and expiry, as for options: `roll` is what separates the two, the nodes
     * that keep every strike's vol being those of the open's surface read at
     * the strikes the nodes come to stand on.
     *
     * @param close  its curve holds the open's expiries, `elapsed` nearer.
     * @throws InvalidInput when an observation falls strictly between the two
     *         closes: it has no spot to be read on.
     */
    std::vector<NoteExplain> explain_notes(const std::vector<AutocallNote> &notes, const NoteMarket &open,
                                           const NoteMarket &close, Time elapsed, const NoteSettings &settings = {});
} // namespace quantModeling::book

#endif
