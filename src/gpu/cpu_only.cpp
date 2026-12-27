// The GPU entry points on a build without QM_ENABLE_CUDA: no device, and any
// GPU run is refused with GpuUnavailable (blueprint/wp/19-gpu.md §8).

#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/exposure.hpp"
#include "quantModeling/gpu/paths.hpp"
#include "quantModeling/gpu/script.hpp"
#include "quantModeling/gpu/pde_adi.hpp"
#include "quantModeling/gpu/slv_calibration.hpp"
#include "quantModeling/gpu/rng.hpp"
#include "quantModeling/gpu/sabr.hpp"
#include "quantModeling/gpu/vanilla_bs.hpp"

namespace quantModeling::gpu
{

    bool compiled_with_cuda() noexcept
    {
        return false;
    }

    int device_count() noexcept
    {
        return 0;
    }

    int compile_only_arch() noexcept
    {
        return 0;
    }

    void simulate_out_of_memory(bool) noexcept {}

    bool out_of_memory_simulated() noexcept
    {
        return false;
    }

    std::string device_name(int)
    {
        return "";
    }

    std::size_t free_memory(int)
    {
        return 0;
    }

    std::size_t total_memory(int)
    {
        return 0;
    }

    double memory_fraction() noexcept
    {
        return 1.0;
    }

    std::size_t trim_idle_pools(std::size_t)
    {
        return 0;
    }

    std::size_t pool_reserved_bytes(int)
    {
        return 0;
    }

    mc::VanillaStats simulate_vanilla_terminal(const VanillaGpuRequest &)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    mc::VanillaStats simulate_vanilla_sobol(const VanillaSobolGpuRequest &)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    std::vector<double> terminal_spots(const PathModelSpec &, const std::vector<Time> &, uint32_t, uint64_t, int)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    SabrPaths simulate_sabr_paths(const SabrPathRequest &)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    std::string script_kernel_cache_dir()
    {
        return "";
    }

    void forget_compiled_scripts() {}

    ScriptKernelsRebuilt rebuild_script_kernels(int, int)
    {
        return {};
    }

    ScriptKernelsPruned prune_script_kernels(int)
    {
        return {};
    }

    ScriptGpuStats simulate_script(const ScriptGpuRequest &)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    std::vector<std::vector<WelfordAccumulator>> simulate_script_duals(const ScriptGpuRequest &, std::string *)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    std::vector<std::vector<WelfordAccumulator>> simulate_script_vibrato(const ScriptGpuRequest &, int,
                                                                         std::string *)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    ScriptAdjointGpuResult simulate_script_adjoint(const ScriptGpuRequest &)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    int simulate_exposure_cube(const ExposureGpuRequest &, const ExposureCubeTarget &)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    NettingSetGpuProfile simulate_netting_set(const ExposureGpuRequest &, const NettingSetGpuRequest &)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    void warm_up(int)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    std::vector<double> sobol_uniforms(int, uint64_t, uint32_t, uint32_t, int)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    std::vector<double> philox_uniforms(uint64_t, uint64_t, uint32_t, uint32_t, int)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    std::unique_ptr<slv::ParticleBackend> make_slv_particles(const slv::ParticleSetup &, int)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

    void adi_backward_batch(const AdiOperator2D &, const std::vector<AdiStep> &, std::vector<Real> &, std::size_t,
                            int)
    {
        throw GpuUnavailable("GPU requested, but this server has no usable CUDA device (the pricing library was built "
                             "without the CUDA backend: QM_ENABLE_CUDA=ON)");
    }

} // namespace quantModeling::gpu
