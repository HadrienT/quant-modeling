#ifndef QM_SRC_RISK_LIVE_TRADES_HPP
#define QM_SRC_RISK_LIVE_TRADES_HPP

#include "quantModeling/risk/capital.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

/**
 * @file live_trades.hpp
 * @brief The trades of a netting set as SA-CCR sees them on one path at one
 *        date of a cube: what the exposure at default (capital.cpp) and the
 *        leverage exposure (leverage.cpp) compute their add-ons on.
 */

namespace quantModeling
{
    class LiveTrades
    {
      public:
        static constexpr Real kTimeEps = 1e-10;

        /// @throws InvalidInput on CapitalInputs::option_underlying that does
        ///         not fit the trades or the cube.
        LiveTrades(const CapitalInputs &in, const std::vector<Time> &times, std::size_t paths)
            : in_(in), times_(times), exercise_index_(in.trades.size(), times.size() + 1)
        {
            const std::size_t n = times.size();
            per_path_ = std::any_of(in.option_underlying.begin(), in.option_underlying.end(),
                                    [](const auto &u)
                                    { return u.has_value(); });
            if (!per_path_)
                return;
            if (in.option_underlying.size() != in.trades.size())
                throw InvalidInput("capital projection: option_underlying needs one entry per trade");
            for (std::size_t k = 0; k < in.trades.size(); ++k)
            {
                const auto &u = in.option_underlying[k];
                if (!u)
                    continue;
                if (!in.trades[k].option)
                    throw InvalidInput("capital projection: an underlying path is given for a "
                                       "trade that is not an option");
                if (u->values.size() != paths * n)
                    throw InvalidInput("capital projection: the underlying path of an option "
                                       "must have one value per path and date of the cube");
                if (!u->exercised_at.empty() && u->exercised_at.size() != paths)
                    throw InvalidInput("capital projection: the exercise dates of an option must "
                                       "have one value per path of the cube");
                for (std::size_t i = 0; i < n; ++i)
                    if (times[i] <= in.trades[k].option->exercise + kTimeEps)
                        exercise_index_[k] = i;
            }
        }

        /// Whether an option's add-on moves with the path's underlying (B5).
        bool per_path() const { return per_path_; }

        /// Those left at the date i on the path p.
        void on_path(std::size_t p, std::size_t i, std::vector<sa_ccr::Trade> &live) const
        {
            const std::size_t n = times_.size();
            const Time t = times_[i];
            live.clear();
            for (std::size_t k = 0; k < in_.trades.size(); ++k)
            {
                const sa_ccr::Trade &trade = in_.trades[k];
                const auto &u = in_.option_underlying[k];
                std::optional<sa_ccr::Trade> aged;
                if (!u)
                    aged = aged_trade(trade, t);
                else
                {
                    OptionPathState state;
                    state.underlying = u->values[p * n + i];
                    state.underlying_at_exercise = exercise_index_[k] < n
                                                       ? u->values[p * n + exercise_index_[k]]
                                                       : trade.option->underlying_price;
                    state.exercise_by_moneyness = u->exercise_by_moneyness;
                    state.settled = !u->exercised_at.empty() && u->exercised_at[p] <= t + kTimeEps;
                    aged = aged_trade(trade, t, state);
                }
                if (aged)
                    live.push_back(std::move(*aged));
            }
        }

      private:
        const CapitalInputs &in_;
        const std::vector<Time> &times_;
        /// For each option on the paths, the last grid date on or before its
        /// last exercise date (beyond the grid for none: today's price).
        std::vector<std::size_t> exercise_index_;
        bool per_path_ = false;
    };

} // namespace quantModeling

#endif // QM_SRC_RISK_LIVE_TRADES_HPP
