#include "quantModeling/market/vol_surface_pipeline.hpp"

#include "quantModeling/market/essvi.hpp"

#include "quantModeling/market/svi_surface.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <utility>

namespace quantModeling
{

    std::vector<std::size_t> select_surface_slices(const std::vector<SVISliceCalibration> &slices,
                                                   const std::vector<std::size_t> &n_quotes, Real k_min,
                                                   Real k_max, const SurfaceSliceSelection &selection,
                                                   const std::vector<QuotedBand> *bands)
    {
        std::vector<std::size_t> candidates;
        for (std::size_t i = 0; i < slices.size(); ++i)
            if (slices[i].ttm >= selection.min_ttm)
                candidates.push_back(i);
        if (candidates.size() < 2)
        {
            candidates.resize(slices.size());
            for (std::size_t i = 0; i < slices.size(); ++i)
                candidates[i] = i;
        }

        // Longest path in the DAG whose edges are the admissible consecutive
        // pairs (candidates are in maturity order): the most slices, then
        // the most quotes. Slices first, because each one is a pillar of the
        // term structure; quotes only break ties, as a slice with many
        // quotes is not more right about its level than its neighbours (on
        // SPY, weighting by quotes kept a 150-quote slice two vol points
        // above the others and dropped the three that followed it).
        using Score = std::pair<std::size_t, std::size_t>; // (slices, quotes)
        const std::size_t n = candidates.size();
        std::vector<Score> best(n);
        std::vector<std::size_t> previous(n, n);
        for (std::size_t j = 0; j < n; ++j)
        {
            const SVISliceCalibration &longer = slices[candidates[j]];
            const std::size_t quotes = n_quotes[candidates[j]];
            best[j] = {1, quotes};
            for (std::size_t i = 0; i < j; ++i)
            {
                const SVISliceCalibration &shorter = slices[candidates[i]];
                const Score through{best[i].first + 1, best[i].second + quotes};
                Real lo = k_min, hi = k_max;
                if (bands != nullptr)
                {
                    lo = std::max((*bands)[candidates[i]].lo, (*bands)[candidates[j]].lo);
                    hi = std::min((*bands)[candidates[i]].hi, (*bands)[candidates[j]].hi);
                }
                if (through <= best[j] || longer.ttm < (1.0 + selection.min_relative_gap) * shorter.ttm ||
                    !(hi > lo) || !svi_slices_are_calendar_arbitrage_free(shorter, longer, lo, hi))
                    continue;
                best[j] = through;
                previous[j] = i;
            }
        }
        std::size_t last = 0;
        for (std::size_t j = 1; j < n; ++j)
            if (best[j] > best[last])
                last = j;
        std::vector<std::size_t> chain;
        for (std::size_t j = last; j != n; j = previous[j])
            chain.push_back(candidates[j]);
        std::reverse(chain.begin(), chain.end());
        return chain.size() >= 2 ? chain : candidates;
    }

