#include "quantModeling/models/rates/cheyette_sv.hpp"

#include "quantModeling/models/rates/vasicek_series.hpp"

#include <algorithm>
#include <utility>

namespace quantModeling
{

    CheyetteSvModel::CheyetteSvModel(CheyetteSvParams params, DiscountCurve discount, DiscountCurve projection)
        : p_(std::move(params)), discount_(std::move(discount)), projection_(std::move(projection))
    {
        if (!std::isfinite(p_.mean_reversion))
            throw InvalidInput("CheyetteSvModel: the mean reversion must be finite");
        if (!(p_.kappa1 >= 0.0) || !(p_.kappa2 >= 0.0) || !std::isfinite(p_.kappa1 + p_.kappa2))
            throw InvalidInput("CheyetteSvModel: kappa1 and kappa2 must be >= 0 and finite");
        if (!(p_.theta > 0.0) || !(p_.sigma0 > 0.0) || !std::isfinite(p_.theta + p_.sigma0))
            throw InvalidInput("CheyetteSvModel: theta and sigma0 must be > 0 and finite");
        const std::size_t n = p_.bucket_ends.size() + 1;
        if (p_.alpha.size() != n || p_.beta.size() != n || p_.epsilon.size() != n)
            throw InvalidInput("CheyetteSvModel: one alpha, beta and epsilon per bucket");
        Time previous = 0.0;
        for (const Time t : p_.bucket_ends)
        {
            if (!(t > previous) || !std::isfinite(t))
                throw InvalidInput("CheyetteSvModel: the bucket ends must be increasing and > 0");
            previous = t;
        }
        for (std::size_t i = 0; i < n; ++i)
            if (!(p_.alpha[i] > 0.0) || !(p_.epsilon[i] >= 0.0) || !std::isfinite(p_.alpha[i] + p_.beta[i] + p_.epsilon[i]))
                throw InvalidInput("CheyetteSvModel: alpha must be > 0, epsilon >= 0, all finite");
    }

    CheyetteSvModel::CheyetteSvModel(CheyetteSvParams params, DiscountCurve discount)
        : CheyetteSvModel(std::move(params), discount, discount)
    {
    }

    std::size_t CheyetteSvModel::bucket(Time t) const
    {
        const auto &ends = p_.bucket_ends;
        return static_cast<std::size_t>(std::upper_bound(ends.begin(), ends.end(), t) - ends.begin());
    }

    Real CheyetteSvModel::G(Time t, Time T) const
    {
        return (T - t) * vasicek_series::phi(p_.mean_reversion * (T - t));
    }

    CheyetteSvModel::Step::Step(const CheyetteSvParams &p, std::size_t bucket, Time dt)
        : alpha_(p.alpha[bucket]), beta_(p.beta[bucket]), t_(0.5 * dt), Dm_(std::exp(-0.25 * p.mean_reversion * dt))
    {
        if (!(dt > 0.0))
            throw InvalidInput("CheyetteSvModel: a step must have a positive length");
        const Real epsilon = p.epsilon[bucket];
        vol_w_ = beta_ * std::sqrt(dt);
        vol_b_ = epsilon * std::sqrt(0.5 * dt);
        alpha_sqrt_dt_ = alpha_ * std::sqrt(dt);
        // sigma' = a + c sigma - kappa2 sigma^2, the drift less nu^2 sigma / 2
        // (Stratonovich): a homography of sigma, with w^2 = c^2/4 + a kappa2.
        const Real a = p.kappa1 * p.theta;
        const Real c = p.kappa2 * p.theta - p.kappa1 - 0.5 * (beta_ * beta_ + epsilon * epsilon);
        const Real w = std::sqrt(0.25 * c * c + a * p.kappa2), t = 0.25 * dt;
        const Real C = std::cosh(w * t), S = w * t > 1e-8 ? std::sinh(w * t) / w : t;
        num0_ = a * S;
        num1_ = C + 0.5 * c * S;
        den0_ = C - 0.5 * c * S;
        den1_ = p.kappa2 * S;
    }

} // namespace quantModeling
