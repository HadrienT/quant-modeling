#ifndef GPU_SCRIPT_HPP
#define GPU_SCRIPT_HPP

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/mc/logical_blocks.hpp"
#include "quantModeling/engines/mc/script_path.hpp"
#include "quantModeling/engines/mc/sobol_bridge.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/scripting/bytecode.hpp"
#include "quantModeling/scripting/ir.hpp"
#include "quantModeling/utils/accumulators.hpp"
#include "quantModeling/utils/variance_reduction/multi_control.hpp"

/**
 * @file script.hpp
 * @brief A compiled script priced on the GPU, and its model risks
 *        (blueprint/wp/19-gpu.md §3-§6, lots G2-G3).
 *
 * One thread per unit -- a path, or an antithetic pair -- runs
 * mc::script_path (engines/mc/script_path.hpp): the DeviceModel stepped by
 * the shared functors, each event's bytecode run by the CPU's own
 * interpreter. Units, Philox draws and reduction tree are those of the CPU
 * generic engine with mc_rng = Philox, which is therefore the GPU's oracle.
 *
 * Lot G3 adds, on the same kernel shape:
 *  - the generic variance reduction: spot control variates (the regression
 *    statistics of each unit) and a stratified terminal value (independent
 *    replicates of `strata` units, one launch each);
 *  - model risks without a tape: forward-mode duals for Black-Scholes and
 *    Heston, the per-path adjoint for local vol (every sigma_loc point).
 *
 * The per-path machine lives in fixed-size local arrays; a script or model
 * beyond these limits stays on the CPU (script_gpu_unsupported says why).
 */

namespace quantModeling::gpu
{

    using ScriptLimits = mc::ScriptLimits;

    /// "" when the GPU engine can run this program on this model, else the
    /// reason, in words a user can read.
    /// False when QM_SCRIPT_JIT=0: the scripts then run on the interpreted
    /// kernels (the one place the switch is read; jit::enabled() asks here).
    inline bool script_jit_enabled()
    {
        const char *v = std::getenv("QM_SCRIPT_JIT");
        return !(v && std::strcmp(v, "0") == 0);
    }

    inline std::string script_gpu_unsupported(const scripting::Program &p, const DeviceModel &m,
                                              const std::vector<std::vector<Time>> &discount_mats)
    {
        using L = ScriptLimits;
        if (p.code.empty())
            return "the script is not compiled to bytecode";
        // the interpreted kernels read no forward: only the kernels compiled
        // from the IR compute fwd() (WP 16 §15)
        if (p.has_forward && !script_jit_enabled())
            return "fwd() runs in the GPU kernels compiled from the IR, and compilation is off (QM_SCRIPT_JIT=0)";
        // nor the model's volatility at a date (vol(), issue #691)
        if (p.has_vol && !script_jit_enabled())
            return "vol() runs in the GPU kernels compiled from the IR, and compilation is off (QM_SCRIPT_JIT=0)";
        // the interpreted kernels have no exercise rule: only the kernels
        // compiled from the IR decide (WP 26 §16)
        if (p.has_exercise && !script_jit_enabled())
            return "exercise() / call() run in the GPU kernels compiled from the IR, and compilation is off "
                   "(QM_SCRIPT_JIT=0)";
        // the interpreted kernels compute neither lastStep*() nor the bridge
        // survivals, only the kernels compiled from the IR
        if (p.has_monitor && !script_jit_enabled())
            return "lastStep*() and survivalAbove() / survivalBelow() run in the GPU kernels compiled from the IR, "
                   "and compilation is off (QM_SCRIPT_JIT=0)";
        // the interpreted kernels step one local-vol grid: several assets'
        // run in the kernels compiled from the IR only (#644)
        if (m.kind == DeviceModel::Kind::LocalVol && m.n_assets > 1 && !script_jit_enabled())
            return "local vol on several underlyings runs in the GPU kernels compiled from the IR, and compilation "
                   "is off (QM_SCRIPT_JIT=0)";
        // Heston-Hull-White is stepped by the IR alone (#751)
        if (m.kind == DeviceModel::Kind::HestonHullWhite && !script_jit_enabled())
            return "Heston-Hull-White runs in the GPU kernels compiled from the IR, and compilation is off "
                   "(QM_SCRIPT_JIT=0)";
        // so is rough Bergomi, by its factors (#949)
        if (m.kind == DeviceModel::Kind::RoughBergomi && !script_jit_enabled())
            return "rough Bergomi runs in the GPU kernels compiled from the IR, and compilation is off "
                   "(QM_SCRIPT_JIT=0)";
        if (p.has_bridge && m.n_assets != 1)
            return "survivalAbove() / survivalBelow() cover one underlying";
        if (p.has_bridge && m.kind != DeviceModel::Kind::BlackScholes && m.kind != DeviceModel::Kind::LocalVol)
            return "survivalAbove() / survivalBelow() run under Black-Scholes and local vol";
        if (p.n_vars > L::kVars)
            return "the script has more than " + std::to_string(L::kVars) + " variables";
        if (p.max_stack > L::kStack || p.max_degrees > L::kDegrees)
            return "the script's expressions are nested too deeply for the GPU kernel";
        if (p.n_if_slots > L::kIfSlots || p.n_if_modes > L::kIfModes)
            return "the script's fuzzy ifs are nested too deeply for the GPU kernel";
        if (m.n_assets > L::kAssets)
            return "more than " + std::to_string(L::kAssets) + " underlyings";
        for (const auto &mats : discount_mats)
            if (static_cast<int>(mats.size()) > L::kDiscounts)
                return "more than " + std::to_string(L::kDiscounts) + " df() lookups on one date";
        return "";
    }

