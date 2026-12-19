#ifndef QM_SCRIPTING_CUDA_CODEGEN_HPP
#define QM_SCRIPTING_CUDA_CODEGEN_HPP

#include <string>

#include "quantModeling/scripting/ir.hpp"
#include "quantModeling/scripting/ir_path.hpp"

/**
 * @file cuda_codegen.hpp
 * @brief A path's IR turned into CUDA source
 *        (blueprint/wp/27-ir-ad.md §4 and §6, lots L1-L4; the run-time
 *        compilation is blueprint/wp/26-performance.md §5, lot P1b).
 *
 * The generator writes the blocks of a path (scripting/ir_path.hpp: the
 * state's start, the model's step, each distinct block of the script) as
 * straight-line CUDA functions: every SSA value a local double, the regions
 * as `if`s. For the risks it writes the blocks' tangents or adjoints
 * (scripting/ir_ad.hpp) the same way. The GPU backend compiles the source
 * at run time (NVRTC) and links it into the kernel that loops over the
 * steps (src/gpu/script_jit.*), so the device compiler sees the model and
 * the script together and keeps the path's state in registers.
 *
 * The interpreter's numbers within the CPU/GPU tolerance (2026-11-16), no
 * longer its bits:
 *  - the IR holds the interpreter's and the models' operations in their
 *    order, per path, and the generator writes them one for one;
 *  - as plain operators, compiled with FMA contraction (issue #419 lead 6,
 *    #361 lot 1): the device compiler fuses and schedules them as it sees
 *    fit, so the last bits depend on the optimiser;
 *  - the fuzzy ramps and blends written as the interpreter writes them;
 *  - constants as hexadecimal floating literals, exact to the bit.
 *
 * The source holds no user text: only indices, operations turned into C and
 * numbers. It needs no header (NVRTC has no standard library).
 */

namespace quantModeling::scripting
{

    struct CudaSource
    {
        std::string source; ///< empty when the program cannot be generated
        std::string why;    ///< then: the reason, in words a user can read
        /// Adjoint: the most (parameter, adjoint) pairs one run of a block
        /// can add to the path's sparse gradient trail -- 8 per GridAccum,
        /// 2 per GridLevAccum (a GridLevSlopeAccum's, or a GridSlopeAccum's,
        /// go with their GridLevAccum's or GridAccum's), 1 per grid parameter's adjoint written as an
        /// output. Every statement runs at most once a run (a block has no
        /// loop), so the trail's length is bounded by construction.
        int grid_writes_init = 0;
        int grid_writes_step = 0;
        int grid_writes_event = 0; ///< the largest over the events' blocks
    };

    /// What the generated path computes: the price, the price and its
    /// derivative against every scalar parameter of the model (tangent), or
    /// the price and its gradient against every parameter, the local-vol
    /// grid's points included (adjoint).
    enum class PathKernel : int
    {
        Price = 0,
        Tangent = 1,
        Adjoint = 2,
        /// The tangent's blocks driven by Vibrato (WP 27 §14.11): linked
        /// with the tangent's kernel, whose output it shares.
        Vibrato = 3
    };

    /**
     * @brief The CUDA source of a script on a model kind (DeviceModel::Kind)
     *        with `n_assets` underlyings, or why it cannot be generated.
     *
     * It defines, for the kernel that loops over the steps
     * (src/gpu/script_jit_kernel.cu):
     *
     *     void qm_init(const QmFrame *)             the state at t = 0
     *     void qm_step(const QmFrame *)             one model step
     *     void qm_event(int kind, const QmFrame *)  a date's block
     *     ... qm_init_adjoint, qm_step_adjoint, qm_event_adjoint  (Adjoint)
     *     qm_path(...)   the per-path entry: the state's arrays, sized for
     *                    this script, then the kernel's loop (qm_drive)
     *
     * One `case` per distinct block of the script: which block a date runs,
     * the dates themselves and (ScriptSettings::terms_as_parameters) the
     * product's terms are data. The Tangent kernel's blocks advance the
     * state and its tangents together.
     */
    /// `qe`: a Heston or SLV price kernel steps the variance by QE (#317).
    /// `half`: multilevel's coarse path conditioned on the fine one
    /// (ir::PathLayout::half, WP 26 §26.2), local vol only.
    /// `milstein`: local vol, Milstein before the dates (#371); every kernel
    /// since #725 (the adjoint differentiates the vol's slope).
    CudaSource cuda_path_source(const ir::Script &script, int model_kind, int n_assets, PathKernel kernel,
                                bool qe = false, bool half = false, bool milstein = false,
                                /// WP 32 F4: a model on a forward curve (PathLayout::curve).
                                bool curve = false,
                                /// WP 32: its pillar shifts, differentiated by the
                                /// adjoint kernel only (PathLayout::n_pillars).
                                int pillars = 0);

    /**
     * What one compiled kernel serves: the model and the sampling options of
     * a request. The kernel (src/gpu/script_jit_kernel.cu) reads them as
     * constants instead of its arguments, so that link-time optimisation
     * drops the code of the other models and samplers -- the same operations
     * run on every path, in less code (the instruction cache was the
     * bottleneck: WP 26 §5, P1b). The host builds it from the request it
     * launches, so the constants equal the arguments they replace.
     */
    struct CudaKernelSpec
    {
        int model_kind = 0; ///< DeviceModel::Kind
        int n_assets = 1;
        bool sobol = false;
        bool sobol_streamed = false; ///< the bridge run forward (mc::SobolStream, issue #754)
        bool stratified = false;
        bool importance = false; ///< an importance-sampling drift
        bool antithetic = true;
        int controls = 0; ///< spot control variates (0: none)
    };

    /// The spec's constants as CUDA source (qm_spec_* functions).
    std::string cuda_spec_source(const CudaKernelSpec &spec);

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_CUDA_CODEGEN_HPP
