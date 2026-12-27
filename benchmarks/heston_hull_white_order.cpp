// The Heston-Hull-White step's weak order by coupled levels (issue #722):
// each level's price is Rao-Blackwellised given the variance's draws
// (HestonHullWhiteSimModel::conditional_option), the coarse draw is the
// normalised sum of two fine ones, and four differences of known mean
// serve as control variates (the conditional deflated spot and discount
// factor, whose means are S0 and P(0, T) on every grid; V_T, whose mean QE
// matches; Andersen's trapezoid of the integrated variance, whose mean is
// the trapezoid of the exact mean).
//
//     build/qm_heston_hull_white_order rho_sv rho_sr rho_vr xi [log2 paths=20]
//         [threads=8] [coarsest dt=0.3125] [levels=3] [seed=1] [strike=100]
//         [kappa=0.5] [put=1]
//
// BENCHOP-SLV problem 3 (v0 = theta = 0.04, kappa = 0.5, T = 10, Vasicek
// a = 0.08, b = 0.10, sigma = 0.09, r0 = 0.10, here Hull-White fitted to
// its curve), the correlations and xi as given. One line per level: the
// coarse price, the coarse minus fine difference and its standard error,
// plain and with the control variates.

#include "quantModeling/models/hybrid/heston_hull_white_sim_model.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <thread>
#include <vector>

using namespace quantModeling;

namespace
{
    double vasicek_zcb(double a, double b, double sigma, double r0, double T)
    {
        const double B = (1.0 - std::exp(-a * T)) / a;
        const double lnA = (b - sigma * sigma / (2.0 * a * a)) * (B - T) - sigma * sigma * B * B / (4.0 * a);
        return std::exp(lnA - B * r0);
    }

    constexpr int kCv = 4;

    /// Running sums of the difference d and the controls y.
    struct Sums
    {
        double n = 0.0, coarse = 0.0, coarse2 = 0.0, d = 0.0, dd = 0.0;
        std::array<double, kCv> y{}, dy{};
        std::array<std::array<double, kCv>, kCv> yy{};
        void add(const Sums &o)
        {
            n += o.n, coarse += o.coarse, coarse2 += o.coarse2, d += o.d, dd += o.dd;
            for (int i = 0; i < kCv; ++i)
            {
                y[i] += o.y[i], dy[i] += o.dy[i];
                for (int j = 0; j < kCv; ++j)
                    yy[i][j] += o.yy[i][j];
            }
        }
    };

    /// The regression coefficients: a x = b, a the controls' covariance
    /// (positive semi-definite), by elimination without pivoting; a control
    /// whose variance left is nil (constant, or a combination of the
    /// others: the discount factor's when rho_{v,r} = 0) gets 0.
    std::array<double, kCv> solve(std::array<std::array<double, kCv>, kCv> a, std::array<double, kCv> b)
    {
        const auto diag = a;
        std::array<bool, kCv> used{};
        for (int k = 0; k < kCv; ++k)
        {
            used[k] = diag[k][k] > 1e-24 && a[k][k] > 1e-10 * diag[k][k]; // sd > 1e-12
            if (!used[k])
                continue;
            for (int r = k + 1; r < kCv; ++r)
            {
                const double f = a[r][k] / a[k][k];
                for (int j = k; j < kCv; ++j)
                    a[r][j] -= f * a[k][j];
                b[r] -= f * b[k];
            }
        }
        std::array<double, kCv> x{};
        for (int k = kCv - 1; k >= 0; --k)
        {
            if (!used[k])
                continue;
            double s = b[k];
            for (int j = k + 1; j < kCv; ++j)
                s -= a[k][j] * x[j];
            x[k] = s / a[k][k];
        }
        return x;
    }
} // namespace

