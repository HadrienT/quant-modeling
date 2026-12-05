#include "quantModeling/engines/pde/pde_model_1d.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling::pde
{
    LocalVolPdeModel1D::LocalVolPdeModel1D(ForwardCurve curve, const IVolatility &vol)
        : curve_(std::move(curve)), vol_(vol), flat_(dynamic_cast<const FlatVol *>(&vol) != nullptr)
    {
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
