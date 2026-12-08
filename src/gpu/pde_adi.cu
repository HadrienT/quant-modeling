// The 2D ADI backward solve on a GPU for a batch sharing one operator
// (blueprint/wp/33-pde.md lot G, issue #463); see
// include/quantModeling/gpu/pde_adi.hpp.

#include <algorithm>
#include <map>
#include <vector>

#include <cuda_runtime.h>

#include "logical_blocks.cuh"
#include "quantModeling/gpu/pde_adi.hpp"

namespace quantModeling::gpu
{
    namespace
    {
        constexpr int kThreads = 256;

        template <class T>
        struct DeviceBuffer
        {
            T *p = nullptr;
            std::size_t n = 0;
            explicit DeviceBuffer(std::size_t count) : p(detail::device_alloc<T>(count, "PDE ADI")), n(count) {}
            DeviceBuffer(const DeviceBuffer &) = delete;
            DeviceBuffer &operator=(const DeviceBuffer &) = delete;
            ~DeviceBuffer() { detail::device_free(p); }
            void upload(const std::vector<T> &v)
            {
                detail::check(cudaMemcpy(p, v.data(), v.size() * sizeof(T), cudaMemcpyHostToDevice), "cudaMemcpy");
            }
        };

        /// The Thomas factorisation of (I + scale A) for every line of one
        /// direction, as TridiagonalSolver::solve_shifted computes it:
        /// a_i = scale lower_i, b_i = 1 + scale diag_i - a_i c_{i-1},
        /// c_i = scale upper_i / b_i (0 on the last row).
        struct Factor
        {
            std::vector<Real> a, b, c;
        };

        Factor factor(const std::vector<Real> &lo, const std::vector<Real> &di, const std::vector<Real> &up,
                      std::size_t lines, std::size_t n, Real scale)
        {
            Factor f;
            f.a.resize(lines * n);
            f.b.resize(lines * n);
            f.c.resize(lines * n);
            for (std::size_t l = 0; l < lines; ++l)
            {
                const std::size_t o = l * n;
                Real b = 1.0 + scale * di[o];
                f.a[o] = 0.0;
                f.b[o] = b;
                f.c[o] = (n > 1 ? scale * up[o] : 0.0) / b;
                for (std::size_t i = 1; i < n; ++i)
                {
                    const Real a = scale * lo[o + i];
                    b = 1.0 + scale * di[o + i] - a * f.c[o + i - 1];
                    f.a[o + i] = a;
                    f.b[o + i] = b;
                    f.c[o + i] = (i + 1 < n ? scale * up[o + i] : 0.0) / b;
                }
            }
            return f;
        }

        struct DevFactor
        {
            DeviceBuffer<Real> a, b, c;
            explicit DevFactor(const Factor &f) : a(f.a.size()), b(f.b.size()), c(f.c.size())
            {
                a.upload(f.a);
                b.upload(f.b);
                c.upload(f.c);
            }
        };

        struct Op
        {
            const Real *l1lo, *l1di, *l1up, *l2lo, *l2di, *l2up, *mix, *wx, *wv;
            int nx, nv, B;
        };

        __device__ inline std::size_t at(const Op &o, int b, int i, int j)
        {
            return static_cast<std::size_t>(b) + static_cast<std::size_t>(o.B) * (i + static_cast<std::size_t>(o.nx) * j);
        }

        /// A0 u, A1 u and A2 u at node (i, j) of problem b, in the CPU's
        /// order of operations (SplitOperator::apply0/1/2).
        __device__ inline void apply(const Op &o, const Real *u, int b, int i, int j, Real &f0, Real &f1, Real &f2)
        {
            const int nx = o.nx, nv = o.nv;
            // A1, line j.
            {
                const std::size_t r = static_cast<std::size_t>(j) * nx + i;
                const Real c = u[at(o, b, i, j)];
                if (i == 0)
                    f1 = o.l1di[r] * c + o.l1up[r] * u[at(o, b, i + 1, j)];
                else if (i == nx - 1)
                    f1 = o.l1lo[r] * u[at(o, b, i - 1, j)] + o.l1di[r] * c;
                else
                    f1 = o.l1lo[r] * u[at(o, b, i - 1, j)] + o.l1di[r] * c + o.l1up[r] * u[at(o, b, i + 1, j)];
            }
            // A2, line i.
            {
                const std::size_t r = static_cast<std::size_t>(i) * nv + j;
                const Real c = u[at(o, b, i, j)];
                if (j == 0)
                    f2 = o.l2di[r] * c + o.l2up[r] * u[at(o, b, i, j + 1)];
                else if (j == nv - 1)
                    f2 = o.l2lo[r] * u[at(o, b, i, j - 1)] + o.l2di[r] * c;
                else
                    f2 = o.l2lo[r] * u[at(o, b, i, j - 1)] + o.l2di[r] * c + o.l2up[r] * u[at(o, b, i, j + 1)];
            }
            // A0, interior.
            f0 = 0.0;
            if (i > 0 && i < nx - 1 && j > 0 && j < nv - 1)
            {
                Real s = 0.0;
                for (int l = -1; l <= 1; ++l)
                    for (int k = -1; k <= 1; ++k)
                        s += o.wv[3 * j + l + 1] * o.wx[3 * i + k + 1] * u[at(o, b, i + k, j + l)];
                f0 = o.mix[i + static_cast<std::size_t>(nx) * j] * s;
            }
        }