int main(int argc, char **argv)
{
    if (argc < 5)
    {
        std::fprintf(stderr, "usage: %s rho_sv rho_sr rho_vr xi [log2 paths] [threads] [dt0] [levels] [seed] [K] "
                             "[kappa] [put]\n",
                     argv[0]);
        return 1;
    }
    const double rsv = std::atof(argv[1]), rsr = std::atof(argv[2]), rvr = std::atof(argv[3]), xi = std::atof(argv[4]);
    const int lg = argc > 5 ? std::atoi(argv[5]) : 20;
    const int nth = argc > 6 ? std::atoi(argv[6]) : 8;
    const double dt0 = argc > 7 ? std::atof(argv[7]) : 0.3125;
    const int levels = argc > 8 ? std::atoi(argv[8]) : 3;
    const unsigned seed = argc > 9 ? static_cast<unsigned>(std::atoi(argv[9])) : 1u;
    const double K = argc > 10 ? std::atof(argv[10]) : 100.0;
    const double kappa = argc > 11 ? std::atof(argv[11]) : 0.5;
    const bool put = argc > 12 ? std::atoi(argv[12]) != 0 : true;
    const double T = 10.0;
    std::vector<double> ct, cd;
    for (int i = 1; i <= 80; ++i)
        ct.push_back(0.25 * i), cd.push_back(vasicek_zcb(0.08, 0.10, 0.09, 0.10, 0.25 * i));
    const DiscountCurve curve(ct, cd, CurveExtrapolation::FlatForward);
    mc::HestonParamsT<double> h{};
    h.v0 = 0.04;
    h.kappa = kappa;
    h.theta = 0.04;
    h.xi = xi;
    h.rho = rsv;
    const auto make = [&](double dt)
    {
        HestonHullWhiteSimModel m(100.0, 0.0, h, HullWhiteCurveModel(0.08, 0.09, curve),
                                  HestonHullWhiteCorrelations{rsv, rsr, rvr}, dt);
        m.init({T}, std::vector<SampleDef>(1));
        return m;
    };
    // E[trapezoid of int v] on a grid: the trapezoid of the exact mean.
    const auto mean_trapezoid = [&](const TimeLine &grid)
    {
        const auto m = [&](double t)
        { return h.theta + (h.v0 - h.theta) * std::exp(-h.kappa * t); };
        double s = 0.0, prev = 0.0;
        for (const double t : grid)
            s += 0.5 * (m(prev) + m(t)) * (t - prev), prev = t;
        return s;
    };
    std::printf("# rho_sv %g rho_sr %g rho_vr %g xi %g kappa %g, %s K = %g, 2^%d paths, seed %u\n", rsv, rsr, rvr, xi,
                kappa, put ? "put" : "call", K, lg, seed);
    std::printf("# dt_coarse  coarse price (se)  coarse-fine plain (se)  coarse-fine with controls (se)  seconds\n");
    const long long n = 1LL << lg;
    for (int l = 0; l < levels; ++l)
    {
        const auto t0 = std::chrono::steady_clock::now();
        const double dtc = dt0 / std::pow(2.0, l), dtf = 0.5 * dtc;
        const HestonHullWhiteSimModel coarse = make(dtc), fine = make(dtf);
        const std::size_t nc = coarse.sim_timeline().size(), nf = fine.sim_timeline().size();
        if (nf != 2 * nc)
        {
            std::fprintf(stderr, "the fine grid is not the coarse one halved (%zu, %zu steps)\n", nc, nf);
            return 1;
        }
        const double known_trap = mean_trapezoid(fine.sim_timeline()) - mean_trapezoid(coarse.sim_timeline());
        std::vector<Sums> sums(static_cast<std::size_t>(nth));
        std::vector<std::thread> pool;
        for (int t = 0; t < nth; ++t)
            pool.emplace_back(
                [&, t]
                {
                    std::vector<double> zf(nf), zc(nc);
                    std::mt19937_64 rng(seed * 1000003ULL + static_cast<unsigned long long>(t) * 7919ULL +
                                        static_cast<unsigned long long>(l) * 104729ULL);
                    std::normal_distribution<double> N;
                    Sums &s = sums[static_cast<std::size_t>(t)];
                    for (long long p = 0; p < n / nth; ++p)
                    {
                        for (double &z : zf)
                            z = N(rng);
                        for (std::size_t k = 0; k < nc; ++k)
                            zc[k] = (zf[2 * k] + zf[2 * k + 1]) * M_SQRT1_2;
                        const auto lf = fine.conditional_terminal_law(zf), lc = coarse.conditional_terminal_law(zc);
                        const double vf = fine.conditional_option(lf, K, !put),
                                     vc = coarse.conditional_option(lc, K, !put);
                        const std::array<double, kCv> y{
                            std::exp(lf.mean_y + 0.5 * lf.var_y) - std::exp(lc.mean_y + 0.5 * lc.var_y),
                            lf.discount * std::exp(lf.mean_z + 0.5 * lf.var_z) -
                                lc.discount * std::exp(lc.mean_z + 0.5 * lc.var_z),
                            lf.variance - lc.variance, lf.integrated_variance - lc.integrated_variance - known_trap};
                        const double d = vc - vf;
                        s.n += 1.0, s.coarse += vc, s.coarse2 += vc * vc, s.d += d, s.dd += d * d;
                        for (int i = 0; i < kCv; ++i)
                        {
                            s.y[i] += y[i], s.dy[i] += d * y[i];
                            for (int j = 0; j < kCv; ++j)
                                s.yy[i][j] += y[i] * y[j];
                        }
                    }
                });
        for (auto &th : pool)
            th.join();
        Sums tot;
        for (const Sums &s : sums)
            tot.add(s);
        const double m = tot.n, md = tot.d / m, vd = tot.dd / m - md * md;
        std::array<std::array<double, kCv>, kCv> cyy{};
        std::array<double, kCv> cdy{}, my{};
        for (int i = 0; i < kCv; ++i)
            my[i] = tot.y[i] / m;
        for (int i = 0; i < kCv; ++i)
        {
            cdy[i] = tot.dy[i] / m - md * my[i];
            for (int j = 0; j < kCv; ++j)
                cyy[i][j] = tot.yy[i][j] / m - my[i] * my[j];
        }
        const auto b = solve(cyy, cdy);
        double mcv = md, vcv = vd;
        for (int i = 0; i < kCv; ++i)
            mcv -= b[i] * my[i], vcv -= b[i] * cdy[i];
        const double mc = tot.coarse / m, vc = tot.coarse2 / m - mc * mc;
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::printf("%9.6f  %.5f (%.5f)  %+.6f (%.6f)  %+.6f (%.6f)  %.1f\n", dtc, mc, std::sqrt(vc / m), md,
                    std::sqrt(vd / m), mcv, std::sqrt(std::max(vcv, 0.0) / m), sec);
        std::fflush(stdout);
    }
    return 0;
}