    struct ScriptGpuRequest
    {
        const scripting::Program *program = nullptr;
        /// The script's IR (blueprint/wp/27-ir-ad.md): what the compiled
        /// kernels are generated from. Null: the request runs interpreted.
        const scripting::ir::Script *ir = nullptr;
        const DeviceModel *model = nullptr;
        std::vector<Real> baseline;                   ///< starting variables; empty = zeros
        std::vector<std::vector<Time>> discount_mats; ///< per event: the df() maturities
        uint64_t n_units = 0;                         ///< per replicate when stratified
        uint64_t seed = 1;
        bool antithetic = true;
        int device = 0;
        /// Devices sharing the logical blocks (lot G4); empty: `device` alone.
        /// The result does not depend on how many -- bit for bit.
        std::vector<int> devices;
        uint64_t max_blocks_per_launch = 0;

        /// Spot control variates (n > 0): each unit reports (payoff,
        /// controls) for the regression estimate.
        mc::SpotControls controls;
        /// Stratified terminal value: `replicates` launches of n_units
        /// units, unit i of each in stratum i of n_units.
        bool stratified = false;
        int replicates = 1;
        /// Sobol RQMC: sobol->replicates replicates of n_units points, the
        /// generic engine's scheme (engines/mc/sobol_bridge_host.hpp); the
        /// caller keeps the tables alive. Null: Philox.
        const mc::SobolTables *sobol = nullptr;
        /// Importance sampling: the drift of each Brownian factor (empty:
        /// none); every path is weighted by its likelihood ratio.
        std::vector<double> is_theta;
        /// Run the script's generated code, compiled at run time (lot P1b of
        /// blueprint/wp/26-performance.md), where it covers the request:
        /// prices without spot controls. False, or QM_SCRIPT_JIT=0: the
        /// bytecode interpreter. The two give the same bits.
        bool compile = true;
        /// One thread per unit, the samples reduced in logical-block order
        /// (lot P1g): the serial kernel's bits, more threads in flight.
        /// False: each thread runs its 8 units in turn (the oracle in tests;
        /// the compiled kernel is parallel only, so the interpreter runs).
        bool parallel_units = true;
    };

    /// Per replicate (one entry when not stratified): the payoff statistics,
    /// in `plain` without controls, in `controlled` with them (or
    /// `stratified_controlled`, for the within-stratum slope).
    struct ScriptGpuStats
    {
        std::vector<WelfordAccumulator> plain;
        std::vector<MultiControlAccumulator> controlled;
        std::vector<StratifiedControlAccumulator> stratified_controlled; ///< stratified and controlled
        /// The script ran its compiled code (else the interpreter).
        bool compiled = false;
        /// How the events ran, for the diagnostics: "compiled script (...)"
        /// or "interpreted bytecode (why not compiled)".
        std::string events_note;
    };

    /// Throws GpuUnavailable without a device, InvalidInput when
    /// script_gpu_unsupported() is not empty.
    ScriptGpuStats simulate_script(const ScriptGpuRequest &req);

    /// The directory compiled kernels are stored in, to be read back by a
    /// later process instead of compiled (blueprint/wp/27-ir-ad.md §6.1, lot
    /// L1b): QM_KERNEL_CACHE_DIR, else under the user's cache directory;
    /// empty when QM_KERNEL_CACHE=0 or without a GPU backend.
    std::string script_kernel_cache_dir();

    struct ScriptKernelsRebuilt
    {
        int current = 0; ///< kernels of the cache already built for this library
        int rebuilt = 0; ///< kernels of an older build compiled again
        int failed = 0;  ///< sources that no longer compile (removed)
        int dropped = 0; ///< an older build's kernels unused for longer than the limit (removed, not compiled)
    };

