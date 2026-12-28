#ifndef MARKET_ANDREASEN_HUGE_HPP
#define MARKET_ANDREASEN_HUGE_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/market/svi_calibration.hpp"
#include "quantModeling/models/volatility.hpp"

#include <cstddef>
#include <vector>

/**
 * @file andreasen_huge.hpp
 * @brief A local-vol surface fitted to option quotes through the forward
 *        equation itself, expiry after expiry (issue #917,
 *        blueprint/wp/30-vol-surface.md §7).
 *
 * J. Andreasen, B. Huge, "Volatility interpolation", Risk, March 2011: between
 * two expiries the local vol is a function of the strike alone, theta_i(x),
 * x = ln(K / F_T), and the normalised calls c(T, x) = E[(S_T / F_T - e^x)^+]
 * go from one expiry to the next by the forward equation
 *
 *     c_T = theta_i(x)^2 / 2 (c_xx - c_x).
 *
 * The paper takes ONE implicit step per expiry and reads the surface between
 * expiries off a shorter step. That is arbitrage-free, but its local vol is
 * not theta: from the payoff, one step of size T gives a Laplace density, and
 * Dupire on it returns, with a flat theta and a = sqrt(2 / (theta^2 T)),
 *
 *     sigma_loc^2(T, x) = theta^2 (1 + a |x|) / 2,
 *
 * a V at the spot that narrows as T falls: a gamma spike at the money, on a
 * flat market with exact quotes (#917). Here each interval is solved to
 * convergence instead (Crank-Nicolson, after four implicit steps off the
 * payoff's kink), the levels are fitted through that solve, and theta_i(x) IS
 * the local vol, constant in T between two expiries. It is positive, so the
 * surface it generates is free of static arbitrage, and no Dupire quotient is
 * taken.
 */

namespace quantModeling
{

    struct AndreasenHugeSettings
    {
        /// Weight of the second differences of the log levels across nodes,
        /// against the fit's weighted rms error in vol points (0.01). 0.2: the
        /// smallest of those measured whose gamma at the spot is within 10 %
        /// for bumps of 0.25 % and 4 % on SPY, TSLA and NVDA (#917).
        Real smoothing = 0.2;
        /// Levels per expiry: one per five quotes, at least three, at most this.
        std::size_t max_nodes = 12;
        /// Expiries fitted: at least this far apart in relative maturity
        /// (andreasen_huge_expiries), as eSSVI's pillars, and not before
        /// min_ttm, where a step of the x grid is no longer small against
        /// the smile. min_quotes: an expiry with fewer is not fitted.
        Real min_relative_gap = 0.25;
        Real min_ttm = 0.01;
        std::size_t min_quotes = 6;
        /// The forward equation's grid: ln(K / F) from -x_down to x_up at
        /// least, wider when the quotes' variance asks for it, step dx.
        Real x_down = 2.0;
        Real x_up = 1.2;
        Real dx = 0.0025;
        std::size_t first_steps = 30; ///< time steps from the payoff, graded
        std::size_t next_steps = 8;   ///< time steps between two expiries
        /// Bounds of a level.
        Real min_vol = 0.01;
        Real max_vol = 5.0;
    };

    /// One expiry's levels: the local vol on (previous expiry, ttm], linear in
    /// x between the nodes and flat past them.
    struct AndreasenHugeSlice
    {
        Real ttm = 0.0;
        std::vector<Real> nodes;  ///< x = ln(K / F_T), increasing
        std::vector<Real> levels; ///< theta_i at the nodes
        Real rmse = 0.0;          ///< weighted, in implied vol (to first order)
        Real worst_residual = 0.0;
        std::size_t iterations = 0;
        bool converged = false;

        Real local_vol(Real x) const noexcept;
    };

    /// The slices, in maturity order. Before the first expiry its levels, past
    /// the last one the last one's.
    class AndreasenHugeSurface
    {
      public:
        explicit AndreasenHugeSurface(std::vector<AndreasenHugeSlice> slices);

