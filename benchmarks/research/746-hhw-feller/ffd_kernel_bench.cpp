// Cost of candidate E's inner loop in C++ (a stand-alone timing, not the
// library): for n_u values of u, Nt Crank-Nicolson steps of the complex
// tridiagonal system in v (M + 1 nodes), with the coefficients rebuilt at
// every step as fourier_fd.py does (Heston control C_c(tau) in closed form,
// one complex exp per u and step), and the boundary rows eliminated to keep
// the system tridiagonal. Prints ns per (u, node, step) and the time of one
// maturity at the prototype's settings.
//
//   g++ -O3 -march=native -std=c++20 ffd_kernel_bench.cpp -o /tmp/ffd && /tmp/ffd
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <vector>

using cd = std::complex<double>;

static double run(int n_u, int M, int Nt)
{
    const double kappa = 0.5, theta = 0.04, xi = 1.0, rho = -0.9, rsr = -0.5, rvr = 0.5, a = 0.08, sr = 0.09,
                 T = 10.0, vmax = 8.0;
    std::vector<double> v(M + 1), sv(M + 1);
    for (int j = 0; j <= M; ++j)
    {
        const double x = double(j) / M;
        v[j] = vmax * x * x * x * x;
        sv[j] = std::sqrt(v[j]);
    }
    std::vector<double> l1(M + 1), c1(M + 1), u1(M + 1), l2(M + 1), c2(M + 1), u2(M + 1);
    for (int j = 1; j < M; ++j)
    {
        const double hm = v[j] - v[j - 1], hp = v[j + 1] - v[j];
        l1[j] = -hp / (hm * (hm + hp));
        c1[j] = (hp - hm) / (hm * hp);
        u1[j] = hm / (hp * (hm + hp));
        l2[j] = 2 / (hm * (hm + hp));
        c2[j] = -2 / (hm * hp);
        u2[j] = 2 / (hp * (hm + hp));
    }
    std::vector<cd> h(M + 1), lo(M + 1), di(M + 1), up(M + 1), rhs(M + 1), cp(M + 1), dp(M + 1);
    double sink = 0.0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int k = 0; k < n_u; ++k)
    {
        const double u = 0.1 * (k + 1);
        const cd iu(0.0, u), q = 0.5 * iu * (iu - 1.0);
        const cd beta = kappa - rho * xi * iu, d = std::sqrt(beta * beta + xi * xi * (u * u + iu)),
                 g = (beta - d) / (beta + d);
        std::fill(h.begin(), h.end(), cd(1.0));
        for (int n = 0; n < Nt; ++n)
        {
            const double ta = T * std::pow(double(n) / Nt, 2), tb = T * std::pow(double(n + 1) / Nt, 2);
            const double tau = 0.5 * (ta + tb), dt = tb - ta;
            const double s = sr * (1 - std::exp(-a * tau)) / a;
            const cd e = std::exp(-d * tau);
            const cd C = (beta - d) / (xi * xi) * (1.0 - e) / (1.0 - g * e);
            const cd potc = s * (rvr * xi * (iu - 1.0) * C + iu * (iu - 1.0) * rsr);
            for (int j = 1; j < M; ++j)
            {
                const cd drift = kappa * theta - kappa * v[j] - rvr * xi * s * sv[j] +
                                 iu * xi * (rho * v[j] + rvr * s * sv[j]) + xi * xi * v[j] * C;
                const double diff = 0.5 * xi * xi * v[j];
                const cd pot = potc * sv[j];
                lo[j] = -0.5 * dt * (drift * l1[j] + diff * l2[j]);
                di[j] = 1.0 - 0.5 * dt * (drift * c1[j] + diff * c2[j] + pot);
                up[j] = -0.5 * dt * (drift * u1[j] + diff * u2[j]);
                rhs[j] = h[j] + (h[j] - di[j] * h[j]) - lo[j] * h[j - 1] - up[j] * h[j + 1] + (1.0 - di[j]) * 0.0;
            }
            // boundaries (first order here: the cost is the interior's)
            di[0] = 1.0 + 0.5 * dt * kappa * theta / (v[1] - v[0]);
            up[0] = -0.5 * dt * kappa * theta / (v[1] - v[0]);
            rhs[0] = h[0];
            lo[M] = 0.0;
            di[M] = 1.0;
            rhs[M] = h[M];
            cp[0] = up[0] / di[0];
            dp[0] = rhs[0] / di[0];
            for (int j = 1; j <= M; ++j)
            {
                const cd m = di[j] - lo[j] * cp[j - 1];
                cp[j] = up[j] / m;
                dp[j] = (rhs[j] - lo[j] * dp[j - 1]) / m;
            }
            h[M] = dp[M];
            for (int j = M - 1; j >= 0; --j)
                h[j] = dp[j] - cp[j] * h[j + 1];
        }
        sink += std::real(h[M / 10]);
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (sink == 12345.678)
        std::printf("%g\n", sink);
    return secs;
}

int main()
{
    for (const auto [M, Nt] : {std::pair{50, 20}, std::pair{100, 20}, std::pair{100, 40}})
    {
        const int n_u = 64;
        double best = 1e30;
        for (int trial = 0; trial < 7; ++trial)
            best = std::min(best, run(n_u, M, Nt));
        std::printf("M %3d Nt %3d: %.1f ns per (u, node, step), %d u: %.3f ms per maturity\n", M, Nt,
                    1e9 * best / (double(n_u) * (M + 1) * Nt), n_u, 1e3 * best);
    }
    std::printf("Richardson M 50 + 100 at Nt 20 on 64 u = the sum of the first two lines\n");
}
