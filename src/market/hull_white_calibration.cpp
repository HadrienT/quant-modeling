#include "quantModeling/market/hull_white_calibration.hpp"

#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/market/calibration/objective_function.hpp"

#include <cmath>
#include <numeric>

namespace quantModeling
{
    namespace
    {
        constexpr Real kBp = 1e4;
        constexpr Real kMinA = 1e-4, kMaxA = 1.0, kMinSigma = 1e-5, kMaxSigma = 0.2;

        /// Whether a fitted mean reversion is inside its bounds: at one of them
        /// only σ follows the quotes.
        bool inside_bounds(Real a)
        {
            return a > kMinA * (1.0 + 1e-6) && a < kMaxA * (1.0 - 1e-6);
        }

        struct AtmSwaption
        {
            Swaption swaption;
            Real forward;
            Real annuity;
        };

        AtmSwaption atm_swaption(const DiscountCurve &discount, const DiscountCurve &projection, Time expiry,
                                 Time tenor, int fixed_frequency, int float_frequency)
        {
            Swaption s(make_swap(expiry, tenor, 0.0, fixed_frequency, float_frequency), expiry);
            const SwaptionForward f = swaption_forward(s, MultiCurve{discount, projection});
            s.swap.fixed_rate = f.forward;
            return {s, f.forward, f.annuity};
        }

        Real model_vol(const HullWhiteCurveModel &model, const AtmSwaption &atm)
        {
            const Real price = hull_white_european_swaption(atm.swaption, model);
            return bachelier_implied_vol(true, price, atm.forward, atm.forward, atm.swaption.expiry, atm.annuity);
        }

        class HullWhiteObjective final : public calibration::ObjectiveFunction
        {
          public:
            HullWhiteObjective(const DiscountCurve &discount, const DiscountCurve &projection,
                               std::vector<AtmSwaption> atms, std::vector<SwaptionVolQuote> quotes,
                               std::optional<Real> fixed_a)
                : discount_(discount), projection_(projection), atms_(std::move(atms)), quotes_(std::move(quotes)), fixed_a_(fixed_a)
            {
            }

            std::size_t num_params() const override { return fixed_a_ ? 1 : 2; }
            std::size_t num_residuals() const override { return quotes_.size(); }

            HullWhiteCurveModel model(const std::vector<Real> &p) const
            {
                return fixed_a_ ? HullWhiteCurveModel(*fixed_a_, p[0], discount_, projection_)
                                : HullWhiteCurveModel(p[0], p[1], discount_, projection_);
            }

            std::vector<Real> residuals(const std::vector<Real> &p) const override
            {
                const HullWhiteCurveModel m = model(p);
                std::vector<Real> r(quotes_.size());
                for (std::size_t i = 0; i < quotes_.size(); ++i)
                {
                    const Real v = model_vol(m, atms_[i]);
                    // A price Bachelier cannot invert is a failed point, not a
                    // zero residual: a large finite penalty keeps LM away.
                    r[i] = std::isfinite(v) ? (v - quotes_[i].normal_vol) * kBp : 1e3;
                }
                return r;
            }

            std::vector<Real> weights() const override
            {
                std::vector<Real> w;
                for (const SwaptionVolQuote &q : quotes_)
                    w.push_back(q.weight);
                return w;
            }

            std::vector<Real> lower_bounds() const override
            {
                return fixed_a_ ? std::vector<Real>{kMinSigma} : std::vector<Real>{kMinA, kMinSigma};
            }
            std::vector<Real> upper_bounds() const override
            {
                return fixed_a_ ? std::vector<Real>{kMaxSigma} : std::vector<Real>{kMaxA, kMaxSigma};
            }

          private:
            const DiscountCurve &discount_;
            const DiscountCurve &projection_;
            std::vector<AtmSwaption> atms_;
            std::vector<SwaptionVolQuote> quotes_;
            std::optional<Real> fixed_a_;
        };
    } // namespace

    Real hull_white_atm_normal_vol(const HullWhiteCurveModel &model, Time expiry, Time tenor, int fixed_frequency,
                                   int float_frequency)
    {
        return model_vol(model, atm_swaption(model.discount(), model.projection(), expiry, tenor, fixed_frequency,
                                             float_frequency));
    }

