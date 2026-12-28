#ifndef QM_TESTS_SUPPORT_HULL_WHITE_LATTICE_VALUE_HPP
#define QM_TESTS_SUPPORT_HULL_WHITE_LATTICE_VALUE_HPP

#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace quantModeling::testing_support
{
    /**
     * @brief A physically settled Hull-White Bermudan valued by the lattice
     *        at every date of every path, exercised where the lattice says:
     *        the reference of the regression's exposure, on the same paths.
     *        `cover`: the largest |state| the scenarios reach.
     */
    class LatticeBermudanValue final : public FutureValue
    {
      public:
        LatticeBermudanValue(const BermudanSwaption &bermudan, const HullWhiteCurveModel &model, Real cover = 0.0)
            : lattice_(bermudan, model, {401, 8.0, cover}), exercise_times_(bermudan.exercise_times), maturity_(bermudan.swap.maturity())
        {
            for (const Time e : exercise_times_)
                tails_.push_back(make_future_value(bermudan.swap.tail_from(e), model));
        }

        std::vector<Time> event_times() const override
        {
            std::vector<Time> times = exercise_times_;
            for (const auto &tail : tails_)
            {
                const std::vector<Time> events = tail->event_times();
                times.insert(times.end(), events.begin(), events.end());
            }
            return times;
        }
        Time maturity() const override { return maturity_; }
        Real value_today() const override { return lattice_.today(); }

        void bind(const std::vector<Time> &grid) override
        {
            grid_ = grid;
            for (const auto &tail : tails_)
                tail->bind(grid);
        }

        Real value(std::size_t i, const Real *state) const override
        {
            std::vector<Real> values(i + 1);
            evaluate_path(state, i + 1, values.data(), nullptr, nullptr);
            return values[i];
        }

        Real cashflow(std::size_t i, const Real *state) const override
        {
            std::vector<Real> values(i + 1), flows(i + 1);
            evaluate_path(state, i + 1, values.data(), flows.data(), nullptr);
            return flows[i];
        }

        void evaluate_path(const Real *state, std::size_t dates, Real *values, Real *cashflows,
                           Workspace * /*workspace*/) const override
        {
            std::size_t next = 0, held = tails_.size(); // held: the right exercised
            for (std::size_t i = 0; i < dates; ++i)
            {
                if (cashflows != nullptr)
                    cashflows[i] = held < tails_.size() ? tails_[held]->cashflow(i, state) : 0.0;
                if (held < tails_.size())
                {
                    values[i] = tails_[held]->value(i, state);
                    continue;
                }
                values[i] = next < tails_.size() ? lattice_.value(grid_[i], state[i]) : 0.0;
                if (next < tails_.size() && std::abs(grid_[i] - exercise_times_[next]) < 1e-9)
                {
                    const Real exercise = tails_[next]->value(i, state);
                    if (exercise > 0.0 && exercise >= values[i])
                    {
                        held = next;
                        values[i] = exercise;
                    }
                    ++next;
                }
            }
        }

        /// As the regression's trade: 0 while it is an option, 1 + the right
        /// exercised after.
        std::size_t regime(std::size_t i, const Real *state) const override
        {
            for (std::size_t k = 0; k < tails_.size(); ++k)
            {
                std::size_t e = 0;
                while (e <= i && grid_[e] < exercise_times_[k] - 1e-9)
                    ++e;
                if (e > i)
                    break;
                const Real exercise = tails_[k]->value(e, state);
                if (exercise > 0.0 && exercise >= lattice_.value(grid_[e], state[e]))
                    return 1 + k;
            }
            return 0;
        }

      private:
        HullWhiteBermudanLattice lattice_;
        std::vector<Time> exercise_times_;
        Time maturity_;
        std::vector<std::unique_ptr<FutureValue>> tails_;
        std::vector<Time> grid_;
    };
} // namespace quantModeling::testing_support

#endif // QM_TESTS_SUPPORT_HULL_WHITE_LATTICE_VALUE_HPP
