#ifndef QM_TESTS_SUPPORT_RATE_SCRIPTS_HPP
#define QM_TESTS_SUPPORT_RATE_SCRIPTS_HPP

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/future_value.hpp"
#include "quantModeling/models/rates/hull_white_curve.hpp"
#include "quantModeling/pricers/context.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

// Scripts on rates that the exposure engine values by regression, notional
// 100, yearly dates: what the bias of that regression is measured on (issue
// #947, tests/testRegressionCertificate.cpp and
// benchmarks/script_regression_bias.cpp).

namespace quantModeling::testing_support
{
    inline const Date kScriptToday = Date::from_iso("2024-06-03");

    inline ValuationContext script_context()
    {
        return ValuationContext{kScriptToday};
    }

    /// Year k on the script's calendar: exactly t = k under ACT/365F.
    inline std::string script_year(int k)
    {
        return (kScriptToday + 365 * k).to_iso();
    }

    inline constexpr Real kRatchetPremium = 0.0045;

    /// A payer swap from today to year `end`: the coupon fixed a year before
    /// it is paid, kept in `libor`; `fixed` is the rate paid.
    inline std::string payer_swap_script(const HullWhiteCurveModel &m, int end, Real fixed)
    {
        std::string s;
        for (int k = 1; k <= end; ++k)
        {
            s += script_year(k) + "\n    pays 100 * (" +
                 (k == 1 ? std::to_string(1.0 / m.discount().discount(1.0) - 1.0) : std::string("libor")) + " - " +
                 std::to_string(fixed) + ")\n";
            if (k < end)
                s += "    libor = 1 / df(" + script_year(k + 1) + ") - 1\n";
        }
        return s;
    }

    /// 100 max(phi (P(T, S) - K), 0) paid at T: the closed form that a script
    /// paying only on its last date is compared with (#978). Jamshidian
    /// (1989): given the state, the bond is lognormal under the T-forward
    /// measure, of mean P(t, S) / P(t, T).
    class BondOption final : public FutureValue
    {
      public:
        /// @param dates put on the grid next to the expiry.
        BondOption(const HullWhiteCurveModel &m, Time expiry, Time bond, Real strike, int phi,
                   std::vector<Time> dates = {})
            : m_(m), T_(expiry), S_(bond), K_(strike), phi_(phi), dates_(std::move(dates))
        {
            dates_.push_back(T_);
        }
        std::vector<Time> event_times() const override { return dates_; }
        Time maturity() const override { return T_; }
        Real value_today() const override { return at(0.0, 0.0); }
        void bind(const std::vector<Time> &grid) override { grid_ = grid; }
        Real value(std::size_t i, const Real *state) const override
        {
            return grid_[i] < T_ - 1e-9 ? at(grid_[i], state[i]) : 0.0;
        }
        Real cashflow(std::size_t i, const Real *state) const override
        {
            return std::abs(grid_[i] - T_) < 1e-9 ? 100.0 * std::max(phi_ * (m_.zcb(T_, S_, state[i]) - K_), 0.0) : 0.0;
        }

      private:
        Real at(Time t, Real x) const
        {
            const auto N = [](Real d)
            { return 0.5 * std::erfc(-d / std::sqrt(2.0)); };
            const Real forward = m_.zcb(t, S_, x) / m_.zcb(t, T_, x);
            // How ln P(T, S) moves with x(T).
            const Real slope = std::log(m_.zcb(T_, S_, 1.0) / m_.zcb(T_, S_, 0.0));
            const Real sd = std::abs(slope) * std::sqrt(m_.transition(t, T_, T_).variance);
            const Real d = std::log(forward / K_) / sd + 0.5 * sd;
            return 100.0 * m_.zcb(t, T_, x) * phi_ * (forward * N(phi_ * d) - K_ * N(phi_ * (d - sd)));
        }
        const HullWhiteCurveModel &m_;
        Time T_, S_;
        Real K_;
        int phi_;
        std::vector<Time> dates_;
        std::vector<Time> grid_;
    };

    /// (name, script): a swap (the state and the coupon in progress say
    /// everything), a ratchet cap paid by a yearly premium (its strike
    /// remembers the past fixings), a target redemption swap (the coupons paid
    /// so far and a flag), a call on the average fixing, and a Bermudan
    /// swaption (exercise()); the options against a yearly premium.
    inline std::vector<std::pair<std::string, std::string>> rate_scripts(const HullWhiteCurveModel &m)
    {
        const auto number = [](Real x)
        { return std::to_string(x); };
        const std::string first = number(1.0 / m.discount().discount(1.0) - 1.0);
        const auto fixing = [](int k)
        { return "    libor = 1 / df(" + script_year(k + 1) + ") - 1\n"; };
        const Real par =
            value_swap(make_swap(0.0, 10.0, 0.0, 1, 1), MultiCurve{m.discount(), m.projection()}).par_rate;

        std::string ratchet, target, average, bermudan;
        for (int k = 1; k <= 6; ++k)
        {
            const std::string libor = k == 1 ? first : "libor", strike = k == 1 ? "0.04" : "strike";
            ratchet += script_year(k) + "\n    pays 100 * (max(" + libor + " - " + strike + ", 0) - " +
                       number(kRatchetPremium) + ")\n";
            if (k < 6)
                ratchet += "    strike = min(" + strike + ", " + libor + ") + 0.0025\n" + fixing(k);
        }
        for (int k = 1; k <= 10; ++k)
        {
            const std::string libor = k == 1 ? first : "libor";
            const std::string coupon = "max(0.06 - " + libor + ", 0)";
            target += script_year(k) + "\n";
            if (k == 1)
                target += "    paid = " + coupon + "\n    alive = 1\n    pays 100 * (" + coupon + " - 0.02)\n";
            else
                target += "    if alive > 0.5 then\n        pays 100 * (" + coupon + " - 0.02)\n        paid = paid + " +
                          coupon + "\n    endIf\n";
            target += "    if paid >= 0.12 then\n        alive = 0\n    endIf\n";
            if (k < 10)
                target += fixing(k);

            average += script_year(k) + "\n";
            average += k == 1 ? "    sum = " + first + "\n" : "    sum = sum + libor\n";
            average += k < 10 ? "    pays 0 - 0.6\n" + fixing(k) : "    pays 1000 * max(sum / 10 - 0.04, 0)\n";

            // The right to enter, each year, a payer swap to year 10, settled in
            // cash, against a yearly premium until it is used.
            bermudan += script_year(k) + "\n";
            if (k == 1)
                bermudan += "    alive = 1\n";
            bermudan += "    if alive > 0.5 then\n        pays 0 - 0.6\n    endIf\n";
            if (k < 10)
            {
                std::string annuity;
                for (int i = k + 1; i <= 10; ++i)
                    annuity += (annuity.empty() ? "" : " + ") + ("df(" + script_year(i) + ")");
                bermudan += "    here = 100 * (1 - df(" + script_year(10) + ") - " + number(par) + " * (" + annuity +
                            "))\n    if here > 0 and exercise(here) then\n        pays here\n        alive = 0\n    endIf\n";
            }
        }
        return {{"swap", payer_swap_script(m, 10, par)},
                {"ratchet", ratchet},
                {"target redemption", target},
                {"average call", average},
                {"bermudan", bermudan}};
    }
} // namespace quantModeling::testing_support

#endif // QM_TESTS_SUPPORT_RATE_SCRIPTS_HPP
