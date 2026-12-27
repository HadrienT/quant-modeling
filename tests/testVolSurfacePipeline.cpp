#include <gtest/gtest.h>

#include "quantModeling/engines/pde/pde_pricing.hpp"
#include "quantModeling/market/vol_surface_pipeline.hpp"
#include "quantModeling/utils/stats.hpp"

#include "../benchmarks/slv_market.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace quantModeling
{
    namespace
    {

        Real bs_call_price(Real S, Real K, Real T, Real r, Real sigma)
        {
            const Real vol_sqrt_t = sigma * std::sqrt(T);
            const Real d1 = (std::log(S / K) + (r + 0.5 * sigma * sigma) * T) / vol_sqrt_t;
            const Real d2 = d1 - vol_sqrt_t;
            return S * norm_cdf(d1) - K * std::exp(-r * T) * norm_cdf(d2);
        }

        std::vector<RawOptionQuote> synthetic_slice(Real spot, Real ttm, const SVIParams &params)
        {
            std::vector<RawOptionQuote> raw;
            for (Real strike = 75.0; strike <= 130.0; strike += 2.5)
            {
                const Real k = std::log(strike / spot);
                const Real iv = svi_implied_vol(k, ttm, params);
                const Real price = bs_call_price(spot, strike, ttm, 0.0, iv);

                RawOptionQuote q;
                q.strike = strike;
                q.ttm = ttm;
                q.is_call = true;
                q.bid = price - 0.001;
                q.ask = price + 0.001;
                q.last = price;
                q.volume = 500;
                q.open_interest = 1000;
                q.implied_vol = iv;
                q.has_iv = true;
                raw.push_back(q);
            }
            return raw;
        }

        SVIParams smile(Real a)
        {
            return SVIParams{a, 0.10, -0.40, 0.0, 0.30};
        }

        std::vector<RawOptionQuote> two_maturity_chain(Real spot)
        {
            std::vector<RawOptionQuote> raw = synthetic_slice(spot, 0.25, smile(0.02));
            const std::vector<RawOptionQuote> raw_1y = synthetic_slice(spot, 1.00, smile(0.10));
            raw.insert(raw.end(), raw_1y.begin(), raw_1y.end());
            return raw;
        }

    } // namespace

    TEST(VolSurfacePipeline, ThrowsWithFewerThanTwoUsableMaturities)
    {
        const std::vector<RawOptionQuote> raw = synthetic_slice(100.0, 0.5, smile(0.04)); // one maturity only
        EXPECT_THROW(calibrate_vol_surface(raw, 100.0, 0.0, 0.0), InvalidInput);
    }

    TEST(VolSurfacePipeline, ProducesOneReportPerUsableMaturityAndAMatchingGrid)
    {
        const std::vector<RawOptionQuote> raw = two_maturity_chain(100.0);
        const auto result = calibrate_vol_surface(raw, 100.0, 0.0, 0.0, -0.6, 0.6, 40, 20);

        EXPECT_EQ(result.cleaning_stats.raw_count, raw.size());
        ASSERT_EQ(result.slices.size(), 2u);
        EXPECT_NEAR(result.slices[0].ttm, 0.25, 1e-9);
        EXPECT_NEAR(result.slices[1].ttm, 1.00, 1e-9);
        EXPECT_TRUE(result.slices[0].converged);
        EXPECT_TRUE(result.slices[1].converged);
        EXPECT_LT(result.slices[0].rmse, 1e-2);
        EXPECT_LT(result.slices[1].rmse, 1e-2);

        ASSERT_EQ(result.calendar_arbitrage_free.size(), 1u);
        EXPECT_TRUE(result.calendar_arbitrage_free[0]);

        EXPECT_EQ(result.K_grid.size(), 40u);
        EXPECT_EQ(result.T_grid.size(), 20u);
        EXPECT_EQ(result.sigma_loc.size(), 40u * 20u);
    }

    TEST(VolSurfacePipeline, EveryGridCellIsFiniteAndPositive)
    {
        const std::vector<RawOptionQuote> raw = two_maturity_chain(100.0);
        const auto result = calibrate_vol_surface(raw, 100.0, 0.02, 0.0, -0.6, 0.6, 30, 15);

        for (const Real sigma : result.sigma_loc)
        {
            EXPECT_FALSE(std::isnan(sigma));
            EXPECT_GT(sigma, 0.0);
        }
    }

    TEST(VolSurfacePipeline, ANarrowSliceIsNotExtrapolatedPastItsQuotes)
    {
        // A short-dated slice quoted only close to the money (narrow strike
        // range) alongside a long-dated slice with the usual wide range.
        // Requesting a wide k range must not force the short slice's SVI
        // wing to extrapolate past what it actually observed -- found to
        // matter against a real AAPL chain, where a ~6-day slice implied a
        // ~600% vol at the edge of a fixed +/-0.6 log-moneyness request.
        const Real spot = 100.0;
        std::vector<RawOptionQuote> raw;
        for (Real strike = 92.5; strike <= 107.5; strike += 2.5)
        {
            const Real k = std::log(strike / spot);
            const Real iv = svi_implied_vol(k, 0.02, smile(0.005));
            const Real price = bs_call_price(spot, strike, 0.02, 0.0, iv);

            RawOptionQuote q;
            q.strike = strike;
            q.ttm = 0.02;
            q.is_call = true;
            q.bid = price - 0.001;
            q.ask = price + 0.001;
            q.last = price;
            q.volume = 500;
            q.open_interest = 1000;
            q.implied_vol = iv;
            q.has_iv = true;
            raw.push_back(q);
        }
        const std::vector<RawOptionQuote> raw_1y = synthetic_slice(spot, 1.00, smile(0.10));
        raw.insert(raw.end(), raw_1y.begin(), raw_1y.end());

        const auto result = calibrate_vol_surface(raw, spot, 0.0, 0.0, -0.6, 0.6, 30, 15);

        const Real narrow_k_min = std::log(92.5 / 100.0);
        const Real narrow_k_max = std::log(107.5 / 100.0);
        // Each slice reports the band it is trusted on: its quotes' range.
        ASSERT_EQ(result.slices.size(), 2u);
        EXPECT_NEAR(result.slices[0].band.lo, narrow_k_min, 1e-9);
        EXPECT_NEAR(result.slices[0].band.hi, narrow_k_max, 1e-9);
        // The grid's strikes span the union of the bands (WP 26 §9.3)...
        EXPECT_GT(result.k_max - result.k_min, narrow_k_max - narrow_k_min + 0.1);
        // ... but every maturity here interpolates the narrow slice, so its
        // local vol is computed on the narrow band only and flat past it:
        // no wing blow-up from extrapolating the short slice's SVI.
        for (const Real sigma_loc : result.sigma_loc)
            EXPECT_LT(sigma_loc, 3.0);
        const std::size_t nK = result.K_grid.size(), nT = result.T_grid.size();
        for (std::size_t j = 0; j < nT; ++j)
            EXPECT_EQ(result.sigma_loc[j], result.sigma_loc[nT + j]) << "column " << j << " flat below its band";
        (void)nK;
    }

    TEST(VolSurfacePipeline, ALongMaturityIsNotCappedByAShortSlicesRange)
    {
        // A three-month slice quoted within +/-7 %, then two wide ones: the
        // maturities between the wide slices get local vols past +/-7 %
        // (SPY's three-week slice, quoted to +8 %, capped its whole two-year
        // grid there before WP 26 §9.3).
        const Real spot = 100.0;
        std::vector<RawOptionQuote> raw;
        for (Real strike = 93.0; strike <= 107.0; strike += 1.0)
        {
            const Real k = std::log(strike / spot);
            const Real iv = svi_implied_vol(k, 0.25, smile(0.25 * 0.04));
            RawOptionQuote q;
            q.strike = strike;
            q.ttm = 0.25;
            q.is_call = true;
            const Real price = bs_call_price(spot, strike, 0.25, 0.0, iv);
            q.bid = price - 0.001;
            q.ask = price + 0.001;
            q.last = price;
            q.volume = 500;
            q.open_interest = 1000;
            q.implied_vol = iv;
            q.has_iv = true;
            raw.push_back(q);
        }
        for (const Real T : {0.5, 1.0})
        {
            const std::vector<RawOptionQuote> wide = synthetic_slice(spot, T, smile(T * 0.04));
            raw.insert(raw.end(), wide.begin(), wide.end());
        }
        const auto result = calibrate_vol_surface(raw, spot, 0.0, 0.0, -0.6, 0.6, 60, 30);
        const Real narrow = std::log(107.0 / 100.0);
        EXPECT_GT(result.k_max, narrow + 0.05);

        // A column between the two wide slices: its local vol still moves
        // with the strike past +7 %.
        const std::size_t nK = result.K_grid.size(), nT = result.T_grid.size();
        std::size_t j = 0;
        while (j + 1 < nT && result.T_grid[j] < 0.75)
            ++j;
        std::vector<Real> past;
        for (std::size_t i = 0; i < nK; ++i)
        {
            const Real k = std::log(result.K_grid[i] / spot);
            if (k > narrow + 0.02 && k < result.k_max - 0.02)
                past.push_back(result.sigma_loc[i * nT + j]);
        }
        ASSERT_GE(past.size(), 3u);
        EXPECT_NE(past.front(), past.back()) << "flat past +7 %: capped by the short slice";
        for (const Real sigma_loc : result.sigma_loc)
            EXPECT_LT(sigma_loc, 3.0);
    }

    // A few-day slice quoted near the money, next to two wide ones: it no
    // longer narrows the grid, and stays out of the surface.
    TEST(VolSurfacePipeline, ShortSlicesNeitherNarrowTheRangeNorEnterTheSurface)
    {
        const Real spot = 100.0;
        std::vector<RawOptionQuote> raw;
        for (const RawOptionQuote &q : synthetic_slice(spot, 0.02, smile(0.005)))
            if (q.strike >= 92.5 && q.strike <= 107.5)
                raw.push_back(q);
        for (const Real ttm : {0.25, 1.0})
        {
            const std::vector<RawOptionQuote> slice = synthetic_slice(spot, ttm, smile(ttm == 1.0 ? 0.10 : 0.02));
            raw.insert(raw.end(), slice.begin(), slice.end());
        }

        const auto result = calibrate_vol_surface(raw, spot, 0.0, 0.0, -0.6, 0.6, 30, 15);

        ASSERT_EQ(result.slices.size(), 3u);
        EXPECT_FALSE(result.slices[0].in_surface);
        EXPECT_TRUE(result.slices[1].in_surface);
        EXPECT_TRUE(result.slices[2].in_surface);
        EXPECT_LT(result.k_min, std::log(90.0 / spot)); // wider than the short slice's 92.5..107.5
        EXPECT_GT(result.k_max, std::log(110.0 / spot));
        // Columns on (0, 1]: 15 split 5 / 10 between [0, 0.25] and [0.25, 1],
        // with a column on each side of the 0.25 slice.
        ASSERT_EQ(result.T_grid.size(), 15u);
        EXPECT_NEAR(result.T_grid.front(), 0.05, 1e-12);
        EXPECT_EQ(result.T_grid[4], 0.25);
        EXPECT_EQ(result.T_grid[5], 0.25 * (1.0 + 1e-9));
        EXPECT_EQ(result.T_grid.back(), 1.0);
        for (const Real sigma_loc : result.sigma_loc)
        {
            EXPECT_GT(sigma_loc, 0.05);
            EXPECT_LT(sigma_loc, 3.0);
        }
    }

    namespace
    {
        SVISliceCalibration slice_at(Real ttm, Real a)
        {
            SVISliceCalibration s;
            s.ttm = ttm;
            s.params = smile(a);
            return s;
        }

        std::vector<Real> ttms_of(const std::vector<SVISliceCalibration> &slices, const std::vector<std::size_t> &idx)
        {
            std::vector<Real> out;
            for (const std::size_t i : idx)
                out.push_back(slices[i].ttm);
            return out;
        }
    } // namespace

    // Two slices closer than min_relative_gap are never consecutive; between
    // equally long chains, the one with more quotes wins.
    TEST(SurfaceSliceSelection, SpacesThePillarsAndBreaksTiesOnQuotes)
    {
        const std::vector<SVISliceCalibration> slices{slice_at(0.02, 0.001), slice_at(0.25, 0.02), slice_at(0.30, 0.025),
                                                      slice_at(0.5, 0.05), slice_at(1.0, 0.10)};
        EXPECT_EQ(ttms_of(slices, select_surface_slices(slices, {10, 10, 50, 10, 10}, -0.4, 0.4)),
                  (std::vector<Real>{0.30, 0.5, 1.0}));
        EXPECT_EQ(ttms_of(slices, select_surface_slices(slices, {10, 50, 10, 10, 10}, -0.4, 0.4)),
                  (std::vector<Real>{0.25, 0.5, 1.0}));
    }

    // A slice above its neighbours' variance (calendar arbitrage against the
    // ones after it) is the one left out: keeping it would end the chain.
    TEST(SurfaceSliceSelection, LeavesOutTheSliceThatContradictsTheOthers)
    {
        const std::vector<SVISliceCalibration> slices{slice_at(0.25, 0.02), slice_at(0.5, 0.20), slice_at(0.75, 0.07),
                                                      slice_at(1.0, 0.10), slice_at(1.5, 0.14)};
        const std::vector<std::size_t> kept = select_surface_slices(slices, {10, 500, 10, 10, 10}, -0.4, 0.4);
        EXPECT_EQ(ttms_of(slices, kept), (std::vector<Real>{0.25, 0.75, 1.0, 1.5}));
        for (std::size_t i = 0; i + 1 < kept.size(); ++i)
            EXPECT_TRUE(svi_slices_are_calendar_arbitrage_free(slices[kept[i]], slices[kept[i + 1]], -0.4, 0.4));
    }

    // Fewer than two slices reach min_ttm: every slice is a candidate, as
    // before the selection existed.
    TEST(SurfaceSliceSelection, FallsBackToEverySliceWhenTooFewAreLongEnough)
    {
        const std::vector<SVISliceCalibration> slices{slice_at(0.01, 0.001), slice_at(0.02, 0.002), slice_at(1.0, 0.1)};
        EXPECT_EQ(select_surface_slices(slices, {10, 10, 10}, -0.4, 0.4), (std::vector<std::size_t>{0, 1, 2}));
    }

    TEST(VolSurfacePipeline, RecoversAFlatVolatilityGridEndToEnd)
    {
        constexpr Real sigma = 0.22;
        std::vector<RawOptionQuote> raw = synthetic_slice(100.0, 0.25, SVIParams{sigma * sigma * 0.25, 0.0, 0.0, 0.0, 0.1});
        const std::vector<RawOptionQuote> raw_1y =
            synthetic_slice(100.0, 1.00, SVIParams{sigma * sigma * 1.00, 0.0, 0.0, 0.0, 0.1});
        raw.insert(raw.end(), raw_1y.begin(), raw_1y.end());

        const auto result = calibrate_vol_surface(raw, 100.0, 0.0, 0.0, -0.4, 0.4, 25, 12);

        for (const Real sigma_loc : result.sigma_loc)
            EXPECT_NEAR(sigma_loc, sigma, 5e-3);
    }

    // Issue #880: under eSSVI the local-vol grid goes on below the lowest
    // quoted strike. On SPY's market of 2026-12-04 (smoothed vols, no quote),
    // whose strikes are quoted down to 60 % of the spot at best.
    namespace
    {
        const qm_bench::Market &spy()
        {
            static const qm_bench::Market m = qm_bench::read_fixture(QM_SLV_MARKET);
            return m;
        }

        /// The surface of the fixture's slices, quoted where they were.
        VolSurfacePipelineResult spy_surface(Real grid_k_min = kESSVIGridKMin, Real quoted_width = 1.0)
        {
            const qm_bench::Market &m = spy();
            std::vector<RawOptionQuote> raw;
            for (const qm_bench::Slice &s : m.slices)
                for (int i = 0; i <= 40; ++i)
                {
                    const Real k = quoted_width * (s.k_lo + (s.k_hi - s.k_lo) * i / 40.0);
                    RawOptionQuote q;
                    q.ttm = s.ttm;
                    q.forward = m.forward(s.ttm);
                    q.discount = m.discount(s.ttm);
                    q.strike = q.forward * std::exp(k);
                    q.is_call = k >= 0.0;
                    q.implied_vol = m.implied_vol(k, &s);
                    q.has_iv = true;
                    q.bid = 1.0, q.ask = 1.02, q.last = 1.01;
                    raw.push_back(q);
                }
            CleaningParams cleaning;
            cleaning.ingestion_cleaned = true;
            return calibrate_vol_surface(raw, m.spot, m.rate, m.dividend, -0.6, 0.6, 100, 50, 6, cleaning, {}, {}, {},
                                         SurfaceModel::ESSVI, {}, &*m.curve, grid_k_min);
        }

        /// A put's price on the grid's local vol (1D PDE, no noise) against
        /// its price on the slices, in basis points of implied vol.
        Real put_gap_bp(const VolSurfacePipelineResult &r, Real strike, Time T)
        {
            const qm_bench::Market &m = spy();
            pde::PdeProblem1D p;
            p.maturity = T;
            p.payoff = [=](Real s)
            { return std::max(strike - s, Real(0.0)); };
            p.kinks = {strike};
            pde::PdeSettings1D st;
            st.space_intervals = 1600;
            st.time_steps = 800;
            const Real pde = pde::price_local_vol_pde({{1.0, p}}, *m.curve, GridLocalVol(r.K_grid, r.T_grid, r.sigma_loc),
                                                      st, 1.0, "put")
                                 .npv;
            // The slices' total variance, linear in the maturity.
            const auto hi = std::find_if(m.slices.begin(), m.slices.end(), [&](const auto &s)
                                         { return s.ttm >= T; });
            const auto lo = hi - 1;
            const Real F = m.forward(T), k = std::log(strike / F), w = (T - lo->ttm) / (hi->ttm - lo->ttm);
            const Real sd = std::sqrt((1.0 - w) * svi_total_variance(k, lo->p) + w * svi_total_variance(k, hi->p));
            const Real d1 = -k / sd + 0.5 * sd;
            const Real black = m.discount(T) * (strike * norm_cdf(sd - d1) - F * norm_cdf(-d1));
            const Real vega = m.discount(T) * F * norm_pdf(d1) * std::sqrt(T);
            return 1e4 * (pde - black) / vega;
        }
    } // namespace

    TEST(ESSVIGridWing, APutAtAnAutocallsProtectionIsRepricedByTheLocalVol)
    {
        const VolSurfacePipelineResult r = spy_surface();
        for (const Time T : {1.0, 2.0, 3.0})
        {
            EXPECT_LT(std::fabs(put_gap_bp(r, 0.6 * spy().spot, T)), 5.0) << "T = " << T;
            EXPECT_LT(std::fabs(put_gap_bp(r, spy().spot, T)), 5.0) << "at the money, T = " << T;
        }
        // The grid that stopped at the lowest quoted strike: 25, 34, 43 bp low.
        EXPECT_LT(put_gap_bp(spy_surface(0.0), 0.6 * spy().spot, 3.0), -30.0);
    }

    TEST(ESSVIGridWing, TheStrikesAboveTheLowestQuoteDoNotMove)
    {
        const VolSurfacePipelineResult r = spy_surface(), quoted = spy_surface(0.0);
        ASSERT_EQ(quoted.K_grid.size(), 100u);
        const std::size_t extra = r.K_grid.size() - 100, nT = r.T_grid.size();
        EXPECT_GT(extra, 40u);
        EXPECT_LE(r.k_min, kESSVIGridKMin);
        EXPECT_GT(r.k_min, kESSVIGridKMin - 0.02);
        EXPECT_EQ(r.quoted_k_min, quoted.k_min);
        EXPECT_EQ(quoted.quoted_k_min, quoted.k_min);
        for (std::size_t i = 0; i < 100; ++i)
        {
            EXPECT_NEAR(r.K_grid[extra + i] / quoted.K_grid[i], 1.0, 1e-12);
            for (std::size_t j = 0; j < nT; ++j)
                EXPECT_NEAR(r.sigma_loc[(extra + i) * nT + j], quoted.sigma_loc[i * nT + j], 1e-10);
        }
    }

    TEST(ESSVIGridWing, ItIsNoLongerThanTheQuotedRangeIsWide)
    {
        // Quoted on a tenth of the range: -1.3 would be ten times its width away.
        const VolSurfacePipelineResult r = spy_surface(kESSVIGridKMin, 0.1);
        EXPECT_NEAR(r.quoted_k_min - r.k_min, r.k_max - r.quoted_k_min, 1e-12);
        for (const Real sigma : r.sigma_loc)
            EXPECT_TRUE(std::isfinite(sigma) && sigma > 0.0);
    }

} // namespace quantModeling
