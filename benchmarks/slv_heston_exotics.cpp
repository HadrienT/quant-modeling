// SLV calibrated to a Heston surface must be Heston (issue #432, lot 5).
//
// The local vol is Dupire's on exact Heston prices (COS, r = q = 0), and the
// SLV takes the same Heston parameters: by Gyongy, sigma_loc^2(K, t) =
// E[v_t | S_t = K], so the true leverage is 1 everywhere and every product,
// path-dependent or not, must price as Heston does. The vanilla repricing
// bench (slv_repricing.cpp) cannot see the dynamics; this one can.
//
// The reference is the same SLVSimModel with its leverage set to 1, on the
// same draws and the same step: the scheme's own bias cancels, and what is
// left is the calibration's (particles, estimator, regularisation, the
// leverage's time lag). The difference's standard error comes from `seeds`
// independent runs.
//
//     build-cuda/qm_slv_heston_exotics [case=cui|spy] [key=value...]
//
// case=cui   Cui, del Bano Rollin & Germano (2017)'s Heston, the cui2017
//            golden's market: v0 0.08, kappa 3, theta 0.1, xi 0.25, rho -0.8
//            (Feller ratio 9.6).
// case=spy   SPY's production fit of 2026-12-04 (slv_spy_2026-12-04.txt):
//            v0 0.0406, kappa 4.03, theta 0.0539, xi 1.569, rho -0.746
//            (Feller ratio 0.18), the regime production runs in.
//
// Keys (defaults in brackets): paths [262144] a seed, seeds [8], particles
// [50000], cseed [1] (the calibration's particles), max_dt [1/504] (the calibration's step, also the pricing's),
// tau [the default], cdevice [gpu] (cpu or gpu), scheme [qe] (the pricing's
// variance scheme, euler or qe), threads [16], calibrator [particles] (pde:
// the forward Fokker-Planck PDE of WP 33 P4, pde_steps [80] a year).
//
// Products, s0 = 100, one year, daily fixings:
//   call        European call, K = 100
//   uo-call     up-and-out call, K = 100, H = 130, daily
//   di-put      down-and-in put, K = 100, H = 80, daily
//   fwd-start   forward-start call (S_1 / S_0.5 - 1)+
//   cliquet     sum of 12 monthly returns, each floored at 0 and capped at 2 %

#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "../tests/support/heston_dupire.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    constexpr Real kS0 = 100.0;
    constexpr int kDays = 252;

    struct Exotics final : ISimulatableProduct<Real>
    {
        TimeLine tl_;
        std::vector<SampleDef> dl_;
        std::vector<std::string> labels_{"call", "uo-call", "di-put", "fwd-start", "cliquet"};
        Exotics()
            : dl_(kDays)
        {
            for (int d = 1; d <= kDays; ++d)
                tl_.push_back(static_cast<Time>(d) / kDays);
        }
        const TimeLine &timeline() const override { return tl_; }
        const std::vector<SampleDef> &defline() const override { return dl_; }
        const std::vector<std::string> &payoff_labels() const override { return labels_; }
        std::size_t n_underlyings() const override { return 1; }
        void payoffs(const Scenario<Real> &p, std::vector<Real> &out) const override
        {
            Real hi = kS0, lo = kS0, cliquet = 0.0, prev_month = kS0;
            for (int d = 0; d < kDays; ++d)
            {
                const Real S = p[static_cast<std::size_t>(d)].spots[0];
                hi = std::max(hi, S);
                lo = std::min(lo, S);
                if ((d + 1) % 21 == 0) // the end of each of the 12 months
                {
                    cliquet += std::clamp(S / prev_month - 1.0, 0.0, 0.02);
                    prev_month = S;
                }
            }
            const Real ST = p.back().spots[0], S_half = p[kDays / 2 - 1].spots[0], N = p.back().numeraire;
            out.assign(5, 0.0);
            out[0] = std::max(ST - kS0, 0.0) / N;
            out[1] = (hi < 130.0 ? std::max(ST - kS0, 0.0) : 0.0) / N;
            out[2] = (lo <= 80.0 ? std::max(kS0 - ST, 0.0) : 0.0) / N;
            out[3] = kS0 * std::max(ST / S_half - 1.0, 0.0) / N;
            out[4] = kS0 * cliquet / N;
        }
    };

    std::map<std::string, std::string> parse(int argc, char **argv)
    {
        std::map<std::string, std::string> kv{{"case", "cui"}, {"paths", "262144"}, {"seeds", "8"}, {"particles", "50000"}, {"cseed", "1"}, {"max_dt", "0.001984126984126984"}, {"tau", ""}, {"cdevice", "gpu"}, {"scheme", "qe"}, {"threads", "16"}, {"calibrator", "particles"}, {"pde_steps", "80"}};
        for (int a = 1; a < argc; ++a)
        {
            const std::string s = argv[a];
            const auto eq = s.find('=');
            if (eq == std::string::npos || !kv.count(s.substr(0, eq)))
            {
                std::fprintf(stderr, "unknown argument %s\n", s.c_str());
                std::exit(2);
            }
            kv[s.substr(0, eq)] = s.substr(eq + 1);
        }
        return kv;
    }
} // namespace

