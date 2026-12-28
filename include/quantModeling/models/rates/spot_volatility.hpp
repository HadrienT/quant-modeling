#ifndef MODELS_RATES_SPOT_VOLATILITY_HPP
#define MODELS_RATES_SPOT_VOLATILITY_HPP

#include "quantModeling/core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <type_traits>
#include <vector>

namespace quantModeling
{

    /**
     * @brief The volatility of a spot (an exchange rate, the price of an
     *        asset) as a known function of time, constant by period
     *        (blueprint/wp/23-xva.md §20, M1).
     *
     * values()[k] holds up to ends()[k], included, from the end before it (or
     * from today); the last one also holds after its end. One value is a
     * constant volatility, whose end means nothing.
     */
    class SpotVolatility
    {
      public:
        /// A constant volatility. Implicit: a number is one.
        /// @throws InvalidInput unless it is finite and > 0.
        SpotVolatility(Real constant);
        /// @throws InvalidInput unless there is one end per value, the ends
        ///         increase strictly from above 0 and the values are finite
        ///         and > 0.
        SpotVolatility(std::vector<Time> ends, std::vector<Real> values);

        bool constant() const { return values_.size() == 1; }
        const std::vector<Time> &ends() const { return ends_; }
        const std::vector<Real> &values() const { return values_; }
        Real at(Time t) const;

      private:
        std::vector<Time> ends_;
        std::vector<Real> values_;
    };

    /**
     * @brief ∫_from^to f(a, b, σ_k) summed over the periods of a volatility
     *        constant by period, [a, b] the part of [from, to] in the period
     *        of σ_k: `panel` integrates one of them. A volatility that does
     *        not change inside [from, to] is one call of `panel`, whose
     *        result is returned as it is.
     *
     * Generic in the volatility's number, so that the adjoint run
     * (src/engines/xva/cross_currency_xva_risks.cpp) splits its integrals
     * where the model does.
     */
    template <class T, class Panel>
    auto over_periods(const std::vector<Time> &ends, const std::vector<T> &values, Time from, Time to,
                      Panel panel)
    {
        std::size_t k = 0;
        while (k + 1 < values.size() && ends[k] <= from)
            ++k;
        using Result = std::decay_t<decltype(panel(from, to, values[k]))>;
        if (k + 1 >= values.size() || ends[k] >= to)
            return Result(panel(from, to, values[k]));
        Result sum = panel(from, ends[k], values[k]);
        for (Time a = ends[k]; a < to;)
        {
            ++k;
            const Time b = k + 1 < values.size() ? std::min(ends[k], to) : to;
            sum = sum + panel(a, b, values[k]);
            a = b;
        }
        return sum;
    }

} // namespace quantModeling

#endif
