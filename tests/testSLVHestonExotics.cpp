#include <gtest/gtest.h>

#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "support/heston_dupire.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// #432 lot 5: an SLV calibrated to a Heston surface is Heston. The local vol
// is Dupire's on exact Heston prices (COS) and the SLV takes the same Heston:
// by Gyongy the true leverage is 1, so the calibrated one must stay near 1
// where the paths are, and path-dependent products -- which the vanilla
// repricing cannot see -- must price as the same model with leverage 1, on
// the same draws and step (benchmarks/slv_heston_exotics.cpp measures it at
// production size).

namespace quantModeling
{
    namespace
    {
        constexpr Real kS0 = 100.0;
        constexpr int kWeeks = 52;
        /// The production step (stochastic_vol.SLV_STEPS_PER_YEAR), for the
        /// particles and the pricing alike. At 1/126 and 20 000 particles
        /// the up-and-out sat 0.8 to 1.7 % under Heston on every seed (1/252:
        /// 0.5 to 1.2 %): the leverage absorbs the Euler particles' step
        /// error, which the QE price run does not make. Not the product's
        /// regime, so not this test's.
        constexpr Real kStep = 1.0 / 504;

        /// Weekly fixings over a year: a call, an up-and-out call (H = 130)
        /// and a forward-start call struck at week 26.
        struct WeeklyExotics final : ISimulatableProduct<Real>
        {
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"call", "uo-call", "fwd-start"};
            WeeklyExotics()
                : dl_(kWeeks)
            {
                for (int w = 1; w <= kWeeks; ++w)
                    tl_.push_back(static_cast<Time>(w) / kWeeks);
            }
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<Real> &p, std::vector<Real> &out) const override
            {
                Real hi = kS0;
                for (const auto &s : p)
                    hi = std::max(hi, s.spots[0]);
                const Real ST = p.back().spots[0], S_half = p[kWeeks / 2 - 1].spots[0], N = p.back().numeraire;
                out.assign(3, 0.0);
                out[0] = std::max(ST - kS0, 0.0) / N;
                out[1] = (hi < 130.0 ? std::max(ST - kS0, 0.0) : 0.0) / N;
                out[2] = kS0 * std::max(ST / S_half - 1.0, 0.0) / N;
            }
        };

        /// SPY's production Heston of 2026-12-04 (Feller ratio 0.18), the
        /// regime the site calibrates in.
        const HestonParams kSpy{0.04060732078531336, 4.025486144774295, 0.05394477227831586, 1.5690999866189679,
                                -0.74603855455912};

        struct HestonWorld
        {
            std::vector<Real> K_grid, T_grid, sigma_loc;
            HestonWorld()
            {
                for (int i = 0; i < 80; ++i)
                    K_grid.push_back(kS0 * std::exp(-0.9 + 1.5 * static_cast<Real>(i) / 79.0));
                for (Real t : {0.02, 0.05, 0.1, 0.2, 0.35, 0.5, 0.75, 1.0, 1.1})
                    T_grid.push_back(t);
                sigma_loc = test_support::heston_local_vol(kSpy, kS0, K_grid, T_grid);
            }
            SLVLeverageGrid calibrate(std::uint64_t seed) const
            {
                SLVCalibrationSettings s;
                s.n_particles = 50000;
                s.max_dt = kStep;
                s.threads = 4;
                s.seed = seed;
                return calibrate_slv_leverage(kS0, 0.0, 0.0, kSpy, K_grid, T_grid, sigma_loc, s);
            }
        };

        /// The rms of leverage - 1 over the cells within two standard
        /// deviations of the log-spot, for t in (a, b].
        Real leverage_rms(const SLVLeverageGrid &g, Real a, Real b)
        {
            const std::size_t nT = g.T_grid.size();
            Real sum2 = 0.0;
            int n = 0;
            for (std::size_t j = 0; j < nT; ++j)
            {
                const Real t = g.T_grid[j];
                if (t <= a || t > b)
                    continue;
                const Real mean_v = kSpy.theta + (kSpy.v0 - kSpy.theta) * (1.0 - std::exp(-kSpy.kappa * t)) /
                                                     (kSpy.kappa * t);
                const Real sd = std::sqrt(mean_v * t);
                for (std::size_t i = 0; i < g.K_grid.size(); ++i)
                    if (std::abs(std::log(g.K_grid[i] / kS0)) <= 2.0 * sd)
                    {
                        const Real e = g.leverage[i * nT + j] - 1.0;
                        sum2 += e * e;
                        ++n;
                    }
            }
            return n ? std::sqrt(sum2 / n) : 0.0;
        }

        /// The products under the calibrated leverage and under leverage 1,
        /// QE as the site prices SLV, on the same draws.
        std::pair<std::vector<Real>, std::vector<Real>> price_both(const SLVLeverageGrid &g)
        {
            const WeeklyExotics product;
            const std::vector<Real> ones(g.leverage.size(), 1.0);
            SLVSimModel<Real> slv{kS0, 0.0, 0.0, kSpy.v0, kSpy.kappa, kSpy.theta, kSpy.xi, kSpy.rho,
                                  g.K_grid, g.T_grid, g.leverage, kStep};
            SLVSimModel<Real> ref{kS0, 0.0, 0.0, kSpy.v0, kSpy.kappa, kSpy.theta, kSpy.xi, kSpy.rho,
                                  g.K_grid, g.T_grid, ones, kStep};
            slv.set_variance_scheme(mc::VarianceScheme::QE);
            ref.set_variance_scheme(mc::VarianceScheme::QE);
            PricingSettings ps;
            ps.mc_paths = 1 << 16;
            ps.mc_seed = 3;
            return {simulate(product, slv, ps).values, simulate(product, ref, ps).values};
        }
    } // namespace

    TEST(SLVHestonExotics, TheLeverageOfAHestonSurfaceIsOneAndItsExoticsAreHestons)
    {
        const HestonWorld w;
        const SLVLeverageGrid g = w.calibrate(1);
        EXPECT_EQ(g.clamped_mass, 0.0);
        // Measured over calibration seeds 1 to 4: rms 0.016 to 0.032 in each
        // band (the kink of a put/call switch in the Dupire stencils, fixed
        // in support/heston_dupire.hpp, gave 0.33 before 0.1 year).
        for (const auto &[a, b] : {std::pair{0.0, 0.1}, std::pair{0.1, 0.5}, std::pair{0.5, 1.0}})
            EXPECT_LT(leverage_rms(g, a, b), 0.05) << "t in (" << a << ", " << b << "]";

        // Over seeds 1 to 4, SLV against Heston: call -0.06 to +0.47 %,
        // up-and-out -0.12 to -0.42 %, forward-start +0.05 to +0.68 %. The
        // spread is the particles' (50 000): the ATM call moves 0.5 %, some 9
        // implied-vol bp, from one calibration seed to the next.
        const auto [slv, ref] = price_both(g);
        const WeeklyExotics product;
        for (std::size_t k = 0; k < slv.size(); ++k)
            EXPECT_NEAR(slv[k] / ref[k], 1.0, 0.015) << product.payoff_labels()[k] << ": SLV " << slv[k]
                                                     << ", Heston " << ref[k];
    }

} // namespace quantModeling
