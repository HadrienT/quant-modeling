#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/market/slv_calibration.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quantModeling
{
    SLVLeverageGrid calibrate_slv_leverage_pde(Real s0, Real r, Real q, const HestonParams &heston,
                                               const std::vector<Real> &K_grid, const std::vector<Real> &T_grid,
                                               const std::vector<Real> &sigma_loc,
                                               const SLVPdeCalibrationSettings &settings, const ForwardCurve *forwards)
    {
        if (T_grid.empty() || !(T_grid.back() > 0.0))
            throw std::invalid_argument("calibrate_slv_leverage_pde: needs a positive horizon");
        const Time T = T_grid.back();
        const GridLocalVol vol(K_grid, T_grid, sigma_loc);
        pde::PdeModel2D model;
        model.curve = forwards != nullptr ? *forwards : ForwardCurve::flat(s0, r, q);
        model.heston = heston;
        pde::SlvPdeSettings st;
        st.x_intervals = settings.x_intervals;
        st.x_concentration = settings.x_concentration;
        st.v_intervals = settings.v_intervals;
        st.time_steps = std::max<std::size_t>(50, static_cast<std::size_t>(std::ceil(settings.steps_per_year * T)));
        st.leverage_floor = settings.leverage_floor;
        st.leverage_cap = settings.leverage_cap;
        st.corrector_iterations = settings.corrector_iterations;
        st.douglas_theta = settings.douglas_theta;
        st.time_power = settings.time_power;
        st.v_max_tail = settings.v_max_tail;
        st.max_diffusion_number = settings.max_diffusion_number;
        const pde::SlvPdeCalibration cal = pde::solve_forward_2d(model, T, &vol, st);

        // A fixed strike axis: the grid's spots at today's level.
        SLVLeverageGrid out;
        const auto &x = cal.xgrid.x;
        for (Real xi : x)
            out.K_grid.push_back(model.curve.spot() * std::exp(xi));
        out.T_grid.push_back(0.0);
        for (const pde::PdeStep &s : cal.plan)
            out.T_grid.push_back(s.t1);
        const std::size_t nK = out.K_grid.size(), nT = out.T_grid.size();
        out.leverage.assign(nK * nT, 1.0);
        for (std::size_t n = 0; n + 1 < nT; ++n)
        {
            const pde::PdeStep &s = cal.plan[n];
            const Real lnF = std::log(model.curve.forward(0.5 * (s.t0 + s.t1)) / model.curve.spot());
            const auto &L = cal.leverage[n];
            for (std::size_t i = 0; i < nK; ++i)
            {
                // x on step n's own frame: ln(K / F(t_mid)).
                const Real xk = x[i] - lnF;
                Real v;
                if (xk <= x.front())
                    v = L.front();
                else if (xk >= x.back())
                    v = L.back();
                else
                {
                    const auto it = std::upper_bound(x.begin(), x.end(), xk);
                    const std::size_t k = static_cast<std::size_t>(it - x.begin());
                    const Real w = (xk - x[k - 1]) / (x[k] - x[k - 1]);
                    v = (1.0 - w) * L[k - 1] + w * L[k];
                }
                out.leverage[i * nT + n] = v;
            }
        }
        for (std::size_t i = 0; i < nK; ++i)
            out.leverage[i * nT + nT - 1] = out.leverage[i * nT + nT - 2];
        out.clamped_mass = cal.clamped_mass;
        return out;
    }

} // namespace quantModeling
