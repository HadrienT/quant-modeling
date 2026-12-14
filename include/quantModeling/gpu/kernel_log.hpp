#ifndef GPU_KERNEL_LOG_HPP
#define GPU_KERNEL_LOG_HPP

#include <memory>
#include <string>
#include <vector>

#include "quantModeling/gpu/device.hpp"

/**
 * @file kernel_log.hpp
 * @brief What a pricing did with its script's GPU kernels (issue #626): each
 *        kernel it compiled, read from the disk cache or found loaded, and
 *        how long that took; and, for a compile request, the kernels
 *        compiled without anything launched.
 *
 * A scope is opened on the calling thread (begin_kernel_log) and closed by
 * end_kernel_log, which returns what was recorded. A run that starts a
 * thread of its own carries the scope to it (KernelScopeAdopt), so the
 * kernels compiled there are counted too. Without a scope nothing is
 * recorded and nothing changes.
 */

namespace quantModeling::gpu
{
    enum class KernelKind
    {
        Price,
        Tangent,
        Adjoint,
        Vibrato
    };

    enum class KernelOutcome
    {
        Compiled,      ///< NVRTC and nvJitLink ran for it
        ReadFromCache, ///< read from the disk cache (or the image's kernels)
        InMemory,      ///< already loaded by this process
        Interpreted    ///< no kernel: the run would take the interpreter (`why`)
    };

    struct KernelLogEntry
    {
        KernelKind kind = KernelKind::Price;
        KernelOutcome outcome = KernelOutcome::Compiled;
        double ms = 0.0; ///< compile (or read) time; 0 when in memory
        std::string why; ///< Interpreted: why no kernel
    };

    /// Thrown by a GPU script run under a compile-only scope once its kernel
    /// is compiled (or found): nothing was launched. A GpuUnavailable, so
    /// that under device Auto the CPU takes the run on its few paths and the
    /// request goes on to its next stages, whose kernels compile in turn.
    struct KernelCompiledForRequest : GpuUnavailable
    {
        using GpuUnavailable::GpuUnavailable;
    };

    struct KernelScope;

    /// Opens a scope on the calling thread; `compile_only` (or an enclosing
    /// compile-only scope) makes the GPU script runs compile their kernels
    /// and launch nothing.
    void begin_kernel_log(bool compile_only = false);

    /// Closes the calling thread's innermost scope and returns what it
    /// recorded (also added to the enclosing scope, if any). Empty without
    /// a scope.
    std::vector<KernelLogEntry> end_kernel_log();

    /// The calling thread's innermost scope (null without one), to carry to
    /// a thread the run starts.
    std::shared_ptr<KernelScope> current_kernel_scope() noexcept;

    /// Records into the calling thread's scope; no effect without one.
    void record_kernel(const KernelLogEntry &entry);

    /// Whether the calling thread's scope is compile-only.
    bool kernel_compile_only() noexcept;

    /// Makes `scope` the current one of the thread it is constructed on, for
    /// its lifetime (a thread a run starts).
    class KernelScopeAdopt
    {
      public:
        explicit KernelScopeAdopt(std::shared_ptr<KernelScope> scope);
        ~KernelScopeAdopt();
        KernelScopeAdopt(const KernelScopeAdopt &) = delete;
        KernelScopeAdopt &operator=(const KernelScopeAdopt &) = delete;

      private:
        bool adopted_ = false;
    };

} // namespace quantModeling::gpu

#endif // GPU_KERNEL_LOG_HPP