    HullWhiteCalibration calibrate_hull_white(const DiscountCurve &discount, const DiscountCurve &projection,
                                              const std::vector<SwaptionVolQuote> &quotes, int fixed_frequency,
                                              int float_frequency, std::optional<Real> fixed_mean_reversion,
                                              const calibration::StopTest &stop)
    {
        if (quotes.empty())
            throw InvalidInput("calibrate_hull_white: need at least one swaption quote");
        if (!fixed_mean_reversion && quotes.size() < 2)
            throw InvalidInput("calibrate_hull_white: fitting both a and sigma needs at least two quotes");
        std::vector<AtmSwaption> atms;
        Real mean_vol = 0.0;
        for (const SwaptionVolQuote &q : quotes)
        {
            if (!(q.expiry > 0.0) || !(q.tenor > 0.0) || !(q.normal_vol > 0.0))
                throw InvalidInput("calibrate_hull_white: expiry, tenor and vol must be > 0");
            atms.push_back(atm_swaption(discount, projection, q.expiry, q.tenor, fixed_frequency, float_frequency));
            mean_vol += q.normal_vol / static_cast<Real>(quotes.size());
        }
        if (fixed_mean_reversion && !(*fixed_mean_reversion >= kMinA && *fixed_mean_reversion <= kMaxA))
            throw InvalidInput("calibrate_hull_white: the fixed mean reversion must lie in [1e-4, 1]");

        const HullWhiteObjective objective(discount, projection, atms, quotes, fixed_mean_reversion);
        // σ of a short rate is close to the normal vol of short swap rates.
        std::vector<Real> guess = fixed_mean_reversion ? std::vector<Real>{mean_vol}
                                                       : std::vector<Real>{0.03, mean_vol};
        HullWhiteCalibration out;
        // Each residual inverts a price to a vol: the cost carries ~1e-12 of
        // noise, below which no step can decrease it. Stop on a relative
        // decrease of 1e-10 rather than exhaust λ at that noise floor.
        calibration::LevenbergMarquardtSettings settings;
        settings.cost_tol = 1e-10;
        settings.step_tol = 1e-10;
        settings.stop = stop;
        out.report = calibration::levenberg_marquardt(objective, guess, settings);
        const std::vector<Real> &p = out.report.params;
        out.mean_reversion = fixed_mean_reversion ? *fixed_mean_reversion : p[0];
        out.sigma = fixed_mean_reversion ? p[0] : p[1];
        out.mean_reversion_free = !fixed_mean_reversion && inside_bounds(out.mean_reversion);
        const HullWhiteCurveModel model = objective.model(p);
        for (std::size_t i = 0; i < quotes.size(); ++i)
        {
            out.strikes.push_back(atms[i].forward);
            out.market_vols.push_back(quotes[i].normal_vol);
            out.model_vols.push_back(model_vol(model, atms[i]));
        }
        return out;
    }

