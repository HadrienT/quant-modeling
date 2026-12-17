// Issue #505 (batch 16): the QE step's bias on Europeans and on realised
// variance, by Monte Carlo and by a deterministic backward recursion.
//
//   qm_heston_qe_505_b16 rec   <case> <steps/yr> <eq|cal> <n_z> <n_v> [refinement]
//   qm_heston_qe_505_b16 rvmc  <case> <steps/yr> <eq|cal> <log2 paths> <threads>
//   qm_heston_qe_505_b16 euro  <case> <T> <steps/yr> <log2 paths> <threads>
//   qm_heston_qe_505_b16 script <case> <steps/yr> <paths> <seed>
//
// Cases: BJSV (Broadie-Jain 2008's SV parameters, the pinned test's kSV),
// BK (v0 0.0194, kappa 1.15, theta 0.0348, xi 0.39, rho -0.64: the set #505's
// body and batch 15's benches used), SPY (the 2026-12-04 fit). Schedules:
// eq, twelve equal months; cal, the variance_swap_1m_1y template's dates.
// rec: E[sum of squared log-returns] of the QE step without noise (grid
// uniform in sqrt(V), z_v by the trapezoid, the Gaussian part analytically).
// rvmc / euro: BatesSimModel without jumps (Sobol, 16 replicates, Brownian
// bridge, seed 7), against the exact discrete strike / COS. script: the
// pinned test's route (price_by_script, CPU), its npv / (notional df scale).
// Output lines are CSV.
#include "library_product.hpp"
#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "variance_swap_oracle.hpp"

#include <array>
#include <cmath>
#include <map>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#ifdef QM_QE505_SHADOW
namespace quantModeling::mc
{
    int qe505_variant = 0;
    double qe505_delta_max = 0.5;
    // Heston's conditional kappa2, kappa3 of ln S'/S given V: a + b V, from
    // the Riccati equations' u-expansion integrated by RK4; cached per dt
    // (parameters and L fixed in a run of the bench).
    void qe505_exact_moments(double k, double th, double xi, double rho, double L, double dt, double &al2,
                             double &be2, double &al3, double &be3)
    {
        thread_local std::map<double, std::array<double, 4>> cache;
        const auto it = cache.find(dt);
        if (it != cache.end())
        {
            al2 = it->second[0];
            be2 = it->second[1];
            al3 = it->second[2];
            be3 = it->second[3];
            return;
        }
        auto f = [&](const std::array<double, 6> &y)
        {
            const double b1 = y[0], b2 = y[1], b3 = y[2];
            return std::array<double, 6>{-0.5 * L * L - k * b1,
                                         0.5 * L * L + rho * xi * L * b1 - k * b2 + 0.5 * xi * xi * b1 * b1,
                                         rho * xi * L * b2 - k * b3 + xi * xi * b1 * b2,
                                         k * th * b1,
                                         k * th * b2,
                                         k * th * b3};
        };
        std::array<double, 6> y{};
        const int N = 2000;
        const double h = dt / N;
        for (int i = 0; i < N; ++i)
        {
            auto k1 = f(y), y2 = y;
            for (int j = 0; j < 6; ++j)
                y2[j] = y[j] + 0.5 * h * k1[j];
            auto k2 = f(y2);
            for (int j = 0; j < 6; ++j)
                y2[j] = y[j] + 0.5 * h * k2[j];
            auto k3 = f(y2);
            for (int j = 0; j < 6; ++j)
                y2[j] = y[j] + h * k3[j];
            auto k4 = f(y2);
            for (int j = 0; j < 6; ++j)
                y[j] += h / 6.0 * (k1[j] + 2 * k2[j] + 2 * k3[j] + k4[j]);
        }
        al2 = 2.0 * y[4];
        be2 = 2.0 * y[1];
        al3 = 6.0 * y[5];
        be3 = 6.0 * y[2];
        cache[dt] = {al2, be2, al3, be3};
    }
} // namespace quantModeling::mc
#endif

using namespace quantModeling;

