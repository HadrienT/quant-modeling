#ifndef ENGINE_PDE_PDE_ENGINE_1D_HPP
#define ENGINE_PDE_PDE_ENGINE_1D_HPP

#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"

namespace quantModeling
{
    /**
     * @brief The 1D finite-difference engine (blueprint/wp/33-pde.md, P0):
     *        European vanillas under any ILocalVolModel, on its forward
     *        curve and its local volatility.
     *
     * Grid in x = ln(S/F(t)), sinh-concentrated at the strike, the spot on a
     * node, its half-width 6 standard deviations beyond spot and strike;
     * Crank-Nicolson with Rannacher's start (or TR-BDF2); linear-in-S
     * boundaries. Delta, gamma and theta come off the grid. The
     * discretisation bias is estimated from a second solve at half the
     * nodes and steps: for a second-order scheme, (coarse - fine) / 3.
     *
     * Settings: pde_space_steps (cells, >= 8), pde_time_steps (>= 2),
     * pde_scheme.
     */
    class PDEEngine1D final : public EngineBase
    {
      public:
        explicit PDEEngine1D(PricingContext ctx);

        void visit(const VanillaOption &opt) override;
    };
} // namespace quantModeling

#endif
