#include <gtest/gtest.h>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/utils/stats.hpp"

#include <cmath>
#include <span>
#include <vector>

// issue #37's SLV item: Heston dynamics (already in C++, BatesSimModel at
// lambda=0) combined with Dupire's local-vol exactness (already in C++,
// LocalVolSimModel / market/slv_calibration.hpp's particle method).

namespace quantModeling
{
    namespace
    {
        using aad::Number;
        using aad::Tape;

        struct TapeSwitch
        {
            Tape *saved = Number::tape;
            explicit TapeSwitch(Tape &t) { Number::tape = &t; }
            ~TapeSwitch() { Number::tape = saved; }
        };

        template <class T>
        struct EuroCallT final : ISimulatableProduct<T>
        {
            Real K;
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"price"};

            EuroCallT(Real k, Real maturity)
                : K(k), tl_{maturity}, dl_(1) {}
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<T> &p, std::vector<T> &out) const override
            {
                using std::max;
                out.assign(1, max(p[0].spots[0] - K, 0.0) / p[0].numeraire);
            }
        };

        template <class T>
        struct DeflatedSpotT final : ISimulatableProduct<T>
        {
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"price"};

            explicit DeflatedSpotT(Real maturity)
                : tl_{maturity}, dl_(1) {}
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<T> &p, std::vector<T> &out) const override
            {
                out.assign(1, p[0].spots[0] / p[0].numeraire);
            }
        };

        Real bs_call(Real S0, Real K, Real r, Real q, Real vol, Real Tm)
        {
            const Real sd = vol * std::sqrt(Tm);
            const Real d1 = (std::log(S0 / K) + (r - q + 0.5 * vol * vol) * Tm) / sd;
            const Real d2 = d1 - sd;
            return S0 * std::exp(-q * Tm) * norm_cdf(d1) - K * std::exp(-r * Tm) * norm_cdf(d2);
        }
    } // namespace

    TEST(SLVSimModel, RejectsNonPositiveKappa)
    {
        std::vector<Real> K{80, 100, 120}, Tg{0.5, 1.0}, lev(6, 1.0);
        EXPECT_THROW((SLVSimModel<Real>{100.0, 0.03, 0.0, 0.04, 0.0, 0.04, 0.5, -0.5, K, Tg, lev}),
                     InvalidInput);
    }

    TEST(SLVSimModel, RejectsRhoOutOfRange)
    {
        std::vector<Real> K{80, 100, 120}, Tg{0.5, 1.0}, lev(6, 1.0);
        EXPECT_THROW((SLVSimModel<Real>{100.0, 0.03, 0.0, 0.04, 1.5, 0.04, 0.5, -1.5, K, Tg, lev}),
                     InvalidInput);
    }

    TEST(SLVSimModel, RejectsLeverageSizeMismatch)
    {
        std::vector<Real> K{80, 100, 120}, Tg{0.5, 1.0}, lev(5, 1.0); // needs 6
        EXPECT_THROW((SLVSimModel<Real>{100.0, 0.03, 0.0, 0.04, 1.5, 0.04, 0.5, -0.5, K, Tg, lev}),
                     InvalidInput);
    }

    // ── the core promise of SLV calibration: target a *flat* local-vol
    // surface (Black-Scholes) under genuinely stochastic Heston dynamics.
    // The theoretical leverage L(S,t) = flat_vol / sqrt(E[v_t|S_t=S]) is
    // itself far from flat (Heston's own smile varies with S) -- so this
    // exercises real calibration work, not a degenerate no-op -- yet the
    // *priced* option, if the particle method got E[v|S] right, must land
    // on the closed-form Black-Scholes price, regardless of which
    // reasonable Heston parameters were used underneath. This is the test
    // that actually proves the leverage function does what it claims ──────

    // Grid resolution here is not arbitrary: nearest-strike bucketing's own
    // bias shrinks with it, measured directly rather than assumed --
    // nK=5 biased one strike by ~6 std errors, nK=15 by ~3, nK=25 (used
    // below) keeps every strike within ~2. This is the bucketing method's
    // known bias-variance tradeoff (a coarser bucket averages E[v|S] over a
    // wider, less accurate window, regardless of how many particles fill
    // it), not noise that a fixed particle count would eventually wash out
    // -- exactly why a real desk's SLV calibration grid is this fine or
    // finer in practice.
    TEST(SLVSimModel, CalibratedToFlatVolReproducesBlackScholes)
    {
        const Real s0 = 100.0, r = 0.03, q = 0.01, flat_vol = 0.2;
        const HestonParams heston{/*v0=*/0.03, /*kappa=*/1.5, /*theta=*/0.04,
                                  /*xi=*/0.4, /*rho=*/-0.6};

        std::vector<Real> K_grid;
        for (int i = 0; i < 25; ++i)
            K_grid.push_back(50.0 + static_cast<Real>(i) * (200.0 - 50.0) / 24.0);
        const std::vector<Real> T_grid{0.1, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0};
        const std::vector<Real> sigma_loc(K_grid.size() * T_grid.size(), flat_vol);

        SLVCalibrationSettings settings;
        settings.n_particles = 150000;
        settings.seed = 7;
        settings.max_dt = 1.0 / 100;
        const SLVLeverageGrid grid =
            calibrate_slv_leverage(s0, r, q, heston, K_grid, T_grid, sigma_loc, settings);
        // A flat 20 % surface is within reach of this Heston almost
        // everywhere the particles go.
        EXPECT_GE(grid.clamped_mass, 0.0);
        EXPECT_LT(grid.clamped_mass, 0.01);

        SLVSimModel<Real> model(s0, r, q, heston.v0, heston.kappa, heston.theta,
                                heston.xi, heston.rho, grid.K_grid, grid.T_grid,
                                grid.leverage, 1.0 / 100);

        for (Real K : {90.0, 100.0, 110.0})
        {
            const Real Tm = 1.0;
            EuroCallT<Real> product(K, Tm);

            PricingSettings ps;
            ps.mc_paths = 150000;
            ps.mc_seed = 11;
            ps.mc_antithetic = true;
            const SimulationMCResult res = simulate<Real>(product, model, ps);

            const Real expected = bs_call(s0, K, r, q, flat_vol, Tm);
            EXPECT_NEAR(res.npv(), expected, 4.0 * res.std_error() + 0.15) << "strike " << K;
        }
    }

    // The same promise where the Feller condition fails badly (2 kappa
    // theta = 0.12 against xi^2 = 0.81): full-truncation Euler then drives
    // v below zero on many paths, and E[v|S] must be the mean of the
    // variance the spot diffuses with, max(v, floor), not of v itself --
    // averaging the raw v left the leverage too large and the calls too
    // dear (issue #113). What error remains is the leverage held at column
    // j-1 over (T_{j-1}, T_j], first order in the column spacing: it must
    // shrink as the columns get closer.
    TEST(SLVSimModel, CalibratedToFlatVolConvergesToBlackScholesWhenFellerFails)
    {
        const Real s0 = 100.0, r = 0.03, q = 0.01, flat_vol = 0.2, Tm = 0.5;
        const HestonParams heston{/*v0=*/0.02, /*kappa=*/1.5, /*theta=*/0.04,
                                  /*xi=*/0.9, /*rho=*/-0.7};
        std::vector<Real> K_grid;
        for (int i = 0; i < 41; ++i)
            K_grid.push_back(50.0 + static_cast<Real>(i) * (200.0 - 50.0) / 40.0);

        std::vector<double> errors;
        for (const Real dT : {0.05, 0.0125})
        {
            std::vector<Real> T_grid;
            for (Real t = dT; t < Tm + 1e-9; t += dT)
                T_grid.push_back(t);
            const std::vector<Real> sigma_loc(K_grid.size() * T_grid.size(), flat_vol);
            SLVCalibrationSettings settings;
            settings.n_particles = 150000;
            settings.seed = 7;
            settings.max_dt = std::min(dT, 1.0 / 100);
            const SLVLeverageGrid grid = calibrate_slv_leverage(s0, r, q, heston, K_grid, T_grid, sigma_loc, settings);
            SLVSimModel<Real> model(s0, r, q, heston.v0, heston.kappa, heston.theta, heston.xi, heston.rho,
                                    grid.K_grid, grid.T_grid, grid.leverage, settings.max_dt);
            EuroCallT<Real> product(115.0, Tm);
            PricingSettings ps;
            ps.mc_paths = 150000;
            ps.mc_seed = 11;
            const SimulationMCResult res = simulate<Real>(product, model, ps);
            const Real expected = bs_call(s0, 115.0, r, q, flat_vol, Tm);
            errors.push_back(std::abs(res.npv() - expected) / expected);
        }
        EXPECT_LT(errors[1], 0.6 * errors[0]);
        EXPECT_LT(errors[1], 0.05);
    }

    // ── the general oracle, independent of the calibration entirely:
    // discounted spot is a martingale for any leverage grid -- the SDE
    // structure itself, not the calibration's quality ──────────────────────

    TEST(SLVSimModel, DiscountedSpotIsAMartingale)
    {
        const Real s0 = 100.0, r = 0.03, q = 0.02, Tm = 1.0;
        std::vector<Real> K_grid{60, 100, 160}, T_grid{0.5, 1.5};
        std::vector<Real> leverage(6, 0.9); // an arbitrary, non-trivial leverage grid

        DeflatedSpotT<Real> product(Tm);
        SLVSimModel<Real> model(s0, r, q, 0.04, 1.2, 0.04, 0.5, -0.5, K_grid, T_grid, leverage);

        PricingSettings settings;
        settings.mc_paths = 200000;
        settings.mc_seed = 5;
        settings.mc_antithetic = true;
        const SimulationMCResult res = simulate<Real>(product, model, settings);

        const Real expected = s0 * std::exp(-q * Tm);
        EXPECT_NEAR(res.npv(), expected, 4.0 * res.std_error());
    }

    TEST(SLVSimModel, CloneKeepsItsOwnParameterPointers)
    {
        std::vector<Real> K_grid{80, 100, 120}, T_grid{0.5, 1.0}, leverage(6, 1.0);
        SLVSimModel<Real> model(100.0, 0.03, 0.0, 0.04, 1.5, 0.04, 0.5, -0.5, K_grid, T_grid, leverage);
        const auto clone = model.clone();

        ASSERT_EQ(model.parameters().size(), clone->parameters().size());
        for (std::size_t i = 0; i < model.parameters().size(); ++i)
            EXPECT_NE(model.parameters()[i], clone->parameters()[i])
                << "parameter " << i << " (" << model.parameter_labels()[i] << ")";
    }

    // ── simulate_aad reports every parameter -- 8 Heston-side plus one per
    // leverage grid point -- all finite. Every reachable leverage point has
    // a positive standard error (the variance-floor NaN trap BatesSimModel
    // already documents applies here identically, same scheme, same
    // sqrt(v_plus)); the grid's *last* T column never is reachable, and
    // that is asserted explicitly rather than silently excluded --
    // mc::leverage_staircase()'s staircase-in-T lookup (documented there)
    // uses column j-1 for the interval ending at T_grid[j], so column
    // nT-1 would only ever be read for t > T_grid.back(), which the
    // clamp in that lookup never lets happen. Pricing is unaffected --
    // the interval (T_grid[nT-2], T_grid[nT-1]] is fully covered by
    // column nT-2 -- but a risk report correctly has nothing to say about
    // a grid point no path ever touches. ─────────────────────────────────

    TEST(SLVSimModel, SimulateAadReportsEveryParameterFiniteWithPositiveStdError)
    {
        const Real s0 = 100.0, r = 0.03, q = 0.01;
        std::vector<Real> K_grid{80, 100, 120}, T_grid{0.5, 1.0};
        const std::size_t nT = T_grid.size();
        std::vector<Real> leverage(K_grid.size() * nT, 1.0);

        Tape tape;
        TapeSwitch guard(tape);

        std::vector<Number> lev_T;
        for (Real l : leverage)
            lev_T.emplace_back(l);

        EuroCallT<Number> product(100.0, 1.0);
        SLVSimModel<Number> model{Number(s0), Number(r), Number(q), Number(0.04),
                                  Number(1.5), Number(0.04), Number(0.5), Number(-0.5),
                                  K_grid, T_grid, lev_T};

        const AADSimulResults res = simulate_aad(product, model, 40000, 4);

        ASSERT_EQ(res.risk_labels.size(), 8u + K_grid.size() * nT);
        EXPECT_EQ(res.risk_labels[0], "spot");
        EXPECT_EQ(res.risk_labels[3], "v0");
        EXPECT_TRUE(res.risk_labels[8].rfind("leverage[", 0) == 0);

        EXPECT_TRUE(std::isfinite(res.price));
        for (std::size_t i = 0; i < res.risks.size(); ++i)
        {
            EXPECT_TRUE(std::isfinite(res.risks[i])) << res.risk_labels[i];

            // leverage grid points are indices [8, 8 + nK*nT); the j-th
            // column of grid point i is index 8 + i*nT + j.
            const bool is_last_t_column = i >= 8 && (i - 8) % nT == nT - 1;
            if (is_last_t_column)
                EXPECT_EQ(res.risk_std_errors[i], 0.0) << res.risk_labels[i];
            else
                EXPECT_GT(res.risk_std_errors[i], 0.0) << res.risk_labels[i];
        }
    }

    // ── the kernel regression of E[v|S] (Guyon & Henry-Labordere): with the
    // Feller condition broken, a nearest-strike average of a few hundred
    // particles leaves the leverage noisy from one strike to the next, and
    // the pathwise delta, which reads the leverage's slope on every step,
    // inherits that noise (AAPL 2026-11-17: delta 0.82 +- 0.21, rate risk
    // 43 +- 390). The kernel must leave the leverage smooth in the strike and
    // the delta's error several times smaller, the price unmoved. ──────────

    TEST(SLVSimModel, KernelCalibrationSmoothsTheLeverageAndTheDelta)
    {
        const Real s0 = 100.0, r = 0.03, q = 0.01, flat_vol = 0.25, Tm = 1.0;
        const HestonParams heston{/*v0=*/0.06, /*kappa=*/2.0, /*theta=*/0.06,
                                  /*xi=*/1.2, /*rho=*/-0.5}; // Feller ratio 0.17
        std::vector<Real> K_grid, T_grid;
        for (int i = 0; i <= 100; ++i)
            K_grid.push_back(40.0 + 1.6 * static_cast<Real>(i));
        for (int j = 1; j <= 20; ++j)
            T_grid.push_back(0.05 * static_cast<Real>(j));
        const std::vector<Real> sigma_loc(K_grid.size() * T_grid.size(), flat_vol);

        struct Outcome
        {
            Real roughness, price, delta, delta_se;
        };
        const auto run = [&](Real kernel_scale, Real tikhonov_tau = SLVCalibrationSettings{}.tikhonov_tau)
        {
            SLVCalibrationSettings settings;
            settings.estimator = SLVConditionalEstimator::kernel; // this test's subject
            settings.tikhonov_tau = tikhonov_tau;
            settings.n_particles = 50000;
            settings.seed = 3;
            settings.kernel_scale = kernel_scale;
            const SLVLeverageGrid g = calibrate_slv_leverage(s0, r, q, heston, K_grid, T_grid, sigma_loc, settings);
            const std::size_t nT = g.T_grid.size();
            // Mean squared second difference across strikes, 80 to 125, after
            // the first quarter year.
            Real rough = 0.0;
            int n = 0;
            for (std::size_t j = 0; j < nT; ++j)
            {
                if (g.T_grid[j] < 0.25)
                    continue;
                for (std::size_t i = 1; i + 1 < g.K_grid.size(); ++i)
                {
                    if (g.K_grid[i] < 80.0 || g.K_grid[i] > 125.0)
                        continue;
                    const Real d2 = g.leverage[(i - 1) * nT + j] - 2.0 * g.leverage[i * nT + j] +
                                    g.leverage[(i + 1) * nT + j];
                    rough += d2 * d2;
                    ++n;
                }
            }
            Tape tape;
            TapeSwitch guard(tape);
            std::vector<Number> lev;
            for (Real l : g.leverage)
                lev.emplace_back(l);
            EuroCallT<Number> product(100.0, Tm);
            SLVSimModel<Number> model{Number(s0), Number(r), Number(q), Number(heston.v0),
                                      Number(heston.kappa), Number(heston.theta), Number(heston.xi),
                                      Number(heston.rho), g.K_grid, g.T_grid, lev,
                                      // priced at 1/252, not the particles' 1/50: the step's
                                      // leverage correction (#672) is first order, accurate
                                      // from 1/252; at 1/50 it overshoots on this leverage
                                      // (-2.6 % against the flat-vol call; -1.6 % at 1/252)
                                      1.0 / 252.0};
            const AADSimulResults res = simulate_aad(product, model, 20000, 9);
            return Outcome{rough / n, res.price, res.risks[0], res.risk_std_errors[0]};
        };
        const Outcome bucket = run(0.0), kernel = run(1.5);

        EXPECT_LT(kernel.roughness, 0.1 * bucket.roughness);
        EXPECT_LT(kernel.delta_se, 0.5 * bucket.delta_se);
        // Same marginals targeted: the price stays the flat-vol call's. The
        // band holds three things: the particle method's own bias here
        // (Feller ratio 0.17; measured -0.8 to -1.3 % at 200 000 paths over
        // calibration seeds 3 to 5), the column regularisation of #431
        // (below) and the Monte Carlo error of 20 000 paths (about 1 %).
        const Real expected = bs_call(s0, 100.0, r, q, flat_vol, Tm);
        EXPECT_NEAR(kernel.price, expected, 0.025 * expected);
        // What the regularisation costs in price, on the same draws: measured
        // -0.32 to -0.41 % over calibration seeds 3 to 5, against a delta
        // error two to five times smaller.
        const Outcome unregularised = run(1.5, 0.0);
        EXPECT_NEAR(kernel.price, unregularised.price, 0.006 * expected);
        EXPECT_LT(kernel.delta_se, unregularised.delta_se);
        EXPECT_GT(kernel.delta, 0.3);
        EXPECT_LT(kernel.delta, 0.9);
    }

    // ── #431: where E[v|S] collapses (a short-dated upper wing, Feller badly
    // broken, a strongly negative rho), the raw leverage climbs to its cap
    // within a few strikes, and the pathwise delta, which multiplies the
    // leverage's slope at every step, has unbounded variance (Glasserman
    // 2003 §7.2.2, A4): on SPY 2026-12-03 a vanilla call's delta came out
    // 15 900 +- 18 700 on one seed. Each column is now regularised in ln K
    // (Tikhonov, alpha by the discrepancy principle). The adjoint delta must
    // agree with a bump of the spot on the same leverage and the same draws,
    // seed after seed, with a small error. ─────────────────────────────────

    namespace
    {
        /// The case of #431: a skew whose upper wing turns up, steeper at short
        /// maturities, as an equity index's Dupire surface does, with the Feller
        /// condition badly broken and a strongly negative rho.
        struct WingCase
        {
            Real s0 = 100.0, r = 0.03, q = 0.01, Tm = 1.0;
            HestonParams heston{/*v0=*/0.03, /*kappa=*/3.0, /*theta=*/0.05,
                                /*xi=*/1.3, /*rho=*/-0.7}; // Feller ratio 0.18
            std::vector<Real> K_grid, T_grid, sigma_loc;

            WingCase()
            {
                for (int i = 0; i < 100; ++i)
                    K_grid.push_back(s0 * std::exp(-0.55 + 1.1 * static_cast<Real>(i) / 99.0));
                for (Real t : {0.01, 0.02, 0.04, 0.08, 0.15, 0.25, 0.5, 0.75, 1.0, 1.5})
                    T_grid.push_back(t);
                for (Real K : K_grid)
                    for (Real t : T_grid)
                    {
                        const Real x = std::log(K / s0), c = 1.0 / std::sqrt(std::max(t, 0.02));
                        sigma_loc.push_back(std::clamp(0.15 - 0.25 * c * x + 1.2 * c * x * x, 0.08, 0.9));
                    }
            }

            SLVLeverageGrid calibrate(SLVConditionalEstimator estimator, Real tikhonov_tau) const
            {
                SLVCalibrationSettings settings;
                settings.seed = 5;
                settings.estimator = estimator;
                settings.tikhonov_tau = tikhonov_tau;
                return calibrate_slv_leverage(s0, r, q, heston, K_grid, T_grid, sigma_loc, settings);
            }

            /// The adjoint delta of the ATM call and its standard error.
            std::pair<Real, Real> delta(const SLVLeverageGrid &g, unsigned long long seed) const
            {
                Tape tape;
                TapeSwitch guard(tape);
                std::vector<Number> lev;
                for (Real l : g.leverage)
                    lev.emplace_back(l);
                EuroCallT<Number> product(s0, Tm);
                SLVSimModel<Number> model{Number(s0), Number(r), Number(q), Number(heston.v0),
                                          Number(heston.kappa), Number(heston.theta), Number(heston.xi),
                                          Number(heston.rho), g.K_grid, g.T_grid, lev, 1.0 / 50};
                const AADSimulResults res = simulate_aad(product, model, 20000, seed);
                return {res.risks[0], res.risk_std_errors[0]};
            }

            /// The bump: central, 1 % of the spot, on common random numbers and
            /// the same leverage (sticky strike, as the adjoint holds it).
            Real bumped_delta(const SLVLeverageGrid &g) const
            {
                const auto price_at = [&](Real spot)
                {
                    SLVSimModel<Real> model(spot, r, q, heston.v0, heston.kappa, heston.theta, heston.xi, heston.rho,
                                            g.K_grid, g.T_grid, g.leverage, 1.0 / 50);
                    EuroCallT<Real> product(s0, Tm);
                    PricingSettings ps;
                    ps.mc_paths = 200000;
                    ps.mc_seed = 21;
                    return simulate<Real>(product, model, ps).npv();
                };
                const Real h = 0.01 * s0;
                return (price_at(s0 + h) - price_at(s0 - h)) / (2.0 * h);
            }

            /// The adjoint delta agrees with the bump, seed after seed, with a
            /// small error (measured 0.006).
            void expect_delta_agrees_with_the_bump(const SLVLeverageGrid &g) const
            {
                const Real bump = bumped_delta(g);
                for (unsigned long long seed : {1ull, 2ull, 3ull, 4ull})
                {
                    const auto [d, se] = delta(g, seed);
                    EXPECT_LT(se, 0.015) << "seed " << seed;
                    // The bump's own error (200 000 paths, common draws) is
                    // about 0.002: 4 errors of the adjoint and that much on top.
                    EXPECT_NEAR(d, bump, 4.0 * se + 0.005) << "seed " << seed;
                }
            }
        };

        Real max_log_slope(const SLVLeverageGrid &g)
        {
            const std::size_t nT = g.T_grid.size();
            Real m = 0.0;
            for (std::size_t i = 0; i + 1 < g.K_grid.size(); ++i)
                for (std::size_t j = 0; j < nT; ++j)
                    m = std::max(m, std::abs(g.leverage[(i + 1) * nT + j] - g.leverage[i * nT + j]) /
                                        std::log(g.K_grid[i + 1] / g.K_grid[i]));
            return m;
        }
    } // namespace

    TEST(SLVSimModel, RegularisedLeverageGivesADeltaThatAgreesWithTheBump)
    {
        const WingCase c;
        // The kernel estimate, where the cliff of #431 was seen.
        const SLVLeverageGrid raw = c.calibrate(SLVConditionalEstimator::kernel, 0.0);
        const SLVLeverageGrid reg = c.calibrate(SLVConditionalEstimator::kernel, 1.0);

        // The case reproduces the cliff: the raw leverage reaches its cap.
        EXPECT_GT(raw.clamped_mass, 0.0);
        EXPECT_GT(max_log_slope(raw), 100.0);
        // Regularised, it stays inside its bounds and its slope is an order
        // of magnitude smaller (measured: 413 -> 35).
        EXPECT_EQ(reg.clamped_mass, 0.0);
        EXPECT_LT(max_log_slope(reg), 0.15 * max_log_slope(raw));

        c.expect_delta_agrees_with_the_bump(reg);
        // The raw leverage's delta is the one that was broken (measured 0.02
        // to 0.46).
        Real worst_raw_se = 0.0;
        for (unsigned long long seed : {1ull, 2ull, 3ull, 4ull})
            worst_raw_se = std::max(worst_raw_se, c.delta(raw, seed).second);
        EXPECT_GT(worst_raw_se, 0.1);
    }

    // ── #432 lot 2: Muguruza's estimator, the default. Each particle weighs
    // in at a strike by its conditional Gaussian, so the raw estimate hardly
    // climbs to the cap (measured slope 226 against the kernel's 413) and the
    // regularised leverage's delta is as good as the kernel's (error 0.006
    // either way), although Tikhonov flattens it less (176). ─────────────

    TEST(SLVSimModel, ExactEstimatorGivesADeltaThatAgreesWithTheBump)
    {
        const WingCase c;
        const SLVLeverageGrid raw = c.calibrate(SLVConditionalEstimator::exact_gaussian, 0.0);
        // The production default (0.5 since #432 lot 4): the delta is as
        // good as at 1.0 (measured error 0.016 against the bump, se 0.008,
        // at 1.0, 0.5 and 0.25 alike).
        const SLVLeverageGrid reg =
            c.calibrate(SLVConditionalEstimator::exact_gaussian, SLVCalibrationSettings{}.tikhonov_tau);
        // Measured 1.5e-6 of the particles at the cap, the kernel's 2e-4.
        EXPECT_LT(raw.clamped_mass, 1e-5);
        EXPECT_EQ(reg.clamped_mass, 0.0);
        EXPECT_LT(max_log_slope(reg), max_log_slope(raw));
        c.expect_delta_agrees_with_the_bump(reg);
    }

    // ── #432: the leverage is the fixed point of the particles' scheme.
    // Calibrated on a 0.02 step and priced on 1/252, the SLV left the
    // surface it was calibrated to (SPY 2026-12-04: 45 implied-vol bp low on
    // average against the plain Dupire grid, benchmarks/slv_repricing.cpp);
    // on the pricing step, much less. Flat 25 % surface, Feller ratio 0.17:
    // the one-year ATM call, priced on the same draws for both leverages,
    // measured -69 bp (coarse) against -19 bp (same step) at 2^20 paths. ──

    TEST(SLVSimModel, CalibratingOnThePricingStepKeepsTheSurface)
    {
        const Real s0 = 100.0, r = 0.03, q = 0.01, flat_vol = 0.25, Tm = 1.0, price_dt = 1.0 / 252.0;
        const HestonParams heston{/*v0=*/0.06, /*kappa=*/2.0, /*theta=*/0.06,
                                  /*xi=*/1.2, /*rho=*/-0.5}; // Feller ratio 0.17
        std::vector<Real> K_grid, T_grid;
        for (int i = 0; i <= 100; ++i)
            K_grid.push_back(40.0 + 1.6 * static_cast<Real>(i));
        for (int j = 1; j <= 20; ++j)
            T_grid.push_back(0.05 * static_cast<Real>(j));
        const std::vector<Real> sigma_loc(K_grid.size() * T_grid.size(), flat_vol);
        const Real expected = bs_call(s0, s0, r, q, flat_vol, Tm);

        const auto relative_error = [&](Time calibration_dt)
        {
            SLVCalibrationSettings settings;
            settings.seed = 3;
            settings.max_dt = calibration_dt;
            settings.threads = 2;
            const SLVLeverageGrid g = calibrate_slv_leverage(s0, r, q, heston, K_grid, T_grid, sigma_loc, settings);
            SLVSimModel<Real> model{s0, r, q, heston.v0, heston.kappa, heston.theta, heston.xi, heston.rho,
                                    g.K_grid, g.T_grid, g.leverage, price_dt};
            EuroCallT<Real> call(s0, Tm);
            PricingSettings ps;
            ps.mc_paths = 1 << 17;
            ps.mc_seed = 11;
            return (simulate(call, model, ps).values[0] - expected) / expected;
        };
        const Real coarse = relative_error(1.0 / 50.0), same_step = relative_error(price_dt);
        // In implied-vol bp, over calibration seeds 3 to 5 at 2^17 paths
        // (se 7): -78, -77, -56 coarse against -28, -18, -4 on the same step
        // (vega 0.39 a vol point, price 11.4: -56 bp is -1.9 %).
        EXPECT_LT(coarse, -0.012) << "same step " << same_step;
        EXPECT_LT(std::abs(same_step), 0.5 * std::abs(coarse)) << "coarse " << coarse;
    }

    // The particles' draws are Philox on (seed, particle, substep): the
    // leverage is the same bits on any number of threads.
    TEST(SLVSimModel, LeverageDoesNotDependOnTheThreadCount)
    {
        const HestonParams heston{0.04, 1.5, 0.05, 0.9, -0.7};
        std::vector<Real> K_grid, T_grid{0.1, 0.2, 0.3};
        for (int i = 0; i <= 40; ++i)
            K_grid.push_back(60.0 + 2.0 * static_cast<Real>(i));
        std::vector<Real> sigma_loc;
        for (Real K : K_grid)
            for (std::size_t j = 0; j < T_grid.size(); ++j)
                sigma_loc.push_back(0.2 - 0.3 * std::log(K / 100.0));
        SLVCalibrationSettings one, three;
        one.n_particles = three.n_particles = 4000;
        one.max_dt = three.max_dt = 0.01;
        three.threads = 3;
        const SLVLeverageGrid a = calibrate_slv_leverage(100.0, 0.02, 0.0, heston, K_grid, T_grid, sigma_loc, one);
        const SLVLeverageGrid b = calibrate_slv_leverage(100.0, 0.02, 0.0, heston, K_grid, T_grid, sigma_loc, three);
        EXPECT_EQ(a.T_grid, b.T_grid);
        EXPECT_EQ(a.leverage, b.leverage);
        EXPECT_EQ(a.clamped_mass, b.clamped_mass);
    }

} // namespace quantModeling
