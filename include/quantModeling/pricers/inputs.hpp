#ifndef PRICERS_INPUTS_HPP
#define PRICERS_INPUTS_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/instruments/equity/asian.hpp"
#include "quantModeling/instruments/equity/barrier.hpp"
#include "quantModeling/instruments/equity/digital.hpp"
#include "quantModeling/models/equity/heston.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/equity/sabr_pde_2d.hpp"
#include "quantModeling/pricers/context.hpp"
#include <string>
#include <vector>

namespace quantModeling
{

    struct VanillaBSInput
    {
        Real spot;
        Real strike;
        Time maturity;
        Real rate;
        Real dividend;
        Real vol;
        bool is_call;

        int n_paths = 200000;
        int seed = 1;
        Real mc_epsilon = 0.0;
        int tree_steps = 100;
        int pde_space_steps = 100;
        int pde_time_steps = 100;
        /// Monte-Carlo only: CPU, GPU, or GPU when present (blueprint/wp/19-gpu.md §8).
        ComputeDevice device = ComputeDevice::Cpu;
        /// Monte-Carlo on the CPU only (a GPU run is always Philox): Philox
        /// gives the GPU's draws, so the two prices agree to a few ulps.
        RngKind rng = RngKind::Pcg32;
        /// The binomial engine's lattice (#487). Last, so that positional
        /// initialisers of the fields above still compile.
        TreeMethod tree_method = TreeMethod::CRR;
    };

    struct AmericanVanillaBSInput
    {
        Real spot;
        Real strike;
        Time maturity;
        Real rate;
        Real dividend;
        Real vol;
        bool is_call;

        int tree_steps = 100;      // For binomial/trinomial trees
        int pde_space_steps = 100; // For PDE
        int pde_time_steps = 100;  // For PDE

        /// The binomial engine's lattice: BBSR, whose error at 250 steps is
        /// below CRR's at 2000 on Longstaff-Schwartz's puts (#487). Last, so
        /// that positional initialisers of the fields above still compile.
        TreeMethod tree_method = TreeMethod::BBSR;
    };

    struct AsianBSInput
    {
        Real spot;
        Real strike;
        Time maturity;
        Real rate;
        Real dividend;
        Real vol;
        bool is_call;
        AsianAverageType average_type = AsianAverageType::Arithmetic;

        bool compute_greeks = true; ///< false: price only (PDE)
    };

    struct EquityFutureInput
    {
        Real spot;
        Real strike;
        Time maturity;
        Real rate;
        Real dividend;
        Real notional = 1.0;
    };

    struct BarrierBSInput
    {
        Real spot;
        Real strike;
        Time maturity;
        Real rate;
        Real dividend;
        Real vol;
        bool is_call;
        BarrierType barrier_type = BarrierType::DownAndOut;
        Real barrier_level = 0.0;
        Real rebate = 0.0;
        int n_steps = 0; ///< 0 = auto (52×T steps/yr, i.e. weekly monitoring)
        /// true: continuous monitoring (Reiner-Rubinstein); false: the barrier
        /// is watched on the n_steps dates only (the quadrature of #490).
        bool brownian_bridge = true;

        /// false: price only (the dated quadrature skips its Greeks).
        bool compute_greeks = true;
        /// The PDE engine's grid (EngineKind::PDEFiniteDifference).
        int pde_space_steps = 800;
        int pde_time_steps = 400;
    };

    struct DigitalBSInput
    {
        Real spot;
        Real strike;
        Time maturity;
        Real rate;
        Real dividend;
        Real vol;
        bool is_call;
        DigitalPayoffType payoff_type = DigitalPayoffType::CashOrNothing;
        Real cash_amount = 1.0; ///< used only for CashOrNothing
        int pde_space_steps = 400;
        int pde_time_steps = 200;
    };

    struct ZeroCouponBondInput
    {
        Time maturity;
        Real rate;
        Real notional = 1.0;
        std::vector<Time> discount_times;
        std::vector<Real> discount_factors;
    };