        /// Stage 1: bb = A1 u, cc = A2 u, y0 = u + h (A0 + A1 + A2) u,
        /// w = y0 - th bb.
        __global__ void stage1(Op o, const Real *u, Real *bb, Real *cc, Real *y0, Real *w, Real h, Real th)
        {
            const std::size_t t = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            const std::size_t total = static_cast<std::size_t>(o.B) * o.nx * o.nv;
            if (t >= total)
                return;
            const int b = static_cast<int>(t % o.B);
            const std::size_t k = t / o.B;
            const int i = static_cast<int>(k % o.nx), j = static_cast<int>(k / o.nx);
            Real f0, f1, f2;
            apply(o, u, b, i, j, f0, f1, f2);
            bb[t] = f1;
            cc[t] = f2;
            const Real y = u[t] + h * (f0 + f1 + f2);
            y0[t] = y;
            w[t] = y - th * f1;
        }

        /// Stage 2 of modified Craig-Sneyd: from d = y2 - u (in `d`),
        /// w = y0 + th A0 d + (1/2 - theta) h A d - th bb.
        __global__ void stage2(Op o, const Real *d, const Real *bb, const Real *y0, Real *w, Real h, Real th,
                               Real theta)
        {
            const std::size_t t = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            const std::size_t total = static_cast<std::size_t>(o.B) * o.nx * o.nv;
            if (t >= total)
                return;
            const int b = static_cast<int>(t % o.B);
            const std::size_t k = t / o.B;
            const int i = static_cast<int>(k % o.nx), j = static_cast<int>(k / o.nx);
            Real e, f, g;
            apply(o, d, b, i, j, e, f, g);
            w[t] = y0[t] + th * e + (0.5 - theta) * h * (e + f + g) - th * bb[t];
        }

        __global__ void difference(std::size_t n, const Real *y2, const Real *u, Real *d)
        {
            const std::size_t t = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (t < n)
                d[t] = y2[t] - u[t];
        }

        /// The x-lines: (I + scale A1) x = rhs, one thread per (b, j), in
        /// place allowed. Thomas with the shared factorisation.
        __global__ void solve_x(Op o, const Real *fa, const Real *fb, const Real *fc, const Real *rhs, Real *x)
        {
            const std::size_t t = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (t >= static_cast<std::size_t>(o.B) * o.nv)
                return;
            const int b = static_cast<int>(t % o.B), j = static_cast<int>(t / o.B);
            const std::size_t r = static_cast<std::size_t>(j) * o.nx;
            Real d = rhs[at(o, b, 0, j)] / fb[r];
            x[at(o, b, 0, j)] = d;
            for (int i = 1; i < o.nx; ++i)
            {
                d = (rhs[at(o, b, i, j)] - fa[r + i] * d) / fb[r + i];
                x[at(o, b, i, j)] = d;
            }
            for (int i = o.nx - 1; i-- > 0;)
                x[at(o, b, i, j)] = x[at(o, b, i, j)] - fc[r + i] * x[at(o, b, i + 1, j)];
        }

        /// The v-lines: (I + scale A2) x = rhs - th cc, one thread per
        /// (b, i).
        __global__ void solve_v(Op o, const Real *fa, const Real *fb, const Real *fc, const Real *rhs, const Real *cc,
                                Real th, Real *x)
        {
            const std::size_t t = static_cast<std::size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (t >= static_cast<std::size_t>(o.B) * o.nx)
                return;
            const int b = static_cast<int>(t % o.B), i = static_cast<int>(t / o.B);
            const std::size_t r = static_cast<std::size_t>(i) * o.nv;
            std::size_t k = at(o, b, i, 0);
            Real d = (rhs[k] - th * cc[k]) / fb[r];
            x[k] = d;
            for (int j = 1; j < o.nv; ++j)
            {
                k = at(o, b, i, j);
                d = ((rhs[k] - th * cc[k]) - fa[r + j] * d) / fb[r + j];
                x[k] = d;
            }
            for (int j = o.nv - 1; j-- > 0;)
                x[at(o, b, i, j)] = x[at(o, b, i, j)] - fc[r + j] * x[at(o, b, i, j + 1)];
        }

