#include "quantModeling/market/jump_calibration.hpp"

#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <utility>

namespace quantModeling
{

    namespace
    {
        using C = std::complex<Real>;

        constexpr Real kRelativeVegaFloor = 1e-8; ///< as the Heston fit's
        constexpr std::size_t kScoutIterations = 10;
        constexpr std::size_t kFinalists = 2;
        /// A refit of the profile reads an RMSE, to 0.1 bp, not parameters.
        constexpr std::size_t kProfileIterations = 20;
        constexpr Real kProfileCostTol = 1e-4;
        constexpr Real kNaN = std::numeric_limits<Real>::quiet_NaN();

        /// The COS settings of the search: a put to 1e-8 of its strike, 1e-3 bp
        /// of vol, with half the terms or fewer of the default's 1e-12. The
        /// errors reported are priced with the default.
        HestonCOSSettings search_cos()
        {
            HestonCOSSettings cos;
            cos.truncation_L = 12.0;
            cos.tail_tolerance = 1e-9;
            return cos;
        }

        struct Box
        {
            std::vector<Real> lower, upper;
        };

        /// The diffusion's bounds are the Heston fit's. The jumps': up to ten
        /// a year, a mean log-jump of -60 % to +30 %, a spread up to 50 %;
        /// Kou's eta_up above 1, without which E[S_T] is infinite, and mean
        /// jumps of 1 % (eta = 100) to 67 %. The intensity's floor is not 0,
        /// where the sizes would have no effect on any price.
        const Box &box(JumpModel model)
        {
            static const Box bates{{1e-4, 0.05, 1e-4, 0.05, -0.99, 1e-3, -0.6, 1e-3},
                                   {2.0, 15.0, 2.0, 4.0, 0.99, 10.0, 0.3, 0.5}};
            static const Box merton{{0.01, 1e-3, -0.6, 1e-3}, {1.5, 10.0, 0.3, 0.5}};
            static const Box kou{{0.01, 1e-3, 0.0, 1.5, 1.5}, {1.5, 10.0, 1.0, 100.0, 100.0}};
            return model == JumpModel::Bates ? bates : model == JumpModel::Merton ? merton
                                                                                  : kou;
        }

        C lognormal_exponent(Real u, Real lambda, Real mean, Real vol)
        {
            const C i(0.0, 1.0);
            return lambda * (std::exp(C(-0.5 * vol * vol * u * u, mean * u)) - Real(1.0) -
                             i * u * std::expm1(mean + 0.5 * vol * vol));
        }

        C double_exponential_exponent(Real u, Real lambda, Real p, Real up, Real down)
        {
            const C i(0.0, 1.0);
            const Real k = p * up / (up - 1.0) + (1.0 - p) * down / (down + 1.0) - 1.0;
            return lambda * (p * up / (up - i * u) + (1.0 - p) * down / (down + i * u) - Real(1.0) - i * u * k);
        }

        void check_size(JumpModel model, const std::vector<Real> &params)
        {
            if (params.size() != jump_parameter_names(model).size())
                throw InvalidInput("jump model: " + std::to_string(jump_parameter_names(model).size()) +
                                   " parameters expected, " + std::to_string(params.size()) + " given");
        }

        /// Candidate starts. The jump settings span rare crashes to frequent
        /// small jumps around the fits of Bakshi, Cao & Chen (1997, table III:
        /// 0.6 jumps a year of -5 % to -9 %).
        std::vector<std::vector<Real>> starts(JumpModel model, Real atm_vol, const HestonParams &h)
        {
            std::vector<std::vector<Real>> out;
            if (model == JumpModel::Kou)
            {
                for (const Real scale : {0.9, 0.6})
                    for (const auto &[lambda, p, up, down] :
                         {std::array<Real, 4>{0.3, 0.2, 15.0, 5.0}, {1.0, 0.3, 25.0, 10.0}, {4.0, 0.3, 50.0, 20.0}})
                        out.push_back({scale * atm_vol, lambda, p, up, down});
                return out;
            }
            const std::array<std::array<Real, 3>, 3> jumps{{{0.1, -0.3, 0.2}, {0.6, -0.05, 0.07}, {2.0, -0.05, 0.05}}};
            for (const auto &[lambda, mean, vol] : jumps)
            {
                if (model == JumpModel::Merton)
                {
                    for (const Real scale : {0.9, 0.6})
                        out.push_back({scale * atm_vol, lambda, mean, vol});
                    continue;
                }
                // The variance the jumps add comes off the diffusion's, and
                // part of the skew off its vol of vol.
                const Real jump_variance = lambda * (mean * mean + vol * vol);
                out.push_back({std::max(h.v0 - jump_variance, 0.3 * h.v0), h.kappa,
                               std::max(h.theta - jump_variance, 0.3 * h.theta), 0.6 * h.xi, h.rho, lambda, mean, vol});
            }
            return out;
        }

