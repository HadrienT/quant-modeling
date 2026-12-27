#ifndef QM_TESTS_SUPPORT_SPY_SLV_HPP
#define QM_TESTS_SUPPORT_SPY_SLV_HPP

// SPY's calibrated SLV on its frozen market of 2026-12-04 and a three-year
// autocall, its thresholds smoothed as the page's greeks run smooths them
// (issue #894): 2 kappa theta / xi^2 = 0.18 and a leverage steep in the spot,
// where the other fixtures have 0.42 and a mild one.

#include "../../benchmarks/slv_market.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace quantModeling::spy_test
{
    struct SpySlv
    {
        qm_bench::Market market;
        SLVLeverageGrid leverage;

        /// `file`: benchmarks/data/slv_spy_2026-12-04.txt. The site's
        /// calibration on a coarser grid (a second instead of ten).
        explicit SpySlv(const std::string &file)
            : market(qm_bench::read_fixture(file))
        {
            SLVPdeCalibrationSettings s;
            s.steps_per_year = 50;
            s.x_concentration = 0.5;
            s.corrector_iterations = 1;
            leverage = calibrate_slv_leverage_pde(market.spot, market.rate, market.dividend, market.heston,
                                                  market.K_grid, market.T_grid, market.sigma_loc, s, &*market.curve);
        }

        /// The vol of vol at which Feller's condition just holds.
        HestonParams at_feller() const
        {
            HestonParams h = market.heston;
            h.xi = std::sqrt(2.0 * h.kappa * h.theta);
            return h;
        }

        /// The fit with the long-run variance one ulp higher.
        static HestonParams one_ulp_up(HestonParams h)
        {
            h.theta = std::nextafter(h.theta, 1.0);
            return h;
        }

        template <class T>
        std::unique_ptr<SLVSimModel<T>> model(const HestonParams &h) const
        {
            auto m = std::make_unique<SLVSimModel<T>>(
                T(market.spot), T(0.0), T(0.0), T(h.v0), T(h.kappa), T(h.theta), T(h.xi), T(h.rho), leverage.K_grid,
                leverage.T_grid, std::vector<T>(leverage.leverage.begin(), leverage.leverage.end()), 1.0 / 504.0);
            m->set_forward_curve(*market.curve);
            return m;
        }

        template <class T>
        ScriptedProduct<T> autocall() const
        {
            const Date start = Date::from_iso("2026-12-04");
            ScriptSettings s;
            s.fuzzy = true;
            s.default_eps = 0.05 * market.spot;
            return ScriptedProduct<T>(
                "2026-12-04\n    s0 = spot()\n    alive = 1\n"
                "2027-12-04\n    if spot() >= s0 then\n        pays 1080\n        alive = 0\n    endIf\n"
                "2028-12-04\n    if spot() >= s0 then\n        pays alive * 1160\n        alive = 0\n    endIf\n"
                "2029-12-04\n    if spot() >= s0 then\n        pays alive * 1240\n    else\n"
                "        if spot() < 0.6 * s0 then pays alive * 1000 * spot() / s0 else pays alive * 1000 endIf\n"
                "    endIf\n",
                ValuationContext{start}, s, {{start, {market.spot}}});
        }
    };
} // namespace quantModeling::spy_test

#endif // QM_TESTS_SUPPORT_SPY_SLV_HPP
