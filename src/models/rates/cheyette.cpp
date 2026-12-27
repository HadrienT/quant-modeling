#include "quantModeling/models/rates/cheyette.hpp"

#include "quantModeling/models/rates/vasicek_series.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace quantModeling
{

    CheyetteModel::CheyetteModel(Real mean_reversion, Real sigma, DiscountCurve discount, DiscountCurve projection)
        : a_(mean_reversion), sigma_(sigma), discount_(std::move(discount)), projection_(std::move(projection))
    {
        if (!std::isfinite(a_))
            throw InvalidInput("CheyetteModel: the mean reversion must be finite");
        if (!(sigma_ > 0.0) || !std::isfinite(sigma_))
            throw InvalidInput("CheyetteModel: sigma must be > 0 and finite");
    }

    CheyetteModel::CheyetteModel(Real mean_reversion, Real sigma, DiscountCurve discount)
        : CheyetteModel(mean_reversion, sigma, discount, discount)
    {
    }

    Real CheyetteModel::G(Time t, Time T) const
    {
        return (T - t) * vasicek_series::phi(a_ * (T - t));
    }

    Real CheyetteModel::zcb(Time t, Time T, Real x, Real y) const
    {
        const Real g = G(t, T);
        return discount_.discount(T) / discount_.discount(t) * std::exp(-g * x - 0.5 * g * g * y);
    }

    CheyetteModel::Step::Step(Real mean_reversion, Real sigma, Time dt)
    {
        if (!(dt > 0.0))
            throw InvalidInput("CheyetteModel: a step must have a positive length");
        const Real k = mean_reversion * dt, s2 = sigma * sigma;
        decay_ = std::exp(-k);
        G_ = dt * vasicek_series::phi(k);
        // int_0^dt G(u)^2 du = -dt^3 g2(a dt), by series where its closed
        // form cancels.
        const Real J = -dt * dt * dt * vasicek_series::g2(k);
        const Real variance_x = s2 * G_ * 0.5 * (1.0 + decay_);
        const Real covariance = s2 * 0.5 * G_ * G_;
        gain_y_ = variance_x;
        mean_x_ = covariance;
        mean_i_ = 0.5 * s2 * J;
        sd_x_ = std::sqrt(variance_x);
        cross_ = covariance / sd_x_;
        rest_ = std::sqrt(std::max(s2 * J - cross_ * cross_, Real(0.0)));
    }

} // namespace quantModeling
