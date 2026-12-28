#ifndef QM_MODELS_DEVICE_MODEL_HPP
#define QM_MODELS_DEVICE_MODEL_HPP

#include <optional>
#include <vector>

#include "quantModeling/engines/mc/rough_kernel_factors.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/equity/path_steps.hpp"

/**
 * @file device_model.hpp
 * @brief A simulation model as plain data, for the GPU script engine
 *        (blueprint/wp/19-gpu.md §4, lot G2).
 *
 * The closed set of models the device simulates. A CPU model fills one of
 * these after init() (ISimulationModel::describe_device); the kernel steps it
 * with the functors of path_steps.hpp, or with the per-step coefficients the
 * CPU model itself precomputed (Black-Scholes), so that a path on the GPU is
 * the CPU's path up to the last ulps of exp and sqrt.
 *
 * Draws: drawing step d reads gaussians d * stride + f, f < factors -- the
 * CPU model's own layout (BrownianLayout), so the same Philox stream feeds
 * both.
 */

namespace quantModeling
{

    struct DeviceModel
    {
        enum class Kind : int
        {
            BlackScholes, ///< flat rate; one or several correlated assets
            LocalVol,
            Heston, ///< Bates without jumps: the scripts' Heston
            SLV,
            HestonHullWhite, ///< Heston by QE under Hull-White rates (prices only, #751)
            RoughBergomi     ///< by exponential factors, `roughness` (issue #949)
        };

        Kind kind = Kind::BlackScholes;
        int n_assets = 1;
        Real r = 0.0;
        Real q = 0.0;           ///< single-asset diffusions
        std::vector<Real> s0;   ///< n_assets
        std::vector<Real> chol; ///< n_assets² row-major, Black-Scholes with n_assets > 1
        /// Black-Scholes, per asset: the parameters behind drift and
        /// vol_sqrt_dt, which a dual run differentiates (lot G3).
        std::vector<Real> divs, vols;
        mc::HestonParamsT<Real> heston{0.0, 0.0, 0.0, 0.0, 0.0};
        /// Bates's jump compensator k = E[Y - 1] (lambda = 0 on the device):
        /// dV/dlambda = -k (...) is not zero when k is, which the duals do not
        /// carry -- the risks then stay on the CPU.
        Real jump_k = 0.0;
        std::vector<Real> K, T_grid, grid; ///< local vol σ(K, T) or SLV leverage, K-major
        /// Local vol on several assets (MultiAssetLocalVolSimModel, #644):
        /// one grid per asset, K, T_grid and grid their concatenations in
        /// asset order, asset a's grid of grid_nK[a] strikes and grid_nT[a]
        /// times. Empty: one grid, all of K and T_grid. The assets'
        /// correlation is `chol` and their dividends `divs`, as
        /// Black-Scholes's.
        std::vector<int> grid_nK, grid_nT;

        /// Rough Bergomi on its uniform grid (mc::RoughFactorScheme). The
        /// variance at step k's end is xi[k + 1] exp(eta I - eta^2 / 2
        /// scheme.variance[k + 1]), I the scheme's Gaussian. A step here is
        /// the k-th that draws; `t` holds an event's own date, which may
        /// differ from its grid date, read at the nearest step.
        struct Roughness
        {
            /// The factors a path carries: a constant, so that one kernel
            /// serves every H and maturity.
            static constexpr int kFactors = 6;
            Real xi0 = 0.0, eta = 0.0, rho = 0.0;
            Time dt = 0.0;
            std::vector<Real> xi; ///< the forward variances at 0, dt, 2 dt, ...
            mc::RoughFactorScheme scheme;
        };
        Roughness roughness;

        /// The simulation grid: one entry per step of the CPU model's
        /// sim_timeline(), in order.
        std::vector<Time> t;
        std::vector<int> draws; ///< 1 when the step draws (Black-Scholes skips t = 0)
        std::vector<int> event; ///< index of the product event written at this step, or -1
        /// Black-Scholes coefficients per step and asset (step-major), as the
        /// CPU model computed them.
        std::vector<Real> drift, vol_sqrt_dt;
        /// Multilevel's coarse path conditioned on the fine one (WP 26 §26.2):
        /// per step, the fine path's first sub-step's share of it. Empty:
        /// unconditional. Set by the engine on the coarse level's model; the
        /// kernel then draws two fine gaussians a step (scripting/ir_path.hpp,
        /// PathLayout::half).
        std::vector<Real> half_share;
        /// Local vol: Milstein on every step that reaches no product date,
        /// log-Euler on the others (#371, LocalVolSimModel::
        /// set_milstein_before_dates). Every kernel since #725: the IR
        /// differentiates the vol's slope (GridCurv, GridSlopeAccum).
        bool milstein_before_dates = false;

