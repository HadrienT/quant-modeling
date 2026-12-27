#ifndef PRICERS_CONTEXT_HPP
#define PRICERS_CONTEXT_HPP

#include <chrono>
#include <memory>
#include <optional>

#include "quantModeling/core/results.hpp"
#include "quantModeling/engines/pde/core/scheme.hpp"
#include "quantModeling/models/base.hpp"
#include "quantModeling/market/discount_curve.hpp"

namespace quantModeling
{

    struct DiscountCurve;
    struct VolSurface;
    struct Fixings;

    /// How N(0,1) samples are produced by MC engines.
    /// BoxMuller reproduces the historical draw sequence; InverseNormal is the
    /// stateless transform required by QMC (Sobol) and the CUDA backend.
    enum class GaussianKind
    {
        BoxMuller,
        InverseNormal
    };

    /// The lattice of the binomial engine (issue #487).
    /// - CRR: Cox, Ross & Rubinstein (1979). Order one, oscillating with
    ///   the step count, so not extrapolable.
    /// - LeisenReimer: Leisen & Reimer (1996), the tree centred on the
    ///   strike by Peizer-Pratt's inversion (method 2). Its error decreases
    ///   smoothly; an even step count is raised by one, the method needs an
    ///   odd one.
    /// - BBSR: Broadie & Detemple (1996), CRR with the Black-Scholes price
    ///   over the last step (BBS), then Richardson on n and n / 2 steps.
    enum class TreeMethod
    {
        CRR,
        LeisenReimer,
        BBSR
    };

    /// Point-set driving the Monte-Carlo paths.
    /// PseudoRandom: PCG32 stream. Sobol: scrambled low-discrepancy sequence
    /// (randomized QMC — paths are split into mc_rqmc_batches independent
    /// digital shifts; the reported std error is the spread of batch means).
    /// Stratified: jittered equiprobable strata of the first uniform — same
    /// batching scheme as Sobol for the error bars. In the generic engine
    /// (and on the GPU): the first Brownian factor's terminal value W(T) is
    /// stratified and the path filled in by the conditional Brownian bridge
    /// (blueprint/wp/19-gpu.md §2.5), with Philox draws.
    enum class SamplerKind
    {
        PseudoRandom,
        Sobol,
        Stratified
    };

    /// Uniform generator for pseudo-random sampling. Pcg32 is the historical
    /// stream; Philox is counter-based (blueprint/wp/19-gpu.md §2.3): draw j
    /// of path p is a pure function of (seed, p, j), which is what the GPU
    /// runs, so a CPU run with Philox reproduces the GPU's draws.
    enum class RngKind
    {
        Pcg32,
        Philox
    };

    /// Where Monte-Carlo paths run (blueprint/wp/19-gpu.md §8). Auto takes
    /// the GPU when a device is present and the engine supports the request
    /// there, the CPU otherwise; Gpu refuses to fall back. A GPU run always
    /// uses Philox.
    enum class ComputeDevice
    {
        Cpu,
        Gpu,
        Auto
    };

