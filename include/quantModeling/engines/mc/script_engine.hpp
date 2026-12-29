#ifndef QM_ENGINES_MC_SCRIPT_ENGINE_HPP
#define QM_ENGINES_MC_SCRIPT_ENGINE_HPP

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/pricers/context.hpp"

namespace quantModeling
{

    /**
     * @brief Price a script on the CPU or the GPU (blueprint/wp/19-gpu.md §8,
     *        lot G2).
     *
     * settings.mc_device picks: Cpu runs the generic engine (simulate());
     * Gpu runs the compiled script on the device, or throws saying why it
     * cannot (a model or a script the kernel does not support); Auto takes the GPU when a device is present and the request
     * fits, the CPU otherwise, and says so in the diagnostics. A GPU run is
     * Philox or Sobol RQMC (with the Brownian bridge), as is the CPU run it
     * is checked against (mc_rng = Philox). The generic variance reduction
     * (mc_spot_control, SamplerKind::Stratified, mc_importance_drift) runs
     * on either side, with the same estimators.
     */
    SimulationMCResult simulate_script(const ScriptedProduct<Real> &product, ISimulationModel<Real> &model,
                                       const PricingSettings &settings, ThreadPool *pool = nullptr);

    /**
     * @brief A script's model risks on the GPU (blueprint/wp/19-gpu.md §6,
     *        lot G3): forward-mode duals under Black-Scholes (one or two
     *        assets) and Heston, the per-path adjoint under local vol (every
     *        sigma_loc point: the superbucket's input).
     *
     * Same labels, same paths as simulate_aad(..., RngKind::Philox, sampler),
     * its oracle -- Philox, or Sobol RQMC with the Brownian bridge
     * (kAadRqmcReplicates replicates). nullopt, with `why` in words a user
     * can read, when the GPU cannot take the request (no device, jumps, a
     * script too large). max_gpus: as PricingSettings::mc_gpus.
     */
    std::optional<AADSimulResults> simulate_script_aad_gpu(const ScriptedProduct<Real> &product,
                                                           ISimulationModel<Real> &model, std::size_t n_paths,
                                                           std::uint64_t seed, std::string &why,
                                                           SamplerKind sampler = SamplerKind::PseudoRandom,
                                                           int max_gpus = 0, bool vibrato = false);

    /// price_script(preintegration=True) on a request
    /// preintegrated_risks_refusal() refuses.
    struct PreintegrationRefused : InvalidInput
    {
        using InvalidInput::InvalidInput;
    };

    /**
     * @brief Why the adjoint risks of `product` under `model` would not be
     *        preintegrated (ScriptSettings::preintegration, issue #747), empty
     *        when they are: the planner's refusal, a model whose log-spot is
     *        neither affine nor a line, or, with `on_gpu` on a server with a
     *        card, what the generated kernels do not cover -- the run would
     *        then fall to the CPU's tape. A run that was not asked first
     *        differentiates the hard payoff, whose adjoint misses the jumps.
     */
    std::string preintegrated_risks_refusal(const ScriptedProduct<Real> &product,
                                            const ISimulationModel<Real> &model, bool on_gpu);

    /**
     * @brief A script's price and model risks by multilevel QMC on the GPU
     *        (blueprint/wp/26-performance.md §10.2): simulate_script's
     *        multilevel levels, each launch the per-path adjoint instead of
     *        the price kernel. A risk is the sum over the levels of the
     *        fine-minus-coarse risks (Burgos & Giles 2012), its error the
     *        replicates' spread; the points per level follow the price's
     *        target (eps, or rel_eps of the price floored at eps), as in
     *        MlqmcSettings.
     *
     * Local vol (the adjoint's model). nullopt, with `why`, when the GPU
     * cannot take the request or the script does not suit multilevel.
     */
    std::optional<AADSimulResults> simulate_script_aad_mlqmc_gpu(const ScriptedProduct<Real> &product,
                                                                 const ISimulationModel<Real> &model, double eps,
                                                                 double rel_eps, std::uint64_t seed,
                                                                 std::string &why, int max_gpus = 0,
                                                                 std::optional<std::chrono::steady_clock::time_point>
                                                                     deadline = std::nullopt);

