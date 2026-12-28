// Issue #374, lead 3: paths in FP32 corrected by an FP64 level,
//
//   E[P64] = E[P32] + E[P64 - P32],
//
// both payoffs of the second term on the same draws (Giles & Sheridan-Methven,
// arXiv:2102.08164 §3.2, there for approximate normals; Haas & Giles,
// arXiv:2502.07123 §2.2, for low precision arithmetic). A study prototype: it
// changes nothing in the library.
//
// One path template on the number type, Real = double or float, reproduces the
// library's log-Euler local vol step and its lookup, C1 in the strike
// (mc::local_vol_step, mc::GridView::strike_hermite, path_steps.hpp), and the
// full-truncation Heston Euler step. `check` tests the double instance against
// the library's functions bit for bit. Skewed 5 x 3 surface, S0 = 100,
// r = 5 %, q = 2 %, T = 1 (WP 26 §26). Products: call K = 100; digital, 100
// above K; up-and-out call B = 130 on daily closes (on every step when n < 252
// steps); digital conditioned on the last step (lastStepDigital's idea).
//
// A draw is a 32-bit word w, u = (w + 1/2) / 2^32, as the library's Sobol
// points. Two FP32 variants:
//   z64  Phi^-1 (and the Brownian bridge) in FP64, the normal cast to float;
//   all  Phi^-1 (AS 241's PPND7, the tail read from the word) and the bridge
//        in FP32 too.
//
// Flips (a digital or a barrier that falls on two sides in the two
// precisions) are too rare to count: next to the raw sample moments the bench
// prints the flip probability, mean and second moment computed from the paths
// that end within h of the threshold X*, with X the quantity compared and d
// its FP64 - FP32 gap: P(flip) = E[|d| 1{|X - X*| < h}] / (2h), and so on
// ("window"; exact when the law of (X, d) is flat over the window).
//
// Experiments (argv[1]):
//   check                              the oracles above, Black-Scholes, the
//                                      two-level estimator against plain FP64
//   mc    <lv|heston> <steps> <paths>  moments of P64 and P64 - P32, i.i.d.
//   rqmc  <lv|heston> <steps> <log2 N> 32 digitally shifted Sobol replicates
//                                      through the bridge: N Var[mean], the
//                                      gain against r = c32 / c64
//   levels <mc|rqmc> <paths a level>   time-step multilevel: a correction per
//                                      level, one global correction, or no
//                                      extra level: P64_L - P32_{L-1} at the top
//   time                               CPU ns per path-step, thread CPU time
//   sum                                FP32 accumulation across paths
//   floor                              the gain when the correction level has
//                                      a minimum size
//
//   g++ -std=c++20 -O3 -DNDEBUG -march=x86-64-v3 -ffp-contract=off
//       -fno-trapping-math -Iinclude
//       benchmarks/fp32_levels_study.cpp src/utils/data/sobol_directions.cpp
//       -o fp32_levels_study
// One thread. -fno-trapping-math changes no value: it lets gcc vectorise the
// lanes of `time`. Reading: WP 26, "§ #374 lead 3".

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/utils/brownian_bridge.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/sobol.hpp"

namespace qm = quantModeling;

namespace
{
    constexpr double kS0 = 100.0, kR = 0.05, kQ = 0.02, kT = 1.0;
    constexpr double kStrike = 100.0, kBarrier = 130.0, kPays = 100.0;
    constexpr double kV0 = 0.04, kKappa = 1.5, kTheta = 0.04, kRho = -0.7;
    double g_xi = 0.8; // QM_FP32_XI; 2 kappa theta / xi^2 = 0.19 here, 1 at xi = 0.346 (Feller)
    constexpr int nK = 5, nT = 3;
    constexpr double kK[nK] = {50.0, 80.0, 100.0, 120.0, 200.0}, kTg[nT] = {0.0, 0.5, 2.0};
    constexpr double kSig[nK * nT] = {0.80, 0.70, 0.60, 0.45, 0.40, 0.35, 0.25, 0.24,
                                      0.22, 0.16, 0.15, 0.14, 0.10, 0.10, 0.10};
    constexpr double kGainWanted = 1.5;

    // ------------------------------------------------------------ the path
    template <class Real>
    struct Surface
    {
        Real K[nK], T[nT], v[nK * nT], slope[3 * nK];
        explicit Surface(double flat = 0.0)
        {
            for (int i = 0; i < nK; ++i)
                K[i] = static_cast<Real>(kK[i]);
            for (int j = 0; j < nT; ++j)
                T[j] = static_cast<Real>(kTg[j]);
            for (int i = 0; i < nK * nT; ++i)
                v[i] = static_cast<Real>(flat > 0.0 ? flat : kSig[i]);
            const qm::mc::GridView<double> g{kK, nK, kTg, nT, nullptr};
            const auto s = g.node_slopes();
            for (int i = 0; i < 3 * nK; ++i)
                slope[i] = static_cast<Real>(s[static_cast<std::size_t>(i)]);
        }
    };

    /// mc::bracket: i1 the first node >= v, clamped to [1, n - 1].
    template <class Real>
    int upper_node(const Real *x, int n, Real v)
    {
        int i = 0;
        while (i < n && x[i] < v)
            ++i;
        return std::clamp(i, 1, n - 1);
    }

    /// mc::local_vol_bilinear, its operations in its order.
    template <class Real>
    Real local_vol(const Surface<Real> &g, Real S, Real t)
    {
        const Real Sc = std::clamp(S, g.K[0], g.K[nK - 1]);
        const int i1 = upper_node(g.K, nK, Sc), i0 = i1 - 1;
        const Real h = g.K[i1] - g.K[i0], u = (Sc - g.K[i0]) / h, u2 = u * u, u3 = u2 * u;
        const Real h00 = Real(2) * u3 - Real(3) * u2 + Real(1), h10 = u3 - Real(2) * u2 + u;
        const Real h01 = Real(-2) * u3 + Real(3) * u2, h11 = u3 - u2;
        const Real *m0 = g.slope + 3 * i0, *m1 = g.slope + 3 * i1;
        const int idx[4] = {i0 > 0 ? i0 - 1 : i0, i0, i1, i1 + 1 < nK ? i1 + 1 : i1};
        const Real w[4] = {h * h10 * m0[0], h00 + h * h10 * m0[1] + h * h11 * m1[0],
                           h01 + h * h10 * m0[2] + h * h11 * m1[1], h * h11 * m1[2]};
        const Real tc = std::clamp(t, g.T[0], g.T[nT - 1]);
        const int j1 = upper_node(g.T, nT, tc), j0 = j1 - 1;
        const Real wT = (tc - g.T[j0]) / (g.T[j1] - g.T[j0]);
        Real sig = Real(0);
        for (int k = 0; k < 4; ++k)
            sig = sig + w[k] * ((Real(1) - wT) * g.v[idx[k] * nT + j0] + wT * g.v[idx[k] * nT + j1]);
        return std::max(sig, Real(1e-6));
    }

