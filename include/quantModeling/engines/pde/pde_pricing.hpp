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

    /// Which risks the pricing adds by bumping (delta, gamma, theta always
    /// come off the grid).
    struct PdeBumps
    {
        /// Central bump of the local vol by +-1 point, in parallel.
        bool vega = false;
        /// Central bump of the rate by +-1 bp, the forward moving with it.
        bool rho = false;
    };

    /**
     * @brief Prices a combination of problems on a local-vol model
     *        (blueprint/wp/33-pde.md §4.7): the value and the grid Greeks,
     *        the discretisation bias from two more solves at a half and a
     *        quarter of the cells and steps, (half - fine) / (2^p - 1) with
     *        the order p measured from the three in [1, 2], and vega and rho
     *        by central bumps when asked.
     *
     * @param label  what the diagnostics name the product.
     */
    PricingResult price_local_vol_pde(const std::vector<PdeLeg> &legs, const ForwardCurve &curve,
                                      const IVolatility &vol, const PdeSettings1D &settings, Real notional,
                                      const std::string &label, const PdeBumps &bumps = {});

    /// A parallel shift of a volatility, kept flat (FlatVol) or on its grid
    /// (GridLocalVol) when it is one of these, so that the PDE still builds a
    /// flat model's operator once.
    std::unique_ptr<IVolatility> shifted_vol(const IVolatility &vol, Real shift);

} // namespace quantModeling::pde

#endif