    struct MlqmcSettings; // engines/mc/mlqmc.hpp

    /// One level of a fixed multilevel QMC run (mlqmc_fixed_levels).
    struct QmcLevelStats
    {
        double mean = 0.0;               ///< E[P_0], or E[P_l - P_{l-1}]
        double estimator_variance = 0.0; ///< of the mean, over the replicates
        double cost = 0.0;               ///< model steps per point
        long long points = 0;            ///< per replicate
    };

    /**
     * @brief Levels 0..finest of a script's multilevel QMC with `points` per
     *        replicate each, on the GPU (`gpu`) or the CPU, for benchmarks
     *        (qm_gpu_mlqmc_conditional_bench, WP 26 §26.2). The two devices
     *        draw the same Sobol points (the levels' keys are shared), so
     *        their levels can be compared one by one. `s` gives the
     *        replicates, the seed and the coarse conditioning; its targets
     *        are not read.
     */
    std::vector<QmcLevelStats> mlqmc_fixed_levels(const ScriptedProduct<Real> &product,
                                                  const ISimulationModel<Real> &model, int finest, long long points,
                                                  const MlqmcSettings &s, bool gpu);

    /**
     * @brief A script's model risks on the CPU without the tape
     *        (blueprint/wp/27-ir-ad.md §7, lot L7): the adjoint blocks built
     *        from the script's IR, run by the IR's evaluator -- a checkpoint
     *        of the state per step and per date instead of a node per
     *        operation.
     *
     * simulate_aad(..., RngKind::Philox)'s paths, labels and estimates
     * (risks averaged over batches of 64 paths, their error the batches'
     * spread), its oracle. Pseudo-random Philox paths. nullopt, with `why`,
     * for what the IR does not cover (a model without a device description,
     * early exercise, survivalAbove / Below, jumps).
     */
    std::optional<AADSimulResults> simulate_script_aad_ir(const ScriptedProduct<Real> &product,
                                                          ISimulationModel<Real> &model, std::size_t n_paths,
                                                          std::uint64_t seed, std::string &why);

    /// A script's second-order risks (WP 27 §9, §14.10).
    struct ScriptSecondOrderResults
    {
        std::vector<std::string> labels; ///< the model's risks (its parameter_labels)
        /// d2 price / d spot d theta_i, for every risk i: gamma, then the
        /// spot's cross-derivatives (vanna against a vol parameter or a
        /// grid point).
        std::vector<Real> spot_row, spot_row_std_errors;
        Real gamma = 0.0, gamma_std_error = 0.0;
        /// d delta / d vol and d vega / d vol: against the vol parameter
        /// (Black-Scholes) or a parallel shift of the local-vol grid; unset
        /// for a model without one vol (Heston, SLV).
        std::optional<Real> vanna, vanna_std_error, volga, volga_std_error;
        Real spot_bump = 0.0, vol_bump = 0.0;

        /// Per underlying (issue #696), for one asset as for several: the
        /// spots' labels ("spot", or "spot[i]"), the n x n gamma matrix
        /// d2 price / d S_i d S_j row-major (symmetric: a cross term is the
        /// mean of its two estimates, bump i read on delta j and bump j read
        /// on delta i, replicate by replicate), and each asset's vanna
        /// d vega_i / d S_i and volga d vega_i / d vol_i against its own vol
        /// (Black-Scholes's vol[i]) or a parallel shift of its own grid
        /// (lvol[i:...]); empty for a model without them (Heston, SLV). One
        /// asset: a 1 x 1 matrix equal to gamma, and vanna / volga again.
        std::vector<std::string> spot_labels;
        std::vector<Real> gamma_matrix, gamma_matrix_std_errors;
        std::vector<Real> vannas, vanna_std_errors, volgas, volga_std_errors;
        std::vector<Real> spot_bumps; ///< each asset's absolute bump
        /// The spot rows: row i holds d2 price / d S_i d theta_k for every
        /// risk k (labels' order), unsymmetrized; spot_row is row 0.
        std::vector<std::vector<Real>> spot_rows;
        std::string method;      ///< how they were computed, in words a user can read
        std::string diagnostics; ///< the first-order runs' diagnostics
    };