    struct FixedRateBondInput
    {
        Time maturity;
        Real rate;
        Real coupon_rate;
        int coupon_frequency = 1;
        Real notional = 1.0;
        std::vector<Time> discount_times;
        std::vector<Real> discount_factors;
    };

    // ─────────────────────────────────────────────────────────────────────────
    //  Local-vol surface params — the grid PdeLocalVolInput carries
    // ─────────────────────────────────────────────────────────────────────────

    /**
     * @brief Reusable sub-struct carrying the Dupire σ_loc(K,T) grid.
     *
     * PdeLocalVolInput carries it.
     * Grid layout: sigma_loc_flat[i * T_grid.size() + j] = σ_loc(K_grid[i], T_grid[j]).
     */
    struct LocalVolSurface
    {
        std::vector<Real> K_grid;         ///< Strictly increasing strike axis
        std::vector<Real> T_grid;         ///< Strictly increasing time axis
        std::vector<Real> sigma_loc_flat; ///< K-major flattened σ_loc values
    };

    /**
     * @brief A one-asset product for the 1D PDE under local vol on a
     *        forward curve (blueprint/wp/33-pde.md P1, decision D6): a
     *        vanilla or cash digital, European, American or Bermudan, with
     *        an optional knock-out or knock-in on one or two barriers.
     *
     * The curve is (forward_times, forwards, forward_dfs) when given, the
     * flat (rate, dividend) curve otherwise; a proportional dividend is a
     * jump of the forwards (two pillars a moment apart). The surface is the
     * K x T grid of LocalVolSurface, or the flat `vol` when empty.
     */
    struct PdeLocalVolInput
    {
        Real spot = 100.0;
        Real rate = 0.0;
        Real dividend = 0.0;
        std::vector<Time> forward_times;
        std::vector<Real> forwards;
        std::vector<Real> forward_dfs;
        LocalVolSurface surface;
        Real vol = 0.2;

        bool is_call = true;
        Real strike = 100.0;
        Time maturity = 1.0;
        /// Pays `cash` when in the money instead of the vanilla payoff.
        bool digital = false;
        /// Pays `cash` at maturity whatever the spot (a touch or no-touch
        /// with a barrier); the strike is then unused.
        bool fixed_payout = false;
        Real cash = 1.0;
        Real notional = 1.0;

        /// "european", "american" or "bermudan" (exercise_dates, before
        /// maturity).
        std::string exercise = "european";
        std::vector<Time> exercise_dates;

        /// 0 for none; both for a double barrier.
        Real lower_barrier = 0.0;
        Real upper_barrier = 0.0;
        Real rebate = 0.0;
        /// A knock-in (single barrier) rather than a knock-out.
        bool knock_in = false;
        /// Empty: continuous monitoring; otherwise the monitoring dates.
        std::vector<Time> monitoring_dates;

        int space_steps = 400;
        int time_steps = 200;
        PdeScheme scheme = PdeScheme::Auto;
        /// Vega (a parallel shift of the local vol) and rho (the rate, the
        /// forward moving with it, cash dividends' amounts held fixed:
        /// #618), by the adjoint of the scheme (#568).
        bool compute_greeks = true;
        /// With compute_greeks, the adjoint's whole report in
        /// PricingResult::risks: "rate", "div" (the dividend rho, cash
        /// amounts held fixed as for rho), and "vol"
        /// for a flat vol or "lvol[i,j]" per node of the surface (K_grid[i],
        /// T_grid[j]), whose sum is the vega. Under the 2D PDE
        /// (PdeStochVolInput, #614): "v0", "kappa", "theta", "xi", "rho",
        /// "rate", "div" and, for SLV, "lev[i,j]" per leverage node
        /// (lev_K_grid[i], lev_T_grid[j]).
        bool risk_report = false;

        /// Cash dividends (#566; blueprint/wp/33-pde.md §4.6): ex-dates
        /// (years) and amounts. The spot drops by the amount at its ex-date
        /// whatever its level (Haug, Haug & Lewis 2003), so an American
        /// call may be exercised just before. The curve is then built from
        /// the flat (rate, dividend) with a jump of the forward at each
        /// ex-date; not with forward_times nor a local-vol surface (a
        /// surface in ln(K/F) is consistent with cash dividends only through
        /// Buehler's pure process, a later lot).
        std::vector<Time> cash_dividend_times;
        std::vector<Real> cash_dividend_amounts;
    };

