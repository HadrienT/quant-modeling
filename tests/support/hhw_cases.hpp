#ifndef QM_TESTS_SUPPORT_HHW_CASES_HPP
#define QM_TESTS_SUPPORT_HHW_CASES_HPP

#include "quantModeling/core/date.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

/**
 * @file hhw_cases.hpp
 * @brief The Heston-Hull-White markets and scripts on which the IR's step
 *        (#751) must be the CPU model's: every branch of the step, and
 *        everything a script reads of a date.
 */
namespace quantModeling::test_support::hhw
{
    inline const Date kToday = Date::from_iso("2024-06-03");

    struct Market
    {
        std::string name;
        scripting::ScriptModelSpec spec;
    };

    inline scripting::ScriptModelSpec spec(HestonParams heston, double rho_sr, double rho_vr, double max_dt,
                                           double hw_sigma = 0.012)
    {
        scripting::ScriptModelSpec s;
        s.model = "heston_hull_white";
        s.spot = 100.0;
        s.dividend = 0.01;
        s.heston = heston;
        s.hw_mean_reversion = 0.05;
        s.hw_sigma = hw_sigma;
        s.hw_rho = rho_sr;
        s.hw_rho_variance = rho_vr;
        for (const double t : {0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0})
        {
            s.curve_times.push_back(t);
            s.curve_dfs.push_back(std::exp(-(0.03 + 0.0015 * t) * t));
        }
        s.max_dt = max_dt;
        return s;
    }

    inline std::vector<Market> markets()
    {
        std::vector<Market> out{
            // Feller violated: both of QE's branches, the coupling table's jump
            {"feller violated", spec({0.04, 0.5, 0.04, 1.0, -0.9}, -0.3, 0.2, 1.0 / 12.0, 0.09)},
            {"equity index", spec({0.03, 1.8, 0.05, 0.6, -0.7}, 0.3, -0.2, 1.0 / 52.0)},
            // xi sqrt(dt) small: past the coupling table's last node
            {"small vol of vol", spec({0.04, 1.5, 0.04, 0.005, -0.5}, 0.4, 0.3, 1.0 / 52.0)},
            {"no rates correlation", spec({0.04, 1.5, 0.04, 0.5, -0.5}, 0.0, 0.0, 1.0 / 12.0)},
            // the spot's loading on the rate's noise at its cap
            {"variance started at zero", spec({0.0, 0.5, 0.04, 1.0, 0.0}, -0.8, 0.5, 1.0 / 4.0)},
            {"variance and rates tied", spec({0.04, 0.5, 0.04, 1.0, -0.4}, -0.4, 1.0, 1.0 / 12.0)},
        };
        Market carry{"dividend and repo curve", spec({0.04, 1.0, 0.05, 0.8, -0.6}, 0.25, -0.1, 1.0 / 24.0)};
        for (const double t : {0.5, 1.0, 2.0, 5.0})
        {
            carry.spec.carry_times.push_back(t);
            carry.spec.carry_dfs.push_back(std::exp(-0.004 * t * (1.0 + t)));
        }
        out.push_back(carry);
        return out;
    }

    struct Product
    {
        std::string name, script;
    };

    inline std::vector<Product> products()
    {
        return {
            {"call", "2025-12-01\n    pays max(spot() - 100, 0)\n"},
            {"asian", "2024-09-02\n    s = spot()\n2024-12-02\n    s = s + spot()\n2025-06-02\n"
                      "    s = s + spot()\n    pays max(s / 3 - 100, 0)\n"},
            {"bond option", "2025-06-02\n    pays max(df(2028-06-01) - 0.89, 0) * 100 + df(2026-06-01)\n"
                            "2026-06-01\n    pays 100 * df(2027-06-01)\n"},
            {"forward", "2025-06-02\n    pays max(fwd(2026-06-01) - 100, 0) + 0.1 * fwd(2027-06-01)\n"},
            {"variance", "2025-06-02\n    v0 = vol()\n2026-06-01\n    pays 100 * max(vol() - v0, 0)\n"},
            {"last step", "2025-06-02\n    pays lastStepCall(100) + 2 * lastStepPut(95) + 10 * lastStepDigital(105)\n"},
        };
    }
} // namespace quantModeling::test_support::hhw

#endif // QM_TESTS_SUPPORT_HHW_CASES_HPP