    /// Compile again, for this build of the library, every script the cache
    /// directory holds a kernel of from an older build (the cache stores
    /// each kernel's source): after a deployment that changed the kernel,
    /// the scripts priced before -- the catalogue's shapes and the users'
    /// scripts -- are ready before the first request. No effect without a
    /// cache directory; on a CPU-only build returns zeros. A kernel of an
    /// older build that nobody used for `max_age_days` is removed instead
    /// (negative: no limit), and a rebuilt one keeps its date of last use.
    ScriptKernelsRebuilt rebuild_script_kernels(int device = 0, int max_age_days = -1);

    struct ScriptKernelsPruned
    {
        int current = 0; ///< kernels built for this library, kept
        int recent = 0;  ///< an older build's kernels used within the age limit, kept
        int removed = 0; ///< an older build's kernels unused for longer (and stray temporaries)
        std::uintmax_t removed_bytes = 0;
        std::uintmax_t kept_bytes = 0;
    };

    /// The development cache's clean-up (issue #620): every kernel the
    /// cache directory holds for an older build of the library and that no
    /// process read for `max_age_days` is removed. A read refreshes its
    /// file's date, so another branch's kernels stay while it is in use.
    /// Needs no device; on a CPU-only build returns zeros.
    ScriptKernelsPruned prune_script_kernels(int max_age_days);

    /// Drop the compiled kernels this process holds in memory, as a restart
    /// would: the next request reads the cache on disk, or compiles. For
    /// tests and benchmarks.
    void forget_compiled_scripts();

    /// The devices of `req` its logical blocks actually go to (lot G4): a
    /// card joins only with kMinBlocksPerDevice blocks to do.
    inline int gpus_used(const ScriptGpuRequest &req)
    {
        const unsigned long long reps =
            req.sobol        ? static_cast<unsigned long long>(req.sobol->replicates > 0 ? req.sobol->replicates : 1)
            : req.stratified ? static_cast<unsigned long long>(req.replicates > 0 ? req.replicates : 1)
                             : 1ull;
        const std::size_t available = req.devices.empty() ? 1 : req.devices.size();
        return static_cast<int>(devices_used(available, mc::LogicalBlocks::count(req.n_units) * reps));
    }

    /// Forward-mode risks (Black-Scholes, one or two assets, and Heston): per
    /// replicate (one without Sobol), the price's Welford, then one per
    /// derivative, in the CPU model's label order (mc::dual_directions). One
    /// path per unit, no mirror.
    /// Since WP 27 (lot L3) the tangent kernel generated from the script's
    /// IR runs them, in any number of directions; the dual numbers on the
    /// interpreter remain where the script is not compiled (`note` says
    /// which, and why).
    std::vector<std::vector<WelfordAccumulator>> simulate_script_duals(const ScriptGpuRequest &req,
                                                                       std::string *note = nullptr);

    /// Vibrato (WP 27 §14.11) in the kernel compiled from the IR: per
    /// replicate, the price's Welford then one per scalar risk (`dirs` of
    /// them, the path layout's: Black-Scholes's four, local vol's three),
    /// as simulate_script_duals. One underlying under Black-Scholes or local
    /// vol; throws when the kernel cannot be compiled.
    std::vector<std::vector<WelfordAccumulator>> simulate_script_vibrato(const ScriptGpuRequest &req, int dirs,
                                                                         std::string *note = nullptr);

    struct ScriptAdjointGpuResult
    {
        WelfordAccumulator price;
        std::vector<Real> risks;           ///< spot, rate, div, then sigma_loc K-major
        std::vector<Real> risk_std_errors; ///< over batches of 512 paths (one warp)
        long long batches = 0;
        /// Sobol RQMC only: each replicate's price and risks
        /// (replicates x risks, replicate-major) -- what a multilevel level
        /// subtracts, replicate by replicate (WP 26 §10.2).
        std::vector<Real> replicate_prices, replicate_risks;
        /// Which adjoint ran: the kernel generated from the IR, or the one
        /// written by hand (and why).
        std::string note;
        /// The cards the run went to: gpus_used(req), or every card when
        /// one alone would take more than one launch (issue #756).
        int gpus = 1;
    };

    /// The per-path adjoint of a script: d price / d (every scalar parameter
    /// of the model, in its label order, then every point of its grid --
    /// local vol's sigma_loc, SLV's leverage). One path per unit, no mirror.
    /// Generated from the script's IR (WP 27, lot L4) for every model whose
    /// step is in it; the adjoint written by hand covers local vol alone.
    ScriptAdjointGpuResult simulate_script_adjoint(const ScriptGpuRequest &req);

} // namespace quantModeling::gpu

#endif // GPU_SCRIPT_HPP
