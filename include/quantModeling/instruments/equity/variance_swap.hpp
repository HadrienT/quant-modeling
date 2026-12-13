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
     * 1 / maturity when 0 (the library's convention), or 252 / n for a swap
     * quoted on n daily returns.
     */
    struct VarianceSwap final : Instrument
    {
        Time maturity;                       ///< expiry
        Real strike_var;                     ///< K_var (annualised variance)
        Real notional = 100.0;               ///< vega notional (in variance terms)
        std::vector<Time> observation_dates; ///< discrete monitoring schedule (optional)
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
     * The same realised variance as VarianceSwap, its schedule included,
     * under a square root: the strike is a volatility, the notional per unit
     * of volatility.
     */
    struct VolatilitySwap final : Instrument
    {
        Time maturity;                       ///< expiry
        Real strike_vol;                     ///< K_vol (annualised volatility)
        Real notional = 100.0;               ///< amount per unit of volatility
        std::vector<Time> observation_dates; ///< discrete monitoring schedule (optional)
        Real annualisation = 0.0;            ///< A (0: 1 / maturity)

        VolatilitySwap(Time mat, Real K_vol, Real notional_ = 100.0,
                       std::vector<Time> obs = {})
            : maturity(mat), strike_vol(K_vol), notional(notional_), observation_dates(std::move(obs)) {}

        void accept(IInstrumentVisitor &v) const override { v.visit(*this); }
    };

} // namespace quantModeling

#endif