namespace
{
    struct Case
    {
        double S, r, q, v0, k, th, xi, rho, vmax;
    };
    Case case_of(const std::string &c)
    {
        if (c == "BJSV")
            return {100.0, 0.0319, 0.0, 0.1011 * 0.1011, 6.21, 0.019, 0.31, -0.70, 0.3};
        if (c == "BK")
            return {100.0, 0.0319, 0.0, 0.0194, 1.15, 0.0348, 0.39, -0.64, 0.6};
        if (c == "SPY")
            return {728.0800170898438, 0.05049033159208217, 0.012297670565033815, 0.04060732078531336,
                    4.025486144774295, 0.05394477227831586, 1.5690999866189679, -0.74603855455912,
                    2.0};
        std::fprintf(stderr, "unknown case %s\n", c.c_str());
        std::exit(2);
    }

    std::vector<double> schedule(const std::string &s)
    {
        if (s == "eq")
        {
            std::vector<double> t;
            for (int i = 1; i <= 12; ++i)
                t.push_back(i / 12.0);
            return t;
        }
        const auto c = library_test::rendered("variance_swap_1m_1y");
        auto t = library_test::event_times(c.script, c.valuation);
        t.erase(t.begin());
        return t;
    }

    struct Euro final : ISimulatableProduct<Real>
    {
        std::vector<double> K;
        double S0;
        TimeLine tl_;
        std::vector<SampleDef> dl_;
        std::vector<std::string> lab_;
        Euro(std::vector<double> k, double s0, double T)
            : K(std::move(k)), S0(s0), tl_{T}, dl_(1)
        {
            for (double x : K)
                lab_.push_back(std::to_string(x));
        }
        const TimeLine &timeline() const override { return tl_; }
        const std::vector<SampleDef> &defline() const override { return dl_; }
        const std::vector<std::string> &payoff_labels() const override { return lab_; }
        std::size_t n_underlyings() const override { return 1; }
        struct St : PayoffState
        {
        };
        std::unique_ptr<PayoffState> make_payoff_state() const override { return std::make_unique<St>(); }
        void payoffs(const Scenario<Real> &p, std::vector<Real> &out) const override
        {
            out.resize(K.size());
            const double S = p[0].spots[0];
            for (std::size_t i = 0; i < K.size(); ++i)
            {
                const double k = K[i] * S0;
                out[i] = (K[i] < 1.0 ? std::max(k - S, 0.0) : std::max(S - k, 0.0)) / p[0].numeraire;
            }
        }
    };

    struct RV final : ISimulatableProduct<Real>
    {
        double S0;
        TimeLine tl_;
        std::vector<SampleDef> dl_;
        std::vector<std::string> lab_{"rv"};
        RV(double s0, std::vector<double> t)
            : S0(s0), tl_(std::move(t)), dl_(tl_.size()) {}
        const TimeLine &timeline() const override { return tl_; }
        const std::vector<SampleDef> &defline() const override { return dl_; }
        const std::vector<std::string> &payoff_labels() const override { return lab_; }
        std::size_t n_underlyings() const override { return 1; }
        struct St : PayoffState
        {
        };
        std::unique_ptr<PayoffState> make_payoff_state() const override { return std::make_unique<St>(); }
        void payoffs(const Scenario<Real> &p, std::vector<Real> &out) const override
        {
            double prev = S0, s = 0;
            for (std::size_t i = 0; i < tl_.size(); ++i)
            {
                const double x = std::log(p[i].spots[0] / prev);
                s += x * x;
                prev = p[i].spots[0];
            }
            out.assign(1, s);
        }
    };

    PricingSettings settings_of(int lp, int th)
    {
        PricingSettings s;
        s.mc_paths = 1 << lp;
        s.mc_seed = 7;
        s.mc_threads = th;
        s.mc_rqmc_batches = 16;
        s.mc_brownian_bridge = true;
        s.mc_sampler = SamplerKind::Sobol;
        return s;
    }