    /**
     * @brief The same product as PdeLocalVolInput, under Heston or SLV, for
     *        the 2D PDE (blueprint/wp/33-pde.md P3, P4). SLV when
     *        leverage_flat is given: L(t, S) on (lev_K_grid, lev_T_grid),
     *        K-major, read as the Monte Carlo reads it (bilinear in S, a
     *        staircase in t: mc::leverage_staircase).
     */
    struct PdeStochVolInput
    {
        PdeLocalVolInput product; ///< its surface and vol are ignored
        Real v0 = 0.04, kappa = 1.5, theta = 0.04, xi = 0.3, rho = -0.6;
        std::vector<Real> lev_K_grid, lev_T_grid, leverage_flat;
        int x_steps = 200;
        int v_steps = 100;
        int t_steps = 100;
    };

    // ─────────────────────────────────────────────────────────────────────────
    //  Short-rate model inputs
    // ─────────────────────────────────────────────────────────────────────────

    /**
     * @brief Input for pricing a ZCB under a short-rate model (Vasicek/CIR/HW).
     */
    struct ShortRateZCBInput
    {
        std::string model_type; ///< "vasicek", "cir", or "hull_white"
        Real a;                 ///< mean reversion speed
        Real b;                 ///< long-term mean rate
        Real sigma;             ///< volatility
        Real r0;                ///< initial short rate
        Time maturity;          ///< bond maturity
        Real notional = 1.0;
    };

    /**
     * @brief Input for pricing a fixed-rate bond under a short-rate model.
     */
    struct ShortRateBondInput
    {
        std::string model_type;
        Real a;
        Real b;
        Real sigma;
        Real r0;
        Time maturity;
        Real coupon_rate;
        int coupon_frequency = 1;
        Real notional = 1.0;
    };

    /**
     * @brief Input for pricing a European bond option under a short-rate model.
     */
    struct ShortRateBondOptionInput
    {
        std::string model_type;
        Real a;
        Real b;
        Real sigma;
        Real r0;
        Time option_maturity; ///< option expiry T
        Time bond_maturity;   ///< underlying ZCB maturity S  (S > T)
        Real strike;          ///< option strike K
        bool is_call = true;
        Real notional = 1.0;
    };

    /**
     * @brief Input for pricing a cap or floor under a short-rate model.
     */
    struct ShortRateCapFloorInput
    {
        std::string model_type;
        Real a;
        Real b;
        Real sigma;
        Real r0;
        std::vector<Time> schedule; ///< tenor schedule [T_0, ..., T_n]
        Real strike;                ///< cap/floor rate K
        bool is_cap = true;
        Real notional = 1.0;
    };

    // ─────────────────────────────────────────────────────────────────────────
    //  Short-rate caplet input
    // ─────────────────────────────────────────────────────────────────────────

    /**
     * @brief Input for pricing a standalone Caplet/Floorlet under a short-rate model.
     */
    struct ShortRateCapletInput
    {
        std::string model_type; ///< "vasicek", "cir", or "hull_white"
        Real a;
        Real b;
        Real sigma;
        Real r0;
        Time start;  ///< caplet fixing date
        Time end;    ///< caplet payment date
        Real strike; ///< cap/floor rate K
        bool is_cap = true;
        Real notional = 1.0;
    };

    // ─────────────────────────────────────────────────────────────────────────
    //  Volatility products inputs
    // ─────────────────────────────────────────────────────────────────────────