    /// What the payoffs read of a path.
    template <class Real>
    struct PathEnd
    {
        Real S, M;          // the spot at T, the maximum of the closes
        Real S_prev, sigma; // the spot and the volatility of the last step
    };

    struct Steps
    {
        int n, stride; // steps, steps between two closes
        double dt;
        explicit Steps(int steps)
            : n(steps), stride(steps > 252 ? steps / 252 : 1), dt(kT / steps) {}
    };

    /// S *= exp((r - q - sigma^2 / 2) dt + sigma sqrt(dt) z), sigma at the
    /// step's start and the time of its end, as LocalVolSimModel.
    template <class Real>
    PathEnd<Real> lv_path(const Surface<Real> &g, const Steps &st, const Real *z)
    {
        const Real dt = static_cast<Real>(st.dt), r = static_cast<Real>(kR), q = static_cast<Real>(kQ);
        const Real sdt = static_cast<Real>(std::sqrt(st.dt));
        PathEnd<Real> p{static_cast<Real>(kS0), Real(0), Real(0), Real(0)};
        for (int k = 0; k < st.n; ++k)
        {
            const Real sig = local_vol(g, p.S, static_cast<Real>((k + 1) * st.dt));
            const Real drift = (r - q - Real(0.5) * sig * sig) * dt;
            p.S_prev = p.S, p.sigma = sig;
            p.S *= std::exp(drift + sig * sdt * z[k]);
            if ((k + 1) % st.stride == 0)
                p.M = std::max(p.M, p.S);
        }
        return p;
    }

    /// Full-truncation Euler (mc::heston_variance_step, heston_log_return);
    /// z holds (spot, independent) a step.
    template <class Real>
    PathEnd<Real> heston_path(const Steps &st, const Real *z)
    {
        const Real dt = static_cast<Real>(st.dt), r = static_cast<Real>(kR), q = static_cast<Real>(kQ);
        const Real sdt = static_cast<Real>(std::sqrt(st.dt));
        const Real kappa = static_cast<Real>(kKappa), theta = static_cast<Real>(kTheta), xi = static_cast<Real>(g_xi);
        const Real rho = static_cast<Real>(kRho), rhob = std::sqrt(Real(1) - rho * rho);
        PathEnd<Real> p{static_cast<Real>(kS0), Real(0), Real(0), Real(0)};
        Real v = static_cast<Real>(kV0);
        for (int k = 0; k < st.n; ++k)
        {
            const Real vp = std::max(v, static_cast<Real>(qm::mc::variance_floor())), sv = std::sqrt(vp);
            const Real zs = z[2 * k], dW = rho * zs + rhob * z[2 * k + 1];
            p.S_prev = p.S, p.sigma = sv;
            p.S *= std::exp((r - q - Real(0.5) * vp) * dt + sv * (sdt * zs));
            v = v + kappa * (theta - vp) * dt + xi * sv * (sdt * dW);
            if ((k + 1) % st.stride == 0)
                p.M = std::max(p.M, p.S);
        }
        return p;
    }

    enum Product
    {
        Call,
        Digital,
        UpOut,
        CondDigital,
        kProducts
    };
    constexpr const char *kNames[kProducts] = {"call", "digital", "up-and-out", "digital, last step"};

    template <class Real>
    std::array<Real, kProducts> payoffs(const PathEnd<Real> &p, const Steps &st)
    {
        const Real df = static_cast<Real>(std::exp(-kR * kT)), K = static_cast<Real>(kStrike);
        const Real pays = static_cast<Real>(kPays) * df, dt = static_cast<Real>(st.dt);
        const Real call = df * std::max(p.S - K, Real(0));
        const Real mu = (static_cast<Real>(kR) - static_cast<Real>(kQ) - Real(0.5) * p.sigma * p.sigma) * dt;
        const Real d2 = (std::log(p.S_prev / K) + mu) / (p.sigma * std::sqrt(dt));
        return {call, p.S > K ? pays : Real(0), p.M < static_cast<Real>(kBarrier) ? call : Real(0),
                pays * Real(0.5) * std::erfc(-d2 * static_cast<Real>(0.70710678118654752440))};
    }

    // ----------------------------------------------------------- the draws
    double normal64(std::uint32_t w)
    {
        return qm::inverse_normal_cdf(qm::sobol_to_uniform(w, 0u));
    }

    /// Phi^-1((w + 1/2) / 2^32) in float: Wichura's PPND7 (AS 241, 1988).
    /// q = u - 1/2 and the tail probability are read from the word, not from a
    /// float u: u rounds to 1 for the 128 largest words, and Phi^-1(1) = inf.
    float normal32(std::uint32_t w)
    {
        constexpr float inv = 1.0f / 4294967296.0f;
        const float q = (static_cast<float>(static_cast<std::int32_t>(w ^ 0x80000000u)) + 0.5f) * inv;
        if (std::fabs(q) <= 0.425f)
        {
            const float r = 0.180625f - q * q;
            return q * (((59.109374720f * r + 159.29113202f) * r + 50.434271938f) * r + 3.3871327179f) /
                   (((67.187563600f * r + 78.757757664f) * r + 17.895169469f) * r + 1.0f);
        }
        const bool low = w < 0x80000000u;
        const float tail = (static_cast<float>(low ? w : ~w) + 0.5f) * inv;
        float r = std::sqrt(-std::log(tail)); // <= 4.8 with 32 bits: one tail region
        r -= 1.6f;
        const float x = (((0.17023821103f * r + 1.3067284816f) * r + 2.7568153900f) * r + 1.4234372777f) /
                        ((0.12021132975f * r + 0.73700164250f) * r + 1.0f);
        return low ? -x : x;
    }

    /// The normals of one path in time order: FP64, their cast, and FP32
    /// throughout. i.i.d. words from Philox, or a Sobol point through the
    /// bridge.
    class Draws
    {
      public:
        std::vector<double> z;
        std::vector<float> cast, all;

        Draws(int steps, int factors, bool sobol, std::uint64_t seed)
            : z(size(steps * factors)), cast(z.size()), all(z.size()), n_(steps), f_(factors), sobol_(sobol), seed_(seed), words_(z.size() + 4), u_(z.size()), bridge_(grid(steps)), seq_(sobol ? steps * factors : 1, seed), in_(size(steps)), out_(size(steps)), w_(size(steps)), lw_(size(steps)), rw_(size(steps)), sd_(size(steps))
        {
            for (std::size_t i = 0; i < size(steps); ++i)
            {
                lw_[i] = static_cast<float>(bridge_.left_weight()[i]);
                rw_[i] = static_cast<float>(bridge_.right_weight()[i]);
                sd_[i] = static_cast<float>(bridge_.std_dev()[i]);
            }
        }