    HullWhiteCalibrationSensitivity hull_white_calibration_sensitivity(const HullWhiteCurveModel &model,
                                                                       const std::vector<SwaptionVolQuote> &quotes,
                                                                       int fixed_frequency, int float_frequency,
                                                                       bool mean_reversion_fixed)
    {
        if (quotes.empty())
            throw InvalidInput("Hull-White calibration risks: need the swaption volatilities the model was "
                               "calibrated to");
        const DiscountCurve &curve = model.discount();
        const std::vector<Time> &pillars = curve.pillar_times();
        const std::size_t K = pillars.size();
        std::vector<Real> zero;
        for (std::size_t k = 0; k < K; ++k)
            zero.push_back(-std::log(curve.pillar_discount_factors()[k]) / pillars[k]);
        const auto from_zero_rates = [&](const std::vector<Real> &z)
        {
            std::vector<Real> dfs;
            for (std::size_t k = 0; k < K; ++k)
                dfs.push_back(std::exp(-z[k] * pillars[k]));
            return DiscountCurve(pillars, dfs, curve.extrapolation());
        };
        /// Solves the 1 × 1 or 2 × 2 system A x = b.
        const auto solve = [](const std::array<std::array<Real, 2>, 2> &A, const std::array<Real, 2> &b,
                              std::size_t n) -> std::array<Real, 2>
        {
            if (n == 1)
                return {b[0] / A[0][0], 0.0};
            const Real det = A[0][0] * A[1][1] - A[0][1] * A[1][0];
            if (!(std::abs(det) > 0.0))
                throw InvalidInput("Hull-White calibration risks: the swaption volatilities do not determine a and "
                                   "sigma separately; fix the mean reversion");
            return {(b[0] * A[1][1] - b[1] * A[0][1]) / det, (A[0][0] * b[1] - A[1][0] * b[0]) / det};
        };

        const Real a = model.mean_reversion(), sigma = model.sigma();
        const bool a_free = !mean_reversion_fixed && inside_bounds(a);
        const std::size_t n_theta = a_free ? 2 : 1;
        const std::size_t n = quotes.size();
        const auto model_vols = [&](Real a_, Real sigma_, const DiscountCurve &c)
        {
            const HullWhiteCurveModel m(a_, sigma_, c);
            std::vector<Real> v;
            for (const SwaptionVolQuote &q : quotes)
                v.push_back(hull_white_atm_normal_vol(m, q.expiry, q.tenor, fixed_frequency, float_frequency));
            return v;
        };
        const auto difference = [](const std::vector<Real> &high, const std::vector<Real> &low, Real h)
        {
            std::vector<Real> d(high.size());
            for (std::size_t j = 0; j < high.size(); ++j)
                d[j] = (high[j] - low[j]) / (2.0 * h);
            return d;
        };
        // The calibration is at its optimum where the gradient of the cost
        // vanishes: F(θ; z, m) = J(θ, z)ᵀ W (v(θ, z) - m) = 0, v the model's
        // vols and J = ∂v/∂θ. Hence dθ/dx = -(∂F/∂θ)⁻¹ ∂F/∂x. The residuals
        // of a two-parameter fit are a few basis points, not zero: ∂F/∂θ and
        // ∂F/∂z keep the second derivatives of v, which a Gauss-Newton
        // Hessian would drop (it is off by a quarter on some pillars here).
        const Real step_a = 1e-4, step_sigma = 1e-2 * sigma;
        const auto jacobian = [&](Real a_, Real sigma_, const DiscountCurve &c)
        {
            // J[theta][quote]: σ always, a when it was fitted and is inside
            // its bounds.
            std::vector<std::vector<Real>> J;
            if (a_free)
                J.push_back(difference(model_vols(a_ + step_a, sigma_, c), model_vols(a_ - step_a, sigma_, c),
                                       step_a));
            J.push_back(difference(model_vols(a_, sigma_ + step_sigma, c), model_vols(a_, sigma_ - step_sigma, c),
                                   step_sigma));
            return J;
        };
        const auto gradient = [&](Real a_, Real sigma_, const DiscountCurve &c)
        {
            const std::vector<std::vector<Real>> J = jacobian(a_, sigma_, c);
            const std::vector<Real> v = model_vols(a_, sigma_, c);
            std::array<Real, 2> F{};
            for (std::size_t p = 0; p < n_theta; ++p)
                for (std::size_t j = 0; j < n; ++j)
                    F[p] += J[p][j] * quotes[j].weight * (v[j] - quotes[j].normal_vol);
            return F;
        };
        const auto slope = [n_theta](const std::array<Real, 2> &high, const std::array<Real, 2> &low, Real h)
        {
            std::array<Real, 2> d{};
            for (std::size_t p = 0; p < n_theta; ++p)
                d[p] = (high[p] - low[p]) / (2.0 * h);
            return d;
        };
        // H[p][q] = ∂F_p/∂θ_q.
        std::array<std::array<Real, 2>, 2> H{};
        {
            std::size_t q = 0;
            if (a_free)
            {
                const Real h = step_a;
                const std::array<Real, 2> d = slope(gradient(a + h, sigma, curve), gradient(a - h, sigma, curve), h);
                for (std::size_t p = 0; p < n_theta; ++p)
                    H[p][q] = d[p];
                ++q;
            }
            const Real h = step_sigma;
            const std::array<Real, 2> d = slope(gradient(a, sigma + h, curve), gradient(a, sigma - h, curve), h);
            for (std::size_t p = 0; p < n_theta; ++p)
                H[p][q] = d[p];
        }
        HullWhiteCalibrationSensitivity out;
        out.mean_reversion_free = a_free;
        const std::vector<std::vector<Real>> J = jacobian(a, sigma, curve);
        // d theta / d vol_j = H⁻¹ J_j w_j (∂F/∂m_j = -J_j w_j), as (a, σ).
        out.to_vols.resize(n);
        for (std::size_t j = 0; j < n; ++j)
        {
            std::array<Real, 2> b{};
            for (std::size_t p = 0; p < n_theta; ++p)
                b[p] = J[p][j] * quotes[j].weight;
            const std::array<Real, 2> x = solve(H, b, n_theta);
            out.to_vols[j] = a_free ? x : std::array<Real, 2>{0.0, x[0]};
        }
        // d theta / d zero_k = -H⁻¹ ∂F/∂z_k.
        out.to_zero_rates.resize(K);
        for (std::size_t k = 0; k < K; ++k)
        {
            constexpr Real h = 1e-5;
            std::vector<Real> up = zero, down = zero;
            up[k] += h;
            down[k] -= h;
            const std::array<Real, 2> dF =
                slope(gradient(a, sigma, from_zero_rates(up)), gradient(a, sigma, from_zero_rates(down)), h);
            const std::array<Real, 2> x = solve(H, {-dF[0], -dF[1]}, n_theta);
            out.to_zero_rates[k] = a_free ? x : std::array<Real, 2>{0.0, x[0]};
        }
        return out;
    }

} // namespace quantModeling
