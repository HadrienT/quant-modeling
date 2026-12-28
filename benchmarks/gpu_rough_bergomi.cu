// Issue #949: rough Bergomi's variance driver on one GPU, two ways on the same
// normals -- the hybrid scheme's direct sum over the path's whole past, kept in
// device memory (n doubles a path), against four exponential factors with the
// kernel exact over the latest step (MS-4, WP 41 section 6; 4 doubles a path).
// A one-year surface of 28 quotes: 1, 4, 13 and 52 weeks, each read at its
// nearest grid date, strikes at -2 to +2 standard deviations; H = 0.1,
// eta = 1.9, rho = -0.9, xi0 = 0.04.
//
// Per step both draw what rough_bergomi_surface.cpp draws: dW and the residual
// of int u^(H-1/2) dW for the variance, one normal for the spot; the mirror path
// shares them and its history. One Philox block a step (four words, three used).
// Each scheme compensates with its own variance, so E[V_t] = xi0 in both and
// the smiles differ by the kernel alone.
//
// Prints, per step count: the best of 9 launches after a warm-up (the paths;
// the 28 payoffs are then added on the host, the same for both schemes), ns a
// path-step, and the smile: the direct sum's vol, and MS-4's difference in bp
// with its paired standard error, E[X] = 1 as a control variate.
//
//   nvcc -ccbin g++-13 --gpu-architecture sm_70 -std=c++20 -O3 benchmarks/gpu_rough_bergomi.cu -o gpu_rough_bergomi
//   CUDA_VISIBLE_DEVICES=0 ./gpu_rough_bergomi [log2 mirrored pairs = 19] [log2 threads = 17]
// Measured on one V100 (2026-12-28): 9 times at 200 steps, 27 at 520, each scheme at its
// best thread count (WP 41 section 6).
// On a host without CUDA (the path code and the smile only, no timing):
//   g++ -std=c++20 -O2 -x c++ benchmarks/gpu_rough_bergomi.cu -o gpu_rough_bergomi_host

#include <algorithm>
#include <array>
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

constexpr int kFactors = 4, kMats = 4, kStrikes = 7, kBlock = 256;
constexpr double kH = 0.1, kEta = 1.9, kRho = -0.9, kXi0 = 0.04;
constexpr double kZ[kStrikes] = {-2.0, -1.0, -0.5, 0.0, 0.5, 1.0, 2.0};
constexpr int kWeeks[kMats] = {1, 4, 13, 52};

/// MS-4's nodes and weights: K(t) ~ sum w e^(-x t) on [dt, 1], L2-optimal for
/// H = 0.1, from `qm_markovian_rough_bergomi kernel 0.1 <steps>`.
struct Nodes
{
    int steps;
    double x[kFactors], w[kFactors];
};
constexpr Nodes kNodes[] = {
    {200, {0.4734, 6.6152, 34.8275, 174.8513}, {1.5886, 1.7365, 2.9886, 5.8498}},
    {520, {0.5369, 8.1519, 51.4798, 324.5956}, {1.6821, 2.0323, 3.9594, 8.5680}},
};

/// What a path reads: by value, in constant memory; the per-step tables apart.
struct Setup
{
    int steps, read_at[kMats];
    double sdt, dt, l21, l22, scale;          ///< scale = eta sqrt(2 H)
    double decay[kFactors], weight[kFactors]; ///< e^(-x dt), and w e^(-x dt): the factors' sum before the step
    double a0[kFactors], a1[kFactors];        ///< a step's int e^(-x u) dW on its two normals
};
struct Tables
{
    std::vector<double> lag;                       ///< the hybrid scheme's kernel at lag k >= 1, times sqrt(dt)
    std::vector<double> comp_direct, comp_factors; ///< ln sqrt(xi0) - eta^2 Var[I_t] / 4, for sqrt(V)
};

/// int_0^dt e^(-x u) u^p du, by the exponential's series (x dt < 2 here).
double exp_moment(double x, double p, double dt)
{
    double term = std::pow(dt, p + 1.0), sum = 0.0;
    for (int k = 0; k < 60; ++k, term *= -x * dt / k)
        sum += term / (p + 1.0 + k);
    return sum;
}