int main(int argc, char **argv)
{
    auto kv = parse(argc, argv);
    HestonParams h;
    if (kv["case"] == "cui")
        h = HestonParams{0.08, 3.0, 0.1, 0.25, -0.8};
    else if (kv["case"] == "spy")
        h = HestonParams{0.04060732078531336, 4.025486144774295, 0.05394477227831586, 1.5690999866189679,
                         -0.74603855455912};
    else
    {
        std::fprintf(stderr, "case=%s: cui or spy\n", kv["case"].c_str());
        return 2;
    }

    std::vector<Real> K_grid, T_grid;
    for (int i = 0; i < 100; ++i)
        K_grid.push_back(kS0 * std::exp(-0.9 + 1.5 * static_cast<Real>(i) / 99.0));
    for (Real t : {0.02, 0.03, 0.05, 0.075, 0.1, 0.15, 0.2, 0.25, 0.35, 0.5, 0.65, 0.8, 1.0, 1.1})
        T_grid.push_back(t);
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<Real> sigma_loc = test_support::heston_local_vol(h, kS0, K_grid, T_grid);
    const auto t1 = std::chrono::steady_clock::now();

    SLVCalibrationSettings cal;
    cal.n_particles = std::stoul(kv["particles"]);
    cal.max_dt = std::stod(kv["max_dt"]);
    cal.seed = std::stoull(kv["cseed"]);
    cal.threads = std::stoul(kv["threads"]);
    if (!kv["tau"].empty())
        cal.tikhonov_tau = std::stod(kv["tau"]);
    cal.device = kv["cdevice"] == "gpu" ? SLVCalibrationDevice::gpu : SLVCalibrationDevice::cpu;
    SLVPdeCalibrationSettings pde_cal;
    pde_cal.steps_per_year = std::stod(kv["pde_steps"]);
    const bool by_pde = kv["calibrator"] == "pde";
    if (by_pde)
        std::printf("calibrator: the forward PDE (#456), %g steps a year\n", pde_cal.steps_per_year);
    const SLVLeverageGrid g = by_pde ? calibrate_slv_leverage_pde(kS0, 0.0, 0.0, h, K_grid, T_grid, sigma_loc, pde_cal)
                                     : calibrate_slv_leverage(kS0, 0.0, 0.0, h, K_grid, T_grid, sigma_loc, cal);
    const auto t2 = std::chrono::steady_clock::now();
    std::printf("case %s: v0 %.4f kappa %.3f theta %.4f xi %.3f rho %.3f, Feller %.2f\n", kv["case"].c_str(), h.v0,
                h.kappa, h.theta, h.xi, h.rho, 2.0 * h.kappa * h.theta / (h.xi * h.xi));
    std::printf("Dupire on COS %.2f s, leverage %.2f s%s (%zu particles, step %.5f, tau %.2f), clamped mass %.2e\n",
                std::chrono::duration<double>(t1 - t0).count(), std::chrono::duration<double>(t2 - t1).count(),
                g.on_gpu ? " (GPU)" : "", cal.n_particles, cal.max_dt, cal.tikhonov_tau, g.clamped_mass);

    // The leverage against 1 where the paths are: |ln K / s0| within two
    // standard deviations of the log-spot at t (sqrt of the mean variance).
    std::printf("\nleverage - 1 where the paths are (|ln K/s0| <= 2 sd):\n");
    const std::size_t nT = g.T_grid.size();
    for (const auto &[a, b] : std::vector<std::pair<Real, Real>>{{0.0, 0.1}, {0.1, 0.25}, {0.25, 0.5}, {0.5, 1.0}})
    {
        Real worst = 0.0, sum2 = 0.0, sum = 0.0;
        int n = 0;
        for (std::size_t j = 0; j < nT; ++j)
        {
            const Real t = g.T_grid[j];
            if (t <= a || t > b)
                continue;
            const Real sd = std::sqrt(std::max(h.theta + (h.v0 - h.theta) * (1.0 - std::exp(-h.kappa * t)) /
                                                             (h.kappa * t),
                                               1e-4) *
                                      t);
            for (std::size_t i = 0; i < g.K_grid.size(); ++i)
                if (std::abs(std::log(g.K_grid[i] / kS0)) <= 2.0 * sd)
                {
                    const Real e = g.leverage[i * nT + j] - 1.0;
                    worst = std::max(worst, std::abs(e));
                    sum += e;
                    sum2 += e * e;
                    ++n;
                }
        }
        if (n)
            std::printf("  t in (%.2f, %.2f]: mean %+.4f  rms %.4f  worst %.4f  (%d cells)\n", a, b, sum / n,
                        std::sqrt(sum2 / n), worst, n);
    }

    // SLV against the same model with leverage 1, seed by seed.
    const Exotics product;
    const std::vector<Real> ones(g.leverage.size(), 1.0);
    const auto scheme = kv["scheme"] == "qe" ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler;
    ThreadPool pool;
    pool.start(static_cast<std::size_t>(std::max(1, std::stoi(kv["threads"]) - 1)));
    const int seeds = std::stoi(kv["seeds"]);
    const std::size_t nP = product.payoff_labels().size();
    std::vector<std::vector<Real>> slv_v(nP), ref_v(nP);
    for (int s = 0; s < seeds; ++s)
    {
        PricingSettings ps;
        ps.mc_paths = std::stoi(kv["paths"]);
        ps.mc_seed = 1000 + s;
        SLVSimModel<Real> slv{kS0, 0.0, 0.0, h.v0, h.kappa, h.theta, h.xi, h.rho, g.K_grid, g.T_grid, g.leverage,
                              cal.max_dt};
        SLVSimModel<Real> ref{kS0, 0.0, 0.0, h.v0, h.kappa, h.theta, h.xi, h.rho, g.K_grid, g.T_grid, ones,
                              cal.max_dt};
        slv.set_variance_scheme(scheme);
        ref.set_variance_scheme(scheme);
        const SimulationMCResult a = simulate(product, slv, ps, &pool), b = simulate(product, ref, ps, &pool);
        for (std::size_t k = 0; k < nP; ++k)
        {
            slv_v[k].push_back(a.values[k]);
            ref_v[k].push_back(b.values[k]);
        }
    }
    const auto t3 = std::chrono::steady_clock::now();
    std::printf("\npricing: %d seeds x %s paths, step %.5f, %s, %.1f s\n", seeds, kv["paths"].c_str(), cal.max_dt,
                kv["scheme"].c_str(), std::chrono::duration<double>(t3 - t2).count());
    std::printf("%-10s %11s %11s %11s %9s %8s %7s\n", "product", "Heston", "SLV", "SLV-Heston", "se", "rel %",
                "z");
    for (std::size_t k = 0; k < nP; ++k)
    {
        Real m_ref = 0.0, m_slv = 0.0, m_d = 0.0, s2 = 0.0;
        for (int s = 0; s < seeds; ++s)
        {
            m_ref += ref_v[k][s] / seeds;
            m_slv += slv_v[k][s] / seeds;
            m_d += (slv_v[k][s] - ref_v[k][s]) / seeds;
        }
        for (int s = 0; s < seeds; ++s)
        {
            const Real d = slv_v[k][s] - ref_v[k][s] - m_d;
            s2 += d * d;
        }
        const Real se = seeds > 1 ? std::sqrt(s2 / (seeds - 1) / seeds) : 0.0;
        std::printf("%-10s %11.5f %11.5f %+11.5f %9.5f %+8.3f %+7.1f\n", product.payoff_labels()[k].c_str(), m_ref,
                    m_slv, m_d, se, 100.0 * m_d / m_ref, se > 0 ? m_d / se : 0.0);
    }
    return 0;
}