    /**
     * @brief Input for pricing a variance swap under Black-Scholes.
     *
     * The last three fields price a seasoned swap (issue 573; the
     * instrument's doc, instruments/equity/variance_swap.hpp): the sum of
     * ln^2 of the returns already fixed, the last fixing the next return
     * starts from, and the annualisation of the whole sum. A fresh swap
     * leaves them at 0.
     */
    struct VarianceSwapBSInput
    {
        Real spot;
        Real rate;
        Real dividend = 0.0;
        Real vol;
        Time maturity;
        Real strike_var; ///< K_var (annualised variance strike)
        Real notional = 100.0;
        std::vector<Time> observation_dates; ///< optional discrete schedule
        Real realised_sum_sq = 0.0;          ///< sum of ln^2 of the past returns
        Real last_fixing = 0.0;              ///< the last past fixing (0: none)
        Real annualisation = 0.0;            ///< factor of the sum (0: 1 / maturity)
    };

    /**
     * @brief Input for pricing a volatility swap under Black-Scholes: pays
     *        notional x (sqrt(realised variance) - strike_vol).
     */
    struct VolatilitySwapBSInput
    {
        Real spot;
        Real rate;
        Real dividend = 0.0;
        Real vol;
        Time maturity;
        Real strike_vol; ///< K_vol (annualised volatility strike)
        Real notional = 100.0;
        std::vector<Time> observation_dates;
        Real realised_sum_sq = 0.0;
        Real last_fixing = 0.0;
        Real annualisation = 0.0;
    };

    /**
     * @brief Variance or volatility swap under Heston, or Bates with a jump
     *        intensity (log-jumps N(jump_mean, jump_vol^2) at rate
     *        jump_intensity). `strike` is a variance for the variance swap,
     *        a volatility for the volatility swap.
     */
    struct RealisedVarianceHestonInput
    {
        Real spot;
        Real rate;
        Real dividend = 0.0;
        HestonParams heston;
        Real jump_intensity = 0.0;
        Real jump_mean = 0.0;
        Real jump_vol = 0.0;
        Time maturity;
        Real strike;
        Real notional = 100.0;
        std::vector<Time> observation_dates;
        Real realised_sum_sq = 0.0;
        Real last_fixing = 0.0;
        Real annualisation = 0.0;
    };

    /**
     * @brief Variance or volatility swap under Merton's jump-diffusion: a
     *        flat diffusion vol plus log-jumps N(jump_mean, jump_vol^2) at
     *        rate jump_intensity. `strike` as in RealisedVarianceHestonInput.
     */
    struct RealisedVarianceMertonInput
    {
        Real spot;
        Real rate;
        Real dividend = 0.0;
        Real vol;
        Real jump_intensity = 0.0;
        Real jump_mean = 0.0;
        Real jump_vol = 0.0;
        Time maturity;
        Real strike;
        Real notional = 100.0;
        std::vector<Time> observation_dates;
        Real realised_sum_sq = 0.0;
        Real last_fixing = 0.0;
        Real annualisation = 0.0;
    };

    // ─────────────────────────────────────────────────────────────────────────
    //  FX products inputs
    // ─────────────────────────────────────────────────────────────────────────

    /**
     * @brief Input for pricing an FX forward.
     */
    struct FXForwardInput
    {
        Real spot;          ///< spot FX rate (domestic per foreign)
        Real rate_domestic; ///< domestic risk-free rate
        Real rate_foreign;  ///< foreign risk-free rate
        Real vol;           ///< FX volatility (not used for forward, included for consistency)
        Real strike;        ///< delivery rate K
        Time maturity;
        Real notional = 1.0;
    };

    /**
     * @brief Input for pricing a European FX option (Garman-Kohlhagen).
     */
    /**
     * @brief A European option on a foreign asset paid in the domestic
     *        currency at a fixed conversion rate (quanto). See
     *        models/equity/quanto_black_scholes.hpp.
     *
     * `correlation` is corr(asset, FX) with the FX rate quoted DOMESTIC per
     * FOREIGN (a EUR asset paid in USD: corr(asset, EUR/USD)). The payoff is
     * `fx_rate` × max(S_T − K, 0) (call) in the domestic currency.
     */
    struct QuantoBSInput
    {
        Real spot;   ///< asset, in its (foreign) currency
        Real strike; ///< in the foreign currency
        Time maturity;
        Real rate_domestic; ///< r_d, the payment currency's rate
        Real rate_foreign;  ///< r_f, the asset currency's rate
        Real dividend;      ///< asset dividend yield q
        Real vol;           ///< σ_S
        Real fx_vol;        ///< σ_X
        Real correlation;   ///< ρ(S, X), X = domestic per foreign
        Real fx_rate = 1.0; ///< X̄, the fixed conversion rate (domestic per foreign)
        bool is_call = true;
    };