        struct Errors
        {
            Real rmse = kNaN, worst = 0.0;
            std::size_t unpriced = 0;
        };
        Errors summarise(const std::vector<Real> &errors)
        {
            Errors out;
            Real sq = 0.0;
            std::size_t n = 0;
            for (const Real e : errors)
            {
                if (!std::isfinite(e))
                {
                    ++out.unpriced;
                    continue;
                }
                sq += e * e;
                out.worst = std::max(out.worst, std::fabs(e));
                ++n;
            }
            if (n > 0)
                out.rmse = std::sqrt(sq / static_cast<Real>(n));
            return out;
        }
    } // namespace

    const std::vector<std::string> &jump_parameter_names(JumpModel model)
    {
        static const std::vector<std::string> bates{"v0", "kappa", "theta", "xi", "rho",
                                                    "jump_intensity", "jump_mean", "jump_vol"};
        static const std::vector<std::string> merton{"sigma", "jump_intensity", "jump_mean", "jump_vol"};
        static const std::vector<std::string> kou{"sigma", "jump_intensity", "jump_prob_up", "jump_eta_up",
                                                  "jump_eta_down"};
        return model == JumpModel::Bates ? bates : model == JumpModel::Merton ? merton
                                                                              : kou;
    }

    const std::vector<JumpPrior> &jump_prior(JumpModel model)
    {
        static const std::vector<JumpPrior> bates{{5, 0.59, 1.0, true}, {6, -0.05, 0.1, false}, {7, 0.07, 0.1, false}};
        static const std::vector<JumpPrior> merton{{1, 0.59, 1.0, true}, {2, -0.05, 0.1, false}, {3, 0.07, 0.1, false}};
        static const std::vector<JumpPrior> kou{
            {1, 1.0, 1.0, true}, {2, 0.4, 0.3, false}, {3, 10.0, 1.0, true}, {4, 5.0, 1.0, true}};
        return model == JumpModel::Bates ? bates : model == JumpModel::Merton ? merton
                                                                              : kou;
    }

    std::size_t jump_intensity_index(JumpModel model) noexcept
    {
        return model == JumpModel::Bates ? 5 : 1;
    }

    std::complex<Real> jump_log_return_characteristic_function(
        JumpModel model, const std::vector<Real> &p, Real u, Real ttm)
    {
        if (model == JumpModel::Bates)
        {
            const HestonParams h{p[0], p[1], p[2], p[3], p[4]};
            return heston_log_return_characteristic_function(u, ttm, h) *
                   std::exp(ttm * lognormal_exponent(u, p[5], p[6], p[7]));
        }
        const C diffusion = -0.5 * p[0] * p[0] * C(u * u, u);
        return std::exp(ttm * (diffusion + (model == JumpModel::Merton
                                                ? lognormal_exponent(u, p[1], p[2], p[3])
                                                : double_exponential_exponent(u, p[1], p[2], p[3], p[4]))));
    }

    std::vector<Real> jump_cos_prices(
        JumpModel model, const std::vector<Real> &params, Real forward, const std::vector<Real> &strikes, Real ttm,
        Real discount_factor, bool is_call, const HestonCOSSettings &settings)
    {
        check_size(model, params);
        const auto phi_of = [&](Real u)
        { return jump_log_return_characteristic_function(model, params, u, ttm); };
        const COSGrid grid = cos_grid(phi_of, settings);
        std::vector<C> phi(grid.n_terms);
        for (std::size_t k = 0; k < grid.n_terms; ++k)
            phi[k] = phi_of(grid.omega(k));
        if (!(cos_truncation_error(grid, phi) <= one_bp_at_the_money(ttm)))
            throw COSSeriesNotConverged("jump model, COS: no price, the series has not converged after " +
                                        std::to_string(grid.n_terms) + " terms (T = " + std::to_string(ttm) + ")");
        return cos_prices(grid, phi, forward, strikes, discount_factor, is_call);
    }