    /// E[sum of squared log-returns] over `times` of the QE step at max_dt,
    /// by backward recursion on a grid uniform in sqrt(V).
    double recursion(const Case &c, const std::vector<double> &times, double max_dt, int NZ, int NV, int refine)
    {
        const mc::HestonParamsT<double> hp{c.v0, c.k, c.th, c.xi, c.rho};
        const double sq = std::sqrt(c.vmax);
        auto interp = [&](const std::vector<double> &f, double v)
        {
            const double u = std::sqrt(std::max(v, 0.0)) / sq * (NV - 1);
            int i = static_cast<int>(u);
            if (i >= NV - 1)
                i = NV - 2;
            const double w = u - i;
            return f[i] * (1 - w) + f[i + 1] * w;
        };
        std::vector<double> grid(NV);
        for (int i = 0; i < NV; ++i)
        {
            const double s = sq * i / (NV - 1);
            grid[i] = s * s;
        }
        std::vector<double> zz(NZ + 1), ww(NZ + 1);
        double W = 0;
        for (int i = 0; i <= NZ; ++i)
        {
            zz[i] = -10 + 20.0 * i / NZ;
            ww[i] = std::exp(-0.5 * zz[i] * zz[i]) * ((i == 0 || i == NZ) ? 0.5 : 1);
            W += ww[i];
        }
        for (auto &x : ww)
            x /= W;
        std::vector<double> M(NV * (NZ + 1)), S2(M.size()), VN(M.size());
        std::vector<double> h(NV, 0), qq(NV, 0), R(NV, 0), h2(NV), q2(NV), R2(NV);
        for (int j = static_cast<int>(times.size()) - 1; j >= 0; --j)
        {
            const double gap = times[j] - (j == 0 ? 0.0 : times[j - 1]);
            const int n = (gap > max_dt ? static_cast<int>(std::ceil(gap / max_dt)) : 1) * refine;
            const double dt = gap / n;
            for (int g = 0; g < NV; ++g)
                for (int i = 0; i <= NZ; ++i)
                {
                    double v = grid[g], m, sd;
                    mc::qe_variance_step(hp, 1.0, c.r, c.q, v, dt, zz[i], m, sd);
                    const int idx = g * (NZ + 1) + i;
                    M[idx] = m;
                    S2[idx] = sd * sd;
                    VN[idx] = v;
                }
            for (int s = 0; s < n; ++s)
            {
                for (int g = 0; g < NV; ++g)
                {
                    double a = 0, b = 0, cR = 0;
                    for (int i = 0; i <= NZ; ++i)
                    {
                        const int idx = g * (NZ + 1) + i;
                        const double vn = VN[idx], m = M[idx];
                        const double hn = interp(h, vn);
                        a += ww[i] * (m + hn);
                        b += ww[i] * (m * m + S2[idx] + 2 * m * hn + interp(qq, vn));
                        cR += ww[i] * interp(R, vn);
                    }
                    h2[g] = a;
                    q2[g] = b;
                    R2[g] = cR;
                }
                h.swap(h2);
                qq.swap(q2);
                R.swap(R2);
            }
            for (int g = 0; g < NV; ++g)
            {
                R[g] += qq[g];
                h[g] = 0;
                qq[g] = 0;
            }
        }
        return interp(R, c.v0);
    }
} // namespace

