#ifndef MARKET_VOL_SURFACE_PIPELINE_HPP
#define MARKET_VOL_SURFACE_PIPELINE_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/andreasen_huge.hpp"
#include "quantModeling/market/calibration/levenberg_marquardt.hpp"
#include "quantModeling/market/dupire_from_svi.hpp"
#include "quantModeling/market/essvi.hpp"
#include "quantModeling/market/raw_vol_surface.hpp"
#include "quantModeling/market/svi.hpp"
#include "quantModeling/market/svi_calibration.hpp"

#include <cstddef>
#include <vector>

namespace quantModeling
{

    /// Per-maturity calibration diagnostics -- the raw material for the
    /// calibration-report screen (blueprint/wp/15-future-quant-surfaces.md §1:
    /// RMSE in vol points, worst point, iterations, arbitrage status).
    struct VolSurfaceSliceReport
    {
        Real ttm = 0.0;
        SVIParams params;
        Real rmse = 0.0;           ///< implied-vol points
        Real worst_residual = 0.0; ///< implied-vol points
        std::size_t n_quotes = 0;
        std::size_t iterations = 0;
        bool converged = false;
        bool butterfly_arbitrage_free = false;
        /// Whether the slice is one of the maturities the local-vol grid is
        /// built from (see select_surface_slices). A slice left out is still
        /// calibrated and reported, for display and for Heston's fit.
        bool in_surface = false;
        /// eSSVI: the slice was one of calibrate_essvi_slices' inputs (past
        /// min_ttm). Its quotes moved the term structure even when it is not
        /// in the surface, so the superbucket reads them. Andreasen-Huge: the
        /// slice is one of the expiries the local vol was fitted to.
        bool in_calibration = false;
        /// Andreasen-Huge only, on the slices in_calibration: the local vol's
        /// nodes in log-moneyness and its levels on the interval that ends at
        /// ttm (AndreasenHugeSlice). `rmse`, `worst_residual`, `iterations`
        /// and `converged` are then that fit's, while `params` stay the
        /// slice's own SVI fit, a formula for the smile where one is read.
        std::vector<Real> level_nodes;
        std::vector<Real> levels;
        /// The cleaned quotes the slice was fitted to (log-moneyness, implied
        /// vol, weight): the market the superbucket differentiates against.
        std::vector<SVISliceQuote> quotes;
        /// The log-moneyness band the slice's SVI is trusted on
        /// (quoted_band(), WP 26 §9.3).
        QuotedBand band;
    };

    struct VolSurfacePipelineResult
    {
        CleaningStats cleaning_stats;
        std::vector<VolSurfaceSliceReport> slices; ///< sorted by ttm

        /// calendar_arbitrage_free[i] holds for the pair (slices[i], slices[i+1]);
        /// size is slices.size() - 1.
        std::vector<bool> calendar_arbitrage_free;

        /// The local-vol grid, K-major: sigma_loc[i*T_grid.size()+j] =
        /// sigma_loc(K_grid[i], T_grid[j]) -- exactly the layout
        /// quantmodeling's existing LocalVolInput (K_grid/T_grid/sigma_loc_flat)
        /// expects, unchanged.
        std::vector<Real> K_grid;
        std::vector<Real> T_grid;
        std::vector<Real> sigma_loc;

        /// The log-moneyness range of the grid's strikes: the union of the
        /// bands of the slices the surface is built from (quoted_band(),
        /// within the caller's request). Each maturity's local vol is only
        /// computed on its own band (VolSurfaceSliceReport::band, WP 26
        /// §9.3); a display grid built from `slices` should leave out what
        /// lies outside the bands of the two slices it interpolates.
        ///
        /// Under eSSVI the grid goes further down than the bands, to
        /// essvi_grid_k_min: k_min and K_grid.size() are then the extended
        /// grid's, which is what the superbucket rebuilds it from.
        Real k_min = 0.0;
        Real k_max = 0.0;
        /// The low end of that union of bands, before eSSVI's extension: what
        /// a display of the quoted surface starts at. k_min under SVI.
        Real quoted_k_min = 0.0;
    };

    /// How far down in log-moneyness the local-vol grid goes under eSSVI:
    /// about 30 % of the spot (#880). The strikes stopped at the lowest quoted
    /// one, 60 % of the spot at best, and GridLocalVol is flat below: the
    /// paths that end under an autocall's 60 % protection then diffused at a
    /// local vol lower than the surface's, and SPY's three-year 60 % put came
    /// out 43 bp of implied vol under the surface it was built from.
    inline constexpr Real kESSVIGridKMin = -1.3;

    /// What the local-vol grid is built from (#381).
    enum class SurfaceModel
    {
        /// Independent SVI slices, the longest calendar-free chain of them
        /// (select_surface_slices), total variance linear in T.
        SVI,
        /// Extended SSVI calibrated slice by slice under the no-arbitrage
        /// conditions (market/essvi.hpp): every slice with enough quotes
        /// enters unless its feasible set is empty, the surface between them
        /// is free of static arbitrage, and its local vol is computed on the
        /// whole grid (no band: its wings are arbitrage-free too).
        ESSVI,
        /// Local vols fitted to the quotes through the forward equation,
        /// expiry after expiry (market/andreasen_huge.hpp, #917): closer to
        /// the quotes than eSSVI, free of static arbitrage, no Dupire. The
        /// grid takes the strikes and the maturities its levels need, at
        /// least n_strikes and n_maturities of them; `in_surface` marks the
        /// expiries past SurfaceSliceSelection::min_ttm, for what reads the
        /// SVI fits.
        AndreasenHuge,
    };

