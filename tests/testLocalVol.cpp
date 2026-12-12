// Local volatility as the site prices it: the product library's European,
// up-and-out and lookback calls (api/app/product_library), rendered on one
// year from 2026-06-01 (tests/library_cases), on the script route under the
// "local_vol" script model (blueprint WP 36 lot 6; the hand-written
// local-vol routes are gone).

#include <gtest/gtest.h>

#include "quantModeling/models/volatility.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/pricers/script_route.hpp"
#include "quantModeling/utils/rng.hpp"
#include "support/library_product.hpp"

#include <cmath>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr Real S0 = 100.0;
        constexpr Real T = 1.0;
        constexpr Real r = 0.05;
        constexpr Real q = 0.02;
        constexpr Real sigma = 0.20;

        struct Surface
        {
            std::vector<Real> K_grid, T_grid, sigma_loc_flat;
        };

        // 2x2 flat grid: bilinear interpolation returns a constant vol.
        Surface flat(Real vol)
        {
            return {{50.0, 200.0}, {0.01, 2.0}, {vol, vol, vol, vol}};
        }

        // Sticky-strike skew rising into the wings, with a term structure.
        Surface skewed()
        {
            return {{50.0, 80.0, 100.0, 120.0, 200.0},
                    {0.0, 0.5, 2.0},
                    {0.45, 0.40, 0.35,   // K = 50
                     0.30, 0.28, 0.26,   // K = 80
                     0.21, 0.20, 0.19,   // K = 100
                     0.17, 0.17, 0.16,   // K = 120
                     0.15, 0.15, 0.15}}; // K = 200
        }

        scripting::ScriptModelSpec local_vol(const Surface &s, Real steps_per_year = 252.0)
        {
            scripting::ScriptModelSpec m = library_test::black_scholes(S0, r, q, 0.0);
            m.model = "local_vol";
            m.K_grid = s.K_grid;
            m.T_grid = s.T_grid;
            m.sigma_loc_flat = s.sigma_loc_flat;
            m.max_dt = 1.0 / steps_per_year;
            return m;
        }

        PricingResult price_case(const std::string &id, const scripting::ScriptModelSpec &spec, int paths, int seed,
                                 bool greeks)
        {
            const auto &c = library_test::rendered(id);
            EXPECT_DOUBLE_EQ(library_test::maturity(c), T) << id;
            PricingSettings s = library_test::paths(paths, seed);
            s.mc_device = ComputeDevice::Cpu;
            return price_by_script(library_test::route(c, spec), s, greeks);
        }

        PricingResult analytic(bool is_call, Real K, Real vol = sigma)
        {
            VanillaBSInput in{S0, K, T, r, q, vol, is_call};
            return default_registry().price(
                {InstrumentKind::EquityVanillaOption, ModelKind::BlackScholes, EngineKind::Analytic, PricingInput{in}});
        }
    } // namespace

    // ── A flat surface is Black-Scholes ──────────────────────────────────

    TEST(LocalVolMC, FlatSurfaceMatchesBlackScholes)
    {
        for (const bool call : {true, false})
        {
            const PricingResult lv = price_case(call ? "european_call_k100_1y" : "european_put_k100_1y",
                                                local_vol(flat(sigma)), 100000, 1, false);
            const Real bs = analytic(call, 100.0).npv;
            EXPECT_NEAR(lv.npv, bs, 4.0 * lv.mc_std_error) << (call ? "call" : "put");
        }
    }

    TEST(LocalVolMC, GreeksHaveTheirSigns)
    {
        const PricingResult call = price_case("european_call_k100_1y", local_vol(flat(sigma)), 20000, 1, true);
        const PricingResult put = price_case("european_put_k100_1y", local_vol(flat(sigma)), 20000, 1, true);
        ASSERT_TRUE(call.greeks.delta && call.greeks.vega && call.greeks.gamma);
        ASSERT_TRUE(put.greeks.delta && put.greeks.vega);
        EXPECT_GT(*call.greeks.delta, 0.0);
        EXPECT_LT(*put.greeks.delta, 0.0);
        EXPECT_GT(*call.greeks.vega, 0.0);
        EXPECT_GT(*put.greeks.vega, 0.0);
        EXPECT_GT(call.mc_std_error, 0.0);
    }

    TEST(LocalVolMC, Reproducibility)
    {
        const PricingResult a = price_case("european_call_k100_1y", local_vol(flat(sigma)), 10000, 99, false);
        const PricingResult b = price_case("european_call_k100_1y", local_vol(flat(sigma)), 10000, 99, false);
        EXPECT_EQ(a.npv, b.npv);
        EXPECT_EQ(a.mc_std_error, b.mc_std_error);
    }

    TEST(LocalVolMC, HigherVolIncreasesPrice)
    {
        const Real lo = price_case("european_call_k100_1y", local_vol(flat(0.15)), 10000, 1, false).npv;
        const Real hi = price_case("european_call_k100_1y", local_vol(flat(0.30)), 10000, 1, false).npv;
        EXPECT_GT(hi, lo);
    }

    // ── A skewed surface: an independent oracle, parity, vega, bias ───────

    namespace
    {
        // The engine retired by WP 26 P3, kept as the oracle: log-Euler on
        // GridLocalVol with equal steps, PCG32 + Box-Muller, antithetic pairs.
        std::pair<Real, Real> hand_written_euler(const Surface &surface, bool is_call, Real K, int steps, int pairs,
                                                 std::uint64_t seed)
        {
            const GridLocalVol lv(surface.K_grid, surface.T_grid, surface.sigma_loc_flat, 0.0);
            const Real dt = T / steps, sqdt = std::sqrt(dt), df = std::exp(-r * T);
            Pcg32 rng(seed, 54);
            NormalBoxMuller gauss;
            Real mean = 0.0, m2 = 0.0;
            for (int p = 0; p < pairs; ++p)
            {
                Real s[2] = {S0, S0};
                for (int k = 0; k < steps; ++k)
                {
                    const Real z = gauss(rng), t = k * dt;
                    for (int a = 0; a < 2; ++a)
                    {
                        const Real v = lv.value(s[a], t);
                        s[a] *= std::exp((r - q - 0.5 * v * v) * dt + v * sqdt * (a ? -z : z));
                    }
                }
                Real x = 0.0;
                for (int a = 0; a < 2; ++a)
                    x += 0.5 * df * (is_call ? std::max(s[a] - K, 0.0) : std::max(K - s[a], 0.0));
                const Real d = x - mean;
                mean += d / (p + 1);
                m2 += d * (x - mean);
            }
            return {mean, std::sqrt(m2 / (pairs - 1) / pairs)};
        }

        PricingResult skewed_case(bool call, bool greeks = false)
        {
            return price_case(call ? "european_call_k95_1y" : "european_put_k95_1y", local_vol(skewed(), 52.0),
                              1 << 17, 7, greeks);
        }
    } // namespace

    TEST(LocalVolMC, SkewedSurfaceMatchesTheHandWrittenEuler)
    {
        const PricingResult script = skewed_case(false);
        // The route prices with its steps halved (WP 26 §10.4): 104 a year,
        // the oracle's grid.
        const auto [oracle, oracle_se] = hand_written_euler(skewed(), false, 95.0, 104, 200000, 11);
        EXPECT_NEAR(script.npv, oracle, 4.0 * std::hypot(script.mc_std_error, oracle_se))
            << "script " << script.npv << " +- " << script.mc_std_error << ", oracle " << oracle << " +- "
            << oracle_se;
    }

    TEST(LocalVolMC, SkewedSurfaceKeepsPutCallParity)
    {
        // Log-Euler with the -v^2/2 drift keeps the discounted spot a
        // martingale step by step, whatever the surface: C - P is the forward.
        const PricingResult call = skewed_case(true);
        const PricingResult put = skewed_case(false);
        const Real forward = S0 * std::exp(-q * T) - 95.0 * std::exp(-r * T);
        EXPECT_NEAR(call.npv - put.npv, forward, 4.0 * std::hypot(call.mc_std_error, put.mc_std_error));
    }

    TEST(LocalVolMC, VegaIsTheParallelShiftOfTheGrid)
    {
        // The adjoint vega sums every grid point's sensitivity: the price
        // under the grid shifted by +-0.5 vol point, common Sobol points.
        const PricingResult res = skewed_case(true, true);
        Surface up = skewed(), down = skewed();
        for (Real &v : up.sigma_loc_flat)
            v += 0.005;
        for (Real &v : down.sigma_loc_flat)
            v -= 0.005;
        const Real fd = (price_case("european_call_k95_1y", local_vol(up, 52.0), 1 << 17, 7, false).npv -
                         price_case("european_call_k95_1y", local_vol(down, 52.0), 1 << 17, 7, false).npv) /
                        0.01;
        ASSERT_TRUE(res.greeks.vega.has_value());
        EXPECT_NEAR(*res.greeks.vega, fd, 0.02 * fd);
    }

    TEST(LocalVolMC, ThePriceCarriesItsDiscretisationBias)
    {
        // A model that steps on a grid: priced with the steps halved, the
        // bias read from the unhalved run -- small against the price.
        const PricingResult res = skewed_case(false);
        ASSERT_TRUE(res.discretisation_bias.has_value()) << res.diagnostics;
        EXPECT_GT(*res.discretisation_bias, 0.0);
        EXPECT_LT(*res.discretisation_bias, 0.02 * res.npv) << res.diagnostics;
        EXPECT_NE(res.diagnostics.find("steps halved"), std::string::npos) << res.diagnostics;

        // With greeks, the same price and bias: the differences are taken on
        // the route's own grid, beside the priced run.
        const PricingResult g = skewed_case(false, true);
        EXPECT_EQ(g.npv, res.npv);
        EXPECT_EQ(*g.discretisation_bias, *res.discretisation_bias);
        EXPECT_TRUE(g.greeks.delta.has_value());
    }

    TEST(LocalVolMC, ARouteExactBetweenItsDatesHasNoBias)
    {
        // Black-Scholes draws exactly from date to date: nothing to halve.
        PricingSettings s = library_test::paths(1 << 13, 1);
        s.mc_device = ComputeDevice::Cpu;
        const PricingResult res =
            price_by_script(library_test::route(library_test::rendered("fixed_lookback_call_k100_1y"),
                                                library_test::black_scholes(100.0, 0.03, 0.01, 0.2)),
                            s, false);
        ASSERT_TRUE(res.discretisation_bias.has_value()) << res.diagnostics;
        EXPECT_EQ(*res.discretisation_bias, 0.0);
    }

    // ── Validation ───────────────────────────────────────────────────────

    TEST(LocalVolMC, BadGridsThrow)
    {
        EXPECT_ANY_THROW(price_case("european_call_k100_1y", local_vol(Surface{}), 1000, 1, false));
        EXPECT_ANY_THROW(price_case("european_call_k100_1y",
                                    local_vol(Surface{{80.0, 120.0}, {0.5, 1.0}, {0.2, 0.2}}), 1000, 1, false));
    }

    // ── The up-and-out call on the surface ───────────────────────────────
    // Until 2026-11-10 the barrier priced every model at the flat vol
    // sigma_loc(S0, 0): found by the WP 26 P0 benchmark.

    namespace
    {
        PricingResult up_and_out(const scripting::ScriptModelSpec &spec)
        {
            return price_case("up_and_out_call_k100_b130_1y", spec, 100000, 3, false);
        }
    } // namespace

    TEST(LocalVolMC, BarrierOnAFlatGridIsTheBlackScholesBarrier)
    {
        // Two simulation models (Black-Scholes draws per date, local vol per
        // Euler step, exact for a constant volatility): the same price
        // within error.
        const PricingResult lv = up_and_out(local_vol(flat(0.25)));
        const PricingResult bs = up_and_out(library_test::black_scholes(S0, r, q, 0.25));
        EXPECT_NEAR(lv.npv, bs.npv, 4.0 * std::hypot(lv.mc_std_error, bs.mc_std_error));
    }

    TEST(LocalVolMC, BarrierSeesTheVolatilityAfterTimeZero)
    {
        // sigma_loc = 20 % at T = 0, 35 % from T = 0.25 on: the paths live
        // mostly at 35 %. An up-and-out call loses value with the volatility
        // here (vega < 0), so its price sits strictly between the flat-35 %
        // and the flat-20 % prices.
        const PricingResult lv = up_and_out(local_vol(Surface{{50.0, 200.0}, {0.0, 0.25, 2.0}, {0.20, 0.35, 0.35, 0.20, 0.35, 0.35}}));
        const PricingResult low = up_and_out(library_test::black_scholes(S0, r, q, 0.20));
        const PricingResult high = up_and_out(library_test::black_scholes(S0, r, q, 0.35));
        ASSERT_GT(low.npv, high.npv);
        EXPECT_LT(lv.npv, low.npv - 5.0 * low.mc_std_error);
        EXPECT_GT(lv.npv, high.npv + 5.0 * high.mc_std_error);
    }

} // namespace quantModeling