        unsigned blocks(std::size_t n) { return static_cast<unsigned>((n + kThreads - 1) / kThreads); }
    } // namespace

    void adi_backward_batch(const AdiOperator2D &op, const std::vector<AdiStep> &steps, std::vector<Real> &u,
                            std::size_t batch, int device)
    {
        if (device < 0 || device >= device_count())
            throw GpuUnavailable("PDE ADI: no usable CUDA device " + std::to_string(device));
        const std::size_t nx = op.nx, nv = op.nv, N = nx * nv;
        if (batch == 0 || u.size() != batch * N)
            throw std::invalid_argument("adi_backward_batch: u must hold batch x nx x nv values");
        detail::check(cudaSetDevice(device), "cudaSetDevice");

        // The operator and every distinct factorisation, once.
        DeviceBuffer<Real> l1lo(N), l1di(N), l1up(N), l2lo(N), l2di(N), l2up(N), mix(N), wx(3 * nx), wv(3 * nv);
        l1lo.upload(op.l1_lo);
        l1di.upload(op.l1_di);
        l1up.upload(op.l1_up);
        l2lo.upload(op.l2_lo);
        l2di.upload(op.l2_di);
        l2up.upload(op.l2_up);
        mix.upload(op.mix);
        wx.upload(op.wx);
        wv.upload(op.wv);
        std::map<Real, std::unique_ptr<DevFactor>> fx, fv;
        for (const AdiStep &s : steps)
        {
            const Real th = s.theta * s.dt;
            if (!fx.count(-th))
            {
                fx.emplace(-th, std::make_unique<DevFactor>(factor(op.l1_lo, op.l1_di, op.l1_up, nv, nx, -th)));
                fv.emplace(-th, std::make_unique<DevFactor>(factor(op.l2_lo, op.l2_di, op.l2_up, nx, nv, -th)));
            }
        }

        // The batch in chunks of half the free memory: six arrays a problem.
        const std::size_t per_problem = 6 * N * sizeof(Real);
        const std::size_t budget = detail::launch_budget(device, batch * per_problem);
        const std::size_t chunk = std::max<std::size_t>(1, std::min(batch, budget / per_problem));
        for (std::size_t first = 0; first < batch; first += chunk)
        {
            const std::size_t B = std::min(chunk, batch - first);
            const std::size_t n = B * N;
            DeviceBuffer<Real> du(n), bb(n), cc(n), y0(n), w(n), y2(n);
            {
                std::vector<Real> part(n);
                for (std::size_t k = 0; k < N; ++k)
                    for (std::size_t b = 0; b < B; ++b)
                        part[b + B * k] = u[(first + b) + batch * k];
                du.upload(part);
            }
            Op o{l1lo.p, l1di.p, l1up.p, l2lo.p, l2di.p, l2up.p, mix.p, wx.p, wv.p,
                 static_cast<int>(nx), static_cast<int>(nv), static_cast<int>(B)};
            for (const AdiStep &s : steps)
            {
                const Real h = s.dt, th = s.theta * h;
                const DevFactor &FX = *fx.at(-th), &FV = *fv.at(-th);
                stage1<<<blocks(n), kThreads>>>(o, du.p, bb.p, cc.p, y0.p, w.p, h, th);
                solve_x<<<blocks(B * nv), kThreads>>>(o, FX.a.p, FX.b.p, FX.c.p, w.p, w.p);
                if (s.douglas)
                {
                    solve_v<<<blocks(B * nx), kThreads>>>(o, FV.a.p, FV.b.p, FV.c.p, w.p, cc.p, th, du.p);
                    continue;
                }
                solve_v<<<blocks(B * nx), kThreads>>>(o, FV.a.p, FV.b.p, FV.c.p, w.p, cc.p, th, y2.p);
                difference<<<blocks(n), kThreads>>>(n, y2.p, du.p, y2.p); // y2 <- d = y2 - u
                stage2<<<blocks(n), kThreads>>>(o, y2.p, bb.p, y0.p, w.p, h, th, s.theta);
                solve_x<<<blocks(B * nv), kThreads>>>(o, FX.a.p, FX.b.p, FX.c.p, w.p, w.p);
                solve_v<<<blocks(B * nx), kThreads>>>(o, FV.a.p, FV.b.p, FV.c.p, w.p, cc.p, th, du.p);
            }
            detail::check(cudaGetLastError(), "PDE ADI kernels");
            std::vector<Real> part(n);
            detail::check(cudaMemcpy(part.data(), du.p, n * sizeof(Real), cudaMemcpyDeviceToHost), "cudaMemcpy");
            for (std::size_t k = 0; k < N; ++k)
                for (std::size_t b = 0; b < B; ++b)
                    u[(first + b) + batch * k] = part[b + B * k];
        }
    }

} // namespace quantModeling::gpu