    /**
     * @brief Second-order risks by the bump on the adjoint (WP 27 §8, rung
     *        4): central differences of the GPU's first-order risks, at the
     *        spot bumped by +-rel_spot_bump (gamma and the spot's row) and the
     *        vol by +-vol_bump (volga; a parallel shift of a local-vol grid).
     *
     * Every run on the same Sobol RQMC tables: replicate r of the run up and
     * replicate r of the run down share their points, so each replicate
     * gives one difference and the replicates' spread is the error (paired,
     * not two independent errors added). Biased in h^2, robust: it needs no
     * regularity of the payoff, and it is what the local-vol grid needs --
     * the grid is linear by pieces in the spot, so a pathwise second
     * derivative misses its kinks (§14.10). nullopt, with `why`, when the
     * GPU cannot take the first-order runs, or when the payoff jumps (a crisp
     * comparison of the spot, not fuzzy): its pathwise delta is 0 on every
     * path, and so would its bump be -- unless `jumps_measured` says the
     * jumps were measured to cost the hard adjoint less than its error (see
     * simulate_script_second_order).
     *
     * Several underlyings (issue #696): each spot[i] is bumped by
     * +-rel_spot_bump of itself, a pair of runs per asset, which gives the
     * n x n gamma matrix and each asset's vanna; each asset's vol (or grid)
     * by +-vol_bump, another pair per asset, its volga. 4 n adjoint runs.
     */
    std::optional<ScriptSecondOrderResults> simulate_script_second_order_gpu(
        const ScriptedProduct<Real> &product, const ISimulationModel<Real> &model, std::size_t n_paths,
        std::uint64_t seed, std::string &why, double rel_spot_bump = 1e-2, double vol_bump = 2.5e-3,
        int max_gpus = 0, bool vibrato = false, bool jumps_measured = false);

    /**
     * @brief Second-order risks of a payoff that jumps at its final date, by
     *        Vibrato (WP 27 §8 rung 3, §14.11): each path pathwise up to the
     *        last step, a likelihood ratio over it (ir::run_path_vibrato), so
     *        that a hard digital's delta is right; gamma (and the spot's row)
     *        the central difference of that delta at the spot +-rel_spot_bump,
     *        vanna and volga (Black-Scholes) of its vega, the vol +-vol_bump --
     *        every bumped pair on the same paths, each path one difference, so
     *        the error is the paths' spread. On the CPU, Philox paths.
     *
     * nullopt, with `why`, for what Vibrato does not cover: several
     * underlyings, a jump before the final date (a barrier observed on
     * dates), early exercise, bridge survivals, jumps in the model.
     */
    std::optional<ScriptSecondOrderResults> simulate_script_second_order_vibrato(
        const ScriptedProduct<Real> &product, const ISimulationModel<Real> &model, std::size_t n_paths,
        std::uint64_t seed, std::string &why, double rel_spot_bump = 1e-2, double vol_bump = 2.5e-3);

    /// The second order the payoff allows: Vibrato for a hard payoff that
    /// compares the spot (it jumps), the bump on the GPU's adjoint otherwise.
    ///
    /// `jumps_measured`: the caller vouches that this payoff's jumps were
    /// measured to cost its hard adjoint less than its own error (a library
    /// product marked `# greeks: unsmoothed`, the himalaya: WP 26 § #721 for
    /// the first order, § #744 for the second), so a hard payoff that
    /// compares the spot takes the bump on the GPU's adjoint too. The bump
    /// then differentiates a delta that misses the jumps' share, the bias
    /// those measurements bound.
    std::optional<ScriptSecondOrderResults> simulate_script_second_order(const ScriptedProduct<Real> &product,
                                                                         const ISimulationModel<Real> &model,
                                                                         std::size_t n_paths, std::uint64_t seed,
                                                                         std::string &why,
                                                                         bool jumps_measured = false);

} // namespace quantModeling

#endif // QM_ENGINES_MC_SCRIPT_ENGINE_HPP
