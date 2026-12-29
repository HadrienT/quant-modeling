#ifndef QM_TESTS_SUPPORT_PREINTEGRATION_SLV_HPP
#define QM_TESTS_SUPPORT_PREINTEGRATION_SLV_HPP

#include "quantModeling/core/date.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"

#include <string>
#include <vector>

// SLV's preintegrated risks by the script's IR (issue #747): the CPU's test
// (testPreintegrationSlvIr.cpp) and the kernels' (gpu/testGpuPreintegration.cpp).

namespace quantModeling::test_support::preintegration_slv
{
    struct Named
    {
        const char *name;
        std::string script;
    };

    inline std::vector<Named> products()
    {
        const auto weekly = [](const std::string &knock_outs, const std::string &payment)
        {
            return "schedule(2026-01-02, 2026-12-31, 1W, US, F)\n" + knock_outs + "2027-01-01\n" + knock_outs +
                   "    pays " + payment + "\n";
        };
        return {{"digital", "2027-01-01\n    if spot() > 100 then pays 100 endIf\n"},
                {"up-and-out", weekly("    knockOutAbove(130)\n", "max(spot() - 100, 0)")},
                {"double no-touch", weekly("    knockOutBelow(80)\n    knockOutAbove(130)\n", "100")},
                // roots shared by two knock-out sets, a memory coupon, and a
                // redemption that moves with the spot
                {"autocall", "2026-04-01\n    miss = 0\n    knockOutAbove(105, 104)\n"
                             "    if spot() > 80 then pays 4 else miss = 1 endIf\n"
                             "2026-09-01\n    knockOutAbove(105, 104 + 4 * miss)\n"
                             "2027-01-01\n    if spot() > 80 then pays 104 + 4 * miss else pays spot() endIf\n"}};
    }

    template <class T = Real>
    ScriptedProduct<T> product(const std::string &script)
    {
        ScriptSettings s;
        s.preintegration = true;
        return ScriptedProduct<T>(script, ValuationContext{Date::from_iso("2026-01-01")}, s);
    }

    /// SPY's fit of 2026-11-18 (Feller 0.13) under a bent leverage, weekly
    /// steps. `steep`: a far more bent one, where levels have no root within
    /// the walks' reach and ln S jumps along the line. `xi`: kXiAtFeller where
    /// two machines must agree to the rounding.
    constexpr double kV0 = 0.0485, kXi = 1.377;
    constexpr double kXiAtFeller = 0.49; ///< 2 kappa theta / xi^2 = 1.03
    template <class T = Real>
    SLVSimModel<T> slv(bool steep = false, double xi = kXi, double v0 = kV0)
    {
        const std::vector<Real> K{10.0, 70.0, 85.0, 100.0, 115.0, 135.0, 300.0}, times{0.25, 0.5, 1.0};
        std::vector<T> L;
        const std::vector<double> by_strike = steep ? std::vector<double>{3.0, 2.2, 1.6, 1.0, 0.5, 0.3, 0.2}
                                                    : std::vector<double>{1.5, 1.35, 1.15, 1.0, 0.82, 0.85, 0.7};
        for (const double bent : by_strike)
            for (const double later : {1.0, 1.05, 1.1})
                L.push_back(T(bent * later));
        return SLVSimModel<T>(T(100.0), T(0.05), T(0.02), T(v0), T(3.314), T(0.0374), T(xi), T(-0.70), K, times, L,
                              1.0 / 52.0);
    }
} // namespace quantModeling::test_support::preintegration_slv

#endif // QM_TESTS_SUPPORT_PREINTEGRATION_SLV_HPP
