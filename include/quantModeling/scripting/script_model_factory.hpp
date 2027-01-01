#ifndef QM_SCRIPTING_SCRIPT_MODEL_FACTORY_HPP
#define QM_SCRIPTING_SCRIPT_MODEL_FACTORY_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/rough_bergomi_sim_model.hpp"
#include "quantModeling/models/hybrid/heston_hull_white_aad_model.hpp"
#include "quantModeling/models/hybrid/heston_hull_white_sim_model.hpp"
#include "quantModeling/models/hybrid/hull_white_equity_sim_model.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/models/equity/heston.hpp"
#include "quantModeling/models/equity/jump_diffusion.hpp"
#include "quantModeling/models/equity/kou_jump_diffusion_sim_model.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/models/equity/merton_jump_diffusion_sim_model.hpp"
#include "quantModeling/models/equity/multi_asset_bates_sim_model.hpp"
#include "quantModeling/models/equity/multi_asset_bs_sim_model.hpp"
#include "quantModeling/models/equity/multi_asset_local_vol_sim_model.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/models/rates/cir.hpp"
#include "quantModeling/models/rates/hull_white.hpp"
#include "quantModeling/models/rates/short_rate_sim_model.hpp"
#include "quantModeling/models/rates/vasicek.hpp"
#include "quantModeling/models/simulation_model.hpp"

#include <Eigen/Core>

