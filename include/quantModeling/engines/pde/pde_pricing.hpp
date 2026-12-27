#ifndef ENGINE_PDE_PDE_PRICING_HPP
#define ENGINE_PDE_PDE_PRICING_HPP

#include "quantModeling/core/results.hpp"
#include "quantModeling/engines/pde/pde_model_1d.hpp"
#include "quantModeling/engines/pde/pde_solver_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/volatility.hpp"

#include <memory>
#include <string>
#include <vector>

namespace quantModeling::pde
{
    /// One problem of a linear combination: a knock-in is a vanilla minus a
    /// knock-out (in(g, R) = vanilla(g) - out(g - R, 0)).
    struct PdeLeg
    {
        Real weight = 1.0;
        PdeProblem1D problem;
    };

    /// The knock-out payoff that makes in(g, R) = vanilla(g) - out(g - R, 0):
    /// the two legs of a knock-in with rebate R paid at maturity when the
    /// barrier was never touched.
    std::vector<PdeLeg> knock_in_legs(const PdeProblem1D &vanilla, const PdeKnockOut &barrier);

    /// Which risks the pricing adds besides delta, gamma and theta (which
    /// always come off the grid), and how.
    struct PdeBumps
    {
        /// dV/dsigma for a parallel shift of the local vol.
        bool vega = false;
        /// dV/dr, the forward moving with the rate; a curve's cash
        /// dividends keep their amounts (ForwardCurve::shifted_fixed_cash,
        /// #618).
        bool rho = false;
        /// false (the default): both from one adjoint sweep of the discrete
        /// scheme per leg (issue #568), exact derivatives of the price on its
        /// grid. true: central bumps of vol_bump and rate_bump repriced on
        /// the same (frozen) grids -- the adjoint's test oracle.
        bool by_bumping = false;
        Real vol_bump = 0.01;
        Real rate_bump = 1e-4;
    };

    /**
     * @brief Prices a combination of problems on a local-vol model
     *        (blueprint/wp/33-pde.md §4.7): the value and the grid Greeks,
     *        the discretisation bias from two more solves at a half and a
     *        quarter of the cells and steps, (half - fine) / (2^p - 1) with
     *        the order p measured from the three in [1, 2], and vega and rho
     *        when asked, by adjoint (or by bumps, PdeBumps::by_bumping).
     *
     * @param label  what the diagnostics name the product.
     * @param sensitivities  if set (and vega or rho asked by adjoint), the
     *        adjoint's whole report, times the notional: the dividend rho and
     *        the vega per node of a GridLocalVol besides vega and rho.
     */
    PricingResult price_local_vol_pde(const std::vector<PdeLeg> &legs, const ForwardCurve &curve,
                                      const IVolatility &vol, const PdeSettings1D &settings, Real notional,
                                      const std::string &label, const PdeBumps &bumps = {},
                                      PdeSensitivities1D *sensitivities = nullptr);

    /// A parallel shift of a volatility, kept flat (FlatVol) or on its grid
    /// (GridLocalVol) when it is one of these, so that the PDE still builds a
    /// flat model's operator once.
    std::unique_ptr<IVolatility> shifted_vol(const IVolatility &vol, Real shift);

} // namespace quantModeling::pde

#endif
