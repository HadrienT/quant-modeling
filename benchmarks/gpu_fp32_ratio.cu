// Issue #374, lead 3: r = c32 / c64, the cost of a local vol path in FP32 over
// FP64 on one GPU: the number fp32_levels_study.cpp could not measure. The same
// path (log-Euler, C1 lookup, skewed 5 x 3 surface, S0 = K = 100, one year) in
// one kernel templated on the number type, both on the same Philox words, each
// type with its own Phi^-1; the payoffs are added in FP64 in both. Prints the
// best of 9 launches after a warm-up, ns per path-step, r, and P32 against P64.
//
//   nvcc -ccbin g++-13 --gpu-architecture sm_70 -std=c++20 -O3 --fmad=false benchmarks/gpu_fp32_ratio.cu -o gpu_fp32_ratio
//   CUDA_VISIBLE_DEVICES=0 ./gpu_fp32_ratio [log2 paths = 20, at least 8]   (and once without --fmad=false)
// On a host without CUDA (the path code and the reductions only, no timing):
//   g++ -std=c++20 -O2 -x c++ benchmarks/gpu_fp32_ratio.cu -o gpu_fp32_ratio_host
//
// Measured on one V100 (2026-12-28): r = 0.58 to 0.65 (WP 41 section 4).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#ifdef __CUDACC__
#include <cuda_runtime.h>
#define HD __host__ __device__
#else
#define HD
#endif

constexpr int kNK = 5, kNT = 3, kBlock = 256;

template <class Real>
struct Surface // passed by value: it lands in constant memory
{
    Real K[kNK], T[kNT], v[kNK * kNT], slope[3 * kNK];
};

template <class Real>
Surface<Real> make_surface()
{
    const double K[kNK] = {50, 80, 100, 120, 200}, T[kNT] = {0, 0.5, 2};
    const double v[kNK * kNT] = {.80, .70, .60, .45, .40, .35, .25, .24, .22, .16, .15, .14, .10, .10, .10};
    Surface<Real> g{};
    for (int i = 0; i < kNK; ++i)
    {
        const double hl = i > 0 ? K[i] - K[i - 1] : 0, hr = i + 1 < kNK ? K[i + 1] - K[i] : 0;
        // mc::GridView::node_slope: one-sided at the two ends
        const double a = i == 0 ? 0 : (i == kNK - 1 ? -1 / hl : -hr / (hl * (hl + hr)));
        const double c = i == 0 ? 1 / hr : (i == kNK - 1 ? 0 : hl / (hr * (hl + hr)));
        g.K[i] = Real(K[i]), g.slope[3 * i] = Real(a), g.slope[3 * i + 1] = Real(-(a + c)), g.slope[3 * i + 2] = Real(c);
    }
    std::copy(T, T + kNT, g.T), std::copy(v, v + kNK * kNT, g.v);
    return g;
}

HD inline void philox(std::uint32_t c[4], std::uint32_t k0, std::uint32_t k1) // Philox4x32-10
{
    for (int r = 0; r < 10; ++r, k0 += 0x9E3779B9u, k1 += 0xBB67AE85u)
    {
        const std::uint64_t p0 = std::uint64_t(0xD2511F53u) * c[0], p1 = std::uint64_t(0xCD9E8D57u) * c[2];
        const std::uint32_t c1 = c[1], c3 = c[3];
        c[0] = std::uint32_t(p1 >> 32) ^ c1 ^ k0, c[1] = std::uint32_t(p1);
        c[2] = std::uint32_t(p0 >> 32) ^ c3 ^ k1, c[3] = std::uint32_t(p0);
    }
}

// Phi^-1((w + 1/2) / 2^32) from the tail's probability, below 1/2: a float u
// above 1/2 would round to 1 for the last 128 words (Phi^-1 = inf).
template <class Real>
HD inline Real normal(std::uint32_t w)
{
    const bool low = w < 0x80000000u;
    const Real tail = (Real(low ? w : ~w) + Real(0.5)) * Real(1.0 / 4294967296.0);
#ifdef __CUDA_ARCH__
    const Real x = sizeof(Real) == 4 ? Real(normcdfinvf(float(tail))) : Real(normcdfinv(double(tail)));
#else
    double lo = -7, hi = 0; // host check only: bisection
    for (int i = 0; i < 60; ++i)
        (0.5 * erfc(-0.5 * (lo + hi) / std::sqrt(2.0)) < double(tail) ? lo : hi) = 0.5 * (lo + hi);
    const Real x = Real(lo);
#endif
    return low ? x : -x;
}

// mc::local_vol_bilinear's operations in their order.
template <class Real>
HD inline Real local_vol(const Surface<Real> &g, Real S, Real t)
{
    const Real Sc = S < g.K[0] ? g.K[0] : (S > g.K[kNK - 1] ? g.K[kNK - 1] : S);
    int i1 = 1, j1 = 1;
    while (i1 < kNK - 1 && g.K[i1] < Sc)
        ++i1;
    while (j1 < kNT - 1 && g.T[j1] < t)
        ++j1;
    const int i0 = i1 - 1, j0 = j1 - 1;
    const Real h = g.K[i1] - g.K[i0], u = (Sc - g.K[i0]) / h, u2 = u * u, u3 = u2 * u;
    const Real h00 = Real(2) * u3 - Real(3) * u2 + Real(1), h10 = u3 - Real(2) * u2 + u;
    const Real h01 = Real(-2) * u3 + Real(3) * u2, h11 = u3 - u2;
    const Real *m0 = g.slope + 3 * i0, *m1 = g.slope + 3 * i1;
    const int idx[4] = {i0 > 0 ? i0 - 1 : i0, i0, i1, i1 + 1 < kNK ? i1 + 1 : i1};
    const Real w[4] = {h * h10 * m0[0], h00 + h * h10 * m0[1] + h * h11 * m1[0],
                       h01 + h * h10 * m0[2] + h * h11 * m1[1], h * h11 * m1[2]};
    const Real wT = (t - g.T[j0]) / (g.T[j1] - g.T[j0]);
    Real sig = Real(0);
    for (int k = 0; k < 4; ++k)
        sig = sig + w[k] * ((Real(1) - wT) * g.v[idx[k] * kNT + j0] + wT * g.v[idx[k] * kNT + j1]);
    return sig > Real(1e-6) ? sig : Real(1e-6);
}