    struct PricingSettings
    {
        int mc_paths = 0;
        int mc_seed = 0;
        bool mc_antithetic = true;
        int tree_steps = 0;
        int pde_space_steps = 0;
        int pde_time_steps = 0;
        // New fields last: keeps aggregate initialization of the fields above intact.
        GaussianKind mc_gaussian = GaussianKind::BoxMuller;
        /// Sobol RQMC by default, everywhere (decided 2026-11-10, WP 26 §5
        /// P1c): the engines that have no Sobol path run pseudo-random and
        /// say so in their diagnostics.
        SamplerKind mc_sampler = SamplerKind::Sobol;
        int mc_rqmc_batches = 16;            ///< RQMC replicates when mc_sampler == Sobol
        bool mc_control_variate = true;      ///< use analytic controls where available
        bool mc_importance_sampling = false; ///< drift-shift IS (OTM vanillas)
        bool mc_cmc = false;                 ///< conditional MC: smooth indicators analytically
        bool mc_bridge_extrema = false;      ///< sample continuous extrema via bridge inverse transform
        /// Real (not just declared) for a product on the timeline
        /// architecture with T = aad::Number available -- see
        /// engines/mc/simulation_engine_aad.hpp. A caller still picks which
        /// top-level function to invoke (simulate vs simulate_aad) and which
        /// T to instantiate the product/model with; this flag is what the
        /// orchestration layer (a router, a future generic price()) reads
        /// to make that choice, rather than a raw string compared ad hoc at
        /// every call site.
        GreeksMethod greeks = GreeksMethod::Bump;
        RngKind mc_rng = RngKind::Pcg32;
        ComputeDevice mc_device = ComputeDevice::Cpu;
        /// Script routes (pricers/script_route.hpp): CPU threads for the
        /// early-exercise pilot and the CPU runs. 1 by default (the C++
        /// stays on one thread unless the caller chooses); 0: the available
        /// CPUs, at most 16, as price_script.
        int mc_threads = 1;
        /// Sobol only: build each factor's Brownian path by bisection
        /// (terminal value from the first coordinate, then midpoints) for
        /// models that describe their increments (BrownianLayout) --
        /// blueprint/wp/19-gpu.md §2.4. No effect on pseudo-random draws.
        bool mc_brownian_bridge = true;
        /// Generic control variates (blueprint/wp/19-gpu.md §2.5): the
        /// deflated spot at up to 8 event dates, whose mean the model knows,
        /// regressed out of the payoff. Generic engine and GPU scripts; off
        /// by default so that no existing number moves.
        bool mc_spot_control = false;
        /// The CPU's batched interpreter (blueprint/wp/26-performance.md §5,
        /// P1a): several paths per decoded instruction where the product
        /// allows it (a compiled script with hard ifs). The same bits as path
        /// by path; false runs path by path (the oracle in tests).
        bool mc_batch = true;
        /// Generic importance sampling (blueprint/wp/19-gpu.md §2.5): a drift
        /// per Brownian factor at the mode of payoff x density (Glasserman,
        /// Heidelberger & Shahabuddin), kept only when a pilot shows it
        /// lowers the variance. Generic engine and GPU scripts; distinct from
        /// mc_importance_sampling, the dedicated vanilla engine's shift.
        bool mc_importance_drift = false;
        /// GPUs a run may share its logical blocks between (lot G4): 0 for
        /// every usable one. The result is the same bits for any count
        /// (blueprint/wp/19-gpu.md §7), so the default only makes it faster.
        int mc_gpus = 0;
        /// The first of those GPUs: a script's plain GPU run uses cards
        /// mc_first_gpu, mc_first_gpu + 1, ... (wrapping round). The
        /// discretisation bias's two runs use it to run side by side, one
        /// per card (issue #419); the result is the same bits on any card.
        int mc_first_gpu = 0;
        /// Sobol only: randomise each replicate by Owen's nested scrambling
        /// (hash-based, utils/sobol.hpp) instead of the digital shift.
        bool mc_sobol_owen = false;
        /// With mc_sobol_owen: a coin flip per node of Owen's tree
        /// (owen_scramble_nested) instead of the hash, whose flips depend on
        /// one another (WP 26 #226). The plain engine, CPU and GPU; the
        /// multilevel one keeps the hash. Internal, measured before any use.
        bool mc_sobol_owen_nested = false;
        /// With mc_brownian_bridge: the principal-component construction of
        /// the Brownian paths (brownian_pca_matrix) instead of the bridge
        /// (WP 26 #226). The plain engine, CPU and GPU, Sobol; internal,
        /// measured before any use.
        bool mc_brownian_pca = false;
        /// Multilevel Monte Carlo over the time step (blueprint/wp/26-
        /// performance.md §8, WP 26 P4c), opt-in: the target root-mean-square
        /// error, absolute (0: off). A script runs through it when it suits
        /// it -- one payoff, no early exercise, a model that refines its
        /// time grid (local vol) -- and through the plain engine otherwise,
        /// the diagnostics saying why. CPU, pseudo-random: slower than the
        /// Sobol/GPU route until P5/P6, but its discretisation bias is
        /// controlled (below eps / sqrt(2)).
        double mc_mlmc_eps = 0.0;
        /// Multilevel target relative to the price (WP 26 §9.4): the run
        /// aims at max(mc_mlmc_eps, mc_mlmc_rel_eps |price|), mc_mlmc_eps
        /// being then the floor (> 0 required). 0: the absolute target only.
        double mc_mlmc_rel_eps = 0.0;
        /// Multilevel's coarse path conditioned on the fine one for step
        /// quantities (Giles & Szpruch 2012; WP 26 §26.1 on the CPU, §26.2 on
        /// the GPU). Off only to measure what it brings.
        bool mc_mlmc_coarse_conditioning = true;
        /// Estimate the discretisation bias of a plain run (WP 26 §9.4): a
        /// model that refines its grid is priced with every step halved,
        /// and the bias estimated as the difference from the unhalved run
        /// (weak order one, same Sobol seed); 0 for a model simulated
        /// exactly between the product's dates. Off by default so that no
        /// existing number moves.
        bool mc_bias_estimate = false;
        /// When the caller stops waiting (issue #383): a multilevel run
        /// stops there, its bias target unreached and said so. Unset: no
        /// limit.
        std::optional<std::chrono::steady_clock::time_point> mc_deadline;
        /// Time stepping of the PDE engines (blueprint/wp/33-pde.md §4.4).
        PdeScheme pde_scheme = PdeScheme::Auto;
        /// The binomial engine's lattice (#487).
        TreeMethod tree_method = TreeMethod::CRR;
        /// Early exercise (a script with exercise() / call(), #488), opt-in:
        /// the Andersen-Broadie dual bound of the fitted rule
        /// (engines/mc/lsm_dual.hpp) on this many outer paths, returned
        /// next to the price (PricingResult::dual_bound). 0: off, nothing
        /// computed, no number changes.
        int lsm_dual_paths = 0;
        /// Its sub-simulations per exercise date reached (antithetic pairs).
        int lsm_dual_inner_paths = 500;
        /// Control variates in those sub-simulations (LsmDualSettings::
        /// inner_control, #638): on by default, off for the plain mean.
        bool lsm_dual_inner_control = true;
    };

    struct MarketView
    {
        std::shared_ptr<const DiscountCurve> discount;
        // std::shared_ptr<const VolSurface>   vol;
        // std::shared_ptr<const Fixings>      fixings;
    };

    struct PricingContext
    {
        MarketView market;
        PricingSettings settings;
        std::shared_ptr<const IModel> model;
    };

} // namespace quantModeling

#endif
