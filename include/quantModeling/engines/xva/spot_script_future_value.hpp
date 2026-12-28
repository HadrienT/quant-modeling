#ifndef QM_ENGINES_XVA_SPOT_SCRIPT_FUTURE_VALUE_HPP
#define QM_ENGINES_XVA_SPOT_SCRIPT_FUTURE_VALUE_HPP

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/regression_future_value.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace quantModeling
{

    /**
     * @file spot_script_future_value.hpp
     * @brief The exposure of a payoff script on **one share** (or exchange
     *        rate) in the engine of a rate and several shares: barriers,
     *        averages, extrema, and whatever else the language writes on
     *        spot() (blueprint/wp/23-xva.md §14, #173). The counterpart of
     *        script_future_value.hpp, which runs on rates alone.
     *
     * **The dates are the contract's.** The path is simulated at every event
     * of the script. Those that can pay are exposure dates; the others, the
     * fixings of a barrier or of an average, are monitoring dates, read and
     * not kept (CrossCurrencyFutureValue::monitoring_times). An event on or
     * before the valuation date is a past fixing, replayed once: the running
     * average, the extremum and the barrier start where they stand.
     *
     * **Value on a path.** With T the last event and D the deflator, the
     * flows to come are regressed on the state of the path,
     *
     *   V(t) = E[ Σ_{T_j > t} flow_j D(T_j) / D(t) − β₁ M₁ − β₂ M₂ | state ],
     *
     * M₁ is the gain, per unit of the forward F(t, T), of the share bought at
     * t and held to T, M₂ that of the straddle struck at F(t, T): both have a
     * mean of zero given anything known at t, so they take noise out of the
     * target and change no expectation, whatever β₁(state), β₂(state). These
     * are regressed too, on the half of the pilot paths the path is not in.
     *
     * **The state** is ln S(t), the rate x_d(t) (the foreign one when it
     * moves), and what the script remembers. A variable of the script that
     * takes a few values on the pilot (four at most) is a **regime** with its
     * own regression: a barrier hit or not, an early redemption. One that
     * takes many is a **regressor**: a sum, an extremum, a strike still to
     * come. A variable known today is neither. Next to such a number the
     * buckets are cut on the linear fit of the target rather than on ln S:
     * an option on an average bends along the average. In a regime where no pilot
     * path is paid anything the value is exactly zero: nothing is left after
     * a knock-out or a redemption.
     *
     * A value stays between the least and the most its regime's pilot paths
     * were paid: a payoff that cannot be negative has no negative value.
     *
     * knockOutAbove() / knockOutBelow() are the thresholds they stand for,
     * and lastStepCall() / Put() / Digital() the payoffs, both on the fixing:
     * a path of this engine is knocked out or it is not.
     */
    struct SpotScriptSettings
    {
        AmcSettings regression;
        /// For an option on an average: the script's variables holding the
        /// sum of the fixings and their number. The underlying price of its
        /// supervisory delta is then their ratio, "the current value of the
        /// average" (CRE52.42), or the spot before the first fixing. Empty:
        /// the trade has no underlying price.
        std::string average_sum, average_count;
    };

    /**
     * @param fixings the past closes of the underlying, one per event on or
     *                before the valuation date of `ctx`.
     * @param model   the share with the domestic rate; must outlive the
     *                returned object. The trade goes on that asset
     *                (CrossCurrencyExposureEngine::add_on_asset).
     * @throws scripting::ScriptError on a script that does not parse;
     *         InvalidInput on one with no future event, a missing fixing, an
     *         unknown average, or that reads what the engine does not
     *         simulate: a second underlying, vol(), survivalAbove() /
     *         survivalBelow(), exercise() / call().
     */
    std::unique_ptr<CrossCurrencyFutureValue>
    make_spot_script_future_value(const std::string &script, const ValuationContext &ctx,
                                  const std::map<Date, std::vector<double>> &fixings,
                                  const CrossCurrencyHullWhiteModel &model, const SpotScriptSettings &settings = {});

} // namespace quantModeling

#endif // QM_ENGINES_XVA_SPOT_SCRIPT_FUTURE_VALUE_HPP