struct Pay
{
    double call, digital;
};

template <class Real>
HD inline Pay path(const Surface<Real> &g, int steps, std::uint32_t p)
{
    const Real dt = Real(1.0 / steps), sdt = Real(std::sqrt(1.0 / steps)), carry = Real(0.05) - Real(0.02);
    Real S = Real(100);
    std::uint32_t c[4] = {};
    for (int k = 0; k < steps; ++k)
    {
        const int j = k % 4;
        if (j == 0)
            c[0] = std::uint32_t(k / 4), c[1] = 0, c[2] = p, c[3] = 0, philox(c, 374u, 0u);
        const std::uint32_t word = j < 2 ? (j ? c[1] : c[0]) : (j == 2 ? c[2] : c[3]); // no indexed local array
        const Real sig = local_vol(g, S, Real(k + 1) * dt);
        S *= std::exp((carry - Real(0.5) * sig * sig) * dt + sig * sdt * normal<Real>(word));
    }
    const Real df = Real(0.95122942450071400910); // e^-0.05
    return {double(S > Real(100) ? df * (S - Real(100)) : Real(0)), double(S > Real(100) ? Real(100) * df : Real(0))};
}

#ifdef __CUDACC__
template <class Real>
__global__ void kernel(Surface<Real> g, int steps, int per_thread, Pay *out)
{
    const std::uint32_t id = blockIdx.x * blockDim.x + threadIdx.x;
    Pay s{0, 0};
    for (int i = 0; i < per_thread; ++i)
    {
        const Pay x = path(g, steps, id * std::uint32_t(per_thread) + std::uint32_t(i));
        s.call += x.call, s.digital += x.digital;
    }
    out[id] = s;
}
void check(cudaError_t e)
{
    if (e != cudaSuccess)
        std::fprintf(stderr, "CUDA: %s\n", cudaGetErrorString(e)), std::exit(1);
}
#endif
// Means over the paths; ms: the best kernel time (0 on the host).
template <class Real>
Pay run(int steps, int threads, int per_thread, double &ms)
{
    const auto g = make_surface<Real>();
    std::vector<Pay> h(std::size_t(threads), Pay{0, 0});
    ms = 0;
#ifdef __CUDACC__
    Pay *d = nullptr;
    cudaEvent_t a, b;
    check(cudaMalloc(&d, h.size() * sizeof(Pay))), check(cudaEventCreate(&a)), check(cudaEventCreate(&b));
    for (int i = 0; i < 10; ++i)
    {
        float t = 0;
        check(cudaEventRecord(a));
        kernel<Real><<<threads / kBlock, kBlock>>>(g, steps, per_thread, d);
        check(cudaGetLastError()), check(cudaEventRecord(b)), check(cudaEventSynchronize(b)), check(cudaEventElapsedTime(&t, a, b));
        ms = i == 0 ? 1e30 : (t < ms ? t : ms); // the first launch is the warm-up
    }
    check(cudaMemcpy(h.data(), d, h.size() * sizeof(Pay), cudaMemcpyDeviceToHost)), check(cudaFree(d));
#else
    for (int i = 0; i < threads * per_thread; ++i)
    {
        const Pay x = path(g, steps, std::uint32_t(i));
        h[std::size_t(i / per_thread)].call += x.call, h[std::size_t(i / per_thread)].digital += x.digital;
    }
#endif
    Pay s{0, 0};
    for (const Pay &x : h)
        s.call += x.call, s.digital += x.digital;
    return {s.call / threads / per_thread, s.digital / threads / per_thread};
}

int main(int argc, char **argv)
{
    const int log2n = argc > 1 ? std::atoi(argv[1]) : 20, per_thread = log2n > 18 ? 1 << (log2n - 18) : 1;
    const int threads = (1 << log2n) / per_thread;
    for (int steps : {12, 63, 252, 1008})
    {
        double t64, t32;
        const Pay a = run<double>(steps, threads, per_thread, t64), b = run<float>(steps, threads, per_thread, t32);
        const double unit = 1e6 / (std::ldexp(1.0, log2n) * steps);
        std::printf("%4d steps, 2^%d paths: FP64 %.3f ms, %.5f ns a path-step; FP32 %.3f ms, %.5f; r = c32/c64 = %.3f\n", steps, log2n, t64,
                    t64 * unit, t32, t32 * unit, t64 > 0 ? t32 / t64 : 0.0);
        std::printf("     call P64 %.6f, P32 - P64 %.1e; digital P64 %.6f, P32 - P64 %.1e\n", a.call, b.call - a.call, a.digital,
                    b.digital - a.digital);
    }
}