        void next()
        {
            const std::size_t d = z.size();
            if (!sobol_)
            {
                for (std::size_t b = 0; b < d; b += 4)
                {
                    const auto x = qm::philox4x32_10({{static_cast<std::uint32_t>(b / 4), 0u, static_cast<std::uint32_t>(path_),
                                                       static_cast<std::uint32_t>(path_ >> 32)}},
                                                     static_cast<std::uint32_t>(seed_), static_cast<std::uint32_t>(seed_ >> 32));
                    std::copy(x.v, x.v + 4, words_.begin() + static_cast<std::ptrdiff_t>(b));
                }
                ++path_;
                for (std::size_t i = 0; i < d; ++i)
                {
                    z[i] = normal64(words_[i]);
                    all[i] = normal32(words_[i]);
                }
            }
            else
            {
                seq_.next_uniform(u_);
                const double isdt = std::sqrt(n_ / kT);
                const float isdtf = static_cast<float>(isdt);
                const std::size_t n = size(n_), nf = size(f_);
                for (std::size_t f = 0; f < nf; ++f)
                {
                    for (std::size_t i = 0; i < n; ++i)
                        in_[i] = qm::inverse_normal_cdf(u_[i * nf + f]);
                    bridge_.transform(in_, out_);
                    // The same construction (BrownianBridge::transform) in FP32.
                    const auto word = [&](std::size_t i)
                    { return normal32(static_cast<std::uint32_t>(u_[i * nf + f] * 4294967296.0)); };
                    w_[n - 1] = sd_[0] * word(0);
                    for (std::size_t i = 1; i < n; ++i)
                    {
                        const int j = bridge_.left_index()[i];
                        const float left = j != 0 ? w_[size(j) - 1] : 0.0f;
                        w_[size(bridge_.bridge_index()[i])] =
                            lw_[i] * left + rw_[i] * w_[size(bridge_.right_index()[i])] + sd_[i] * word(i);
                    }
                    for (std::size_t k = 0; k < n; ++k)
                    {
                        z[k * nf + f] = (out_[k] - (k ? out_[k - 1] : 0.0)) * isdt;
                        all[k * nf + f] = (w_[k] - (k ? w_[k - 1] : 0.0f)) * isdtf;
                    }
                }
            }
            for (std::size_t i = 0; i < d; ++i)
                cast[i] = static_cast<float>(z[i]);
        }

      private:
        static std::size_t size(int n) { return static_cast<std::size_t>(n); }
        static std::vector<double> grid(int n)
        {
            std::vector<double> t(size(n));
            for (int i = 0; i < n; ++i)
                t[size(i)] = (i + 1) * kT / n;
            return t;
        }
        int n_, f_;
        bool sobol_;
        std::uint64_t seed_, path_ = 0;
        std::vector<std::uint32_t> words_;
        std::vector<double> u_;
        qm::BrownianBridge bridge_;
        qm::SobolSequence seq_;
        std::vector<double> in_, out_;
        std::vector<float> w_, lw_, rw_, sd_;
    };

    // ---------------------------------------------------------- statistics
    /// Raw moments (FP64 sums): mean, variance, kurtosis.
    struct Moments
    {
        double n = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0;
        void add(double x)
        {
            const double x2 = x * x;
            n += 1, s1 += x, s2 += x2, s3 += x2 * x, s4 += x2 * x2;
        }
        double mean() const { return s1 / n; }
        double var() const { return s2 / n - mean() * mean(); }
        double se() const { return std::sqrt(var() / n); }
        double kurtosis() const
        {
            const double m = mean(), v = var();
            return v > 0 ? (s4 / n - 4 * m * s3 / n + 6 * m * m * s2 / n - 3 * m * m * m * m) / (v * v) : 0.0;
        }
    };

    constexpr double kWindow = 1.0; // half width of the threshold's window, in spot

    /// The P64 - P32 correction of one product: the raw sample and, for a
    /// product with a threshold, the window estimates of the flips' share.
    struct Correction
    {
        Moments raw, noflip, p, m1, m2;
        double flips = 0;
        /// x, d: the FP64 quantity compared with x_star and its gap to FP32;
        /// jump: what the payoff gains when x goes above x_star.
        void add(double y, bool flipped, double x, double x_star, double d, double jump)
        {
            raw.add(y), noflip.add(flipped ? 0.0 : y);
            flips += flipped;
            const double k = std::fabs(x - x_star) < kWindow ? 0.5 / kWindow : 0.0;
            p.add(k * std::fabs(d)), m1.add(k * d * jump), m2.add(k * std::fabs(d) * jump * jump);
        }
        /// E[Y^2]: the sample's when it holds 30 flips or more, else the
        /// smooth part's sample and the flips from the window.
        bool counted() const { return flips >= 30; }
        double v1() const { return counted() ? raw.s2 / raw.n : noflip.s2 / noflip.n + m2.mean(); }
        double v1_se() const
        {
            const Moments &y = counted() ? raw : noflip;
            const double a = (y.s4 / y.n - std::pow(y.s2 / y.n, 2)) / y.n;
            return std::sqrt(std::max(a, 0.0) + (counted() ? 0.0 : m2.var() / m2.n));
        }
    };

    std::array<double, kProducts> payoffs_as_double(const std::array<float, kProducts> &p)
    {
        return {p[0], p[1], p[2], p[3]};
    }

    void add_all(std::array<Correction, kProducts> &c, const PathEnd<double> &a, const std::array<double, kProducts> &pa,
                 const PathEnd<float> &b, const std::array<double, kProducts> &pb)
    {
        const double inf = 1e300, df = std::exp(-kR * kT);
        const double dS = a.S - static_cast<double>(b.S), dM = a.M - static_cast<double>(b.M);
        const bool fd = (a.S > kStrike) != (b.S > static_cast<float>(kStrike));
        const bool fb = (a.M < kBarrier) != (b.M < static_cast<float>(kBarrier));
        c[Call].add(pa[Call] - pb[Call], false, inf, 0, 0, 0);
        c[Digital].add(pa[Digital] - pb[Digital], fd, a.S, kStrike, dS, df * kPays);
        c[UpOut].add(pa[UpOut] - pb[UpOut], fb, a.M, kBarrier, dM, -pa[Call]);
        c[CondDigital].add(pa[CondDigital] - pb[CondDigital], false, inf, 0, 0, 0);
    }

    // ------------------------------------------------------------- the gain
    /// Plain FP64 cost over the optimal two-level cost at equal error, with
    /// rho = V1 / V0 and r = c32 / c64: the correction's sample costs c64 + c32.
    double gain(double rho, double r)
    {
        const double s = std::sqrt(r) + std::sqrt(rho * (1.0 + r));
        return 1.0 / (s * s);
    }
    /// The largest r whose gain is `wanted` (0 when there is none).
    double threshold(double rho, double wanted)
    {
        double lo = 0.0, hi = 1.0;
        for (int i = 0; i < 60; ++i)
        {
            const double mid = 0.5 * (lo + hi);
            (gain(rho, mid) >= wanted ? lo : hi) = mid;
        }
        return lo;
    }
    constexpr double kRatios[] = {1.0, 0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.25};