int main(int argc, char **argv)
{
    if (argc < 3)
        return 2;
#ifdef QM_QE505_SHADOW
    if (const char *e = std::getenv("QE505_VARIANT"))
        mc::qe505_variant = std::atoi(e);
    if (const char *e = std::getenv("QE505_DMAX"))
        mc::qe505_delta_max = std::atof(e);
    std::fprintf(stderr, "variant %d dmax %g\n", mc::qe505_variant, mc::qe505_delta_max);
#endif
    const std::string mode = argv[1], cs = argv[2];
    const Case c = case_of(cs);
    if (mode == "rec")
    {
        const double n = std::atof(argv[3]);
        const auto t = schedule(argv[4]);
        const int refine = argc > 7 ? std::atoi(argv[7]) : 1; // the script route's halved steps: 2
        const double v = recursion(c, t, 1.0 / n, std::atoi(argv[5]), std::atoi(argv[6]), refine);
        const double ex = test_support::heston_sum_squared_returns({c.v0, c.k, c.th, c.xi, c.rho}, t, c.r, c.q);
        std::printf("rec,%s,%g,%s,x%d,%.12g,%.12g,%+.4e\n", cs.c_str(), n, argv[4], refine, v, ex, v - ex);
        return 0;
    }
    if (mode == "rvmc")
    {
        const double n = std::atof(argv[3]);
        const auto t = schedule(argv[4]);
        ThreadPool pool;
        const int th = std::atoi(argv[6]);
        pool.start(th - 1);
        BatesSimModel<Real> m(c.S, c.r, c.q, c.v0, c.k, c.th, c.xi, c.rho, 0.0, 0.0, 0.0, 1.0 / n);
        m.set_variance_scheme(mc::VarianceScheme::QE);
        RV p(c.S, t);
        const auto res = simulate<Real>(p, m, settings_of(std::atoi(argv[5]), th), &pool);
        const double ex = test_support::heston_sum_squared_returns({c.v0, c.k, c.th, c.xi, c.rho}, t, c.r, c.q);
        std::printf("rvmc,%s,%g,%s,%.12g,%+.4e,%.4e\n", cs.c_str(), n, argv[4], ex, res.values[0] - ex,
                    res.std_errors[0]);
        return 0;
    }
    if (mode == "euro")
    {
        const double T = std::atof(argv[3]), n = std::atof(argv[4]);
        ThreadPool pool;
        const int th = std::atoi(argv[6]);
        pool.start(th - 1);
        BatesSimModel<Real> m(c.S, c.r, c.q, c.v0, c.k, c.th, c.xi, c.rho, 0.0, 0.0, 0.0, 1.0 / n);
        m.set_variance_scheme(mc::VarianceScheme::QE);
        const std::vector<double> K{0.8, 0.9, 1.0, 1.1, 1.2, 1.3, 1.4};
        Euro e(K, c.S, T);
        const auto res = simulate<Real>(e, m, settings_of(std::atoi(argv[5]), th), &pool);
        const double df = std::exp(-c.r * T), F = c.S * std::exp((c.r - c.q) * T);
        for (std::size_t i = 0; i < K.size(); ++i)
        {
            const double ex =
                heston_cos_price(F, K[i] * c.S, T, df, HestonParams{c.v0, c.k, c.th, c.xi, c.rho}, K[i] >= 1.0);
            std::printf("euro,%s,%g,%g,%g,%.12g,%.6e,%.6e\n", cs.c_str(), T, n, K[i], ex, res.values[i] - ex,
                        res.std_errors[i]);
        }
        return 0;
    }
    if (mode == "script")
    {
        const double n = std::atof(argv[3]);
        const auto tc = library_test::rendered("variance_swap_1m_1y");
        const auto t = schedule("cal");
        scripting::ScriptModelSpec m;
        m.model = "heston";
        m.spot = c.S;
        m.rate = c.r;
        m.dividend = c.q;
        m.heston = HestonParams{c.v0, c.k, c.th, c.xi, c.rho};
        m.max_dt = 1.0 / n;
        m.variance_scheme = mc::VarianceScheme::QE;
        PricingSettings s;
        s.mc_paths = std::atoi(argv[4]);
        s.mc_seed = std::atoi(argv[5]);
        s.mc_device = ComputeDevice::Cpu;
        const auto res = price_by_script(library_test::route(tc, m), s, false);
        const double ex = test_support::heston_sum_squared_returns({c.v0, c.k, c.th, c.xi, c.rho}, t, c.r, c.q);
        const double unit = 10000.0 * std::exp(-c.r * t.back()) * 252.0 / static_cast<double>(t.size());
        std::printf("script,%s,%g,cal,%.12g,%+.4e,%.4e\n", cs.c_str(), n, ex, res.npv / unit + 0.04 * 10000.0 / unit * std::exp(-c.r * t.back()) - ex,
                    res.mc_std_error / unit);
        for (double x : t)
            std::fprintf(stderr, "%.6f ", x);
        std::fprintf(stderr, "\n");
        return 0;
    }
    return 2;
}