        /// Heston and SLV: how a price run steps the variance (#317). The
        /// risk kernels (duals, adjoints) always step it by Euler.
        mc::VarianceScheme variance_scheme = mc::VarianceScheme::Euler;

        /// WP 32 F4: the forward curve the CPU model steps on; none: a flat
        /// rate. `r` and `q` are then parallel shifts over it, and per step
        /// of `t` its carry rate c_k (the CPU model's CurveCarry table): the
        /// step's rate argument is c_k + r. The events' numeraires, discounts
        /// and forwards are the curve's, computed on the host with the CPU
        /// model's expressions. The risks per pillar: curve_pillars below.
        std::optional<ForwardCurve> curve;
        std::vector<Real> step_carry;
        /// The curve's pillar shifts a risk run differentiates (WP 32): set
        /// by the engine for the per-path adjoint, which then gives the
        /// risks per pillar as the CPU's tape does; 0, the rate and the
        /// dividend as parallel shifts only (the tangent, Vibrato).
        int curve_pillars = 0;

        /// Heston-Hull-White (HestonHullWhiteSimModel, #751): everything the
        /// step and the dates read besides `heston` and q, as the CPU model
        /// computed it. The columns are HhwStep's and HhwEvent's.
        struct HestonHullWhiteTables
        {
            Real rho_vr = 0.0;       ///< rho_{v,r}
            Real beta_svr = 0.0;     ///< beta sqrt(1 - rho_{v,r}^2), the spot's loading on the rate's own noise
            std::vector<Real> steps; ///< per step, HhwStep::kCols numbers
            /// The coupling tables (detail::HhwCouplingTable), one after the
            /// other: kPoints + 1 copula factors, then as many trapezoid ones.
            std::vector<Real> tables;
            /// Per date: 1 / P(0, t); per df() slot the pair (a, G) of
            /// P(t, m | x) = exp(a - G x); per fwd() slot the pair (a, G) of
            /// the forward S exp(a + G x).
            std::vector<Real> inv_discount;
            std::vector<std::vector<Real>> discounts, forwards;
        };
        /// The columns of a Heston-Hull-White step.
        struct HhwStep
        {
            enum : int
            {
                Dt,
                SqrtDt,
                Ekt,   ///< e^{-kappa dt}
                Drift, ///< the spot's deterministic log drift: ln P(0, s) / P(0, t), and the carry curve's
                Decay, ///< x's, and the terms of its exact Gaussian step
                G,
                MeanX,
                MeanI,
                Xw,
                Xx,
                Iw,
                Ix,
                Ii,
                InvScale, ///< the coupling table's 1 / (xi sqrt(dt)); 0 without a cross term
                Table,    ///< its first copula factor in `tables`
                JumpCell, ///< the cell of QE's switch of branch, -1 for none
                JumpPos,  ///< the switch's position
                BelowC,   ///< the copula's limits below and above it
                AboveC,   //
                BelowT,   ///< the trapezoid's
                AboveT,   //
                kCols
            };
        };
        HestonHullWhiteTables hhw;

        int factors = 1; ///< Brownian draws per drawing step
        int stride = 1;  ///< draws per drawing step (>= factors)

        /// The number of grids: one per asset under local vol on several
        /// assets, else one (or none).
        int n_grids() const { return grid_nK.empty() ? 1 : static_cast<int>(grid_nK.size()); }
        /// Grid a's strike and time counts.
        int nK_of(int a) const
        {
            return grid_nK.empty() ? static_cast<int>(K.size()) : grid_nK[static_cast<std::size_t>(a)];
        }
        int nT_of(int a) const
        {
            return grid_nT.empty() ? static_cast<int>(T_grid.size()) : grid_nT[static_cast<std::size_t>(a)];
        }
    };

} // namespace quantModeling

#endif // QM_MODELS_DEVICE_MODEL_HPP