    /// The widest step of the strikes' log-moneyness on an Andreasen-Huge
    /// grid: the one its gamma was measured on without a spike (#917).
    inline constexpr Real kAndreasenHugeGridStep = 0.01;

    /// Which calibrated slices the local-vol surface is built from.
    struct SurfaceSliceSelection
    {
        /// Slices shorter than this (in years) do not enter the surface. The
        /// grid starts at the first kept slice; GridLocalVol holds its first
        /// column flat before it. (Each kept slice bounds only the
        /// maturities next to it, through its band: quoted_band(), WP 26
        /// §9.3; the reach rule that let a slice quoted far enough out stop
        /// narrowing one grid-wide range is gone with that range.)
        Real min_ttm = 0.05;
        /// Consecutive surface slices are at least this far apart,
        /// T_next >= (1 + min_relative_gap) T. Linear total variance makes
        /// dw/dT the slope between two slices, so its error is about twice
        /// the fit error over T_next - T: two slices 0.02y apart turned
        /// fit noise of a vol point into local vols of 1 % or 70 %.
        Real min_relative_gap = 0.25;
    };

    /**
     * The slices the surface is built from, as indices into `slices` (sorted
     * by ttm): among the candidates (ttm >= min_ttm), the chain with the
     * most slices (then the most quotes) in which every consecutive pair is calendar-arbitrage-free
     * on [k_min, k_max] and spaced by min_relative_gap -- a longest path in
     * the DAG of admissible pairs, O(n^2) calendar checks. With `bands`
     * (one per slice, quoted_band()), a pair is checked on the intersection
     * of its two bands instead of [k_min, k_max] (WP 26 §9.3): the wings
     * neither slice is quoted on are not read.
     *
     * Independent SVI fits of a real chain are not calendar-consistent: on
     * SPY, the at-the-money total variance of consecutive long slices goes
     * up and down by a third, and Dupire turns every decrease into a
     * negative local variance. The chain keeps the maturities that agree
     * with each other and leaves out the ones that contradict them. Linear
     * interpolation in T between two calendar-free slices is itself
     * calendar-free, so every column of the grid has dw/dT >= 0.
     *
     * Falls back to every candidate (or every slice, when fewer than two
     * reach min_ttm) if no chain of two exists, so a pathological chain
     * still yields a grid -- with the nearest-valid fill doing the rest, as
     * before.
     */
    std::vector<std::size_t> select_surface_slices(const std::vector<SVISliceCalibration> &slices,
                                                   const std::vector<std::size_t> &n_quotes, Real k_min,
                                                   Real k_max, const SurfaceSliceSelection &selection = {},
                                                   const std::vector<QuotedBand> *bands = nullptr);

    /**
     * The full pipeline, raw quotes in, a local-vol grid out: clean
     * (RawVolSurface), calibrate one SVI slice per maturity with enough
     * cleaned quotes (calibrate_svi_slice), interpolate into a surface
     * (SVISurface), build the grid (build_local_vol_grid).
     *
     * Throws InvalidInput if fewer than 2 maturities end up with at least
     * min_quotes_per_slice cleaned quotes -- SVISurface needs at least 2
     * slices, and a single slice is not a surface.
     *
     * k_min/k_max are a request: each slice is trusted on its quotes'
     * range within it (quoted_band()), each grid maturity's local vol is
     * computed on the intersection of the two slices it interpolates and is
     * flat in the strike past it (banded_sources()), and the grid's strikes
     * span the union of the kept slices' bands (VolSurfacePipelineResult::
     * k_min). A fixed range wide enough for a one-year slice would force a
     * one-week slice's SVI wing to extrapolate far past its data --
     * svi_implied_vol divides total variance by T, so the same wing
     * curvature that is a small effect at T=1 becomes a large one at T=1/52
     * -- and one range for every maturity, the intersection of the slices',
     * let the narrowest short slice cap the long ones (WP 26 §9.3).
     *
     * Under eSSVI there is no band, the wings being arbitrage-free, and the
     * strikes are carried below the lowest quoted one, down to
     * essvi_grid_k_min, at the same spacing: the n_strikes nodes asked for
     * stay where they were and the grid returned has more. It is never
     * carried further below the lowest quoted strike than the quoted range is
     * wide, and nothing is added when essvi_grid_k_min is not below it.
     */
    VolSurfacePipelineResult calibrate_vol_surface(
        std::vector<RawOptionQuote> raw_quotes, Real spot, Real rate, Real dividend,
        Real k_min = -0.6, Real k_max = 0.6,
        std::size_t n_strikes = 100, std::size_t n_maturities = 50,
        std::size_t min_quotes_per_slice = 6,
        const CleaningParams &cleaning_params = {},
        const calibration::LevenbergMarquardtSettings &lm_settings = {},
        const DupireFromSVIParams &dupire_params = {},
        const SurfaceSliceSelection &selection = {},
        SurfaceModel surface_model = SurfaceModel::SVI,
        const ESSVICalibrationSettings &essvi = {},
        const ForwardCurve *forwards = nullptr,
        Real essvi_grid_k_min = kESSVIGridKMin,
        const AndreasenHugeSettings &andreasen_huge = {});

} // namespace quantModeling

#endif
