#ifndef INSTRUMENT_EQUITY_VARIANCE_SWAP_HPP
#define INSTRUMENT_EQUITY_VARIANCE_SWAP_HPP

#include "quantModeling/instruments/base.hpp"
#include <vector>

namespace quantModeling
{

    /**
     * @brief Variance swap: pays N_var x (A x sum ln^2(S_i / S_{i-1}) - K_var)
     *        at maturity.
     *
     * The strike K_var is quoted as an annualised variance (sigma^2). The
     * returns are taken on observation_dates, in years from the valuation
     * date, the first from the last fixing; with no dates, the monitoring is
     * continuous (the quadratic variation of ln S). A is the annualisation:
     * 1 / maturity when 0 (a swap starting on the valuation date, the
     * library's convention).
     *
     * A seasoned swap (issue 573), whose observation period started before
     * the valuation date, splits its payoff into the realised part, the sum
     * of squares of the returns already fixed (`realised_sum_sq`), the
     * straddling return from the last fixing (`last_fixing`) to the first
     * date to come, which carries the known move ln(S_0 / S_last), and the
     * future returns. `annualisation` is then 1 / the whole observation
     * period, or 252 / n for a swap quoted on n daily returns. A fresh swap
     * leaves the three at 0.
     */
    struct VarianceSwap final : Instrument
    {
        Time maturity;                       ///< expiry
        Real strike_var;                     ///< K_var (annualised variance)
        Real notional = 100.0;               ///< vega notional (in variance terms)
        std::vector<Time> observation_dates; ///< discrete monitoring schedule (optional)
        Real realised_sum_sq = 0.0;          ///< sum of ln^2 of the returns already fixed
        Real last_fixing = 0.0;              ///< the last past fixing (0: none, the first return starts from the spot)
        Real annualisation = 0.0;            ///< A, the factor of the sum (0: 1 / maturity)

        VarianceSwap(Time mat, Real K_var, Real notional_ = 100.0,
                     std::vector<Time> obs = {})
            : maturity(mat), strike_var(K_var), notional(notional_), observation_dates(std::move(obs)) {}

        void accept(IInstrumentVisitor &v) const override { v.visit(*this); }
    };

    /**
     * @brief Volatility swap: pays N_vol x (sqrt(A x sum ln^2(S_i / S_{i-1}))
     *        - K_vol) at maturity.
     *
     * The same realised variance as VarianceSwap, its schedule and its
     * seasoned part included, under a square root: the strike is a
     * volatility, the notional per unit of volatility. A seasoned swap's
     * realised part is an offset inside the root, E[sqrt(A (R + F))], so it
     * is not a sum of independent pieces (issue 573).
     */
    struct VolatilitySwap final : Instrument
    {
        Time maturity;                       ///< expiry
        Real strike_vol;                     ///< K_vol (annualised volatility)
        Real notional = 100.0;               ///< amount per unit of volatility
        std::vector<Time> observation_dates; ///< discrete monitoring schedule (optional)
        Real realised_sum_sq = 0.0;          ///< sum of ln^2 of the returns already fixed
        Real last_fixing = 0.0;              ///< the last past fixing (0: none)
        Real annualisation = 0.0;            ///< A (0: 1 / maturity)

        VolatilitySwap(Time mat, Real K_vol, Real notional_ = 100.0,
                       std::vector<Time> obs = {})
            : maturity(mat), strike_vol(K_vol), notional(notional_), observation_dates(std::move(obs)) {}

        void accept(IInstrumentVisitor &v) const override { v.visit(*this); }
    };

} // namespace quantModeling

#endif
