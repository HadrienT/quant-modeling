#ifndef GPU_DEVICE_HPP
#define GPU_DEVICE_HPP

#include <cstddef>
#include <string>
#include <vector>

#include "quantModeling/core/types.hpp"

/**
 * @file device.hpp
 * @brief Run-time GPU detection (blueprint/wp/19-gpu.md §8).
 *
 * No CUDA header leaks from here: the library compiles the same with or
 * without QM_ENABLE_CUDA. Without it, gpu_device_count() is 0 and every GPU
 * entry point throws GpuUnavailable.
 */

namespace quantModeling::gpu
{

    /// Thrown when a GPU run is requested and cannot happen (no CUDA build,
    /// no device, or a CUDA error).
    struct GpuUnavailable : PricingError
    {
        using PricingError::PricingError;
    };

    /// Thrown by a GPU script run in a compile-only process (below) once the
    /// kernels it needs are compiled and stored in the kernel cache: nothing
    /// was launched, so there is no result. Neither an InvalidInput nor a
    /// GpuUnavailable: Auto must not take it for a reason to price on the CPU.
    struct KernelsCompiledOnly : PricingError
    {
        using PricingError::PricingError;
    };

    /// True when the library was compiled with the CUDA backend.
    bool compiled_with_cuda() noexcept;

    /**
     * The architecture of a compile-only process (70 for sm_70), 0 for any
     * other (issue #560). QM_KERNEL_COMPILE_ONLY=70 (or sm_70), read once:
     * the process then compiles the script kernels its GPU runs would need,
     * with NVRTC and nvJitLink for that architecture, stores them in the
     * kernel cache (QM_KERNEL_CACHE_DIR) and throws KernelsCompiledOnly
     * instead of launching them. The library never calls the CUDA driver
     * nor the runtime's device functions there: it runs where there is no
     * GPU nor driver (the production image's build). nvJitLink itself loads
     * libcuda when one is installed (nvJitLinkCreate, measured 2026-12-14):
     * with no libcuda it links (a container without the NVIDIA runtime),
     * but with a driver and no visible device it fails with an internal
     * error, so on a GPU server compile with the devices visible, never
     * under CUDA_VISIBLE_DEVICES= (nothing is launched either way).
     * device_count() is then 1, a device no run can reach; every other GPU
     * entry point throws GpuUnavailable. Always 0 on a CPU-only build.
     */
    int compile_only_arch() noexcept;

    /// Usable CUDA devices, probed once (0 on a CPU-only build, with no
    /// driver, or with CUDA_VISIBLE_DEVICES empty).
    int device_count() noexcept;

    /// Tests only (#485): while on, every CUDA call this process checks fails
    /// as out of memory, as when another service fills the card -- to check
    /// that ComputeDevice::Auto then prices on the CPU and Gpu reports the
    /// error. A no-op on a CPU-only build.
    void simulate_out_of_memory(bool on) noexcept;
    bool out_of_memory_simulated() noexcept;

    /// Device name, e.g. "Tesla V100-PCIE-16GB" ("" if out of range).
    std::string device_name(int device);

    /// Free device memory in bytes right now (cudaMemGetInfo). The cards are
    /// shared with the scripting assistant's LLM: batch sizes are computed
    /// from this, never assumed.
    /// Under QM_GPU_MEMORY_FRACTION it is never more than what is left of
    /// this process's share.
    std::size_t free_memory(int device);

    /// The card's whole memory in bytes, whoever holds it (0 if out of range).
    std::size_t total_memory(int device);

    /// The share of each card this process sizes its launches within:
    /// QM_GPU_MEMORY_FRACTION in (0, 1), else 1 (no limit). A development
    /// test run sets it, so that the production API, on the same cards, does
    /// not find them full and fall back to the CPU (issue #763). It bounds
    /// the launches, whose size never changes a result; it is not a hard
    /// limit on every allocation.
    double memory_fraction() noexcept;

    /// Releases what the memory pools of the devices this process has used
    /// hold beyond `keep_bytes` and no allocation uses; returns the bytes
    /// released. A pool keeps the memory freed by a request for the next one
    /// (QM_GPU_POOL_RETAIN_MB); the API calls this once it has been idle, so
    /// that memory goes back to the card's other users (issue #350). Memory
    /// in use is never touched: it is safe while a request runs.
    std::size_t trim_idle_pools(std::size_t keep_bytes);

    /// The bytes `device`'s memory pool holds right now, in use or kept for
    /// the next request (cudaMemPoolAttrReservedMemCurrent); 0 on a device
    /// this process has not used, or on a CPU-only build.
    std::size_t pool_reserved_bytes(int device);

    /// The devices a run shares its logical blocks between (lot G4):
    /// `max_gpus` usable ones, all of them for 0, from card `first` on
    /// (wrapping round). The result does not depend on how many or which
    /// (blueprint §7), so more is only faster.
    inline std::vector<int> devices_for(int max_gpus, int first = 0)
    {
        const int n = device_count();
        const int k = max_gpus > 0 && max_gpus < n ? max_gpus : n;
        const int f = n > 0 && first > 0 ? first % n : 0;
        std::vector<int> out;
        for (int d = 0; d < k; ++d)
            out.push_back((f + d) % n);
        return out.empty() ? std::vector<int>{0} : out;
    }

    /// A card only joins a run with at least this many logical blocks to do:
    /// fewer leave a V100's 80 SMs idle, and a second card's start-up then
    /// costs more than it saves (measured: a 2-block Sobol replicate, 6 ms
    /// on one card, 13 ms on two). The result is the same bits either way.
    constexpr unsigned long long kMinBlocksPerDevice = 128;

    /// How many of `available` devices a run of n_blocks logical blocks uses.
    inline std::size_t devices_used(std::size_t available, unsigned long long n_blocks)
    {
        const unsigned long long useful = n_blocks / kMinBlocksPerDevice > 0 ? n_blocks / kMinBlocksPerDevice : 1;
        const unsigned long long n = available < useful ? available : useful;
        return static_cast<std::size_t>(n > 0 ? n : 1);
    }

    /// "Tesla V100-PCIE-16GB" or "2 x Tesla V100-PCIE-16GB".
    inline std::string devices_label(const std::vector<int> &devices)
    {
        const std::string name = device_name(devices.empty() ? 0 : devices.front());
        return devices.size() > 1 ? std::to_string(devices.size()) + " x " + name : name;
    }

} // namespace quantModeling::gpu

#endif // GPU_DEVICE_HPP
