#ifndef QM_ENGINES_XVA_HULL_WHITE_FUTURE_VALUE_HPP
#define QM_ENGINES_XVA_HULL_WHITE_FUTURE_VALUE_HPP

#include "quantModeling/engines/xva/future_value.hpp"
#include "quantModeling/engines/xva/regression_future_value.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/rates/hull_white_curve.hpp"

#include <memory>

namespace quantModeling
{

    /**
     * @file hull_white_future_value.hpp
     * @brief Exact future values under the curve-fitted Hull-White model
     *        (blueprint/wp/23-xva.md §13.1, ADR-X1): the state is
     *        x(t) = r(t) - f(0, t) and every zero-coupon bond is a closed
     *        form of it, so swaps and European swaptions reprice exactly at
     *        each date of each path — no regression, no nested simulation.
     *        These exact exposures are the oracle of the regression-based
     *        ones of lot X4.
     *
     * The model is held by reference and must outlive the returned object.
     */

    /**
     * @brief Interest rate swap. At date t its value is
     *
     *   - fixed coupons not yet paid: -K δ N P(t, payment);
     *   - floating coupons not yet fixed: N (β P(t, start) - P(t, end)),
     *     the same decomposition as swap_as_bonds;
     *   - the floating coupon in progress, fixed at its start date s < t on
     *     this path: N τ (L(s) + spread) P(t, end), with
     *     1 + τ L(s) = β / P(s, end | x(s)).
     *
     * @throws InvalidInput if a coupon starts in the past (a seasoned swap
     *         would need its historical fixing) or if a floating coupon does
     *         not pay on its period end.
     */
    std::unique_ptr<FutureValue> make_future_value(const InterestRateSwap &swap,
                                                   const HullWhiteCurveModel &model);

    /**
     * @brief European swaption, physically settled, **bought** (a sold one is
     *        a negative quantity in the engine).
     *
     * Before the expiry: the closed-form price given x(t)
     * (hull_white_european_swaption). At the expiry: exercised on the paths
     * where the swap is worth more than zero. After: the swap itself on
     * those paths — with its negative values, the exposure of a swap — and
     * nothing on the others.
     */
    std::unique_ptr<FutureValue> make_future_value(const Swaption &swaption,
                                                   const HullWhiteCurveModel &model);

    /**
     * @brief Bermudan swaption, physically or cash settled, **bought** (a
     *        sold one is a negative quantity in the engine): the one trade
     *        here without a closed form, tabulated on nodes of the state
     *        (issue #946).
     *
     * Each path carries its **exercise state**. Until it exercises, the
     * Bermudan is worth its continuation value: at every date of the grid,
     * the lattice's value at a few nodes of the state and a polynomial
     * between them (engines/xva/bermudan_nodes.hpp), over the states the
     * scenarios reach (FutureValue::tabulate). On each exercise date the holder compares that with the value of the swap entered —
     * exact under Hull-White — and exercises when the swap is worth more.
     * From then on the trade *is* that swap:
     * its exact value, negative ones included, and its coupons.
     *
     * Cash settled (`bermudan.cash_settled`, lot A4 of §20): the same rule,
     * the same continuation, but exercising pays the swap's value on
     * the exercise date as one cash flow, and the trade is worth nothing
     * from then on (Gregory 2020, §11.2.6 note 15). Its exposure is that of
     * the physical one up to the exercise date and zero after, its price
     * the same.
     *
     * value_today() is the lattice price (hull_white_bermudan_swaption),
     * which the exposure's discounted mean starts from.
     */
    std::unique_ptr<FutureValue> make_future_value(const BermudanSwaption &bermudan,
                                                   const HullWhiteCurveModel &model);

    /**
     * @brief The same trade with its continuation value regressed on the
     *        state over pilot paths (lot X4; Longstaff & Schwartz 2001), as
     *        a trade without a lattice has to be: the second opinion on the
     *        nodes, and what the regression's settings are studied on.
     *
     * The rule fitted is an estimate of the optimal one, so the simulated
     * exposure is that of a slightly sub-optimal holder and its discounted
     * mean starts just below the lattice price. How far below, and an upper
     * bound: HullWhiteExposureEngine::exercise_bounds().
     *
     * `settings.target` chooses what the continuation value is regressed
     * from (RegressionTarget; `settings.differential` is not read here).
     */
    std::unique_ptr<FutureValue> make_future_value(const BermudanSwaption &bermudan,
                                                   const HullWhiteCurveModel &model,
                                                   const AmcSettings &settings);

    /**
     * @brief An amount known today, paid at `time`: worth amount × P(t, time)
     *        until then, and nothing after. Not a product: what is left of a
     *        trade whose next payment is already fixed — the coupon in
     *        progress of a swap that has started, which the swap's own
     *        future value refuses for want of its past fixing
     *        (blueprint/wp/23-xva.md §14.16). A closed form of the state, on
     *        the device and in the adjoint run like a swap's coupons.
     *
     * @param amount > 0 received by the bank.
     * @throws InvalidInput unless `time` > 0 and both are finite.
     */
    std::unique_ptr<FutureValue> make_cash_flow_future_value(Time time, Real amount,
                                                             const HullWhiteCurveModel &model);

    /**
     * @brief Dispatch on the instrument by the visitor, as the pricing
     *        engines do: closed form for swaps and European swaptions,
     *        nodes for Bermudans.
     * @throws UnsupportedInstrument for anything else.
     */
    std::unique_ptr<FutureValue> make_hull_white_future_value(const Instrument &instrument,
                                                              const HullWhiteCurveModel &model);

} // namespace quantModeling

#endif // QM_ENGINES_XVA_HULL_WHITE_FUTURE_VALUE_HPP