    VolSurfacePipelineResult calibrate_vol_surface(
        std::vector<RawOptionQuote> raw_quotes, Real spot, Real rate, Real dividend,
        Real k_min, Real k_max,
        std::size_t n_strikes, std::size_t n_maturities,
        std::size_t min_quotes_per_slice,
        const CleaningParams &cleaning_params,
        const calibration::LevenbergMarquardtSettings &lm_settings,
        const DupireFromSVIParams &dupire_params,
        const SurfaceSliceSelection &selection,
        SurfaceModel surface_model,
        const ESSVICalibrationSettings &essvi, const ForwardCurve *forwards, Real essvi_grid_k_min,
        const AndreasenHugeSettings &andreasen_huge)
    {
        RawVolSurface raw_surface(std::move(raw_quotes), spot, rate, dividend, cleaning_params);

        std::map<Real, std::size_t> quotes_per_ttm;
        for (const auto &q : raw_surface.quotes())
            ++quotes_per_ttm[q.ttm];

        std::vector<Real> maturities;
        for (const auto &[ttm, count] : quotes_per_ttm)
            if (count >= min_quotes_per_slice)
                maturities.push_back(ttm);

        if (maturities.size() < 2)
            throw InvalidInput(
                "calibrate_vol_surface: fewer than 2 maturities have at least "
                "min_quotes_per_slice cleaned quotes -- cannot build a surface");

        std::vector<SVISliceCalibration> calibrations;
        std::vector<VolSurfaceSliceReport> reports;
        calibrations.reserve(maturities.size());
        reports.reserve(maturities.size());

        for (const Real ttm : maturities)
        {
            std::vector<SVISliceQuote> slice_quotes = svi_quotes_from_raw_surface(raw_surface, ttm);
            SVISliceCalibration calibration = calibrate_svi_slice(slice_quotes, ttm, lm_settings);

            VolSurfaceSliceReport report;
            report.ttm = ttm;
            report.params = calibration.params;
            report.rmse = calibration.report.rmse;
            report.worst_residual = calibration.report.worst_residual;
            report.n_quotes = slice_quotes.size();
            report.iterations = calibration.report.iterations;
            report.converged = calibration.report.converged;
            report.butterfly_arbitrage_free = calibration.butterfly_arbitrage_free;
            report.quotes = std::move(slice_quotes);

            calibrations.push_back(std::move(calibration));
            reports.push_back(std::move(report));
        }

        // A band per slice (WP 26 §9.3): its quoted log-moneyness range.
        // A fixed k range that looks reasonable
        // for a one-year slice is a wild extrapolation for a one-week one:
        // svi_implied_vol = sqrt(w(k)/T) divides by a tiny T, so whatever
        // wing curvature exists past the quotes is massively amplified on
        // the shortest maturity (found against a real AAPL chain: a ~6-day
        // slice implying ~600 % vol at k = 0.6). The grid used to clamp
        // every maturity to the intersection of the slices' ranges, so the
        // narrowest short slice capped the long ones too (SPY: a three-week
        // slice quoted to +8 % capped the two-year grid there). Now each
        // maturity's local vol is computed on its own band only -- the
        // intersection of the two slices it interpolates -- and the grid's
        // strikes span the union.
        std::vector<QuotedBand> bands;
        for (std::size_t i = 0; i < reports.size(); ++i)
        {
            reports[i].band = quoted_band(reports[i].quotes, k_min, k_max);
            bands.push_back(reports[i].band);
        }

        std::vector<bool> calendar_ok(calibrations.size() - 1);
        for (std::size_t i = 0; i + 1 < calibrations.size(); ++i)
        {
            const Real lo = std::max(bands[i].lo, bands[i + 1].lo), hi = std::min(bands[i].hi, bands[i + 1].hi);
            calendar_ok[i] = hi > lo && svi_slices_are_calendar_arbitrage_free(calibrations[i], calibrations[i + 1], lo, hi);
        }

        if (surface_model == SurfaceModel::ESSVI)
        {
            // Every slice past min_ttm, in maturity order (reports are), fitted
            // under the conditions of the ones before it.
            std::vector<std::size_t> idx;
            std::vector<std::vector<SVISliceQuote>> slice_quotes;
            std::vector<Real> ttms;
            for (std::size_t i = 0; i < reports.size(); ++i)
                if (reports[i].ttm >= selection.min_ttm)
                {
                    idx.push_back(i);
                    reports[i].in_calibration = true;
                    slice_quotes.push_back(reports[i].quotes);
                    ttms.push_back(reports[i].ttm);
                }
            const std::vector<ESSVISliceFit> fits = calibrate_essvi_slices(slice_quotes, ttms, essvi);
            const std::vector<bool> pillar = essvi_surface_pillars(fits, essvi.surface_min_relative_gap);
            Real lo = std::numeric_limits<Real>::infinity(), hi = -std::numeric_limits<Real>::infinity();
            std::size_t feasible = 0;
            std::vector<ESSVISliceFit> pillars;
            for (std::size_t s = 0; s < fits.size(); ++s)
            {
                if (!fits[s].feasible)
                    continue;
                ++feasible;
                VolSurfaceSliceReport &r = reports[idx[s]];
                // Every feasible slice reports its eSSVI fit; the pillars alone
                // build the surface (essvi_surface_pillars).
                r.params = essvi_to_svi(fits[s].params);
                r.rmse = fits[s].rmse;
                r.worst_residual = fits[s].worst_residual;
                r.converged = true;
                r.butterfly_arbitrage_free = true;
                if (!pillar[s])
                    continue;
                pillars.push_back(fits[s]);
                r.in_surface = true;
                lo = std::min(lo, r.band.lo);
                hi = std::max(hi, r.band.hi);
            }
            if (feasible < 1)
                throw InvalidInput("calibrate_vol_surface: no maturity admits an arbitrage-free eSSVI slice");
            if (hi > lo)
                k_min = lo, k_max = hi;
            const Real quoted_k_min = k_min;
            if (n_strikes >= 2 && essvi_grid_k_min < k_min)
            {
                // Whole steps below the lowest strike, so that the nodes above
                // do not move; at most as many as there are above, so that a
                // chain quoted on a narrow range is not extrapolated far past it.
                const Real step = (k_max - k_min) / static_cast<Real>(n_strikes - 1);
                const std::size_t extra = std::min(
                    static_cast<std::size_t>(std::ceil((k_min - essvi_grid_k_min) / step)), n_strikes - 1);
                k_min -= static_cast<Real>(extra) * step;
                n_strikes += extra;
            }
            const ESSVISurface surface(std::move(pillars));
            GridLocalVol grid =
                build_local_vol_grid(surface, spot, rate, dividend, k_min, k_max, n_strikes, n_maturities, dupire_params,
                                     nullptr, forwards);
            VolSurfacePipelineResult result;
            result.cleaning_stats = raw_surface.stats();
            result.slices = std::move(reports);
            result.calendar_arbitrage_free = std::move(calendar_ok);
            result.K_grid = grid.K_grid();
            result.T_grid = grid.T_grid();
            result.sigma_loc = grid.sigma_loc();
            result.k_min = k_min;
            result.k_max = k_max;
            result.quoted_k_min = quoted_k_min;
            return result;
        }

        if (surface_model == SurfaceModel::AndreasenHuge)
        {
            std::vector<std::vector<SVISliceQuote>> all, fitted;
            std::vector<Real> ttms;
            for (const VolSurfaceSliceReport &r : reports)
                all.push_back(r.quotes);
            const std::vector<bool> keep = andreasen_huge_expiries(all, maturities, andreasen_huge);
            std::vector<std::size_t> idx;
            for (std::size_t i = 0; i < keep.size(); ++i)
                if (keep[i])
                {
                    idx.push_back(i);
                    fitted.push_back(std::move(all[i]));
                    ttms.push_back(maturities[i]);
                }
            if (idx.empty())
                throw InvalidInput("calibrate_vol_surface: no maturity has enough quotes for an Andreasen-Huge fit");
            const AndreasenHugeSurface surface = calibrate_andreasen_huge(fitted, ttms, andreasen_huge);
            Real quoted_k_min = std::numeric_limits<Real>::infinity();
            for (std::size_t s = 0; s < idx.size(); ++s)
            {
                VolSurfaceSliceReport &r = reports[idx[s]];
                const AndreasenHugeSlice &fit = surface.slices()[s];
                r.in_calibration = true;
                r.in_surface = r.ttm >= selection.min_ttm;
                r.rmse = fit.rmse;
                r.worst_residual = fit.worst_residual;
                r.iterations = fit.iterations;
                r.converged = fit.converged;
                r.level_nodes = fit.nodes;
                r.levels = fit.levels;
                quoted_k_min = std::min(quoted_k_min, r.band.lo);
            }
            const ForwardCurve fwd = forwards ? *forwards : ForwardCurve::flat(spot, rate, dividend);
            const std::vector<Real> T_grid = andreasen_huge_maturities(surface, fwd, n_maturities);
            const AndreasenHugeRange range = andreasen_huge_grid_range(surface, fwd, T_grid);
            const auto cells = static_cast<std::size_t>(std::ceil((range.k_max - range.k_min) / kAndreasenHugeGridStep));
            GridLocalVol grid = build_local_vol_grid(surface, fwd, range.k_min, range.k_max,
                                                     std::max(n_strikes, cells + 1), T_grid);
            VolSurfacePipelineResult result;
            result.cleaning_stats = raw_surface.stats();
            result.slices = std::move(reports);
            result.calendar_arbitrage_free = std::move(calendar_ok);
            result.K_grid = grid.K_grid();
            result.T_grid = grid.T_grid();
            result.sigma_loc = grid.sigma_loc();
            result.k_min = range.k_min;
            result.k_max = range.k_max;
            result.quoted_k_min = std::max(quoted_k_min, range.k_min);
            return result;
        }

        std::vector<std::size_t> n_quotes;
        for (const auto &report : reports)
            n_quotes.push_back(report.n_quotes);
        std::vector<SVISliceCalibration> kept;
        std::vector<QuotedBand> kept_bands;
        Real grid_k_min = std::numeric_limits<Real>::infinity(), grid_k_max = -std::numeric_limits<Real>::infinity();
        for (const std::size_t i : select_surface_slices(calibrations, n_quotes, k_min, k_max, selection, &bands))
        {
            reports[i].in_surface = true;
            kept.push_back(calibrations[i]);
            kept_bands.push_back(bands[i]);
            grid_k_min = std::min(grid_k_min, bands[i].lo);
            grid_k_max = std::max(grid_k_max, bands[i].hi);
        }
        if (grid_k_max > grid_k_min)
        {
            k_min = grid_k_min;
            k_max = grid_k_max;
        }

        // SVISurface sorts its slices by maturity: the bands follow them.
        std::vector<std::size_t> order(kept.size());
        for (std::size_t s = 0; s < order.size(); ++s)
            order[s] = s;
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b)
                  { return kept[a].ttm < kept[b].ttm; });
        std::vector<QuotedBand> sorted_bands;
        for (const std::size_t s : order)
            sorted_bands.push_back(kept_bands[s]);

        SVISurface surface(std::move(kept));
        GridLocalVol grid = build_local_vol_grid(surface, spot, rate, dividend, k_min, k_max, n_strikes, n_maturities,
                                                 dupire_params, &sorted_bands, forwards);

        VolSurfacePipelineResult result;
        result.cleaning_stats = raw_surface.stats();
        result.slices = std::move(reports);
        result.calendar_arbitrage_free = std::move(calendar_ok);
        result.K_grid = grid.K_grid();
        result.T_grid = grid.T_grid();
        result.sigma_loc = grid.sigma_loc();
        result.k_min = k_min;
        result.k_max = k_max;
        result.quoted_k_min = k_min;
        return result;
    }

} // namespace quantModeling