#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace quantModeling::scripting
{

    /// What make_script_model needs: the model's name and its calibrated
    /// inputs. Each model reads only its own fields.
    struct ScriptModelSpec
    {
        std::string model = "black_scholes";
        double spot = 0.0;
        double rate = 0.0;
        double dividend = 0.0;
        /// The market's forwards and discount factors (WP 32): every
        /// single-underlying equity model steps on its carry and discounts
        /// on its DF(t), and rate and dividend above are then not read. It
        /// contributes ratios F(t)/F(s), so the model's spot stays `spot`.
        /// A flat curve prices as its (rate, dividend) do, bit for bit.
        std::optional<ForwardCurve> forward_curve;
        double vol = 0.0; ///< black_scholes
        /// black_scholes on several underlyings (spot(0), spot(1), ...): one
        /// spot, dividend yield and flat vol per asset, and their correlation
        /// matrix, row-major n x n. Used instead of spot/dividend/vol when
        /// `spots` has two or more entries.
        std::vector<double> spots;
        std::vector<double> dividends;
        std::vector<double> vols;
        std::vector<double> correlation;
        /// local_vol: the Dupire grid; slv: the leverage grid's axes.
        std::vector<double> K_grid;
        std::vector<double> T_grid;
        std::vector<double> sigma_loc_flat; ///< local_vol, K-major
        HestonParams heston;                ///< heston, slv, bates
        LogNormalJumps jumps;               ///< bates, merton (its diffusion is `vol`)
        /// kou: the diffusion is `vol`, the intensity jumps.intensity, and a
        /// log-jump is up with probability kou_prob_up, of mean 1 / kou_eta_up,
        /// else down, of mean 1 / kou_eta_down.
        double kou_prob_up = 0.0, kou_eta_up = 10.0, kou_eta_down = 5.0;
        /// bates on several underlyings: each one's parameters, in spots
        /// order, and the share of the slowest one's jumps that strike every
        /// underlying at once (MultiAssetBatesSimModel).
        std::vector<HestonParams> hestons;
        std::vector<LogNormalJumps> asset_jumps;
        double common_jump_share = 0.0;
        std::vector<double> leverage_flat; ///< slv, K-major on (K_grid, T_grid)
        /// local_vol on several underlyings: one Dupire grid per asset, in
        /// spots order (with spots, dividends and correlation above).
        std::vector<std::vector<double>> K_grids;
        std::vector<std::vector<double>> T_grids;
        std::vector<std::vector<double>> sigma_loc_flats;
        double max_dt = 1.0 / 52.0; ///< Euler step bound (every model but black_scholes, merton and kou, exact)
        /// local_vol (one underlying): the Milstein step instead of log-Euler
        /// (WP 26 P4b), CPU only.
        bool milstein = false;
        /// Local vol: Milstein except on the steps that reach a date (#371).
        bool milstein_before_dates = false;
        /// heston, slv: how a price run (T = Real) steps the variance (#317).
        /// Euler stays for the adjoint risks and multilevel whatever this says.
        mc::VarianceScheme variance_scheme = mc::VarianceScheme::Euler;
        /// rough_bergomi: (H, eta, rho) and the forward variance curve
        /// xi0(t), piecewise constant on (xi_times[i-1], xi_times[i]].
        double rb_H = 0.1;
        double rb_eta = 1.5;
        double rb_rho = -0.7;
        std::vector<double> xi_times;
        std::vector<double> xi_values;
        /// hull_white: the short rate (curve-fitted Hull-White) and its
        /// correlation with the equity; the discount curve as pillars
        /// (times, discount factors), or the flat `rate` when empty.
        double hw_mean_reversion = 0.03;
        double hw_sigma = 0.01;
        double hw_rho = 0.0;
        /// heston_hull_white: the variance's correlation with the short
        /// rate (hw_rho is the equity's, heston.rho the equity-variance one).
        double hw_rho_variance = 0.0;
        std::vector<double> curve_times;
        std::vector<double> curve_dfs;
        /// hull_white, heston_hull_white: the equity's carry term structure
        /// (issue 635), C(t) = exp(-integral of q_c) at pillars (carry_times,
        /// carry_dfs), log-linear between them (a piecewise-flat forward
        /// carry), the first pillar's carry rate before it and the last
        /// one's beyond (CurveExtrapolation::FlatZeroRate). On top of
        /// `dividend`, which stays its parallel shift. Empty: none.
        std::vector<double> carry_times;
        std::vector<double> carry_dfs;
        /// heston_hull_white reads the same curve, hw_mean_reversion,
        /// hw_sigma, the heston parameters and max_dt.
        /// hull_white: the directions its curve is differentiated in
        /// (CurveFactors: pillars x factors, row-major, and their labels);
        /// empty: one parallel factor.
        std::vector<double> curve_factor_basis;
        std::vector<std::string> curve_factor_labels;
        /// Each factor's move of the mean reversion and of sigma
        /// (CurveFactors, issue #320: a calibration followed); empty: none.
        /// Non-empty also reports the risk to the mean reversion.
        std::vector<double> curve_factor_mean_reversion;
        std::vector<double> curve_factor_sigma;
        /// short_rate (WP 26 P3, the catalogue's rate products; prices only):
        /// "vasicek", "cir" or "hull_white" and their parameters, as the
        /// short-rate adapters read them; Euler steps of at most max_dt.
        std::string short_rate_type;
        double sr_a = 0.0, sr_b = 0.0, sr_sigma = 0.0, sr_r0 = 0.0;
    };

    /**
     * @brief The model a script is priced under. A script only describes a
     *        payoff; which dynamics its price depends on is read off it by
     *        script_analyzer.hpp, and model_advice.hpp's recommend() turns
     *        that into a choice (the caller may override it).
     *
     *  "black_scholes": one flat vol, simulated exactly; with `spots`,
     *                   several correlated underlyings, one flat vol each.
     *  "local_vol":     a Dupire surface in the shape calibrate_vol_surface
     *                   returns (K_grid, T_grid, sigma_loc_flat, K-major);
     *                   with `spots`, one surface per asset (K_grids, ...),
     *                   drivers correlated (MultiAssetLocalVolSimModel).
     *  "heston":        Heston stochastic volatility with calibrated
     *                   parameters (market/heston_calibration.hpp): the
     *                   Bates simulation model with no jumps, full-truncation
     *                   Euler.
     *  "bates":         Heston plus compound-Poisson log-normal jumps
     *                   (market/jump_calibration.hpp); with `spots`, one
     *                   Bates per asset (hestons, asset_jumps), spots
     *                   correlated, jumps common for common_jump_share
     *                   (MultiAssetBatesSimModel).
     *  "merton", "kou": one constant vol plus log-normal (Merton 1976) or
     *                   double-exponential (Kou 2002) jumps, simulated
     *                   exactly between the script's dates.
     *  "rough_bergomi": rough Bergomi (H, eta, rho) on the market's forward
     *                   variance curve, daily grid, the kernel as six
     *                   exponentials (issue #949)
     *                   (market/rough_bergomi_calibration.hpp).
     *  "hull_white":    the equity at a flat vol under stochastic Hull-White
     *                   rates fitted to a discount curve, correlated
     *                   (models/hybrid/hull_white_equity_sim_model.hpp);
     *                   df(T) reads the simulated curve.
     *  "heston_hull_white": Heston (variance by QE) under the same
     *                   curve-fitted Hull-White rates, rho_{S,r} = hw_rho,
     *                   rho_{v,r} = hw_rho_variance
     *                   (models/hybrid/heston_hull_white_sim_model.hpp);
     *                   its risks from the same path on the tape
     *                   (heston_hull_white_aad_model.hpp).
     *  "slv":           stochastic-local volatility -- the calibrated Heston
     *                   dynamics times a leverage L(S, t) calibrated so that
     *                   the marginals are the Dupire surface's
     *                   (market/slv_calibration.hpp).
     */
    /// The spec's row-major correlation of n underlyings, checked: n x n,
    /// unit diagonal, entries in [-1, 1], symmetric.
    inline Eigen::MatrixXd correlation_matrix(const ScriptModelSpec &s, std::size_t n)
    {
        if (s.correlation.size() != n * n)
            throw InvalidInput("price_script: the correlation matrix must be n x n for n underlyings");
        Eigen::MatrixXd corr(static_cast<Eigen::Index>(n), static_cast<Eigen::Index>(n));
        for (std::size_t i = 0; i < n; ++i)
            for (std::size_t j = 0; j < n; ++j)
            {
                const double c = s.correlation[i * n + j];
                if (i == j ? std::abs(c - 1.0) > 1e-12 : !(c >= -1.0 && c <= 1.0))
                    throw InvalidInput("price_script: a correlation matrix has a unit diagonal and entries in [-1, 1]");
                if (std::abs(c - s.correlation[j * n + i]) > 1e-12)
                    throw InvalidInput("price_script: the correlation matrix must be symmetric");
                corr(static_cast<Eigen::Index>(i), static_cast<Eigen::Index>(j)) = c;
            }
        return corr;
    }

    template <class T>
    std::unique_ptr<ISimulationModel<T>> make_script_model(const ScriptModelSpec &s)
    {
        auto to_T = [](const std::vector<double> &xs)
        {
            std::vector<T> out;
            out.reserve(xs.size());
            for (double x : xs)
                out.emplace_back(x);
            return out;
        };
        const HestonParams &h = s.heston;

        // The forward curve (WP 32 F2): a flat one is its scalars, today's
        // path; another one makes rate and dividend the model's parallel
        // shifts over it, zero.
        double rate = s.rate, dividend = s.dividend;
        const ForwardCurve *fwd_curve = nullptr;
        if (s.forward_curve)
        {
            if (s.spots.size() > 1 || s.model == "hull_white" || s.model == "heston_hull_white" ||
                s.model == "short_rate")
                throw InvalidInput("price_script: a forward curve is read by the single-underlying equity models "
                                   "(black_scholes, local_vol, heston, slv, bates, merton, kou, rough_bergomi), not by '" +
                                   s.model + (s.spots.size() > 1 ? "' on several underlyings" : "'"));
            if (s.forward_curve->is_flat())
            {
                rate = s.forward_curve->flat_rate();
                dividend = s.forward_curve->flat_dividend();
            }
            else
            {
                rate = dividend = 0.0;
                fwd_curve = &*s.forward_curve;
            }
        }
        auto on_curve = [&](auto m) -> std::unique_ptr<ISimulationModel<T>>
        {
            if (fwd_curve && !m->set_forward_curve(*fwd_curve))
                throw InvalidInput("price_script: model '" + s.model + "' cannot step on a forward curve");
            return m;
        };

        if (s.model == "black_scholes" && s.spots.size() > 1)
        {
            const std::size_t n = s.spots.size();
            if (s.dividends.size() != n || s.vols.size() != n)
                throw InvalidInput("price_script: spots, dividends and vols need one entry per underlying");
            for (double v : s.vols)
                if (!(v > 0.0))
                    throw InvalidInput("price_script: black_scholes needs every vol > 0");
            return std::make_unique<MultiAssetBSSimModel<T>>(
                to_T(s.spots), T(s.rate), to_T(s.dividends), to_T(s.vols), correlation_matrix(s, n));
        }
        if (s.model == "local_vol" && s.spots.size() > 1)
        {
            const std::size_t n = s.spots.size();
            if (s.dividends.size() != n || s.K_grids.size() != n || s.T_grids.size() != n ||
                s.sigma_loc_flats.size() != n)
                throw InvalidInput("price_script: local_vol on several underlyings needs one dividend and one "
                                   "grid (K_grids, T_grids, sigma_loc_flats) per underlying");
            std::vector<typename MultiAssetLocalVolSimModel<T>::Surface> surfaces;
            for (std::size_t i = 0; i < n; ++i)
                surfaces.push_back({s.K_grids[i], s.T_grids[i], to_T(s.sigma_loc_flats[i])});
            return std::make_unique<MultiAssetLocalVolSimModel<T>>(to_T(s.spots), T(s.rate), to_T(s.dividends),
                                                                   std::move(surfaces), correlation_matrix(s, n),
                                                                   s.max_dt);
        }
        if (s.model == "bates" && s.spots.size() > 1)
        {
            const std::size_t n = s.spots.size();
            if (s.dividends.size() != n || s.hestons.size() != n || s.asset_jumps.size() != n)
                throw InvalidInput("price_script: bates on several underlyings needs one dividend and one set of "
                                   "parameters per underlying");
            std::vector<typename MultiAssetBatesSimModel<T>::Asset> assets;
            for (std::size_t i = 0; i < n; ++i)
            {
                const HestonParams &a = s.hestons[i];
                const LogNormalJumps &j = s.asset_jumps[i];
                assets.push_back({T(s.spots[i]), T(s.dividends[i]), T(a.v0), T(a.kappa), T(a.theta), T(a.xi),
                                  T(a.rho), T(j.intensity), T(j.mean), T(j.vol)});
            }
            auto m = std::make_unique<MultiAssetBatesSimModel<T>>(std::move(assets), T(s.rate), correlation_matrix(s, n),
                                                                  s.common_jump_share, s.max_dt);
            m->set_variance_scheme(s.variance_scheme);
            return m;
        }
        if (s.model == "black_scholes")
        {
            if (!(s.vol > 0.0))
                throw InvalidInput("price_script: black_scholes needs vol > 0");
            return on_curve(std::make_unique<BlackScholesSimModel<T>>(T(s.spot), T(rate), T(dividend), T(s.vol)));
        }
        if (s.model == "local_vol")
        {
            auto m = std::make_unique<LocalVolSimModel<T>>(T(s.spot), T(rate), T(dividend), s.K_grid, s.T_grid,
                                                           to_T(s.sigma_loc_flat), s.max_dt);
            m->set_milstein(s.milstein);
            m->set_milstein_before_dates(s.milstein_before_dates);
            return on_curve(std::move(m));
        }
        if (s.model == "merton" || s.model == "kou")
        {
            if (!(s.vol > 0.0))
                throw InvalidInput("price_script: " + s.model + " needs vol > 0");
            if (s.model == "merton")
                return on_curve(std::make_unique<MertonJumpDiffusionSimModel<T>>(
                    T(s.spot), T(rate), T(dividend), T(s.vol), T(s.jumps.intensity), T(s.jumps.mean), T(s.jumps.vol)));
            return on_curve(std::make_unique<KouJumpDiffusionSimModel<T>>(
                T(s.spot), T(rate), T(dividend), T(s.vol), T(s.jumps.intensity), T(s.kou_prob_up), T(s.kou_eta_up),
                T(s.kou_eta_down)));
        }
        if (s.model == "heston" || s.model == "bates")
        {
            const LogNormalJumps j = s.model == "bates" ? s.jumps : LogNormalJumps{};
            auto m = std::make_unique<BatesSimModel<T>>(T(s.spot), T(rate), T(dividend), T(h.v0), T(h.kappa),
                                                        T(h.theta), T(h.xi), T(h.rho), T(j.intensity), T(j.mean),
                                                        T(j.vol), s.max_dt);
            m->set_variance_scheme(s.variance_scheme);
            return on_curve(std::move(m));
        }
        if (s.model == "rough_bergomi")
        {
            if (s.xi_times.empty() || s.xi_times.size() != s.xi_values.size())
                throw InvalidInput("price_script: rough_bergomi needs a forward variance curve (xi_times, xi_values)");
            // The hybrid scheme's uniform grid: at least daily, whatever max_dt.
            const int spy = std::max(365, static_cast<int>(std::lround(1.0 / s.max_dt)));
            auto m = std::make_unique<RoughBergomiSimModel<T>>(T(s.spot), T(rate), T(dividend),
                                                               ForwardVarianceCurve{s.xi_times, s.xi_values},
                                                               T(s.rb_eta), T(s.rb_rho), s.rb_H, spy);
            // The kernel as exponentials, on the CPU as on the card (issue #949).
            m->set_kernel_terms(DeviceModel::Roughness::kFactors);
            return on_curve(std::move(m));
        }
        // The hybrids' carry term structure (issue 635), when given.
        const auto carry_curve = [&]() -> std::optional<DiscountCurve>
        {
            if (s.carry_times.size() != s.carry_dfs.size())
                throw InvalidInput("price_script: " + s.model + " needs as many carry times as carry factors");
            if (s.carry_times.empty())
                return std::nullopt;
            return DiscountCurve(s.carry_times, s.carry_dfs, CurveExtrapolation::FlatZeroRate);
        };
        if (s.model == "hull_white")
        {
            if (!(s.vol >= 0.0))
                throw InvalidInput("price_script: hull_white needs an equity vol >= 0");
            if (s.curve_times.size() != s.curve_dfs.size())
                throw InvalidInput("price_script: hull_white needs as many curve times as discount factors");
            DiscountCurve curve = s.curve_times.empty()
                                      ? DiscountCurve(s.rate)
                                      : DiscountCurve(s.curve_times, s.curve_dfs, CurveExtrapolation::FlatForward);
            return std::make_unique<HullWhiteEquitySimModel<T>>(
                T(s.spot), T(s.dividend), T(s.vol), HullWhiteCurveModel(s.hw_mean_reversion, s.hw_sigma, curve),
                s.hw_rho,
                CurveFactors{s.curve_factor_basis, s.curve_factor_labels, s.curve_factor_mean_reversion,
                             s.curve_factor_sigma, !s.curve_factor_mean_reversion.empty()},
                carry_curve());
        }
        if (s.model == "heston_hull_white")
        {
            if (s.curve_times.size() != s.curve_dfs.size())
                throw InvalidInput("price_script: heston_hull_white needs as many curve times as discount factors");
            DiscountCurve curve = s.curve_times.empty()
                                      ? DiscountCurve(s.rate)
                                      : DiscountCurve(s.curve_times, s.curve_dfs, CurveExtrapolation::FlatForward);
            HullWhiteCurveModel rates(s.hw_mean_reversion, s.hw_sigma, curve);
            const mc::HestonParamsT<double> heston{h.v0, h.kappa, h.theta, h.xi, h.rho};
            const HestonHullWhiteCorrelations corr{h.rho, s.hw_rho, s.hw_rho_variance};
            if constexpr (std::is_same_v<T, Real>)
                return std::make_unique<HestonHullWhiteSimModel>(s.spot, s.dividend, heston, std::move(rates), corr,
                                                                 s.max_dt, carry_curve());
            else
                return std::make_unique<HestonHullWhiteAadModel<T>>(
                    s.spot, s.dividend, heston, std::move(rates), corr, s.max_dt,
                    CurveFactors{s.curve_factor_basis, s.curve_factor_labels, s.curve_factor_mean_reversion,
                                 s.curve_factor_sigma, !s.curve_factor_mean_reversion.empty()},
                    carry_curve());
        }
        if (s.model == "short_rate")
        {
            if constexpr (!std::is_same_v<T, Real>)
                throw std::invalid_argument("price_script: the short-rate model prices only (no adjoint form)");
            else
            {
                std::shared_ptr<const IShortRateModel> m;
                if (s.short_rate_type == "vasicek")
                    m = std::make_shared<VasicekModel>(s.sr_a, s.sr_b, s.sr_sigma, s.sr_r0);
                else if (s.short_rate_type == "cir")
                    m = std::make_shared<CIRModel>(s.sr_a, s.sr_b, s.sr_sigma, s.sr_r0);
                else if (s.short_rate_type == "hull_white")
                    m = std::make_shared<HullWhiteModel>(s.sr_a, s.sr_sigma, s.sr_r0, /*theta=*/s.sr_a * s.sr_b);
                else
                    throw std::invalid_argument("price_script: unknown short-rate model '" + s.short_rate_type + "'");
                return std::make_unique<ShortRateSimModel>(std::move(m), s.max_dt);
            }
        }
        if (s.model == "slv")
        {
            auto m = std::make_unique<SLVSimModel<T>>(T(s.spot), T(rate), T(dividend), T(h.v0), T(h.kappa),
                                                      T(h.theta), T(h.xi), T(h.rho), s.K_grid, s.T_grid,
                                                      to_T(s.leverage_flat), s.max_dt);
            m->set_variance_scheme(s.variance_scheme);
            return on_curve(std::move(m));
        }
        throw std::invalid_argument(
            "price_script: unknown model '" + s.model +
            "' (expected 'black_scholes', 'local_vol', 'heston', 'slv', 'bates', 'merton', 'kou', 'rough_bergomi', "
            "'hull_white', 'heston_hull_white' or 'short_rate')");
    }

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_SCRIPT_MODEL_FACTORY_HPP
