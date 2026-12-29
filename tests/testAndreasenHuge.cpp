// The local vol fitted to option quotes through the forward equation (#917,
// blueprint/wp/30-vol-surface.md §7): what must hold of it whatever the
// market -- a flat market gives a flat local vol, the grid reprices the quotes
// in a PDE that shares no code with the fit, the gamma at the money does not
// depend on the bump -- and its vegas by quote against moving each quote and
// recalibrating.

#include <gtest/gtest.h>

#include "quantModeling/engines/pde/pde_forward_1d.hpp"
#include "quantModeling/market/andreasen_huge.hpp"
#include "quantModeling/market/superbucket.hpp"
#include "quantModeling/market/vol_surface_pipeline.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using Quotes = std::vector<std::vector<SVISliceQuote>>;

        /// An equity-like skew that flattens with the maturity.
        Real skewed_iv(Real k, Real T)
        {
            const Real x = k - 0.02;
            const Real w = 0.02 * T + 0.10 * std::sqrt(T) * (-0.6 * x + std::sqrt(x * x + 0.15 * 0.15));
            return std::sqrt(w / T);
        }

        Quotes market(const std::vector<Real> &ttms, const std::function<Real(Real, Real)> &iv, int per_expiry = 40)
        {
            Quotes out;
            for (const Real T : ttms)
            {
                const Real width = 0.6 * std::sqrt(T); // three standard deviations down, two and a half up
                std::vector<SVISliceQuote> q;
                for (int i = 0; i < per_expiry; ++i)
                {
                    const Real k = -width + 1.8 * width * i / (per_expiry - 1.0);
                    q.push_back({k, iv(k, T), 1.0 + 0.5 * std::cos(static_cast<Real>(i))});
                }
                out.push_back(q);
            }
            return out;
        }

        /// The levels' own finite differences are the check on the adjoint: a
        /// small expiry count and a coarser lattice keep it short.
        AndreasenHugeSettings coarse()
        {
            AndreasenHugeSettings st;
            st.dx = 0.005;
            return st;
        }

        Real call_vega(Real k, Real iv, Real T)
        {
            const Real sd = iv * std::sqrt(T);
            return norm_pdf(-k / sd + 0.5 * sd) * std::sqrt(T);
        }
        Real call_price(Real k, Real iv, Real T)
        {
            const Real sd = iv * std::sqrt(T), d1 = -k / sd + 0.5 * sd;
            return norm_cdf(d1) - std::exp(k) * norm_cdf(d1 - sd);
        }

        GridLocalVol grid_of(const AndreasenHugeSurface &surface, const ForwardCurve &curve)
        {
            const std::vector<Real> T = andreasen_huge_maturities(surface, curve, 30);
            const AndreasenHugeRange r = andreasen_huge_grid_range(surface, curve, T);
            return build_local_vol_grid(surface, curve, r.k_min, r.k_max, 201, T);
        }
    } // namespace

    TEST(AndreasenHuge, AFlatMarketGivesAFlatLocalVol)
    {
        // One implicit step per expiry gives sigma^2 = theta^2 (1 + a |x|) / 2
        // here: 30 % low at the money.
        const std::vector<Real> ttms = {0.05, 0.25, 1.0};
        const AndreasenHugeSurface s =
            calibrate_andreasen_huge(market(ttms, [](Real, Real)
                                            { return 0.2; }),
                                     ttms);
        ASSERT_EQ(s.slices().size(), 3u);
        for (const AndreasenHugeSlice &slice : s.slices())
        {
            EXPECT_TRUE(slice.converged);
            EXPECT_LT(slice.worst_residual, 1e-4);
            for (const Real level : slice.levels)
                EXPECT_NEAR(level, 0.2, 5e-3) << "T=" << slice.ttm;
        }
    }

    TEST(AndreasenHuge, TheGridRepricesTheQuotesInAnIndependentPde)
    {
        const std::vector<Real> ttms = {0.08, 0.25, 0.5, 1.0, 2.0};
        const Quotes quotes = market(ttms, skewed_iv, 60);
        const AndreasenHugeSurface s = calibrate_andreasen_huge(quotes, ttms);
        // rates and dividends: the grid's strikes follow the forward
        const ForwardCurve curve = ForwardCurve::flat(100.0, 0.04, 0.01);
        const GridLocalVol grid = grid_of(s, curve);
        EXPECT_GT(*std::min_element(grid.sigma_loc().begin(), grid.sigma_loc().end()), 0.0);

        const pde::LocalVolPdeModel1D model(curve, grid);
        pde::PdeForwardSettings st;
        st.space_intervals = 1200;
        st.time_steps = 400;
        const pde::PdeForwardSolution sol = pde::solve_forward_1d(model, ttms, st);
        for (std::size_t e = 0; e < ttms.size(); ++e)
        {
            const Real F = curve.forward(ttms[e]);
            std::vector<Real> strikes;
            for (const SVISliceQuote &q : quotes[e])
                strikes.push_back(F * std::exp(q.log_moneyness));
            const std::vector<Real> c = pde::forward_calls(sol, model, e, strikes);
            Real ss = 0.0;
            for (std::size_t i = 0; i < strikes.size(); ++i)
            {
                const SVISliceQuote &q = quotes[e][i];
                const Real err = (c[i] / F - call_price(q.log_moneyness, q.market_iv, ttms[e])) /
                                 call_vega(q.log_moneyness, q.market_iv, ttms[e]);
                ss += err * err;
            }
            EXPECT_LT(std::sqrt(ss / static_cast<Real>(strikes.size())), 1e-3) << "T=" << ttms[e];
        }
    }

    TEST(AndreasenHuge, TheGammaAtTheMoneyDoesNotDependOnTheBump)
    {
        // #917: with one implicit step per expiry, the gamma of a one-year
        // call on a 0.25 % bump is 1.8 times the one on 4 %.
        const std::vector<Real> ttms = {0.08, 0.25, 0.5, 1.0};
        const AndreasenHugeSurface s = calibrate_andreasen_huge(market(ttms, skewed_iv), ttms);
        const GridLocalVol grid = grid_of(s, ForwardCurve::flat(100.0, 0.0, 0.0));
        const auto price = [&](Real spot)
        {
            const pde::LocalVolPdeModel1D model(ForwardCurve::flat(spot, 0.0, 0.0), grid);
            pde::PdeForwardSettings st;
            st.space_intervals = 1200;
            st.time_steps = 200;
            st.domain = {{-3.0, 2.0}};
            return pde::forward_calls(pde::solve_forward_1d(model, {1.0}, st), model, 0, {100.0})[0];
        };
        const auto gamma = [&](Real h)
        { return (price(100.0 + h) - 2.0 * price(100.0) + price(100.0 - h)) / (h * h); };
        EXPECT_NEAR(gamma(0.25) / gamma(4.0), 1.0, 0.1);
    }

    TEST(AndreasenHuge, TheGridJumpsWithTheForwardOnADividend)
    {
        // Between two expiries the local vol is constant in T at a fixed
        // ln(K / F), so at a fixed strike it jumps with the forward on an
        // ex-date. #917: on SPY the grid blended the two sides over months.
        const std::vector<Real> ttms = {0.1, 0.5, 1.0};
        const AndreasenHugeSurface s = calibrate_andreasen_huge(market(ttms, skewed_iv), ttms);
        // inside an interval, twice, and on an expiry
        const ForwardCurve curve = cash_dividend_forward_curve(100.0, 0.03, 0.0, {0.31, 0.5, 0.83}, {2.0, 2.0, 2.0}, 1.0);
        const std::vector<Real> T = andreasen_huge_maturities(s, curve, 5);
        EXPECT_EQ(T.size(), 9u + 2u + 2u); // the dividend on the expiry shares its two columns
        EXPECT_TRUE(std::is_sorted(T.begin(), T.end()));
        EXPECT_EQ(andreasen_huge_maturities(s, curve, T.size()), T);
        for (const std::size_t n : {20u, 41u, 60u})
        {
            const std::vector<Real> more = andreasen_huge_maturities(s, curve, n);
            EXPECT_GE(more.size(), n);
            EXPECT_EQ(andreasen_huge_maturities(s, curve, more.size()), more);
        }
        // columns less than a jump apart: still as many as asked for
        const std::vector<Real> dense = andreasen_huge_maturities(s, curve, 120000);
        EXPECT_GE(dense.size(), 120000u);
        EXPECT_TRUE(std::is_sorted(dense.begin(), dense.end()));
        const AndreasenHugeRange r = andreasen_huge_grid_range(s, curve, T);
        const GridLocalVol grid = build_local_vol_grid(s, curve, r.k_min, r.k_max, 401, T);
        for (const Real t : {0.05, 0.2, 0.309, 0.311, 0.4, 0.499, 0.501, 0.7, 0.829, 0.831, 0.95})
            for (const Real K : {80.0, 90.0, 100.0, 110.0})
                EXPECT_NEAR(grid.value(K, t), s.local_vol(std::log(K / curve.forward(t)), t), 5e-4)
                    << "T=" << t << " K=" << K;
    }

    TEST(AndreasenHuge, TheExpiriesFittedAreSpacedAndKeepTheLongest)
    {
        const std::vector<Real> ttms = {0.005, 0.02, 0.022, 0.1, 0.11, 0.5, 1.0, 1.1};
        Quotes quotes = market(ttms, skewed_iv, 10);
        using B = std::vector<bool>;
        EXPECT_EQ(andreasen_huge_expiries(quotes, ttms), (B{false, true, false, true, false, true, false, true}));
        quotes[3].resize(4); // too few quotes: the next expiry takes its place
        EXPECT_EQ(andreasen_huge_expiries(quotes, ttms), (B{false, true, false, false, true, true, false, true}));
    }

    TEST(AndreasenHuge, ItRefusesWhatItCannotFit)
    {
        const std::vector<Real> ttms = {0.5, 0.25};
        EXPECT_THROW(calibrate_andreasen_huge(market(ttms, skewed_iv), ttms), InvalidInput);
        EXPECT_THROW(calibrate_andreasen_huge(market({0.5}, skewed_iv, 2), {0.5}), InvalidInput);
        EXPECT_THROW(calibrate_andreasen_huge({}, {}), InvalidInput);
        AndreasenHugeSlice s;
        s.ttm = 1.0, s.nodes = {-0.1, 0.1}, s.levels = {0.2};
        EXPECT_THROW(AndreasenHugeSurface({s}), InvalidInput);
    }

    TEST(AndreasenHugeSuperbucket, EachVegaIsTheQuoteMovedAndTheSurfaceRecalibrated)
    {
        // a flat curve, then dividends inside two intervals and on an expiry
        for (const ForwardCurve &curve :
             {ForwardCurve::flat(100.0, 0.03, 0.0),
              cash_dividend_forward_curve(100.0, 0.03, 0.0, {0.2, 0.3, 0.6}, {2.0, 2.0, 2.0}, 0.8)})
        {
            SCOPED_TRACE(curve.pillar_times().size());
            // Quotes with noise, so that the fits have residuals, and a function
            // of every cell of the grid, so that every level counts.
            const std::vector<Real> ttms = {0.1, 0.3, 0.8};
            Quotes quotes = market(ttms, skewed_iv, 18);
            for (std::size_t e = 0; e < quotes.size(); ++e)
                for (std::size_t i = 0; i < quotes[e].size(); ++i)
                    quotes[e][i].market_iv += 0.004 * std::sin(7.0 * static_cast<Real>(i) + static_cast<Real>(e));
            const AndreasenHugeSettings st = coarse();
            const std::size_t nK = 60, nT = andreasen_huge_maturities(calibrate_andreasen_huge(quotes, ttms, st), curve, 12).size();
            const Real k_min = -0.7, k_max = 0.6;
            std::vector<Real> c(nK * nT);
            for (std::size_t i = 0; i < c.size(); ++i)
                c[i] = std::sin(0.37 * static_cast<Real>(i)) + 0.5;
            const auto value = [&](const Quotes &q)
            {
                const AndreasenHugeSurface s = calibrate_andreasen_huge(q, ttms, st);
                const GridLocalVol g = build_local_vol_grid(s, curve, k_min, k_max, nK, andreasen_huge_maturities(s, curve, nT));
                Real v = 0.0;
                for (std::size_t i = 0; i < c.size(); ++i)
                    v += c[i] * g.sigma_loc()[i];
                return v;
            };
            const SuperbucketResult r = andreasen_huge_superbucket(quotes, calibrate_andreasen_huge(quotes, ttms, st), st,
                                                                   100.0, 0.03, 0.0, k_min, k_max, nK, nT, c, &curve);
            ASSERT_EQ(r.quotes.size(), 3u * 18u);
            Real scale = 0.0, total = 0.0;
            for (const QuoteVega &v : r.quotes)
                scale = std::max(scale, std::fabs(v.vega)), total += v.vega;
            constexpr Real h = 1e-4;
            // a wing, the money and the other wing, on every expiry: the first
            // one's quotes reach the later levels through the state only
            for (const std::size_t e : {0u, 1u, 2u})
                for (const std::size_t i : {1u, 9u, 16u})
                {
                    Quotes up = quotes, dn = quotes;
                    up[e][i].market_iv += h, dn[e][i].market_iv -= h;
                    const Real bumped = (value(up) - value(dn)) / (2.0 * h);
                    const QuoteVega &v = r.quotes[e * 18 + i];
                    EXPECT_EQ(v.slice, e);
                    EXPECT_NEAR(v.strike, curve.forward(ttms[e]) * std::exp(quotes[e][i].log_moneyness), 1e-9);
                    EXPECT_NEAR(v.vega, bumped, 2e-3 * scale) << "expiry " << e << " quote " << i;
                }
            Quotes up = quotes, dn = quotes;
            for (std::size_t e = 0; e < quotes.size(); ++e)
                for (std::size_t i = 0; i < quotes[e].size(); ++i)
                    up[e][i].market_iv += h, dn[e][i].market_iv -= h;
            EXPECT_NEAR(total, (value(up) - value(dn)) / (2.0 * h), 2e-3 * std::fabs(total));
        }
    }

    TEST(AndreasenHugePipeline, TheGridAndTheReportsAreTheSurfaces)
    {
        std::vector<RawOptionQuote> raw;
        // the first expiry is past the fit's min_ttm and before the surface's
        for (const Real T : {0.03, 0.25, 0.26, 1.0})
            for (int K = 70; K <= 135; K += 5)
            {
                const Real F = 100.0 * std::exp(0.02 * T), k = std::log(K / F);
                RawOptionQuote q;
                q.strike = K, q.ttm = T, q.is_call = true;
                q.forward = F, q.discount = std::exp(-0.02 * T);
                q.implied_vol = skewed_iv(k, T), q.has_iv = true;
                q.last = std::exp(-0.02 * T) * F * call_price(k, q.implied_vol, T);
                q.bid = 0.995 * q.last, q.ask = 1.005 * q.last;
                q.volume = 100, q.open_interest = 1000;
                raw.push_back(q);
            }
        CleaningParams keep_all;
        keep_all.ingestion_cleaned = true;
        const auto run = [&](SurfaceModel model, std::size_t nK, std::size_t nT)
        { return calibrate_vol_surface(raw, 100.0, 0.02, 0.0, -0.6, 0.6, nK, nT, 6, keep_all, {}, {}, {}, model); };
        const VolSurfacePipelineResult r = run(SurfaceModel::AndreasenHuge, 10, 5);
        // more strikes and maturities than asked for: what the levels need
        ASSERT_EQ(r.T_grid.size(), 9u);
        EXPECT_LE(std::log(r.K_grid[1] / r.K_grid[0]), kAndreasenHugeGridStep * (1.0 + 1e-9));
        EXPECT_EQ(r.sigma_loc.size(), r.K_grid.size() * r.T_grid.size());
        ASSERT_EQ(r.slices.size(), 4u);
        const std::vector<bool> fitted = {true, true, false, true}, shown = {false, true, false, true};
        for (std::size_t s = 0; s < 4; ++s)
        {
            EXPECT_EQ(r.slices[s].in_calibration, fitted[s]) << s;
            EXPECT_EQ(r.slices[s].in_surface, shown[s]) << s;
            EXPECT_EQ(r.slices[s].levels.empty(), !fitted[s]) << s;
        }
        // the default model does not read any of it
        const VolSurfacePipelineResult svi = run(SurfaceModel::SVI, 10, 8);
        EXPECT_EQ(svi.K_grid.size(), 10u);
        EXPECT_TRUE(svi.slices[1].levels.empty());
    }
} // namespace quantModeling
