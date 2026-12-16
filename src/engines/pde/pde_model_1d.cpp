#include "quantModeling/engines/pde/pde_model_1d.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling::pde
{
    LocalVolPdeModel1D::LocalVolPdeModel1D(ForwardCurve curve, const IVolatility &vol)
        : curve_(std::move(curve)), vol_(vol), flat_(dynamic_cast<const FlatVol *>(&vol) != nullptr), grid_(dynamic_cast<const GridLocalVol *>(&vol))
    {
    }

    std::vector<std::pair<Time, Time>> LocalVolPdeModel1D::time_jumps() const
    {
        // A flat vol does not read S: the forward's jumps leave it alone.
        std::vector<std::pair<Time, Time>> jumps;
        if (flat_)
            return jumps;
        // Two pillars closer than this are one jump (kJumpSegment, about
        // five minutes, in pde_solver_1d.hpp).
        constexpr Time kJump = 1e-5;
        const auto add = [&](const std::vector<Time> &t)
        {
            for (std::size_t j = 0; j + 1 < t.size(); ++j)
                if (t[j] > 0.0 && t[j + 1] - t[j] < kJump)
                    jumps.push_back({t[j], t[j + 1]});
        };
        if (grid_ != nullptr)
            add(grid_->T_grid());
        add(curve_.pillar_times());
        std::sort(jumps.begin(), jumps.end());
        return jumps;
    }

    Real LocalVolPdeModel1D::coefficients_adjoint(Time t, const std::vector<Real> &x, const Coefficients1D &coef_bar,
                                                  PdeSensitivities1D &sens) const
    {
        const Real F = curve_.forward(t);
        Real shift_bar = 0.0;
        if (grid_ != nullptr && sens.vol_nodes.size() != grid_->sigma_loc().size())
            sens.vol_nodes.assign(grid_->sigma_loc().size(), 0.0);
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            const Real ab = coef_bar.a[i];
            if (ab == 0.0)
                continue;
            const Real S = F * std::exp(x[i]);
            if (grid_ != nullptr)
            {
                int idx[8];
                Real w[8], dsdS = 0.0;
                const Real sigma = grid_->value_weights(S, t, idx, w, dsdS);
                if (!(sigma > Real(1e-6)))
                    continue; // floored: no sensitivity
                const Real sb = ab * sigma;
                sens.vol_parallel += sb;
                for (int k = 0; k < 8; ++k)
                    sens.vol_nodes[static_cast<std::size_t>(idx[k])] += sb * w[k];
                shift_bar += sb * dsdS * S;
                continue;
            }
            const Real sigma = vol_.value(S, t);
            const Real sb = ab * sigma;
            sens.vol_parallel += sb;
            if (!flat_)
            {
                const Real eps = 1e-6;
                const Real slope = (vol_.value(S * std::exp(eps), t) - vol_.value(S * std::exp(-eps), t)) / (2.0 * eps);
                shift_bar += sb * slope;
            }
        }
        return shift_bar;
    }

    void LocalVolPdeModel1D::coefficients(Time t, const std::vector<Real> &x, std::vector<Real> &a,
                                          std::vector<Real> &b, std::vector<Real> &c) const
    {
        const Real F = curve_.forward(t);
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            const Real sigma = vol_.value(F * std::exp(x[i]), t);
            a[i] = 0.5 * sigma * sigma;
            b[i] = 0.0;
            c[i] = 0.0;
        }
    }

    Real LocalVolPdeModel1D::reference_vol(Time horizon) const
    {
        if (flat_)
            return vol_.value(curve_.spot(), 0.0);
        // The largest vol over a few dates and +-3 standard deviations of
        // the spot, the deviation measured with the vol at the money.
        const Real atm = vol_.value(curve_.spot(), 0.0);
        const Real sd = std::max(atm, 0.05) * std::sqrt(std::max(horizon, 1.0 / 365.0));
        Real vmax = atm;
        for (int it = 0; it <= 4; ++it)
        {
            const Time t = horizon * static_cast<Real>(it) / 4.0;
            const Real F = curve_.forward(t);
            for (int iz = -3; iz <= 3; ++iz)
                vmax = std::max(vmax, vol_.value(F * std::exp(static_cast<Real>(iz) * sd), t));
        }
        return vmax;
    }

} // namespace quantModeling::pde
