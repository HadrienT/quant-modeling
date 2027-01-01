#ifndef QM_MODELS_EQUITY_MULTI_ASSET_BATES_SIM_MODEL_HPP
#define QM_MODELS_EQUITY_MULTI_ASSET_BATES_SIM_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/correlation_factor.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/stats.hpp"

#include <Eigen/Core>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace quantModeling
{

    /**
     * @brief Several underlyings, each under its own Bates model (Heston plus
     *        log-normal jumps), with correlated spots and jumps that may
     *        strike together (WP 43 lot 2).
     *
     * Each asset keeps the law of BatesSimModel with its own parameters, so a
     * vanilla on one of them has its single-name price whatever is below:
     *
     * - **Spots**: Brownians correlated by `corr`. Each variance's Brownian is
     *   rho_i times its spot's plus an independent part, so two variances
     *   are correlated through their spots only, by rho_i rho_j corr_ij.
     *   The matrix of all 2n Brownians is then always a correlation matrix.
     * - **Jumps**: a Poisson clock common to every asset, of intensity
     *   lambda_c = common_share * min_i lambda_i, plus each asset's own of
     *   intensity lambda_i - lambda_c, independent. An asset's jumps arrive at
     *   lambda_i in all, and every one has its own size law N(mean_i, vol_i^2).
     *   At a common jump the sizes are correlated by `corr` too (our choice:
     *   options on single names say nothing of it, nor of common_share).
     *
     * The variance does not see the jumps and only the spots at the script's
     * dates are read, so the jumps are drawn once per date, not once per step:
     * their sum between two dates is exact. Those draws are the tail of the
     * path's (BrownianLayout::tail), after the 2n Brownians of every step.
     */
    template <class T = Real>
    class MultiAssetBatesSimModel final : public ISimulationModel<T>
    {
      public:
        struct Asset
        {
            T s0, q, v0, kappa, theta, xi, rho, lambda, jump_mean, jump_vol;
        };

        MultiAssetBatesSimModel(std::vector<Asset> assets, T r, const Eigen::MatrixXd &corr, double common_share,
                                Time max_dt = 1.0 / 52.0)
            : a_(std::move(assets)), r_(r), common_share_(common_share), max_dt_(max_dt)
        {
            if (a_.empty())
                throw InvalidInput("MultiAssetBatesSimModel: need at least one asset");
            if (static_cast<std::size_t>(corr.rows()) != a_.size() || corr.rows() != corr.cols())
                throw InvalidInput("MultiAssetBatesSimModel: correlation matrix size must match the number of assets");
            if (!(common_share_ >= 0.0 && common_share_ <= 1.0))
                throw InvalidInput("MultiAssetBatesSimModel: the common share of the jumps must be in [0, 1]");
            check_parameters();
            chol_ = correlation_factor(corr, "MultiAssetBatesSimModel");
            set_param_pointers();
        }

        /// params_ points into this object's members: a copy re-points them.
        MultiAssetBatesSimModel(const MultiAssetBatesSimModel &o)
            : a_(o.a_), r_(o.r_), common_share_(o.common_share_), max_dt_(o.max_dt_), scheme_(o.scheme_), chol_(o.chol_), timeline_(o.timeline_), sim_timeline_(o.sim_timeline_), defline_(o.defline_), event_index_of_step_(o.event_index_of_step_), dates_(o.dates_), common_intensity_(o.common_intensity_), own_intensity_(o.own_intensity_), slowest_(o.slowest_), common_jumps_(o.common_jumps_), own_jumps_(o.own_jumps_)
        {
            set_param_pointers();
        }

        std::size_t n_underlyings() const override { return a_.size(); }

        void init(const TimeLine &product_timeline, const std::vector<SampleDef> &defline) override
        {
            refuse_step_monitors(defline, "MultiAssetBatesSimModel");
            check_parameters(); // again, for a parameter bumped in place
            timeline_ = canonical_timeline(product_timeline);
            sim_timeline_ = add_monitoring_steps(timeline_, max_dt_);
            defline_ = defline;
            event_index_of_step_ = event_index_of_step(sim_timeline_, timeline_);
            dates_ = static_cast<std::size_t>(std::count_if(event_index_of_step_.begin(), event_index_of_step_.end(),
                                                            [](std::ptrdiff_t e)
                                                            { return e >= 0; }));

            const std::size_t n = a_.size();
            slowest_ = 0;
            for (std::size_t i = 1; i < n; ++i)
                if (to_double(a_[i].lambda) < to_double(a_[slowest_].lambda))
                    slowest_ = i;
            common_intensity_ = common_share_ * to_double(a_[slowest_].lambda);
            own_intensity_.resize(n);
            for (std::size_t i = 0; i < n; ++i)
                own_intensity_[i] = std::max(to_double(a_[i].lambda) - common_intensity_, 0.0);
            own_jumps_.assign(n, 0);
        }

        const TimeLine &sim_timeline() const override { return sim_timeline_; }
        std::size_t sim_dim() const override { return 2 * a_.size() * sim_timeline_.size() + jump_draws() * dates_; }

        bool stochastic_vol() const override { return true; }

        BrownianLayout brownian_layout() const override
        {
            return BrownianLayout{sim_timeline_, 2 * a_.size(), 2 * a_.size(), jump_draws() * dates_};
        }

        void generate_path(std::span<const double> gaussians, Scenario<T> &path) const override
        {
            using std::exp;
            using std::max;
            using std::sqrt;
            const std::size_t n = a_.size();
            const bool qe = std::is_same_v<T, Real> && scheme_ == mc::VarianceScheme::QE;

            std::vector<T> S, v, k;
            std::vector<mc::HestonParamsT<T>> h;
            for (const Asset &a : a_)
            {
                S.push_back(a.s0);
                v.push_back(a.v0);
                k.push_back(exp(a.jump_mean + 0.5 * a.jump_vol * a.jump_vol) - 1.0); // E[Y] - 1
                h.push_back({a.v0, a.kappa, a.theta, a.xi, a.rho});
            }
            std::vector<double> z(n);
            common_jumps_ = 0;
            std::fill(own_jumps_.begin(), own_jumps_.end(), 0);

            std::size_t g = 0, j = 2 * n * sim_timeline_.size(); // the steps' draws, then the dates' jumps
            Time t_prev = 0.0, t_date = 0.0;
            for (std::size_t s = 0; s < sim_timeline_.size(); ++s)
            {
                const Time t = sim_timeline_[s];
                const Time dt = t - t_prev;
                const double sqdt = std::sqrt(dt);
                correlate(gaussians.subspan(g, n), z);
                for (std::size_t i = 0; i < n; ++i)
                {
                    const double z_own = gaussians[g + n + i]; // the variance's independent part
                    bool stepped = false;
                    if constexpr (std::is_same_v<T, Real>)
                        if (qe)
                        {
                            // QE reads the variance's Brownian and the spot's
                            // part orthogonal to it: the same pair, rotated.
                            const double rho = a_[i].rho, perp = std::sqrt(1.0 - rho * rho);
                            mc::qe_step(h[i], 1.0, r_ - a_[i].lambda * k[i], a_[i].q, S[i], v[i], dt,
                                        rho * z[i] + perp * z_own, perp * z[i] - rho * z_own);
                            stepped = true;
                        }
                    if (!stepped)
                    {
                        const T v_plus = max(v[i], kVarianceFloor);
                        const T sqrt_v_plus = sqrt(v_plus);
                        S[i] = S[i] * exp(mc::heston_log_return(r_, a_[i].q, a_[i].lambda, k[i], v_plus, sqrt_v_plus,
                                                                sqdt, dt, z[i]));
                        mc::heston_variance_step(h[i], v[i], v_plus, sqrt_v_plus, sqdt, dt, z[i], z_own);
                    }
                }
                g += 2 * n;
                t_prev = t;

                const std::ptrdiff_t event = event_index_of_step_[s];
                if (event < 0)
                    continue;
                jump(gaussians.subspan(j, jump_draws()), t - t_date, S, z);
                j += jump_draws();
                t_date = t;

                Sample<T> &smp = path[static_cast<std::size_t>(event)];
                smp.spots = S;
                smp.numeraire = exp(r_ * t);
                // df() at the flat rate; fwd() and vol() are asset 0's, as spot() is.
                const SampleDef &def = defline_[static_cast<std::size_t>(event)];
                smp.discounts.resize(def.discount_mats.size());
                for (std::size_t m = 0; m < def.discount_mats.size(); ++m)
                    smp.discounts[m] = exp(-r_ * (def.discount_mats[m] - t));
                smp.forwards.resize(def.forward_mats.size());
                for (std::size_t m = 0; m < def.forward_mats.size(); ++m)
                    smp.forwards[m] = S[0] * exp((r_ - a_[0].q) * (def.forward_mats[m] - t));
                if (def.inst_vol) // the diffusion's, jumps aside
                    smp.inst_vol = sqrt(max(v[0], kVarianceFloor));
            }
            path_time_ = t_prev;
        }

        std::unique_ptr<ISimulationModel<T>> clone() const override
        {
            return std::make_unique<MultiAssetBatesSimModel<T>>(*this);
        }

        bool set_variance_scheme(mc::VarianceScheme scheme) override
        {
            scheme_ = scheme;
            return true;
        }

        /// The jumps are compensated: S_i(t) / N(t) is a martingale on the grid.
        bool deflated_spot_mean(std::size_t asset, Time t, Real &mean) const override
        {
            if (asset >= a_.size())
                return false;
            mean = to_double(a_[asset].s0) * std::exp(-to_double(a_[asset].q) * t);
            return true;
        }

        /// The counts' score, as BatesSimModel's (#495): a clock of intensity
        /// l that struck N times over T has dlog p / dl = N / l - T. lambda_i
        /// moves its own clock, and the slowest asset's the common one too,
        /// which every own clock gives back.
        bool has_path_score() const override
        {
            return std::any_of(a_.begin(), a_.end(), [](const Asset &a)
                               { return to_double(a.lambda) > 0.0; });
        }
        void add_path_score(std::span<Real> score) const override
        {
            const auto clock = [&](int count, double intensity)
            { return intensity > 0.0 ? count / intensity - path_time_ : 0.0; };
            double common = clock(common_jumps_, common_intensity_);
            for (std::size_t i = 0; i < a_.size(); ++i)
            {
                const double own = clock(own_jumps_[i], own_intensity_[i]);
                score[param_index(i, 7)] += own;
                common -= own;
            }
            score[param_index(slowest_, 7)] += common_share_ * common;
        }

        const std::vector<T *> &parameters() const override { return params_; }
        const std::vector<std::string> &parameter_labels() const override { return labels_; }

      private:
        static constexpr double kVarianceFloor = 1e-10; ///< BatesSimModel's
        static constexpr std::size_t kPerAsset = 10;

        /// A date's jump draws: the common count, n sizes, then each asset's own count and size.
        std::size_t jump_draws() const { return 1 + 3 * a_.size(); }
        /// parameters(): the rate, then each asset's ten in Asset's order.
        static std::size_t param_index(std::size_t asset, std::size_t field) { return 1 + asset * kPerAsset + field; }

        void check_parameters() const
        {
            for (const Asset &a : a_)
            {
                if (!(to_double(a.s0) > 0.0))
                    throw InvalidInput("MultiAssetBatesSimModel: every spot must be > 0");
                if (!(to_double(a.v0) >= 0.0 && to_double(a.kappa) > 0.0 && to_double(a.theta) > 0.0 &&
                      to_double(a.xi) > 0.0))
                    throw InvalidInput("MultiAssetBatesSimModel: every asset needs v0 >= 0 and kappa, theta, xi > 0");
                if (!(std::fabs(to_double(a.rho)) <= 1.0))
                    throw InvalidInput("MultiAssetBatesSimModel: every rho must be in [-1, 1]");
                if (!(to_double(a.lambda) >= 0.0 && to_double(a.jump_vol) >= 0.0))
                    throw InvalidInput("MultiAssetBatesSimModel: jump intensities and jump vols must be >= 0");
            }
        }

        /// z = chol_ u: the full row, since the spectral fallback is dense.
        void correlate(std::span<const double> u, std::vector<double> &z) const
        {
            for (std::size_t i = 0; i < z.size(); ++i)
            {
                double acc = 0.0;
                for (std::size_t c = 0; c < z.size(); ++c)
                    acc += chol_(static_cast<Eigen::Index>(i), static_cast<Eigen::Index>(c)) * u[c];
                z[i] = acc;
            }
        }

        /// The jumps of `dt` years: given its count m, a sum of m log-sizes is
        /// N(m mean, m vol^2). Counts are plain doubles, not differentiated.
        void jump(std::span<const double> u, Time dt, std::vector<T> &S, std::vector<double> &z) const
        {
            using std::exp;
            const std::size_t n = a_.size();
            const int common = count(u[0], common_intensity_ * dt);
            common_jumps_ += common;
            if (common > 0)
                correlate(u.subspan(1, n), z);
            for (std::size_t i = 0; i < n; ++i)
            {
                const int own = count(u[1 + n + i], own_intensity_[i] * dt);
                own_jumps_[i] += own;
                if (common + own == 0)
                    continue;
                const double shock = (common > 0 ? std::sqrt(static_cast<double>(common)) * z[i] : 0.0) +
                                     std::sqrt(static_cast<double>(own)) * u[1 + 2 * n + i];
                S[i] = S[i] * exp(static_cast<double>(common + own) * a_[i].jump_mean + a_[i].jump_vol * shock);
            }
        }

        /// A Poisson count by inversion of a gaussian's uniform.
        static int count(double gaussian, double mean)
        {
            if (!(mean > 0.0))
                return 0;
            const double u = norm_cdf(gaussian);
            double prob = std::exp(-mean), cumulative = prob;
            int m = 0;
            while (u > cumulative && m < 1000)
            {
                prob *= mean / static_cast<double>(++m);
                cumulative += prob;
            }
            return m;
        }

        void set_param_pointers()
        {
            params_ = {&r_};
            labels_ = {"rate"};
            for (std::size_t i = 0; i < a_.size(); ++i)
            {
                Asset &a = a_[i];
                for (T *p : {&a.s0, &a.q, &a.v0, &a.kappa, &a.theta, &a.xi, &a.rho, &a.lambda, &a.jump_mean, &a.jump_vol})
                    params_.push_back(p);
                for (const char *name : {"spot", "div", "v0", "kappa", "theta", "xi", "rho", "jump_intensity",
                                         "jump_mean", "jump_vol"})
                    labels_.push_back(std::string(name) + "[" + std::to_string(i) + "]");
            }
        }

        std::vector<Asset> a_;
        T r_{};
        double common_share_;
        Time max_dt_;
        mc::VarianceScheme scheme_ = mc::VarianceScheme::Euler; // price runs only (#317)
        Eigen::MatrixXd chol_;

        TimeLine timeline_, sim_timeline_;
        std::vector<SampleDef> defline_;
        std::vector<std::ptrdiff_t> event_index_of_step_;
        std::size_t dates_ = 0;         ///< steps that reach a date
        double common_intensity_ = 0.0; ///< init()'s
        std::vector<double> own_intensity_;
        std::size_t slowest_ = 0; ///< the asset whose intensity bounds the common one
        // The last path's counts and length, for add_path_score().
        mutable int common_jumps_ = 0;
        mutable std::vector<int> own_jumps_;
        mutable double path_time_ = 0.0;
        std::vector<T *> params_;
        std::vector<std::string> labels_;
    };

} // namespace quantModeling

#endif // QM_MODELS_EQUITY_MULTI_ASSET_BATES_SIM_MODEL_HPP
