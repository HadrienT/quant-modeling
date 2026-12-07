#ifndef ENGINE_PDE_PDE_ENGINE_1D_HPP
#define ENGINE_PDE_PDE_ENGINE_1D_HPP

#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/equity/barrier.hpp"
#include "quantModeling/instruments/equity/digital.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"

#include <string>
#include <vector>

namespace quantModeling
{
    namespace pde
    {
        struct PdeProblem1D;
        struct PdeLeg;
    } // namespace pde

    /**
     * @brief The 1D finite-difference engine (blueprint/wp/33-pde.md, P0 and
     *        P1): vanillas (European, American, Bermudan) and digitals under
     *        any ILocalVolModel, on its forward curve and its local
     *        volatility. Each product becomes a pde::PdeProblem1D here; the
     *        solver never sees an instrument.
     *
     * Grid in x = ln(S/F(t)), sinh-concentrated at the strike, the spot on a
     * node, its half-width 6 standard deviations beyond spot and strike;
     * Crank-Nicolson with Rannacher's start (or TR-BDF2); linear-in-S
     * boundaries. Delta, gamma and theta come off the grid. The
     * discretisation bias is estimated from two more solves, at a half and
     * a quarter of the cells and steps: (half - fine) / (2^p - 1), the order
     * p measured from the three (2 when smooth, about 1.5 with early
     * exercise).
     * Early exercise is a complementarity problem on every step (American)
     * or a floor on the dates (Bermudan); see PdeSettings1D::lcp.
     *
     * Settings: pde_space_steps (cells, >= 16), pde_time_steps (>= 4),
     * pde_scheme.
     */
    class PDEEngine1D final : public EngineBase
    {
      public:
        explicit PDEEngine1D(PricingContext ctx);

        void visit(const VanillaOption &opt) override;
        void visit(const DigitalOption &opt) override;
        /// Single barriers, out and in (in = vanilla - out), continuous
        /// (brownian_bridge) or on n_steps dates.
        void visit(const BarrierOption &opt) override;

      private:
        void solve(const pde::PdeProblem1D &problem, Real notional, const std::string &label);
        void solve_legs(const std::vector<pde::PdeLeg> &legs, Real notional, const std::string &label);
    };
} // namespace quantModeling

#endif
