#include "quantModeling/gpu/sabr.hpp"
#include "quantModeling/models/equity/sabr_step.hpp"
#include "quantModeling/utils/rng.hpp"

#include "logical_blocks.cuh"

#include <algorithm>

// SABR paths on the GPU (issue #600): see gpu/sabr.hpp.

namespace quantModeling::gpu
{

    namespace
    {
        /// Threads per block. 10,000 to 20,000 paths make 40 to 80 blocks of
        /// 256 on a V100's 80 SMs; 64 spreads them over every SM.
        constexpr unsigned kThreads = 64;

        struct DeviceArgs
        {
            sabr_detail::StepConstants<double> c;
            double f0, alpha0;
            const Time *times;
            const int *event_of_step;
            int n_steps;
            uint64_t seed;
            uint64_t first_path; ///< of this launch, in the whole run
            uint32_t n_paths;    ///< of this launch
            double *forward;     ///< [event * n_paths + p], this launch's paths
            double *inst_vol;    ///< likewise, or null
        };

        __global__ void __launch_bounds__(kThreads) sabr_paths_kernel(DeviceArgs a)
        {
            const uint32_t p = blockIdx.x * blockDim.x + threadIdx.x;
            if (p >= a.n_paths)
                return;
            // The CPU route's stream (engines/mc/path_distribution.cpp):
            // NormalBoxMuller's gaussians, 4 n_steps per path, path p's
            // following the previous paths'. A pair of uniforms makes two
            // gaussians, so a path starting at an odd gaussian index takes
            // the second half of its first pair.
            const uint64_t g0 = (a.first_path + p) * 4u * static_cast<uint64_t>(a.n_steps);
            Pcg32 rng(a.seed, 0);
            rng.skip(g0 / 2u * 2u);
            double spare = 0.0;
            bool has_spare = false;
            if (g0 % 2u != 0u)
            {
                const double u1 = uniform01(rng);
                const double u2 = uniform01(rng);
                double z0 = 0.0;
                box_muller(u1, u2, z0, spare);
                has_spare = true;
            }
            auto gaussian = [&]() {
                if (has_spare)
                {
                    has_spare = false;
                    return spare;
                }
                const double u1 = uniform01(rng);
                const double u2 = uniform01(rng);
                double z0 = 0.0;
                box_muller(u1, u2, z0, spare);
                has_spare = true;
                return z0;
            };
            double F = a.f0, alpha = a.alpha0, pending = 0.0;
            Time t_prev = 0.0;
            for (int i = 0; i < a.n_steps; ++i)
            {
                const Time t = a.times[i];
                const double z_f = gaussian(); // the forward's orthogonal shock
                const double z_v = gaussian(); // the vol's increment over the step
                const double z_m = gaussian(); // the vol's Brownian bridge at mid-step
                const double z_e = gaussian(); // decides the last half shift at an observed date (#718)
                sabr_detail::step(a.c, F, alpha, pending, t - t_prev, z_f, z_v, z_m);
                t_prev = t;
                const int e = a.event_of_step[i];
                if (e < 0)
                    continue;
                sabr_detail::decide_pending(F, pending, z_e);
                a.forward[static_cast<std::size_t>(e) * a.n_paths + p] = F;
                if (a.inst_vol)
                    a.inst_vol[static_cast<std::size_t>(e) * a.n_paths + p] = sabr_detail::inst_vol(F, alpha, a.c.beta);
            }
        }

        /// Device memory from the pool, given back on scope exit.
        template <class T>
        struct DeviceBuffer
        {
            T *p = nullptr;
            explicit DeviceBuffer(std::size_t n) : p(detail::device_alloc<T>(n, "SABR paths")) {}
            ~DeviceBuffer() { detail::device_free(p); }
            DeviceBuffer(const DeviceBuffer &) = delete;
            DeviceBuffer &operator=(const DeviceBuffer &) = delete;
        };
    } // namespace

    SabrPaths simulate_sabr_paths(const SabrPathRequest &req)
    {
        detail::require_device(req.device);
        detail::check(cudaSetDevice(req.device), "cudaSetDevice");
        const std::size_t n_steps = req.times.size();
        if (req.event_of_step.size() != n_steps || req.n_events < 0)
            throw InvalidInput("simulate_sabr_paths: one event index per step");
        if (!(req.f0 > 0.0) || !(req.alpha0 > 0.0) || req.beta < 0.0 || req.beta > 1.0 || req.rho < -1.0 ||
            req.rho > 1.0 || req.nu < 0.0)
            throw InvalidInput("simulate_sabr_paths: need f0 > 0, alpha0 > 0, beta in [0, 1], rho in [-1, 1], nu >= 0");

        const std::size_t n_events = static_cast<std::size_t>(req.n_events);
        SabrPaths out;
        out.stride = (req.n_paths + 7) / 8 * 8;
        if ((out.stride / 8) % 2 == 0)
            out.stride += 8;
        out.forward.assign(n_events * out.stride, 0.0);
        if (req.inst_vol)
            out.inst_vol.assign(n_events * out.stride, 0.0);
        if (req.n_paths == 0 || n_steps == 0 || n_events == 0)
            return out;

        DeviceBuffer<Time> d_times(n_steps);
        DeviceBuffer<int> d_events(n_steps);
        detail::check(cudaMemcpy(d_times.p, req.times.data(), n_steps * sizeof(Time), cudaMemcpyHostToDevice),
                      "cudaMemcpy");
        detail::check(cudaMemcpy(d_events.p, req.event_of_step.data(), n_steps * sizeof(int), cudaMemcpyHostToDevice),
                      "cudaMemcpy");

        // At most half of the free memory: the paths of a launch, date-major.
        const std::size_t per_path = n_events * sizeof(double) * (req.inst_vol ? 2 : 1);
        const std::size_t budget = detail::launch_budget(req.device, per_path * req.n_paths);
        const uint64_t chunk = std::min<uint64_t>({req.n_paths, std::max<std::size_t>(budget / per_path, kThreads),
                                                   uint64_t{1} << 30});
        DeviceBuffer<double> d_forward(n_events * chunk);
        DeviceBuffer<double> d_vol(req.inst_vol ? n_events * chunk : 0);

        DeviceArgs a{sabr_detail::step_constants(req.rho, req.nu, req.beta), req.f0, req.alpha0, d_times.p,
                     d_events.p, static_cast<int>(n_steps), req.seed, 0, 0, d_forward.p, d_vol.p};
        for (uint64_t first = 0; first < req.n_paths; first += chunk)
        {
            const uint64_t n = std::min(chunk, req.n_paths - first);
            a.first_path = first;
            a.n_paths = static_cast<uint32_t>(n);
            sabr_paths_kernel<<<static_cast<unsigned>((n + kThreads - 1) / kThreads), kThreads>>>(a);
            detail::check(cudaGetLastError(), "SABR paths kernel launch");
            // rows of n paths into rows of `stride`, at column `first`
            const std::size_t dpitch = out.stride * sizeof(double), spitch = n * sizeof(double);
            detail::check(cudaMemcpy2D(out.forward.data() + first, dpitch, d_forward.p, spitch, spitch, n_events,
                                       cudaMemcpyDeviceToHost),
                          "cudaMemcpy2D");
            if (req.inst_vol)
                detail::check(cudaMemcpy2D(out.inst_vol.data() + first, dpitch, d_vol.p, spitch, spitch, n_events,
                                           cudaMemcpyDeviceToHost),
                              "cudaMemcpy2D");
        }
        return out;
    }

} // namespace quantModeling::gpu