    void print_gain(const char *label, double v0, double v1)
    {
        const double rho = v1 / v0;
        std::printf("  %-34s %9.2e", label, rho);
        for (double r : kRatios)
            std::printf(" %5.2f", gain(rho, r));
        std::printf("   %.3f\n", threshold(rho, kGainWanted));
    }
    void print_gain_header()
    {
        std::printf("  %-34s %9s", "gain at r =", "V1/V0");
        for (double r : kRatios)
            std::printf(" %5.2f", r);
        std::printf("   r for %.1fx\n", kGainWanted);
    }

    struct Model
    {
        bool heston;
        Surface<double> g64;
        Surface<float> g32;
        explicit Model(bool h, double flat = 0.0)
            : heston(h), g64(flat), g32(flat) {}
        int factors() const { return heston ? 2 : 1; }
        PathEnd<double> path(const Steps &st, const double *z) const { return heston ? heston_path(st, z) : lv_path(g64, st, z); }
        PathEnd<float> path(const Steps &st, const float *z) const { return heston ? heston_path(st, z) : lv_path(g32, st, z); }
    };

    // ------------------------------------------------------------------- mc
    void print_correction(const char *variant, const std::array<Correction, kProducts> &c, const std::array<Moments, kProducts> &p)
    {
        for (int i = 0; i < kProducts; ++i)
        {
            const Correction &y = c[static_cast<std::size_t>(i)];
            std::printf("  %-4s %-19s mean %9.2e +- %.1e  var %9.2e  kurt %8.1e  V1 %9.2e +- %.0e  V1/V0 %8.1e", variant, kNames[i],
                        y.raw.mean(), y.raw.se(), y.raw.var(), y.raw.kurtosis(), y.v1(), y.v1_se(),
                        y.v1() / p[static_cast<std::size_t>(i)].var());
            if (i == Digital || i == UpOut)
                std::printf("  flips %.0f (%.1e), window %.2e +- %.0e, mean %.1e +- %.0e", y.flips, y.flips / y.raw.n, y.p.mean(),
                            y.p.se(), y.m1.mean(), y.m1.se());
            std::printf("\n");
        }
    }

    void run_mc(bool heston, int steps, long paths)
    {
        const Model m(heston);
        const Steps st(steps);
        Draws d(steps, m.factors(), false, 20261227);
        std::array<Moments, kProducts> p64;
        std::array<Correction, kProducts> cast, all;
        for (long i = 0; i < paths; ++i)
        {
            d.next();
            const auto a = m.path(st, d.z.data());
            const auto pa = payoffs(a, st);
            const auto b = m.path(st, d.cast.data()), c = m.path(st, d.all.data());
            for (std::size_t k = 0; k < kProducts; ++k)
                p64[k].add(pa[k]);
            add_all(cast, a, pa, b, payoffs_as_double(payoffs(b, st)));
            add_all(all, a, pa, c, payoffs_as_double(payoffs(c, st)));
        }
        std::printf("## mc %s, %d steps, %ld paths, Philox\n", heston ? ("heston, xi " + std::to_string(g_xi)).c_str() : "lv", steps, paths);
        for (int i = 0; i < kProducts; ++i)
        {
            const Moments &p = p64[static_cast<std::size_t>(i)];
            std::printf("  P64  %-19s %9.5f +- %.5f  V0 %.4g  kurt %.1f\n", kNames[i], p.mean(), p.se(), p.var(), p.kurtosis());
        }
        print_correction("z64", cast, p64);
        print_correction("all", all, p64);
        print_gain_header();
        for (std::size_t i = 0; i < kProducts; ++i)
            print_gain((std::string("all, ") + kNames[i]).c_str(), p64[i].var(), all[i].v1());
        std::printf("\n");
    }

    // ----------------------------------------------------------------- rqmc
    void run_rqmc(bool heston, int steps, int log2n)
    {
        constexpr int kRep = 32;
        const Model m(heston);
        const Steps st(steps);
        std::array<Moments, kProducts> p64;
        std::array<Correction, kProducts> cast, all;
        const int first = std::min(10, log2n);
        // [checkpoint][product]: the replicates' means of P64, of the two corrections
        std::vector<std::array<std::array<Moments, 3>, kProducts>> rep(static_cast<std::size_t>((log2n - first) / 2 + 1));
        for (int b = 0; b < kRep; ++b)
        {
            Draws d(steps, m.factors(), true, 7000u + static_cast<unsigned>(b));
            std::array<std::array<double, 3>, kProducts> s{};
            std::size_t cp = 0;
            for (long i = 1; i <= (1L << log2n); ++i)
            {
                d.next();
                const auto a = m.path(st, d.z.data());
                const auto pa = payoffs(a, st);
                const auto x = m.path(st, d.cast.data()), y = m.path(st, d.all.data());
                const auto px = payoffs_as_double(payoffs(x, st)), py = payoffs_as_double(payoffs(y, st));
                add_all(cast, a, pa, x, px);
                add_all(all, a, pa, y, py);
                for (std::size_t k = 0; k < kProducts; ++k)
                    p64[k].add(pa[k]), s[k][0] += pa[k], s[k][1] += pa[k] - px[k], s[k][2] += pa[k] - py[k];
                if (i == (1L << (first + 2 * static_cast<int>(cp))) && cp < rep.size())
                {
                    for (std::size_t k = 0; k < kProducts; ++k)
                        for (std::size_t j = 0; j < 3; ++j)
                            rep[cp][k][j].add(s[k][j] / static_cast<double>(i));
                    ++cp;
                }
            }
        }
        std::printf("## rqmc %s, %d steps, %d replicates (a variance over them: +-25 %%)\n", heston ? "heston" : "lv", steps, kRep);
        print_correction("z64", cast, p64);
        print_correction("all", all, p64);
        std::printf("  V0, V1 = N Var[replicate mean]; V1 used in the gain: the larger of the RQMC's and of E[Y^2] (V1 above)\n");
        print_gain_header();
        for (std::size_t k = 0; k < kProducts; ++k)
            for (std::size_t cp = 0; cp < rep.size(); ++cp)
            {
                const double n = std::ldexp(1.0, first + 2 * static_cast<int>(cp)), f = n * kRep / (kRep - 1.0);
                const double v0 = f * rep[cp][k][0].var(), vc = f * rep[cp][k][1].var(), va = f * rep[cp][k][2].var();
                std::printf("  %-19s N 2^%-2.0f mean %.5f +- %.5f V0 %9.3e (MC/RQMC %6.1f) V1 z64 %8.1e all %8.1e, E[Y^2] all %8.1e\n",
                            kNames[k], std::log2(n), rep[cp][k][0].mean(), std::sqrt(v0 / n / kRep), v0, p64[k].var() / v0, vc, va,
                            all[k].v1());
                print_gain((std::string(kNames[k]) + ", 2^" + std::to_string(first + 2 * static_cast<int>(cp))).c_str(), v0,
                           std::max(va, all[k].v1()));
            }
        std::printf("\n");
    }