    struct FXOptionInput
    {
        Real spot;
        Real rate_domestic;
        Real rate_foreign;
        Real vol;
        Real strike;
        Time maturity;
        bool is_call = true;
        Real notional = 1.0;
    };

    // ─────────────────────────────────────────────────────────────────────────
    //  Commodity products inputs
    // ─────────────────────────────────────────────────────────────────────────

    /**
     * @brief Input for pricing a commodity forward.
     */
    struct CommodityForwardInput
    {
        Real spot;
        Real rate;
        Real storage_cost = 0.0;      ///< annualised storage cost u
        Real convenience_yield = 0.0; ///< annualised convenience yield y
        Real vol;                     ///< forward vol (not used for forward)
        Real strike;
        Time maturity;
        Real notional = 1.0;
    };

    /**
     * @brief Input for pricing a European commodity option (Black '76).
     */
    struct CommodityOptionInput
    {
        Real spot;
        Real rate;
        Real storage_cost = 0.0;
        Real convenience_yield = 0.0;
        Real vol;
        Real strike;
        Time maturity;
        bool is_call = true;
        Real notional = 1.0;
    };

    /**
     * @brief The Schwartz-Smith (2000) model's inputs (issue #525):
     *        SchwartzSmithModel / SchwartzSmithSimModel.
     */
    struct SchwartzSmithModelInput
    {
        Real spot;
        Real rate;
        Real chi0 = 0.0; ///< initial short-term deviation; xi0 = ln(spot) - chi0
        Real kappa;
        Real sigma_chi;
        Real mu_xi; ///< risk-neutral drift of xi (the paper's mu*_xi)
        Real sigma_xi;
        Real rho = 0.0;
        Real lambda_chi = 0.0; ///< short-term risk premium
    };

    /// A commodity futures maturing at `maturity`, entered at `strike`
    /// (0: the NPV is the futures price).
    struct SchwartzSmithFutureInput : SchwartzSmithModelInput
    {
        Time maturity = 0.0;
        Real strike = 0.0;
        Real notional = 1.0;
    };

    /// A European option expiring at `expiry` on the futures maturing at
    /// `futures_maturity` >= expiry.
    struct SchwartzSmithFutureOptionInput : SchwartzSmithModelInput
    {
        Real strike = 0.0;
        Time expiry = 0.0;
        Time futures_maturity = 0.0;
        bool is_call = true;
        Real notional = 1.0;
        int n_paths = 200000; ///< Monte Carlo only
        int seed = 1;         ///< Monte Carlo only
    };

    /**
     * @brief A European option on a forward (a swap rate under its annuity
     *        measure, a futures price) under shifted SABR (issue #632).
     *
     * The forward F + shift follows SABR (Hagan et al. 2002): the option pays
     * (F_T - K)^+ or (K - F_T)^+ times `numeraire` today, the numeraire being
     * a discount factor, or for a swaption the annuity. Engines:
     * EngineKind::Analytic is Hagan 2002's implied-vol expansion into Black-76;
     * EngineKind::PDEFiniteDifference solves the model's own 2D PDE
     * (sabr_pde_2d_prices), with no expansion, on the grid `pde`.
     */
    struct ForwardOptionSABRInput
    {
        Real forward;
        Real strike;
        Time expiry;
        SABRParams sabr;
        bool is_call = true;
        /// The numeraire's value today: a discount factor, or an annuity.
        Real numeraire = 1.0;
        Real notional = 1.0;
        /// Shifted SABR: the model runs on F + shift, the strike on K + shift.
        Real shift = 0.0;
        /// The 2D PDE's grid (EngineKind::PDEFiniteDifference only).
        SABRPDE2DSettings pde{};
    };

} // namespace quantModeling

#endif
