#ifndef QM_ENGINES_XVA_SIMM_PROGRAM_HPP
#define QM_ENGINES_XVA_SIMM_PROGRAM_HPP

#include "quantModeling/engines/xva/exposure_program.hpp"
#include "quantModeling/risk/simm_math.hpp"
#include "quantModeling/engines/analytic/bachelier.hpp"

#include <utility>
#include <vector>

/**
 * @file simm_program.hpp
 * @brief The sensitivities SIMM takes from the trades of an ExposureProgram,
 *        on one path at one date (blueprint/wp/23-xva.md §20, lots S7 and
 *        G5): FutureValue::sensitivities() in the terms a kernel evaluates.
 *
 * Every term of a closed form is a zero-coupon bond, so its sensitivity goes
 * to its own maturity; an option's vega is taken to the normal volatility
 * its price implies. All the program lacks is when each bond pays: its
 * sources say so.
 */

namespace quantModeling::xva
{
    /// The grid, and the maturity of each bond, index for index with the
    /// program's exps, accrued and option_bonds.
    struct SimmMaturitiesView
    {
        const Time *times = nullptr;
        const Time *exps = nullptr;
        const Time *accrued = nullptr;
        const Time *option_bonds = nullptr;
    };

    struct SimmMaturities
    {
        std::vector<Time> times, exps, accrued, option_bonds;

        SimmMaturities(const ExposureProgram &program, std::vector<Time> grid)
            : times(std::move(grid))
        {
            for (const BondSource &s : program.exp_sources)
                exps.push_back(s.to);
            for (const BondSource &s : program.accrued_sources)
                accrued.push_back(s.to);
            for (const OptionBondSource &s : program.option_bond_sources)
                option_bonds.push_back(s.to);
        }

        SimmMaturitiesView view() const
        {
            return {times.data(), exps.data(), accrued.data(), option_bonds.data()};
        }
    };

    /// Adds `quantity` units of the trade at grid date i to `s`. `exercised`
    /// is program_exercised(). A trade with several exercise dates has no
    /// sensitivity to give: the engine refuses it before.
    template <class State>
    QM_HOST_DEVICE inline void program_sensitivities(const ProgramView &p, const SimmMaturitiesView &maturity,
                                                     const simm::MarginTable &table, const ProgramTrade &trade,
                                                     int i, const State &state, int exercised,
                                                     simm::Sensitivities &s)
    {
        using std::exp;
        using std::isfinite;
        using std::isinf;
        const Time t = maturity.times[i];
        const Real x = state[i], quantity = trade.quantity;
        const auto bond = [&](Time to, Real amount)
        {
            if (to > t)
                simm::add_bond(table, s, to - t, amount * quantity);
        };
        if (i >= trade.expiry)
        {
            if (!exercised)
                return;
            const ProgramDate &date = p.dates[trade.date_begin + i];
            for (int j = date.exp_begin; j < date.exp_end; ++j)
                bond(maturity.exps[j], p.exps[j].amount * exp(-p.exps[j].G * x));
            for (int j = date.accrued_begin; j < date.accrued_end; ++j)
                bond(maturity.accrued[j], program_coupon(p.coupons[p.accrued[j].coupon], state) *
                                              p.accrued[j].amount * exp(-p.accrued[j].G * x));
            return;
        }
        // Before its expiry: the option bond by bond (the integral of
        // program_option_integral(), kept apart per bond).
        const ProgramOptionDate &d = p.option_dates[trade.option_date_begin + i];
        const Real m = d.decay * x + d.drift, v = d.variance;
        const Real discount = d.zcb_amount * exp(-d.zcb_G * x);
        Real price = 0.0;
        for (int k = trade.bond_begin; k < trade.bond_end; ++k)
        {
            const Real G = p.option_bonds[k].G;
            Real probability = 0.0;
            for (int r = trade.interval_begin; r < trade.interval_end; ++r)
            {
                const Real l = p.intervals[r].lower, u = p.intervals[r].upper;
                probability += (isinf(u) ? 1.0 : normal_cdf((u - m + G * v) / d.sd)) -
                               (isinf(l) ? 0.0 : normal_cdf((l - m + G * v) / d.sd));
            }
            const Real term =
                discount * p.option_bonds[k].coefficient * exp(-G * m + G * G * d.convexity) * probability;
            bond(maturity.option_bonds[k], term);
            price += term;
        }
        // Its vega, to the normal volatility the price implies.
        const Time to_expiry = maturity.times[trade.expiry] - t;
        const ProgramAnnuity &bonds = p.annuities[trade.annuity_begin + i];
        Real annuity = 0.0;
        for (int j = bonds.exp_begin; j < bonds.exp_end; ++j)
            annuity += p.annuity_exps[j].amount * exp(-p.annuity_exps[j].G * x);
        if (!(annuity > 0.0) || !(to_expiry > 0.0) || !(price > 0.0))
            return;
        const Real strike = trade.underlying_rate;
        const bool payer = trade.underlying_side > 0.0;
        const Real forward =
            strike + (payer ? 1.0 : -1.0) * program_linear_value(p, trade, i, state) / annuity;
        const Real vol = bachelier::implied_vol(payer, price, forward, strike, to_expiry, annuity);
        if (!isfinite(vol) || !(vol > 0.0))
            return;
        simm::add_vega(table, s, to_expiry,
                       vol * bachelier::vega(forward, strike, to_expiry, vol, annuity) * quantity);
    }

    /// What a path keeps of a two-sided SIMM: the totals.
    struct SimmTotals
    {
        Real received = 0.0;
        Real posted = 0.0;
    };

    /// The SIMM of every trade of the program taken together, received and
    /// posted (simm::TwoSidedMargin), on one path at grid date i.
    /// `exercised(k)` is program_exercised() of trade k.
    template <class State, class Exercised>
    QM_HOST_DEVICE inline SimmTotals program_simm(const ProgramView &p, const SimmMaturitiesView &maturity,
                                                  const simm::MarginTable &table, int i, const State &state,
                                                  const Exercised &exercised)
    {
        simm::Sensitivities s;
        for (int k = 0; k < p.n_trades; ++k)
            program_sensitivities(p, maturity, table, p.trades[k], i, state, exercised(k), s);
        const simm::TwoSidedMargin margin = simm::two_sided_margin_of(table, s);
        return {margin.received.delta + margin.received.vega + margin.received.curvature,
                margin.posted.delta + margin.posted.vega + margin.posted.curvature};
    }
} // namespace quantModeling::xva

#endif // QM_ENGINES_XVA_SIMM_PROGRAM_HPP
