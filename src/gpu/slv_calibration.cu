// The SLV leverage calibration's particles on a GPU (#432, lot 3); see
// include/quantModeling/gpu/slv_calibration.hpp.

#include <algorithm>
#include <memory>
#include <vector>

#include <cuda_runtime.h>

#include "logical_blocks.cuh"
#include "quantModeling/gpu/slv_calibration.hpp"
#include "quantModeling/market/slv_particles.hpp"

namespace quantModeling::gpu
{
    namespace
    {
        constexpr int kThreads = 256;
        /// Particles per CUDA block, one a thread. Blocks of the CPU's
        /// exact_block (1024) left 49 blocks for the V100's 80 SMs at 50 000
        /// particles, and 100 threads of 256 at work in the strikes' loop:
        /// 326 us a substep; at 256, 102 us (nsys, one V100, 2026-12-05).
        /// The sums' order is the CPU's within each block of 256, not
        /// across them: within the tolerance, not to the bit.
        constexpr std::size_t kBlock = 256;
        constexpr int kSums = slv::n_exact_sums;

        /// Device memory from the pool, given back on scope exit.
        template <class T>
        struct DeviceBuffer
        {
            T *p = nullptr;
            explicit DeviceBuffer(std::size_t n) : p(detail::device_alloc<T>(n, "SLV calibration")) {}
            DeviceBuffer(const DeviceBuffer &) = delete;
            DeviceBuffer &operator=(const DeviceBuffer &) = delete;
            ~DeviceBuffer() { detail::device_free(p); }
        };

        /**
         * One substep: each CUDA block steps its exact_block particles
         * (slv::euler_step, the CPU's code), keeps their conditional
         * Gaussians in shared memory, then forms the sums of every strike
         * over them, one thread per strike, in particle order, with no
         * atomic on a double (rule 1 of the GPU code).
         */
        __global__ __launch_bounds__(kThreads) void step_and_sum(
            std::size_t N, slv::ParticleParams c, const double *K, const double *log_K, std::size_t nK,
            double uniform_step, const double *prev, double mu, double dt, double sqdt, std::uint32_t substep,
            bool exact, double *S, double *v, double *partials)
        {
            static_assert(kBlock == kThreads, "one particle a thread");
            __shared__ double sm_m[kBlock], sm_s[kBlock], sm_v[kBlock];
            __shared__ int sm_lo[kBlock], sm_hi[kBlock], sm_near[kBlock];
            const std::size_t base = static_cast<std::size_t>(blockIdx.x) * kBlock;
            const std::size_t cnt = N - base < kBlock ? N - base : kBlock;

            for (std::size_t k = threadIdx.x; k < cnt; k += blockDim.x)
            {
                const std::size_t p = base + k;
                double Sp = S[p], vp = v[p], m = 0.0, s = 1.0;
                const double Lp = slv::interp_column(K, prev, nK, Sp);
                slv::euler_step(c, Lp, mu, dt, sqdt, p, substep, exact, Sp, vp, m, s);
                S[p] = Sp;
                v[p] = vp;
                sm_v[k] = vp > c.variance_floor ? vp : c.variance_floor;
                sm_near[k] = static_cast<int>(slv::nearest_index(K, nK, Sp));
                std::size_t lo = 0, hi = 0;
                if (exact)
                    slv::exact_window(log_K, nK, uniform_step, m, s, lo, hi);
                sm_m[k] = m;
                sm_s[k] = s;
                sm_lo[k] = static_cast<int>(lo);
                sm_hi[k] = static_cast<int>(hi);
            }
            __syncthreads();

            for (std::size_t i = threadIdx.x; i < nK; i += blockDim.x)
            {
                const int ii = static_cast<int>(i);
                const double x = log_K[i];
                double a[kSums] = {};
                for (std::size_t k = 0; k < cnt; ++k)
                {
                    const double vu = sm_v[k];
                    if (ii >= sm_lo[k] && ii < sm_hi[k])
                    {
                        const double w = slv::exact_weight(x, sm_m[k], sm_s[k]);
                        a[slv::sum_w] += w;
                        a[slv::sum_wv] += w * vu;
                        a[slv::sum_w2] += w * w;
                        a[slv::sum_w2v] += w * w * vu;
                        a[slv::sum_w2v2] += w * w * vu * vu;
                    }
                    if (sm_near[k] == ii)
                    {
                        a[slv::sum_bucket_v] += vu;
                        a[slv::sum_bucket_n] += 1.0;
                    }
                }
                double *out = partials + (static_cast<std::size_t>(blockIdx.x) * nK + i) * kSums;
                for (int j = 0; j < kSums; ++j)
                    out[j] = a[j];
            }
        }