    // --------------------------------------------------------------- levels
    enum Design
    {
        Plain,    // FP64 on every level
        PerLevel, // every level in FP32, a correction level each
        Global,   // every level in FP32, one correction at the finest
        Switch    // FP32 but for the finest level's fine path: P64_L - P32_{L-1}, no extra level
    };
    /// f(design, r) = the gain over Plain.
    template <class F>
    void print_designs(F f)
    {
        const char *names[] = {"", "per level", "global", "switch"};
        for (Design d : {PerLevel, Global, Switch})
        {
            std::printf("\n    %-11s", names[d]);
            for (double r : kRatios)
                std::printf(" %5.2f", f(d, r));
            double lo = 0.0, hi = 1.0;
            for (int i = 0; i < 50; ++i)
                (f(d, 0.5 * (lo + hi)) >= kGainWanted ? lo : hi) = 0.5 * (lo + hi);
            std::printf("   r for %.1fx: %.3f", kGainWanted, lo);
        }
        std::printf("\n");
    }

    // Level l's sample D_l = P_l - P_{l-1}; correction a level: D64_l - D32_l;
    // the global one: P64_L - P32_L. Work in steps: n_l (1.5 n_l for a pair).
    void run_levels(bool sobol, long paths)
    {
        const Model m(false);
        for (int first : {12, 252})
        {
            const int L = first == 12 ? 6 : 3, reps = sobol ? 32 : 1;
            std::printf("## levels, lv, %s, %ld paths a level%s, level 0 at %d steps, FP32 variant all\n", sobol ? "rqmc" : "mc", paths,
                        sobol ? " (32 replicates)" : "", first);
            std::printf("  V: %s; V corr: E[Y^2], the flips from the window (the RQMC's when larger)\n",
                        sobol ? "N Var[replicate mean]" : "sample variance");
            std::array<std::vector<double>, kProducts> vd, vc, vg, vx;
            for (int l = 0; l <= L; ++l)
            {
                const Steps f(first << l), c(std::max(1, f.n / 2));
                std::array<Correction, kProducts> cf, cc;
                std::array<Moments, kProducts> D, X, Drep, Yrep, Grep, Xrep;
                for (int b = 0; b < reps; ++b)
                {
                    Draws d(f.n, 1, sobol, 40u + 100u * static_cast<unsigned>(l) + static_cast<unsigned>(b));
                    std::vector<double> zc(static_cast<std::size_t>(c.n));
                    std::vector<float> zcf(zc.size());
                    std::array<std::array<double, 4>, kProducts> s{};
                    for (long i = 0; i < paths / reps; ++i)
                    {
                        d.next();
                        const auto a = m.path(f, d.z.data());
                        const auto af = m.path(f, d.all.data());
                        const auto pa = payoffs(a, f), pf = payoffs_as_double(payoffs(af, f));
                        std::array<double, kProducts> qa{}, qf{};
                        add_all(cf, a, pa, af, pf);
                        if (l > 0)
                        {
                            for (std::size_t k = 0; k < zc.size(); ++k)
                            {
                                zc[k] = (d.z[2 * k] + d.z[2 * k + 1]) * 0.70710678118654752440;
                                zcf[k] = (d.all[2 * k] + d.all[2 * k + 1]) * 0.70710678118654752440f;
                            }
                            const auto e = m.path(c, zc.data());
                            const auto ef = m.path(c, zcf.data());
                            qa = payoffs(e, c), qf = payoffs_as_double(payoffs(ef, c));
                            add_all(cc, e, qa, ef, qf);
                        }
                        for (std::size_t k = 0; k < kProducts; ++k)
                        {
                            const double x = pa[k] - qa[k], y = x - (pf[k] - qf[k]), g = pa[k] - pf[k];
                            const double mixed = pa[k] - qf[k]; // the fine path in FP64, the coarse in FP32
                            D[k].add(x), X[k].add(mixed);
                            s[k][0] += x, s[k][1] += y, s[k][2] += g, s[k][3] += mixed;
                        }
                    }
                    for (std::size_t k = 0; k < kProducts; ++k)
                    {
                        const double n = static_cast<double>(paths / reps);
                        Drep[k].add(s[k][0] / n), Yrep[k].add(s[k][1] / n), Grep[k].add(s[k][2] / n), Xrep[k].add(s[k][3] / n);
                    }
                }
                const double scale = sobol ? static_cast<double>(paths / reps) * reps / (reps - 1.0) : 0.0;
                for (std::size_t k = 0; k < kProducts; ++k)
                {
                    // Per level: twice the two grids' smooth parts (an upper bound of their difference's second
                    // moment) plus the flips on either grid, from the window.
                    const double both = 2.0 * (cf[k].noflip.s2 / cf[k].noflip.n + (l ? cc[k].noflip.s2 / cc[k].noflip.n : 0.0)) +
                                        cf[k].m2.mean() + (l ? cc[k].m2.mean() : 0.0);
                    const double mc_y = l ? both : cf[k].v1();
                    vd[k].push_back(sobol ? scale * Drep[k].var() : D[k].var());
                    vx[k].push_back(sobol ? scale * Xrep[k].var() : X[k].var());
                    vc[k].push_back(std::max(mc_y, scale * Yrep[k].var()));
                    vg[k].push_back(std::max(cf[k].v1(), scale * Grep[k].var()));
                }
            }
            for (std::size_t k = 0; k < kProducts; ++k)
            {
                if ((first == 252) != (k == UpOut))
                    continue;
                std::printf("  %-19s\n    V_l     ", kNames[k]);
                for (double v : vd[k])
                    std::printf(" %8.1e", v);
                std::printf("\n    V corr l");
                for (double v : vc[k])
                    std::printf(" %8.1e", v);
                std::printf("\n    ratio   ");
                for (std::size_t l = 0; l < vd[k].size(); ++l)
                    std::printf(" %8.1e", vc[k][l] / vd[k][l]);
                std::printf("\n    global correction at level %d: %.1e\n    gain at r =", L, vg[k].back());
                for (double r : kRatios)
                    std::printf(" %5.2f", r);
                std::printf("   (switch: V_L with the coarse path in FP32 %.6e, both in FP64 %.6e)", vx[k].back(), vd[k].back());
                const auto cost = [&](double r, Design design)
                {
                    double c = 0.0;
                    for (std::size_t l = 0; l < vd[k].size(); ++l)
                    {
                        const bool top = static_cast<int>(l) == L;
                        const double n = first << l, pair = l ? 1.5 : 1.0;
                        if (design == Switch && top)
                            c += std::sqrt(vx[k][l] * n * (1.0 + 0.5 * r));
                        else
                            c += std::sqrt(vd[k][l] * n * pair * (design == Plain ? 1.0 : r));
                        if (design == PerLevel)
                            c += std::sqrt(vc[k][l] * n * pair * (1.0 + r));
                        if (design == Global && top)
                            c += std::sqrt(vg[k][l] * n * (1.0 + r));
                    }
                    return c * c;
                };
                print_designs([&](Design d, double r)
                              { return cost(1.0, Plain) / cost(r, d); });
            }
        }
        std::printf("\n");
    }