    JumpSurfaceObjective::JumpSurfaceObjective(JumpModel model, std::vector<HestonCalibrationQuote> quotes, Real spot,
                                               Real rate, Real dividend, std::optional<Real> fixed_intensity,
                                               Real prior_weight, const HestonCOSSettings &cos)
        : model_(model), quotes_(std::move(quotes)), fixed_(fixed_intensity), cos_(cos)
    {
        if (quotes_.empty())
            throw InvalidInput("calibrate_jumps: no quotes to fit");
        if (!(spot > 0.0))
            throw InvalidInput("calibrate_jumps: spot must be > 0");
        if (fixed_ && !(*fixed_ >= 0.0))
            throw InvalidInput("calibrate_jumps: a fixed intensity must be >= 0");
        if (!(prior_weight >= 0.0))
            throw InvalidInput("calibrate_jumps: the prior's weight must be >= 0");
        if (prior_weight > 0.0)
            for (const JumpPrior &p : jump_prior(model))
                if (!fixed_ || p.index != jump_intensity_index(model))
                    penalties_.push_back(p);
        Real total = 0.0;
        for (const HestonCalibrationQuote &q : quotes_)
            total += q.weight;
        penalty_scale_ = prior_weight * std::sqrt(total);

        std::map<Real, std::size_t> slice_of_ttm;
        market_price_.resize(quotes_.size());
        market_vega_.resize(quotes_.size());
        is_call_.resize(quotes_.size());
        for (std::size_t i = 0; i < quotes_.size(); ++i)
        {
            const HestonCalibrationQuote &q = quotes_[i];
            if (!(q.strike > 0.0) || !(q.ttm > 0.0) || !(q.implied_vol > 0.0))
                throw InvalidInput("calibrate_jumps: every quote needs strike, ttm and implied_vol > 0");
            const auto [it, inserted] = slice_of_ttm.emplace(q.ttm, slices_.size());
            if (inserted)
                slices_.push_back({q.ttm, spot * std::exp((rate - dividend) * q.ttm), std::exp(-rate * q.ttm), {}, {}});
            Slice &s = slices_[it->second];
            s.index.push_back(i);
            s.strikes.push_back(q.strike);
            const Real call = black76_call_price(s.forward, q.strike, s.ttm, q.implied_vol, s.discount);
            is_call_[i] = q.strike >= s.forward;
            market_price_[i] = is_call_[i] ? call : call - s.discount * (s.forward - q.strike);
            market_vega_[i] = std::max(black76_vega(s.forward, q.strike, s.ttm, q.implied_vol, s.discount),
                                       kRelativeVegaFloor * s.forward);
        }
    }

    std::size_t JumpSurfaceObjective::num_params() const
    {
        return jump_parameter_names(model_).size() - (fixed_ ? 1 : 0);
    }

    std::vector<Real> JumpSurfaceObjective::expand(const std::vector<Real> &free) const
    {
        std::vector<Real> p = free;
        if (fixed_)
            p.insert(p.begin() + static_cast<std::ptrdiff_t>(jump_intensity_index(model_)), *fixed_);
        return p;
    }

    std::vector<Real> JumpSurfaceObjective::reduce(const std::vector<Real> &params) const
    {
        std::vector<Real> p = params;
        if (fixed_)
            p.erase(p.begin() + static_cast<std::ptrdiff_t>(jump_intensity_index(model_)));
        return p;
    }

    std::vector<Real> JumpSurfaceObjective::lower_bounds() const
    {
        return reduce(box(model_).lower);
    }
    std::vector<Real> JumpSurfaceObjective::upper_bounds() const
    {
        return reduce(box(model_).upper);
    }

    std::vector<Real> JumpSurfaceObjective::weights() const
    {
        std::vector<Real> w;
        w.reserve(quotes_.size());
        for (const HestonCalibrationQuote &q : quotes_)
            w.push_back(q.weight);
        w.resize(num_residuals(), 1.0);
        return w;
    }

    std::vector<Real> JumpSurfaceObjective::model_prices(const std::vector<Real> &params, bool calls_only) const
    {
        std::vector<Real> out(quotes_.size(), kNaN);
        for (const Slice &s : slices_)
        {
            std::vector<Real> calls;
            // As the Heston fit: up to eight times the terms before giving up.
            HestonCOSSettings cos = cos_;
            for (std::size_t more = 1; more <= 8 && calls.empty(); more *= 2)
            {
                cos.max_terms = more * cos_.max_terms;
                try
                {
                    calls = jump_cos_prices(model_, params, s.forward, s.strikes, s.ttm, s.discount, true, cos);
                }
                catch (const COSSeriesNotConverged &)
                {
                }
            }
            for (std::size_t j = 0; j < calls.size(); ++j)
            {
                const std::size_t i = s.index[j];
                out[i] = calls_only || is_call_[i] ? calls[j] : calls[j] - s.discount * (s.forward - s.strikes[j]);
            }
        }
        return out;
    }

    std::vector<Real> JumpSurfaceObjective::residuals(const std::vector<Real> &free) const
    {
        const std::vector<Real> params = expand(free);
        std::vector<Real> r = model_prices(params, false);
        for (std::size_t i = 0; i < r.size(); ++i)
        {
            if (!std::isfinite(r[i]))
                return std::vector<Real>(num_residuals(), std::numeric_limits<Real>::infinity());
            r[i] = (r[i] - market_price_[i]) / market_vega_[i];
        }
        for (const JumpPrior &p : penalties_)
        {
            const Real x = params[p.index];
            r.push_back(penalty_scale_ * (p.log ? std::log(x / p.centre) : x - p.centre) / p.width);
        }
        return r;
    }