        /// The blocks' partial sums folded in block order, one thread per sum.
        __global__ void fold_blocks(std::size_t n_blocks, std::size_t n_sums, const double *partials, double *sums)
        {
            const std::size_t e = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (e >= n_sums)
                return;
            double s = 0.0;
            for (std::size_t b = 0; b < n_blocks; ++b)
                s += partials[b * n_sums + e];
            sums[e] = s;
        }

        class GpuParticles final : public slv::ParticleBackend
        {
        public:
            GpuParticles(const slv::ParticleSetup &setup, int device)
                : setup_(setup), device_(device), N_(setup.n_particles), nK_(setup.K_grid.size()),
                  n_blocks_((N_ + kBlock - 1) / kBlock), K_(nK_), log_K_(nK_), prev_(nK_), S_(N_), v_(N_),
                  partials_(n_blocks_ * nK_ * kSums), sums_(nK_ * kSums)
            {
                bind();
                detail::check(cudaMemcpy(K_.p, setup.K_grid.data(), nK_ * sizeof(double), cudaMemcpyHostToDevice),
                              "cudaMemcpy K_grid");
                detail::check(cudaMemcpy(log_K_.p, setup.log_K.data(), nK_ * sizeof(double), cudaMemcpyHostToDevice),
                              "cudaMemcpy log_K");
                const std::vector<double> S0(N_, setup.s0), v0(N_, setup.v0);
                detail::check(cudaMemcpy(S_.p, S0.data(), N_ * sizeof(double), cudaMemcpyHostToDevice), "cudaMemcpy S");
                detail::check(cudaMemcpy(v_.p, v0.data(), N_ * sizeof(double), cudaMemcpyHostToDevice), "cudaMemcpy v");
            }

            void step(const std::vector<double> &prev_column, double mu, double dt, std::uint32_t substep) override
            {
                bind();
                detail::check(cudaMemcpy(prev_.p, prev_column.data(), nK_ * sizeof(double), cudaMemcpyHostToDevice),
                              "cudaMemcpy leverage column");
                const double sqdt = dt > 0.0 ? std::sqrt(dt) : 0.0;
                step_and_sum<<<static_cast<unsigned>(n_blocks_), kThreads>>>(
                    N_, setup_.params, K_.p, log_K_.p, nK_, setup_.uniform_log_step, prev_.p, mu, dt, sqdt, substep,
                    setup_.exact, S_.p, v_.p, partials_.p);
                detail::check(cudaGetLastError(), "step_and_sum");
                const std::size_t n_sums = nK_ * kSums;
                fold_blocks<<<static_cast<unsigned>((n_sums + kThreads - 1) / kThreads), kThreads>>>(
                    n_blocks_, n_sums, partials_.p, sums_.p);
                detail::check(cudaGetLastError(), "fold_blocks");
            }

            void exact_sums(std::vector<double> &sums) override
            {
                bind();
                sums.resize(nK_ * kSums);
                detail::check(cudaMemcpy(sums.data(), sums_.p, sums.size() * sizeof(double), cudaMemcpyDeviceToHost),
                              "cudaMemcpy sums");
            }

        private:
            void bind() const { detail::check(cudaSetDevice(device_), "cudaSetDevice"); }

            slv::ParticleSetup setup_;
            int device_;
            std::size_t N_, nK_, n_blocks_;
            DeviceBuffer<double> K_, log_K_, prev_, S_, v_, partials_, sums_;
        };

        /// Selects the device before the members allocate on it.
        int bound(int device)
        {
            detail::require_device(device);
            detail::check(cudaSetDevice(device), "cudaSetDevice");
            return device;
        }
    } // namespace

    std::unique_ptr<slv::ParticleBackend> make_slv_particles(const slv::ParticleSetup &setup, int device)
    {
        if (!setup.exact)
            throw GpuUnavailable("the SLV calibration runs on the GPU with Muguruza's estimator only");
        return std::make_unique<GpuParticles>(setup, bound(device));
    }

} // namespace quantModeling::gpu