    // ---------------------------------------------------------------- check
    void run_check()
    {
        constexpr unsigned kSeeds = 16;
        std::printf("## check\n");
        // 1. The double instance is the library's steps, to the bit.
        const Model lv(false), he(true);
        const Steps st(252);
        const qm::mc::GridView<double> g{kK, nK, kTg, nT, kSig};
        long differ_lv = 0, differ_he = 0;
        Draws d(st.n, 2, false, 5);
        for (int i = 0; i < 20000; ++i)
        {
            d.next();
            double S = kS0, H = kS0, v = kV0;
            qm::mc::GridHint hint;
            const qm::mc::HestonParamsT<double> hp{kV0, kKappa, kTheta, g_xi, kRho};
            const double sdt = std::sqrt(st.dt);
            for (int k = 0; k < st.n; ++k)
            {
                qm::mc::local_vol_step(g, kR, kQ, S, (k + 1) * st.dt, st.dt, d.z[static_cast<std::size_t>(k)], &hint);
                const double zs = d.z[static_cast<std::size_t>(2 * k)], zi = d.z[static_cast<std::size_t>(2 * k + 1)];
                const double vp = std::max(v, qm::mc::variance_floor()), sv = std::sqrt(vp);
                H *= std::exp(qm::mc::heston_log_return(kR, kQ, 0.0, 0.0, vp, sv, sdt, st.dt, zs));
                qm::mc::heston_variance_step(hp, v, vp, sv, sdt, st.dt, zs, zi);
            }
            differ_lv += S != lv.path(st, d.z.data()).S;
            differ_he += H != he.path(st, d.z.data()).S;
        }
        std::printf("  FP64 template against path_steps.hpp, 20000 paths x 252 steps: %ld local vol and %ld Heston paths differ\n", differ_lv,
                    differ_he);
        // 2. PPND7 from the word, and a float u.
        double worst_rel = 0.0, worst_tail = 0.0;
        for (std::uint64_t w = 0; w < (1ull << 32); w += 997)
        {
            const double a = normal64(static_cast<std::uint32_t>(w)), b = normal32(static_cast<std::uint32_t>(w));
            worst_rel = std::max(worst_rel, std::fabs(b / a - 1.0));
        }
        for (std::uint32_t w = 0; w < 100000; ++w)
            for (std::uint32_t x : {w, ~w})
                worst_tail = std::max(worst_tail, std::fabs(normal32(x) / normal64(x) - 1.0));
        long ones = 0;
        for (std::uint32_t w = 0; w < 100000; ++w)
            ones += static_cast<float>(qm::sobol_to_uniform(~w, 0u)) == 1.0f;
        std::printf("  Phi^-1 in FP32: largest relative error %.1e over the range, %.1e on the 100000 last words of each tail\n", worst_rel,
                    worst_tail);
        std::printf("  words whose u is 1 once cast to float (Phi^-1 infinite): %ld, i.e. %.1e a draw\n", ones,
                    static_cast<double>(ones) / 4294967296.0);
        // 3. Flat 20 % surface against Black-Scholes, both precisions, 16
        // seeds of 2^21 paths. chi2: the sum over the seeds of the squared
        // standardised gaps (16 degrees of freedom: 16 +- 5.7).
        const Model flat(false, 0.2);
        const Steps s12(12);
        const double d1 = (kR - kQ + 0.02) / 0.2, d2 = d1 - 0.2;
        const auto phi = [](double x)
        { return 0.5 * std::erfc(-x / std::sqrt(2.0)); };
        const double exact[2] = {100.0 * std::exp(-kQ) * phi(d1) - 100.0 * std::exp(-kR) * phi(d2), 100.0 * std::exp(-kR) * phi(d2)};
        std::array<std::array<Moments, 2>, 2> pooled;
        double chi[2][2] = {};
        for (unsigned seed = 1; seed <= kSeeds; ++seed)
        {
            Draws e(12, 1, false, seed);
            std::array<std::array<Moments, 2>, 2> one;
            for (long i = 0; i < (1L << 21); ++i)
            {
                e.next();
                const auto a = payoffs(flat.path(s12, e.z.data()), s12);
                const auto b = payoffs_as_double(payoffs(flat.path(s12, e.all.data()), s12));
                for (std::size_t k = 0; k < 2; ++k)
                    one[0][k].add(a[k]), one[1][k].add(b[k]), pooled[0][k].add(a[k]), pooled[1][k].add(b[k]);
            }
            for (std::size_t f = 0; f < 2; ++f)
                for (std::size_t k = 0; k < 2; ++k)
                    chi[f][k] += std::pow((one[f][k].mean() - exact[k]) / one[f][k].se(), 2);
        }
        for (std::size_t f = 0; f < 2; ++f)
            for (std::size_t k = 0; k < 2; ++k)
                std::printf("  flat 20 %%, %s %-8s %.5f +- %.5f, exact %.5f, gap %+.2f standard errors, chi2 %.1f / 16\n", f ? "FP32" : "FP64",
                            kNames[k], pooled[f][k].mean(), pooled[f][k].se(), exact[k],
                            (pooled[f][k].mean() - exact[k]) / pooled[f][k].se(), chi[f][k]);
        // 4. Two levels on unrelated draws against plain FP64 on others.
        const Steps s63(63);
        std::array<Moments, kProducts> low, corr, plain;
        double chi2[kProducts] = {};
        for (unsigned seed = 1; seed <= kSeeds; ++seed)
        {
            Draws x(63, 1, false, 100 + seed), y(63, 1, false, 200 + seed), z(63, 1, false, 300 + seed);
            std::array<Moments, kProducts> l1, c1, p1;
            for (long i = 0; i < (1L << 18); ++i)
            {
                x.next(), z.next();
                const auto a = payoffs_as_double(payoffs(lv.path(s63, x.all.data()), s63));
                const auto b = payoffs(lv.path(s63, z.z.data()), s63);
                for (std::size_t k = 0; k < kProducts; ++k)
                    l1[k].add(a[k]), p1[k].add(b[k]), low[k].add(a[k]), plain[k].add(b[k]);
                if (i % 16 == 0)
                {
                    y.next();
                    const auto p = payoffs(lv.path(s63, y.z.data()), s63);
                    const auto q = payoffs_as_double(payoffs(lv.path(s63, y.all.data()), s63));
                    for (std::size_t k = 0; k < kProducts; ++k)
                        c1[k].add(p[k] - q[k]), corr[k].add(p[k] - q[k]);
                }
            }
            for (std::size_t k = 0; k < kProducts; ++k)
                chi2[k] += std::pow((l1[k].mean() + c1[k].mean() - p1[k].mean()) / std::hypot(l1[k].se(), c1[k].se(), p1[k].se()), 2);
        }
        for (std::size_t k = 0; k < kProducts; ++k)
        {
            const double two = low[k].mean() + corr[k].mean(), se = std::hypot(low[k].se(), corr[k].se(), plain[k].se());
            std::printf("  63 steps, %-19s FP32 + correction %.5f, plain FP64 %.5f, gap %+.2f standard errors, chi2 %.1f / 16\n", kNames[k],
                        two, plain[k].mean(), (two - plain[k].mean()) / se, chi2[k]);
        }
        std::printf("\n");
    }