        const std::vector<AndreasenHugeSlice> &slices() const noexcept { return slices_; }
        /// The slice whose levels hold at T: the first with T <= ttm.
        std::size_t slice_at(Real T) const noexcept;
        Real local_vol(Real x, Real T) const noexcept { return slices_[slice_at(T)].local_vol(x); }

      private:
        std::vector<AndreasenHugeSlice> slices_;
    };

    /// Which expiries are fitted: the first past min_ttm with enough quotes,
    /// then each one at least (1 + min_relative_gap) times the last kept, and
    /// the longest always (it replaces the last kept when too close to it,
    /// unless that is the first). `ttms` increasing.
    std::vector<bool> andreasen_huge_expiries(const std::vector<std::vector<SVISliceQuote>> &quotes,
                                              const std::vector<Real> &ttms, const AndreasenHugeSettings &settings = {});

    /**
     * Fits every expiry given, in order (`ttms` increasing): weighted least
     * squares on the quotes' prices over their vegas -- an implied-vol error
     * to first order -- plus the smoothing. Throws InvalidInput on fewer than
     * three quotes in an expiry, or maturities out of order.
     */
    AndreasenHugeSurface calibrate_andreasen_huge(const std::vector<std::vector<SVISliceQuote>> &quotes,
                                                  const std::vector<Real> &ttms,
                                                  const AndreasenHugeSettings &settings = {});

    /// The columns of the surface's local-vol grid: at least three per
    /// interval on average, on local_vol_maturities (a column at each expiry and one just
    /// past it, where the local vol jumps), whatever `n_maturities` asks for.
    /// The local vol is constant in T at a fixed x, but the grid's strikes are
    /// not at a fixed x when the forward moves: a discrete dividend, two
    /// pillars of the curve a moment apart, gets a column on each side too.
    /// Without them SPY's local vol was 8 bp off at six months (#917).
    std::vector<Real> andreasen_huge_maturities(const AndreasenHugeSurface &surface, const ForwardCurve &forwards,
                                                std::size_t n_maturities);

    /// The log-moneyness range, against the forward at the middle maturity as
    /// build_local_vol_grid, that holds every node of every column: past it
    /// the local vol is flat, as GridLocalVol past its strikes.
    struct AndreasenHugeRange
    {
        Real k_min = 0.0;
        Real k_max = 0.0;
    };
    AndreasenHugeRange andreasen_huge_grid_range(const AndreasenHugeSurface &surface, const ForwardCurve &forwards,
                                                 const std::vector<Real> &T_grid);

    /// The surface's local vol on n_strikes strikes, equal steps of
    /// log-moneyness on [k_min, k_max], and the given columns.
    GridLocalVol build_local_vol_grid(const AndreasenHugeSurface &surface, const ForwardCurve &forwards, Real k_min,
                                      Real k_max, std::size_t n_strikes, const std::vector<Real> &T_grid);

    /// Backwards through that grid: dV / d(level) of every slice from
    /// dV / dsigma_loc (K-major).
    std::vector<std::vector<Real>> andreasen_huge_levels_adjoint(const AndreasenHugeSurface &surface,
                                                                 const ForwardCurve &forwards,
                                                                 const GridLocalVol &grid,
                                                                 const std::vector<Real> &dV_dsigma_loc);

    /**
     * dV / d(implied vol) of every quote, from dV / d(level) of every slice
     * (`levels_bar`, shaped as the surface's levels). Last expiry to first:
     * each fit by the implicit function theorem -- its Hessian and its cross
     * derivatives are central differences of the fit's adjoint gradient, so
     * the residuals' second-order terms are in --, then the forward equation's
     * adjoint, which carries an expiry's risk to the ones before it. A level
     * on a bound is held there. The weights are given, as in the other
     * superbuckets.
     */
    std::vector<std::vector<Real>> andreasen_huge_quote_vegas(const std::vector<std::vector<SVISliceQuote>> &quotes,
                                                              const AndreasenHugeSurface &surface,
                                                              const std::vector<std::vector<Real>> &levels_bar,
                                                              const AndreasenHugeSettings &settings = {});

} // namespace quantModeling

#endif