    std::vector<Real> JumpSurfaceObjective::implied_vol_errors(const std::vector<Real> &params) const
    {
        check_size(model_, params);
        std::vector<Real> e = model_prices(params, true);
        for (const Slice &s : slices_)
            for (std::size_t j = 0; j < s.index.size(); ++j)
            {
                Real &v = e[s.index[j]];
                v = black76_implied_vol(v, s.forward, s.strikes[j], s.ttm, s.discount) - quotes_[s.index[j]].implied_vol;
            }
        return e;
    }

    Real JumpSurfaceObjective::short_at_the_money_vol() const
    {
        const Slice &s = *std::min_element(slices_.begin(), slices_.end(), [](const Slice &a, const Slice &b)
                                           { return a.ttm < b.ttm; });
        const auto nearest = std::min_element(s.index.begin(), s.index.end(), [&](std::size_t a, std::size_t b)
                                              { return std::fabs(std::log(quotes_[a].strike / s.forward)) <
                                                       std::fabs(std::log(quotes_[b].strike / s.forward)); });
        return quotes_[*nearest].implied_vol;
    }

    JumpCalibration calibrate_jumps(
        JumpModel model, std::vector<HestonCalibrationQuote> quotes, Real spot, Real rate, Real dividend,
        const std::vector<Real> &profile_intensities, const std::optional<HestonParams> &heston,
        const calibration::LevenbergMarquardtSettings &settings, Real prior_weight)
    {
        const HestonCOSSettings cos = search_cos();
        const JumpSurfaceObjective objective(model, quotes, spot, rate, dividend, std::nullopt, prior_weight, cos);
        const JumpSurfaceObjective fine(model, quotes, spot, rate, dividend);
        HestonParams h;
        if (model == JumpModel::Bates)
            h = heston ? *heston : calibrate_heston(quotes, spot, rate, dividend, settings).params;

        std::vector<std::vector<Real>> candidates = starts(model, objective.short_at_the_money_vol(), h);
        const std::vector<Real> lower = objective.lower_bounds(), upper = objective.upper_bounds();
        for (std::vector<Real> &c : candidates)
            for (std::size_t j = 0; j < c.size(); ++j)
                c[j] = std::clamp(c[j], lower[j], upper[j]);

        JumpCalibration out;
        out.model = model;
        out.n_quotes = objective.num_quotes();
        out.n_maturities = objective.num_maturities();
        out.n_starts = candidates.size();
        calibration::MultiStartSettings multi;
        multi.scout_iterations = kScoutIterations;
        multi.finalists = kFinalists;
        multi.threads = std::max<std::size_t>(1, available_cpus());
        out.report = calibration::multi_start_levenberg_marquardt(objective, candidates, settings, multi);
        out.params = out.report.params;
        out.iv_errors = fine.implied_vol_errors(out.params);
        const Errors e = summarise(out.iv_errors);
        out.iv_rmse = e.rmse;
        out.iv_worst = e.worst;
        out.n_unpriced = e.unpriced;

        // The profile, walking away from the fitted intensity on each side.
        const std::size_t at = jump_intensity_index(model);
        std::vector<Real> asked = profile_intensities;
        std::sort(asked.begin(), asked.end());
        const auto middle = std::lower_bound(asked.begin(), asked.end(), out.params[at]);
        calibration::LevenbergMarquardtSettings refit = settings;
        refit.jacobian_threads = std::min<std::size_t>(objective.num_params(), multi.threads);
        refit.max_iterations = std::min(refit.max_iterations, kProfileIterations);
        refit.cost_tol = std::max(refit.cost_tol, kProfileCostTol);
        const auto walk = [&](auto first, auto last)
        {
            std::vector<Real> from = out.params;
            for (; first != last; ++first)
            {
                const JumpSurfaceObjective held(model, quotes, spot, rate, dividend, *first, prior_weight, cos);
                from = held.expand(calibration::levenberg_marquardt(held, held.reduce(from), refit).params);
                out.profile.push_back({*first, from, summarise(fine.implied_vol_errors(from)).rmse});
            }
        };
        walk(middle, asked.end());
        walk(std::make_reverse_iterator(middle), asked.rend());
        std::sort(out.profile.begin(), out.profile.end(), [](const JumpProfilePoint &a, const JumpProfilePoint &b)
                  { return a.intensity < b.intensity; });
        return out;
    }

} // namespace quantModeling
