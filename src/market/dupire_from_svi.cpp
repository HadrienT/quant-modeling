#include "quantModeling/market/dupire_from_svi.hpp"

#include "quantModeling/market/svi.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace quantModeling
{

    // The grid's functions read a surface through total_variance(_dk, _dk2,
    // _dT), ttm_min / ttm_max, slices()[i].ttm and bracket(): SVISurface's
    // and ESSVISurface's (#381). Templates here, an overload of each below.
    template <class Surface>
    Real local_variance_t(const Surface &surface, Real k, Real T,
                          const DupireFromSVIParams &params) noexcept
    {
        constexpr Real nan = std::numeric_limits<Real>::quiet_NaN();

        const Real w = surface.total_variance(k, T);
        if (w <= 0.0)
            return nan;

        const Real dwdT = surface.total_variance_dT(k, T);
        if (dwdT < 0.0)
            return nan; // calendar arbitrage at this point

        const Real wp = surface.total_variance_dk(k, T);
        const Real wpp = surface.total_variance_dk2(k, T);
        const Real denom = svi_density_g_from_variance(k, w, wp, wpp);

        if (std::fabs(denom) < params.denom_floor)
            return nan;

        const Real local_var = dwdT / denom;
        if (local_var < 0.0)
            return nan;

        return std::clamp(local_var, params.min_local_var, params.max_local_var);
    }

    std::vector<std::size_t> nearest_valid_sources(const std::vector<Real> &grid,
                                                   std::size_t n_strikes,
                                                   std::size_t n_maturities)
    {
        // Nearest-neighbour fill, matching dupire.py's fallback: ring search
        // outward in grid-index space, good enough for the sparse, localised
        // gaps this formula produces in practice (a pervasively unstable
        // calibration should have failed its own report long before a grid is
        // built from it).
        const auto valid_at = [&](std::size_t i, std::size_t j)
        { return !std::isnan(grid[i * n_maturities + j]); };

        std::vector<std::size_t> source(grid.size(), kNoSource);
        for (std::size_t i = 0; i < n_strikes; ++i)
        {
            for (std::size_t j = 0; j < n_maturities; ++j)
            {
                if (valid_at(i, j))
                {
                    source[i * n_maturities + j] = i * n_maturities + j;
                    continue;
                }

                bool found = false;
                const std::size_t max_radius = n_strikes + n_maturities;
                for (std::size_t radius = 1; radius <= max_radius && !found; ++radius)
                {
                    for (std::size_t di = 0; di <= radius && !found; ++di)
                    {
                        const std::size_t dj = radius - di;
                        const long long signs[2] = {1, -1};
                        for (const long long si : signs)
                        {
                            for (const long long sj : signs)
                            {
                                const long long ci = static_cast<long long>(i) + si * static_cast<long long>(di);
                                const long long cj = static_cast<long long>(j) + sj * static_cast<long long>(dj);
                                if (ci < 0 || cj < 0)
                                    continue;
                                const auto ui = static_cast<std::size_t>(ci);
                                const auto uj = static_cast<std::size_t>(cj);
                                if (ui >= n_strikes || uj >= n_maturities || !valid_at(ui, uj))
                                    continue;
                                source[i * n_maturities + j] = ui * n_maturities + uj;
                                found = true;
                                break;
                            }
                            if (found)
                                break;
                        }
                    }
                }
            }
        }
        return source;
    }

    std::vector<Real> local_vol_maturities(const std::vector<Real> &ends, std::size_t n_maturities)
    {
        // Segments [0, T_1], [T_1, T_2], ... of the surface; dw/dT jumps at
        // each T_i, and a column straddling one would blend two segments.
        const Real ttm_max = ends.back();
        const std::size_t n_seg = ends.size();
        std::vector<Real> T_grid;
        if (n_maturities < 2 * n_seg)
        {
            // Too few columns to give every segment its two edges: equal steps.
            for (std::size_t j = 0; j < n_maturities; ++j)
                T_grid.push_back(ttm_max * static_cast<Real>(j + 1) / static_cast<Real>(n_maturities));
            return T_grid;
        }

        // Two columns per segment, the rest by length (largest remainder).
        const std::size_t spare = n_maturities - 2 * n_seg;
        std::vector<std::size_t> count(n_seg, 2);
        std::vector<std::pair<Real, std::size_t>> remainder;
        std::size_t given = 0;
        for (std::size_t s = 0; s < n_seg; ++s)
        {
            const Real share = static_cast<Real>(spare) * (ends[s] - (s ? ends[s - 1] : 0.0)) / ttm_max;
            const auto whole = static_cast<std::size_t>(share);
            count[s] += whole;
            given += whole;
            remainder.push_back({share - static_cast<Real>(whole), s});
        }
        std::stable_sort(remainder.begin(), remainder.end(),
                         [](const auto &x, const auto &y)
                         { return x.first > y.first; });
        for (std::size_t r = 0; given < spare; ++r, ++given)
            ++count[remainder[r].second];

        for (std::size_t s = 0; s < n_seg; ++s)
        {
            const Real a = s ? ends[s - 1] : 0.0, b = ends[s];
            const auto c = static_cast<Real>(count[s]);
            for (std::size_t j = 0; j < count[s]; ++j)
            {
                if (s == 0) // (0, T_1]: T = 0 has no variance to read
                    T_grid.push_back(b * static_cast<Real>(j + 1) / c);
                else if (j == 0) // just past T_{s-1}: the right limit, this segment's dw/dT
                    T_grid.push_back(a * (1.0 + 1e-9));
                else
                    T_grid.push_back(a + (b - a) * static_cast<Real>(j) / (c - 1.0));
            }
        }
        return T_grid;
    }

    template <class Surface>
    std::vector<Real> maturities_t(const Surface &surface, std::size_t n_maturities)
    {
        std::vector<Real> ends;
        for (const auto &s : surface.slices())
            ends.push_back(s.ttm);
        return local_vol_maturities(ends, n_maturities);
    }

    QuotedBand quoted_band(const std::vector<SVISliceQuote> &quotes, Real k_min, Real k_max)
    {
        if (quotes.empty())
            return {k_min, k_max};
        const auto [lo, hi] = std::minmax_element(quotes.begin(), quotes.end(),
                                                  [](const SVISliceQuote &a, const SVISliceQuote &b)
                                                  { return a.log_moneyness < b.log_moneyness; });
        return {std::max(k_min, lo->log_moneyness), std::min(k_max, hi->log_moneyness)};
    }

    std::vector<bool> outside_column_bands(const std::vector<Real> &K_grid, const std::vector<Real> &T_grid,
                                           Real spot, Real rate, Real dividend,
                                           const std::vector<QuotedBand> &column, const ForwardCurve *forwards)
    {
        const ForwardCurve fwd = forwards ? *forwards : ForwardCurve::flat(spot, rate, dividend);
        const std::size_t nK = K_grid.size(), nT = T_grid.size();
        std::vector<bool> out(nK * nT, false);
        for (std::size_t i = 0; i < nK; ++i)
            for (std::size_t j = 0; j < nT; ++j)
            {
                const Real k = std::log(K_grid[i] / fwd.forward(T_grid[j]));
                out[i * nT + j] = k < column[j].lo || k > column[j].hi;
            }
        return out;
    }

    std::vector<std::size_t> banded_sources(const std::vector<Real> &grid, std::size_t n_strikes,
                                            std::size_t n_maturities, const std::vector<bool> &outside)
    {
        std::vector<std::size_t> source = nearest_valid_sources(grid, n_strikes, n_maturities);
        auto valid = [&](std::size_t idx)
        { return !outside[idx] && !std::isnan(grid[idx]); };
        for (std::size_t j = 0; j < n_maturities; ++j)
            for (std::size_t i = 0; i < n_strikes; ++i)
            {
                const std::size_t idx = i * n_maturities + j;
                if (valid(idx))
                    continue;
                // The column's nearest valid cell along K: flat in the strike
                // past the band or where Dupire is unstable, within the
                // maturity. A column with no valid cell keeps the ring search.
                for (std::size_t d = 1; d < n_strikes; ++d)
                {
                    const bool down_ok = i >= d && valid((i - d) * n_maturities + j);
                    const bool up_ok = i + d < n_strikes && valid((i + d) * n_maturities + j);
                    if (down_ok || up_ok)
                    {
                        source[idx] = down_ok ? (i - d) * n_maturities + j : (i + d) * n_maturities + j;
                        break;
                    }
                }
            }
        return source;
    }

    template <class Surface>
    std::vector<QuotedBand> column_bands_t(const Surface &surface,
                                           const std::vector<QuotedBand> &slice_bands,
                                           const std::vector<Real> &T_grid)
    {
        if (slice_bands.size() != surface.slices().size())
            throw InvalidInput("local_vol_column_bands: one band per surface slice");
        std::vector<QuotedBand> out;
        out.reserve(T_grid.size());
        for (const Real T : T_grid)
        {
            const typename Surface::Bracket b = surface.bracket(T);
            const QuotedBand &upper = slice_bands[b.upper];
            if (b.lower == Surface::kZeroSlice || b.lower == b.upper)
            {
                out.push_back(upper);
                continue;
            }
            const QuotedBand &lower = slice_bands[b.lower];
            out.push_back({std::max(lower.lo, upper.lo), std::min(lower.hi, upper.hi)});
        }
        return out;
    }

    template <class Surface>
    GridLocalVol build_t(const Surface &surface, Real spot, Real rate, Real dividend,
                         Real k_min, Real k_max,
                         std::size_t n_strikes, std::size_t n_maturities,
                         const DupireFromSVIParams &params, const std::vector<QuotedBand> *slice_bands,
                         const ForwardCurve *forwards)
    {
        // The strikes' forwards: the curve's, or the flat one (the same bits
        // as spot e^{(rate - dividend) T}).
        const ForwardCurve fwd = forwards ? *forwards : ForwardCurve::flat(spot, rate, dividend);
        const std::vector<Real> T_grid = maturities_t(surface, n_maturities);

        // Strike grid: fixed log-moneyness band, converted to strikes at the
        // mid-maturity forward -- same convention as
        // api/app/local_vol/dupire.py's calibrate_dupire.
        const Real T_mid = 0.5 * (surface.ttm_min() + surface.ttm_max());
        const Real F_mid = fwd.forward(T_mid);
        std::vector<Real> K_grid(n_strikes);
        for (std::size_t i = 0; i < n_strikes; ++i)
        {
            const Real t = (n_strikes > 1) ? static_cast<Real>(i) / static_cast<Real>(n_strikes - 1) : 0.0;
            K_grid[i] = F_mid * std::exp(k_min + t * (k_max - k_min));
        }

        std::vector<bool> outside;
        if (slice_bands != nullptr)
            outside = outside_column_bands(K_grid, T_grid, spot, rate, dividend,
                                           column_bands_t(surface, *slice_bands, T_grid), forwards);
        std::vector<Real> loc_var(n_strikes * n_maturities);
        for (std::size_t i = 0; i < n_strikes; ++i)
        {
            for (std::size_t j = 0; j < n_maturities; ++j)
            {
                const Real T = T_grid[j];
                const Real F_T = fwd.forward(T);
                const Real k = std::log(K_grid[i] / F_T);
                const std::size_t idx = i * n_maturities + j;
                loc_var[idx] = !outside.empty() && outside[idx] ? std::numeric_limits<Real>::quiet_NaN()
                                                                : local_variance_t(surface, k, T, params);
            }
        }

        const std::vector<std::size_t> source = outside.empty()
                                                    ? nearest_valid_sources(loc_var, n_strikes, n_maturities)
                                                    : banded_sources(loc_var, n_strikes, n_maturities, outside);

        std::vector<Real> sigma_loc(loc_var.size());
        for (std::size_t idx = 0; idx < loc_var.size(); ++idx)
        {
            const Real v = source[idx] == kNoSource ? params.min_local_var : loc_var[source[idx]];
            sigma_loc[idx] = std::sqrt(std::clamp(v, params.min_local_var, params.max_local_var));
        }

        return GridLocalVol(std::move(K_grid), T_grid, std::move(sigma_loc));
    }

    Real svi_surface_local_variance(const SVISurface &surface, Real k, Real T, const DupireFromSVIParams &params) noexcept
    {
        return local_variance_t(surface, k, T, params);
    }
    std::vector<Real> local_vol_maturities(const SVISurface &surface, std::size_t n_maturities)
    {
        return maturities_t(surface, n_maturities);
    }
    std::vector<QuotedBand> local_vol_column_bands(const SVISurface &surface, const std::vector<QuotedBand> &slice_bands,
                                                   const std::vector<Real> &T_grid)
    {
        return column_bands_t(surface, slice_bands, T_grid);
    }
    GridLocalVol build_local_vol_grid(const SVISurface &surface, Real spot, Real rate, Real dividend, Real k_min, Real k_max,
                                      std::size_t n_strikes, std::size_t n_maturities,
                                      const DupireFromSVIParams &params, const std::vector<QuotedBand> *slice_bands,
                                      const ForwardCurve *forwards)
    {
        return build_t(surface, spot, rate, dividend, k_min, k_max, n_strikes, n_maturities, params, slice_bands,
                       forwards);
    }

    Real svi_surface_local_variance(const ESSVISurface &surface, Real k, Real T, const DupireFromSVIParams &params) noexcept
    {
        return local_variance_t(surface, k, T, params);
    }
    std::vector<Real> local_vol_maturities(const ESSVISurface &surface, std::size_t n_maturities)
    {
        return maturities_t(surface, n_maturities);
    }
    std::vector<QuotedBand> local_vol_column_bands(const ESSVISurface &surface, const std::vector<QuotedBand> &slice_bands,
                                                   const std::vector<Real> &T_grid)
    {
        return column_bands_t(surface, slice_bands, T_grid);
    }
    GridLocalVol build_local_vol_grid(const ESSVISurface &surface, Real spot, Real rate, Real dividend, Real k_min, Real k_max,
                                      std::size_t n_strikes, std::size_t n_maturities,
                                      const DupireFromSVIParams &params, const std::vector<QuotedBand> *slice_bands,
                                      const ForwardCurve *forwards)
    {
        return build_t(surface, spot, rate, dividend, k_min, k_max, n_strikes, n_maturities, params, slice_bands,
                       forwards);
    }

} // namespace quantModeling
