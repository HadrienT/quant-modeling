#include "quantModeling/models/commodity/schwartz_smith.hpp"

#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{

    SchwartzSmithModel::SchwartzSmithModel(Real s0, Real r, Real chi0, Real kappa, Real sigma_chi, Real mu_xi,
                                           Real sigma_xi, Real rho, Real lambda_chi)
        : s0_(s0), r_(r), chi0_(chi0), kappa_(kappa), sigma_chi_(sigma_chi), mu_xi_(mu_xi), sigma_xi_(sigma_xi), rho_(rho), lambda_chi_(lambda_chi)
    {
        if (!(s0 > 0.0))
            throw InvalidInput("SchwartzSmithModel: s0 must be > 0");
        if (!(kappa > 0.0))
            throw InvalidInput("SchwartzSmithModel: kappa must be > 0");
        if (!(sigma_chi >= 0.0) || !(sigma_xi >= 0.0))
            throw InvalidInput("SchwartzSmithModel: sigma_chi and sigma_xi must be >= 0");
        if (!(rho >= -1.0 && rho <= 1.0))
            throw InvalidInput("SchwartzSmithModel: rho must be in [-1, 1]");
    }

    Real SchwartzSmithModel::xi0() const
    {
        return std::log(s0_) - chi0_;
    }

    Real SchwartzSmithModel::discount(Time t) const
    {
        return std::exp(-r_ * t);
    }

    Real SchwartzSmithModel::log_futures_drift(Time tau) const
    {
        // E[ln S_tau] - e^{-kappa tau} chi0 - xi0 plus half the variance of ln S_tau.
        const Real e1 = -std::expm1(-kappa_ * tau), e2 = -std::expm1(-2.0 * kappa_ * tau);
        const Real mean = mu_xi_ * tau - e1 * lambda_chi_ / kappa_;
        const Real var = e2 * sigma_chi_ * sigma_chi_ / (2.0 * kappa_) + sigma_xi_ * sigma_xi_ * tau +
                         2.0 * e1 * rho_ * sigma_chi_ * sigma_xi_ / kappa_;
        return mean + 0.5 * var;
    }

    Real SchwartzSmithModel::futures_given_state(Real chi, Real xi, Time tau) const
    {
        if (tau < 0.0)
            throw InvalidInput("SchwartzSmithModel: the futures has matured (T < t)");
        return std::exp(std::exp(-kappa_ * tau) * chi + xi + log_futures_drift(tau));
    }

    Real SchwartzSmithModel::futures(Time T) const
    {
        return futures_given_state(chi0_, xi0(), T);
    }

    Real SchwartzSmithModel::log_futures_variance(Time t, Time T) const
    {
        if (t < 0.0 || T < t)
            throw InvalidInput("SchwartzSmithModel: needs 0 <= t <= T");
        // ln F_{T,t} = a chi_t + xi_t + const, a = e^{-kappa (T - t)}.
        const Real a = std::exp(-kappa_ * (T - t));
        const Real var_chi = -std::expm1(-2.0 * kappa_ * t) * sigma_chi_ * sigma_chi_ / (2.0 * kappa_);
        const Real var_xi = sigma_xi_ * sigma_xi_ * t;
        const Real cov = -std::expm1(-kappa_ * t) * rho_ * sigma_chi_ * sigma_xi_ / kappa_;
        return a * a * var_chi + var_xi + 2.0 * a * cov;
    }

    Real SchwartzSmithModel::futures_option(Time t, Time T, Real strike, bool is_call) const
    {
        if (!(t > 0.0))
            throw InvalidInput("SchwartzSmithModel: the option expiry must be > 0");
        if (!(strike > 0.0))
            throw InvalidInput("SchwartzSmithModel: the strike must be > 0");
        const Real F = futures(T);
        const Real var = log_futures_variance(t, T);
        const Real phi = is_call ? 1.0 : -1.0;
        if (!(var > 0.0))
            return discount(t) * std::max(phi * (F - strike), 0.0);
        const Real s = std::sqrt(var);
        const Real d1 = std::log(F / strike) / s + 0.5 * s;
        return discount(t) * phi * (F * norm_cdf(phi * d1) - strike * norm_cdf(phi * (d1 - s)));
    }

} // namespace quantModeling