    // ----------------------------------------------------------------- time
    double cpu_seconds()
    {
        timespec t{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return static_cast<double>(t.tv_sec) + 1e-9 * static_cast<double>(t.tv_nsec);
    }

    /// e^x for |x| < 80, branchless: 2^k e^f, |f| <= ln 2 / 2, Taylor to
    /// degree 7 (float) or 13 (double), within a few ulp; it vectorises,
    /// which std::exp does not without -ffast-math.
    template <class Real>
    inline Real exp_poly(Real x)
    {
        using Int = std::conditional_t<sizeof(Real) == 4, std::int32_t, std::int64_t>;
        constexpr bool f32 = sizeof(Real) == 4;
        constexpr Real magic = f32 ? Real(12582912.0) : Real(6755399441055744.0); // 1.5 2^23, 1.5 2^52
        constexpr int mant = f32 ? 23 : 52, bias = f32 ? 127 : 1023;
        const Real y = x * Real(1.4426950408889634074) + magic, k = y - magic;
        const Real f = (x - k * (f32 ? Real(0.693359375) : Real(6.93147180369123816490e-01))) -
                       k * (f32 ? Real(-2.12194440e-4) : Real(1.90821492927058770002e-10));
        Real p = f32 ? Real(1.0 / 5040) : Real(1.0 / 6227020800.0);
        if constexpr (!f32)
            for (double c : {1.0 / 479001600, 1.0 / 39916800, 1.0 / 3628800, 1.0 / 362880, 1.0 / 40320, 1.0 / 5040})
                p = p * f + Real(c);
        for (double c : {1.0 / 720, 1.0 / 120, 1.0 / 24, 1.0 / 6, 0.5, 1.0, 1.0})
            p = p * f + static_cast<Real>(c);
        const Int e = std::bit_cast<Int>(y) - std::bit_cast<Int>(magic);
        return p * std::bit_cast<Real>(static_cast<Int>((e + bias) << mant));
    }

    /// lv_path on kLanes paths at once, loops over the lanes only: the
    /// compiler vectorises them. z is step-major. Returns the spots at T.
    constexpr int kLanes = 128;
    template <class Real>
    [[gnu::noinline]] void lv_lanes(const Surface<Real> &g, const Steps &st, const Real *z, Real *S)
    {
        // Each cell's Hermite cubic in u for the 5 nodes' values at the
        // step's time, a table of 4 coefficients a cell, read by a gather.
        const Real dt = static_cast<Real>(st.dt), sdt = static_cast<Real>(std::sqrt(st.dt));
        const Real mu = (static_cast<Real>(kR) - static_cast<Real>(kQ)) * dt;
        using Int = std::conditional_t<sizeof(Real) == 4, std::int32_t, std::int64_t>;
        Real ih[nK - 1];
        for (int i = 0; i + 1 < nK; ++i)
            ih[i] = Real(1) / (g.K[i + 1] - g.K[i]);
        for (int l = 0; l < kLanes; ++l)
            S[l] = static_cast<Real>(kS0);
        for (int k = 0; k < st.n; ++k)
        {
            const Real t = std::clamp(static_cast<Real>((k + 1) * st.dt), g.T[0], g.T[nT - 1]);
            const int j1 = upper_node(g.T, nT, t), j0 = j1 - 1;
            const Real wT = (t - g.T[j0]) / (g.T[j1] - g.T[j0]);
            Real y[nK], m[nK], c[4 * (nK - 1)];
            for (int i = 0; i < nK; ++i)
                y[i] = (Real(1) - wT) * g.v[i * nT + j0] + wT * g.v[i * nT + j1];
            for (int i = 0; i < nK; ++i)
                m[i] = g.slope[3 * i] * y[std::max(i - 1, 0)] + g.slope[3 * i + 1] * y[i] + g.slope[3 * i + 2] * y[std::min(i + 1, nK - 1)];
            for (int i = 0; i + 1 < nK; ++i)
            {
                const Real h = g.K[i + 1] - g.K[i], dy = y[i + 1] - y[i];
                c[4 * i] = y[i], c[4 * i + 1] = h * m[i];
                c[4 * i + 2] = Real(3) * dy - h * (Real(2) * m[i] + m[i + 1]);
                c[4 * i + 3] = h * (m[i] + m[i + 1]) - Real(2) * dy;
            }
            const Real *zk = z + static_cast<std::ptrdiff_t>(k) * kLanes;
            const Real K0 = g.K[0], K1 = g.K[1], K2 = g.K[2], K3 = g.K[3], K4 = g.K[4];
#pragma GCC ivdep
            for (int l = 0; l < kLanes; ++l)
            {
                const Real s0 = S[l] < K0 ? K0 : S[l], s = s0 > K4 ? K4 : s0;
                const Int i = static_cast<Int>(K1 < s) + static_cast<Int>(K2 < s) + static_cast<Int>(K3 < s);
                const Real u = (s - g.K[i]) * ih[i];
                const Real v = ((c[4 * i + 3] * u + c[4 * i + 2]) * u + c[4 * i + 1]) * u + c[4 * i];
                const Real sig = v < Real(1e-6) ? Real(1e-6) : v;
                S[l] *= exp_poly<Real>(mu - Real(0.5) * sig * sig * dt + sig * sdt * zk[l]);
            }
        }
    }

    double g_sink = 0.0; // keeps the timed results alive

    /// Best of 9 passes of f(), in ns per unit.
    template <class F>
    double best_ns(double units, F f)
    {
        double best = 1e300;
        for (int i = 0; i < 9; ++i)
        {
            const double t0 = cpu_seconds();
            f();
            best = std::min(best, cpu_seconds() - t0);
        }
        return best / units * 1e9;
    }

    template <class Real>
    std::array<double, 5> times()
    {
        const Steps st(252);
        constexpr int kPaths = 16 * kLanes;
        const Surface<Real> g;
        std::vector<std::uint32_t> words(static_cast<std::size_t>(kPaths) * 504);
        for (std::size_t i = 0; i < words.size(); ++i)
            words[i] = static_cast<std::uint32_t>(qm::philox_uniform(3, i, 0) * 4294967296.0);
        std::vector<Real> z(words.size()), S(kLanes);
        std::array<double, 5> t{};
        t[0] = best_ns(static_cast<double>(words.size()), [&]
                       {
            for (std::size_t i = 0; i < words.size(); ++i)
                z[i] = sizeof(Real) == 4 ? static_cast<Real>(normal32(words[i])) : static_cast<Real>(normal64(words[i])); });
        const double units = static_cast<double>(kPaths) * st.n;
        t[1] = best_ns(units, [&]
                       {
            for (int p = 0; p < kPaths; ++p)
                g_sink += static_cast<double>(lv_path(g, st, z.data() + static_cast<std::ptrdiff_t>(p) * st.n).S); });
        t[2] = best_ns(units, [&]
                       {
            for (int p = 0; p < kPaths; ++p)
                g_sink += static_cast<double>(heston_path(st, z.data() + static_cast<std::ptrdiff_t>(p) * 2 * st.n).S); });
        t[3] = best_ns(units, [&]
                       {
            for (int p = 0; p < kPaths; p += kLanes)
            {
                lv_lanes(g, st, z.data() + static_cast<std::ptrdiff_t>(p) * st.n, S.data());
                g_sink += static_cast<double>(S[0]);
            } });
        // the lanes against the scalar path: largest relative gap
        std::vector<Real> one(static_cast<std::size_t>(st.n));
        lv_lanes(g, st, z.data(), S.data());
        for (int l = 0; l < kLanes; ++l)
        {
            for (int k = 0; k < st.n; ++k)
                one[static_cast<std::size_t>(k)] = z[static_cast<std::size_t>(k * kLanes + l)];
            const double a = static_cast<double>(lv_path(g, st, one.data()).S);
            t[4] = std::max(t[4], std::fabs(static_cast<double>(S[static_cast<std::size_t>(l)]) / a - 1.0));
        }
        return t;
    }

    void run_time()
    {
        const auto a = times<double>();
        const auto b = times<float>();
        std::printf("## time, CPU ONLY (says nothing of a GPU), ns, best of 9, one thread\n");
        const char *names[] = {"Phi^-1, scalar, a draw", "local vol step, scalar", "Heston step, scalar", "local vol step, 128 lanes"};
        for (std::size_t i = 0; i < 4; ++i)
            std::printf("  %-26s FP64 %6.2f  FP32 %6.2f  r = %.2f\n", names[i], a[i], b[i], b[i] / a[i]);
        std::printf("  local vol, scalar, draw and step: r = %.2f\n", (b[0] + b[1]) / (a[0] + a[1]));
        std::printf("  lanes against scalar, largest relative gap of S_T: FP64 %.1e, FP32 %.1e (sink %g)\n\n", a[4], b[4], g_sink);
    }

    // ------------------------------------------------------------------ sum
    void run_sum()
    {
        std::printf("## sum: FP32 one-step paths, their payoffs added in FP32 and in FP64\n");
        const Model m(false);
        const Steps st(1);
        Draws d(1, 1, false, 9);
        float c = 0.0f, g = 0.0f, one = 0.0f;
        double c64 = 0.0, g64 = 0.0, one64 = 0.0;
        for (long i = 1; i <= (1L << 27); ++i)
        {
            d.next();
            const auto p = payoffs(m.path(st, d.all.data()), st);
            c += p[Call], g += p[Digital], one += p[Digital] > 0.0f ? 1.0f : 0.0f;
            c64 += static_cast<double>(p[Call]), g64 += static_cast<double>(p[Digital]), one64 += p[Digital] > 0.0f ? 1.0 : 0.0;
            if (std::has_single_bit(static_cast<std::uint64_t>(i)) && i >= (1L << 15) && std::countr_zero(static_cast<std::uint64_t>(i)) % 3 == 0)
            {
                const double n = static_cast<double>(i);
                std::printf("  2^%-2d paths: relative error of the FP32 sum: call %8.1e, digital %8.1e, hit count %8.1e; MC error of the call %.1e\n",
                            std::countr_zero(static_cast<std::uint64_t>(i)), static_cast<double>(c) / c64 - 1.0,
                            static_cast<double>(g) / g64 - 1.0, static_cast<double>(one) / one64 - 1.0, 1.5 / std::sqrt(n));
            }
        }
        std::printf("\n");
    }

    // ---------------------------------------------------------------- floor
    void run_floor()
    {
        std::printf("## floor: gain N0 / (N0 r + N1 (1 + r)) when the correction level has N1 paths whatever its variance\n  N1/N0 ");
        for (double r : kRatios)
            std::printf(" %5.2f", r);
        std::printf("   r for %.1fx\n", kGainWanted);
        for (double f : {0.0, 0.01, 0.03, 0.05, 0.1, 0.2, 0.3})
        {
            std::printf("  %5.2f ", f);
            for (double r : kRatios)
                std::printf(" %5.2f", 1.0 / (r + f * (1.0 + r)));
            std::printf("   %.3f\n", (1.0 / kGainWanted - f) / (1.0 + f));
        }
        std::printf("  Multilevel, every level (corrections included) at the same number of points, the minimum\n");
        for (int L : {3, 6})
        {
            std::printf("    levels 0..%d, r =", L);
            for (double r : kRatios)
                std::printf(" %5.2f", r);
            print_designs([L](Design d, double r)
                          {
                double plain = 0.0, c = 0.0;
                for (int l = 0; l <= L; ++l)
                {
                    const double n = std::ldexp(1.0, l), pair = l ? 1.5 * n : n;
                    plain += pair;
                    c += d == Switch && l == L ? n * (1.0 + 0.5 * r) : pair * r;
                    c += d == PerLevel ? pair * (1.0 + r) : (d == Global && l == L ? n * (1.0 + r) : 0.0);
                }
                return plain / c; });
        }
        std::printf("\n");
    }
} // namespace

int main(int argc, char **argv)
{
    const std::string what = argc > 1 ? argv[1] : "";
    const std::string model = argc > 2 ? argv[2] : "lv";
    const bool heston = model == "heston";
    if (const char *xi = std::getenv("QM_FP32_XI"))
        g_xi = std::atof(xi);
    if (what == "check")
        run_check();
    else if (what == "mc" && argc > 4)
        run_mc(heston, std::atoi(argv[3]), std::atol(argv[4]));
    else if (what == "rqmc" && argc > 4)
        run_rqmc(heston, std::atoi(argv[3]), std::atoi(argv[4]));
    else if (what == "levels" && argc > 3)
        run_levels(model == "rqmc", std::atol(argv[3]));
    else if (what == "time")
        run_time();
    else if (what == "sum")
        run_sum();
    else if (what == "floor")
        run_floor();
    else
    {
        std::fprintf(stderr, "usage: %s check | mc <lv|heston> <steps> <paths> | rqmc <lv|heston> <steps> <log2 N> |\n"
                             "       levels <mc|rqmc> <paths> | time | sum | floor\n",
                     argv[0]);
        return 1;
    }
    return 0;
}