Setup make_setup(const Nodes &nodes, Tables &tab)
{
    Setup s{};
    const int n = nodes.steps;
    const double dt = 1.0 / n, alpha = kH - 0.5;
    s.steps = n, s.dt = dt, s.sdt = std::sqrt(dt), s.scale = kEta * std::sqrt(2.0 * kH);
    s.l21 = std::pow(dt, alpha + 1.0) / (alpha + 1.0) / s.sdt;
    s.l22 = std::sqrt(std::pow(dt, 2.0 * kH) / (2.0 * kH) - s.l21 * s.l21);
    for (int m = 0; m < kMats; ++m)
        s.read_at[m] = std::max(1, int(std::lround(kWeeks[m] / 52.0 * n)));
    for (int f = 0; f < kFactors; ++f)
    {
        s.decay[f] = std::exp(-nodes.x[f] * dt), s.weight[f] = nodes.w[f] * s.decay[f];
        s.a0[f] = exp_moment(nodes.x[f], 0.0, dt) / s.sdt;
        s.a1[f] = (exp_moment(nodes.x[f], alpha, dt) - s.l21 * s.a0[f]) / s.l22;
    }
    tab.lag.assign(std::size_t(n) + 1, 0.0);
    tab.comp_direct.assign(std::size_t(n) + 1, 0.0), tab.comp_factors = tab.comp_direct;
    double near = s.l21 * s.l21 + s.l22 * s.l22, vd = near, vf = near, power[kFactors];
    std::copy(s.weight, s.weight + kFactors, power);
    for (int i = 1; i <= n; ++i)
    {
        const double k = i; // the lag the next step adds
        tab.comp_direct[std::size_t(i)] = 0.5 * std::log(kXi0) - 0.25 * s.scale * s.scale * vd;
        tab.comp_factors[std::size_t(i)] = 0.5 * std::log(kXi0) - 0.25 * s.scale * s.scale * vf;
        const double b = std::pow(dt, alpha) * (std::pow(k + 1.0, alpha + 1.0) - std::pow(k, alpha + 1.0)) / (alpha + 1.0);
        tab.lag[std::size_t(i)] = b * s.sdt;
        vd += b * b * dt;
        double c0 = 0.0, c1 = 0.0;
        for (int f = 0; f < kFactors; ++f)
            c0 += power[f] * s.a0[f], c1 += power[f] * s.a1[f], power[f] *= s.decay[f];
        vf += c0 * c0 + c1 * c1;
    }
    return s;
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

HD inline double normal(std::uint32_t w)
{
    const bool low = w < 0x80000000u;
    const double tail = (double(low ? w : ~w) + 0.5) / 4294967296.0;
#ifdef __CUDA_ARCH__
    const double x = normcdfinv(tail);
#else
    double x = -std::sqrt(-2.0 * std::log(tail)); // host: Newton on ln Phi, from the tail's bound
    for (int i = 0; i < 40; ++i)
    {
        const double p = 0.5 * std::erfc(-x / std::sqrt(2.0)), d = std::log(p / tail) * p * 2.5066282746310002 * std::exp(0.5 * x * x);
        x -= d;
        if (std::fabs(d) < 1e-14)
            break;
    }
#endif
    return low ? x : -x;
}

struct Out ///< X = S / F at the four maturities, the path and its mirror
{
    double x[kMats][2];
};

/// One mirrored pair. The driver before the step's own part comes from the
/// path's past: `hist`, its dW normals `stride` apart (Direct), or the factors.
template <bool Direct>
HD inline Out path(const Setup &s, const double *lag, const double *comp, double *hist, std::size_t stride, std::uint32_t p)
{
    Out out{};
    double y[kFactors] = {}, lx = 0.0, lm = 0.0, v = std::sqrt(kXi0), vm = v;
    const double rho_bar = std::sqrt(1.0 - kRho * kRho);
    int next = 0;
    for (int i = 1; i <= s.steps; ++i)
    {
        std::uint32_t c[4] = {std::uint32_t(i), 0, p, 0};
        philox(c, 949u, 0u);
        const double z0 = normal(c[0]), z1 = normal(c[1]), z2 = normal(c[2]);
        const double dz = s.sdt * (kRho * z0 + rho_bar * z2);
        lx += v * dz - 0.5 * v * v * s.dt, lm -= vm * dz + 0.5 * vm * vm * s.dt;
        double far = 0.0;
        if constexpr (Direct)
        {
            for (int j = 1; j < i; ++j)
                far += lag[i - j] * hist[std::size_t(j - 1) * stride];
            hist[std::size_t(i - 1) * stride] = z0;
        }
        else
            for (int f = 0; f < kFactors; ++f)
            {
                far += s.weight[f] * y[f];
                y[f] = s.decay[f] * y[f] + s.a0[f] * z0 + s.a1[f] * z1;
            }
        const double e = 0.5 * s.scale * (s.l21 * z0 + s.l22 * z1 + far);
        v = std::exp(comp[i] + e), vm = std::exp(comp[i] - e);
        if (i == s.read_at[next])
        {
            out.x[next][0] = std::exp(lx), out.x[next][1] = std::exp(lm);
            next += next + 1 < kMats;
        }
    }
    return out;
}

#ifdef __CUDACC__
template <bool Direct>
__global__ void kernel(Setup s, const double *lag, const double *comp, double *hist, int threads, int per_thread, Out *out)
{
    const int id = blockIdx.x * blockDim.x + threadIdx.x;
    for (int i = 0; i < per_thread; ++i)
        out[std::size_t(i) * threads + id] =
            path<Direct>(s, lag, comp, hist + id, std::size_t(threads), std::uint32_t(i) * std::uint32_t(threads) + std::uint32_t(id));
}
void check(cudaError_t e)
{
    if (e != cudaSuccess)
        std::fprintf(stderr, "CUDA: %s\n", cudaGetErrorString(e)), std::exit(1);
}
double *upload(const std::vector<double> &h)
{
    double *d = nullptr;
    check(cudaMalloc(&d, h.size() * sizeof(double)));
    check(cudaMemcpy(d, h.data(), h.size() * sizeof(double), cudaMemcpyHostToDevice));
    return d;
}
#endif

template <bool Direct>
std::vector<Out> run(const Setup &s, const Tables &tab, int threads, int per_thread, double &ms)
{
    const std::vector<double> &comp = Direct ? tab.comp_direct : tab.comp_factors;
    std::vector<Out> h(std::size_t(threads) * std::size_t(per_thread));
    ms = 0;
#ifdef __CUDACC__
    double *lag = upload(tab.lag), *c = upload(comp), *hist = nullptr;
    Out *d = nullptr;
    check(cudaMalloc(&d, h.size() * sizeof(Out)));
    if (Direct)
        check(cudaMalloc(&hist, std::size_t(threads) * std::size_t(s.steps) * sizeof(double)));
    cudaEvent_t a, b;
    check(cudaEventCreate(&a)), check(cudaEventCreate(&b));
    for (int i = 0; i < 10; ++i)
    {
        float t = 0;
        check(cudaEventRecord(a));
        kernel<Direct><<<threads / kBlock, kBlock>>>(s, lag, c, hist, threads, per_thread, d);
        check(cudaGetLastError()), check(cudaEventRecord(b)), check(cudaEventSynchronize(b)), check(cudaEventElapsedTime(&t, a, b));
        ms = i <= 1 ? t : std::min(ms, double(t)); // the first launch is the warm-up
    }
    check(cudaMemcpy(h.data(), d, h.size() * sizeof(Out), cudaMemcpyDeviceToHost));
    check(cudaEventDestroy(a)), check(cudaEventDestroy(b));
    check(cudaFree(d)), check(cudaFree(lag)), check(cudaFree(c)), check(cudaFree(hist));
#else
    std::vector<double> hist(std::size_t(s.steps));
    for (std::size_t p = 0; p < h.size(); ++p)
        h[p] = path<Direct>(s, tab.lag.data(), comp.data(), hist.data(), 1, std::uint32_t(p));
#endif
    return h;
}

double ncdf(double x)
{
    return 0.5 * std::erfc(-x / std::sqrt(2.0));
}
double black(double K, double sd, bool call)
{
    const double d1 = -std::log(K) / sd + 0.5 * sd, c = ncdf(d1) - K * ncdf(d1 - sd);
    return call ? c : c - 1.0 + K;
}

/// Quote (m, K): the price, mirrored and controlled by E[X] = 1; the samples
/// too, for the paired error.
double price(const std::vector<Out> &h, int m, double K, bool call, std::vector<double> &sample)
{
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    const double n = double(h.size());
    sample.resize(h.size());
    std::vector<double> x(h.size());
    for (std::size_t p = 0; p < h.size(); ++p)
    {
        const double a = h[p].x[m][0], b = h[p].x[m][1];
        x[p] = 0.5 * (a + b) - 1.0;
        sample[p] = call ? 0.5 * (std::max(a - K, 0.0) + std::max(b - K, 0.0)) : 0.5 * (std::max(K - a, 0.0) + std::max(K - b, 0.0));
        sx += x[p], sy += sample[p], sxx += x[p] * x[p], sxy += x[p] * sample[p];
    }
    const double beta = (sxy - sx * sy / n) / (sxx - sx * sx / n);
    for (std::size_t p = 0; p < h.size(); ++p)
        sample[p] -= beta * x[p];
    return (sy - beta * sx) / n;
}

int main(int argc, char **argv)
{
    const int log2n = argc > 1 ? std::atoi(argv[1]) : 19, log2t = std::min(log2n, argc > 2 ? std::atoi(argv[2]) : 17);
    const int threads = 1 << log2t, per_thread = 1 << (log2n - log2t);
    for (const Nodes &nodes : kNodes)
    {
        Tables tab;
        const Setup s = make_setup(nodes, tab);
        double td, tf;
        const std::vector<Out> direct = run<true>(s, tab, threads, per_thread, td), factors = run<false>(s, tab, threads, per_thread, tf);
        const double unit = 1e6 / (2.0 * std::ldexp(1.0, log2n) * nodes.steps);
        std::printf("%d steps, 2^%d mirrored pairs, 2^%d threads: direct sum %.2f ms (%.4f ns a path-step, history %.0f MB), "
                    "MS-4 %.2f ms (%.4f); ratio %.2f\n",
                    nodes.steps, log2n, log2t, td, td * unit, double(threads) * nodes.steps * 8e-6, tf, tf * unit, tf > 0 ? td / tf : 0.0);
        double worst = 0.0;
        for (int m = 0; m < kMats; ++m)
        {
            const double T = double(s.read_at[m]) / nodes.steps;
            std::printf("  %2dw:", kWeeks[m]);
            for (const double z : kZ)
            {
                const double K = std::exp(z * std::sqrt(kXi0 * T));
                const bool call = z >= 0.0;
                std::vector<double> a, b;
                const double pd = price(direct, m, K, call, a), pf = price(factors, m, K, call, b);
                double lo = 1e-4, hi = 3.0;
                for (int i = 0; i < 80; ++i)
                    (black(K, 0.5 * (lo + hi) * std::sqrt(T), call) < pd ? lo : hi) = 0.5 * (lo + hi);
                const double h = 1e-4, vega = (black(K, (lo + h) * std::sqrt(T), call) - black(K, (lo - h) * std::sqrt(T), call)) / (2 * h);
                double ss = 0.0;
                for (std::size_t p = 0; p < a.size(); ++p)
                    ss += (b[p] - a[p] - pf + pd) * (b[p] - a[p] - pf + pd);
                const double bp = 1e4 * (pf - pd) / vega, se = 1e4 * std::sqrt(ss) / double(a.size()) / vega;
                if (z <= 1.0)
                    worst = std::max(worst, std::fabs(bp));
                std::printf("  %.4f (%+.2f +- %.2f)", lo, bp, se);
            }
            std::printf("\n");
        }
        std::printf("  largest |MS-4 - direct| from -2 to +1 sd: %.2f bp\n", worst);
    }
}
