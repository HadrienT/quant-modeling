#include "quantModeling/gpu/device.hpp"
#include "logical_blocks.cuh"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

#include <cuda_runtime.h>

namespace quantModeling::gpu
{

    namespace
    {
        std::atomic<bool> g_simulated_oom{false};
    }

    void simulate_out_of_memory(bool on) noexcept
    {
        g_simulated_oom.store(on, std::memory_order_relaxed);
    }

    bool out_of_memory_simulated() noexcept
    {
        return g_simulated_oom.load(std::memory_order_relaxed);
    }

    bool compiled_with_cuda() noexcept
    {
        return true;
    }

    int compile_only_arch() noexcept
    {
        static const int arch = []
        {
            const char *v = std::getenv("QM_KERNEL_COMPILE_ONLY");
            if (!v || !*v || std::strcmp(v, "0") == 0)
                return 0;
            if (std::strncmp(v, "sm_", 3) == 0)
                v += 3;
            const int a = std::atoi(v);
            return a >= 30 && a < 1000 ? a : 0;
        }();
        return arch;
    }

    int device_count() noexcept
    {
        // Probed once: cudaGetDeviceCount initializes the driver, and the
        // answer does not change during the process's life.
        static const int count = []
        {
            if (compile_only_arch() != 0)
                return 1; // a device no run reaches: the kernels are compiled, never launched
            int n = 0;
            if (cudaGetDeviceCount(&n) != cudaSuccess)
            {
                cudaGetLastError(); // clear the sticky "no device" error
                return 0;
            }
            return n;
        }();
        return count;
    }

    std::string device_name(int device)
    {
        // Read once per device: cudaGetDeviceProperties fills every property
        // and cost 127 us a call, paid by every GPU pricing for its
        // diagnostics label (one V100, nvprof, 2026-11-19; issue #330).
        static const std::vector<std::string> names = []
        {
            std::vector<std::string> out(static_cast<std::size_t>(device_count()));
            if (compile_only_arch() != 0)
            {
                out.assign(out.size(), "compile only (sm_" + std::to_string(compile_only_arch()) + ")");
                return out;
            }
            for (int d = 0; d < device_count(); ++d)
            {
                cudaDeviceProp prop{};
                if (cudaGetDeviceProperties(&prop, d) == cudaSuccess)
                    out[static_cast<std::size_t>(d)] = prop.name;
                else
                    cudaGetLastError();
            }
            return out;
        }();
        if (device < 0 || device >= static_cast<int>(names.size()))
            return "";
        return names[static_cast<std::size_t>(device)];
    }

    std::size_t free_memory(int device)
    {
        if (device < 0 || device >= device_count() || compile_only_arch() != 0)
            return 0;
        int previous = 0;
        cudaGetDevice(&previous);
        std::size_t free_bytes = 0, total_bytes = 0;
        if (cudaSetDevice(device) != cudaSuccess || cudaMemGetInfo(&free_bytes, &total_bytes) != cudaSuccess)
            free_bytes = 0;
        cudaSetDevice(previous);
        // This process's share of the card, when it was given one: what the
        // pool already holds counts against it.
        if (const double share = memory_fraction(); share < 1.0)
        {
            const auto cap = static_cast<std::size_t>(share * static_cast<double>(total_bytes));
            const std::size_t held = pool_reserved_bytes(device);
            free_bytes = std::min(free_bytes, cap > held ? cap - held : std::size_t{0});
        }
        return free_bytes;
    }

    std::size_t total_memory(int device)
    {
        cudaDeviceProp prop{};
        if (device < 0 || device >= device_count() || compile_only_arch() != 0)
            return 0;
        if (cudaGetDeviceProperties(&prop, device) != cudaSuccess)
        {
            cudaGetLastError();
            return 0;
        }
        return prop.totalGlobalMem;
    }

    double memory_fraction() noexcept
    {
        static const double share = []
        {
            const char *v = std::getenv("QM_GPU_MEMORY_FRACTION");
            const double f = v ? std::atof(v) : 1.0;
            return f > 0.0 && f < 1.0 ? f : 1.0;
        }();
        return share;
    }

} // namespace quantModeling::gpu

namespace quantModeling::gpu
{
    std::size_t trim_idle_pools(std::size_t keep_bytes)
    {
        std::size_t released = 0;
        int previous = 0;
        if (compile_only_arch() != 0)
            return 0; // nothing allocated, and no driver to ask
        if (cudaGetDevice(&previous) != cudaSuccess)
        {
            cudaGetLastError();
            return 0;
        }
        for (int device = 0; device < device_count() && device < 64; ++device)
        {
            if (!detail::pools_in_use()[device].load(std::memory_order_relaxed))
                continue;
            cudaMemPool_t pool = nullptr;
            if (cudaDeviceGetDefaultMemPool(&pool, device) != cudaSuccess)
            {
                cudaGetLastError();
                continue;
            }
            uint64_t before = 0, after = 0;
            cudaMemPoolGetAttribute(pool, cudaMemPoolAttrReservedMemCurrent, &before);
            if (before <= keep_bytes)
                continue;
            // Memory given back by cudaFreeAsync is released only once a
            // synchronisation has seen the free complete: without it the trim
            // released nothing (4.76 GB stayed reserved after the local-vol
            // adjoint). Called from the API's idle watcher, never on a
            // request's path, so the wait costs no pricing anything. Memory
            // an allocation still holds is never released: a request running
            // on another thread keeps its memory.
            if (cudaSetDevice(device) != cudaSuccess || cudaDeviceSynchronize() != cudaSuccess)
            {
                cudaGetLastError();
                continue;
            }
            cudaMemPoolTrimTo(pool, keep_bytes);
            cudaMemPoolGetAttribute(pool, cudaMemPoolAttrReservedMemCurrent, &after);
            released += before > after ? static_cast<std::size_t>(before - after) : 0;
        }
        cudaGetLastError();
        cudaSetDevice(previous);
        return released;
    }

    std::size_t pool_reserved_bytes(int device)
    {
        if (device < 0 || device >= device_count() || device >= 64 || compile_only_arch() != 0 ||
            !detail::pools_in_use()[device].load(std::memory_order_relaxed))
            return 0;
        cudaMemPool_t pool = nullptr;
        uint64_t reserved = 0;
        if (cudaDeviceGetDefaultMemPool(&pool, device) != cudaSuccess ||
            cudaMemPoolGetAttribute(pool, cudaMemPoolAttrReservedMemCurrent, &reserved) != cudaSuccess)
        {
            cudaGetLastError();
            return 0;
        }
        return static_cast<std::size_t>(reserved);
    }
} // namespace quantModeling::gpu
