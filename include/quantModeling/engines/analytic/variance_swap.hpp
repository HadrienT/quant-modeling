#ifndef ENGINE_ANALYTIC_VARIANCE_SWAP_HPP
#define ENGINE_ANALYTIC_VARIANCE_SWAP_HPP

#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/equity/variance_swap.hpp"

namespace quantModeling
{

    /**
     * Analytic engines of the variance and volatility swaps (issues 504,
     * 506).
     *
     * Variance swap: E[A sum X_i^2] with X_i the ln-returns. Each return's
     * first two moments are the model's, exactly, so the discrete strike is
     * exact for the schedule; continuous monitoring takes E[int v] plus the
     * jumps' lambda T (a^2 + b^2).
     *
     * Volatility swap: E[sqrt(Y)], Y = A F, F the sum, by the Laplace
     * transform E[sqrt(Y)] = (1 / (2 sqrt(pi))) int_0^inf (1 - E[e^{-sY}])
     * s^{-3/2} ds (Broadie and Jain 2008, eq. 3.4). With s = e^{2y} the
     * integrand (1 - L) e^{-y} decays exponentially both ways and is
     * analytic in a strip, so the trapezoidal rule on y converges
     * geometrically in its step. Continuous monitoring under every model here; discrete under
     * Black-Scholes and Merton, where each return is a Poisson mixture of
     * normals and its squared transform is closed. Discrete monitoring under
     * Heston or Bates has no transform here: UnsupportedInstrument (its
     * Monte Carlo is the library's volatility-swap script).
     */

    /// Under Black-Scholes (ILocalVolModel's flat vol).
    class VarianceSwapAnalyticEngine final : public EngineBase
    {
      public:
        using EngineBase::EngineBase;
        void visit(const VarianceSwap &vs) override;
        void visit(const VolatilitySwap &vs) override;
    };

    /// Under Heston and Bates (BatesModel).
    class HestonVarianceSwapAnalyticEngine final : public EngineBase
    {
      public:
        using EngineBase::EngineBase;
        void visit(const VarianceSwap &vs) override;
        void visit(const VolatilitySwap &vs) override;
    };

    /// Under Merton's jump-diffusion (MertonJumpDiffusionModel).
    class MertonVarianceSwapAnalyticEngine final : public EngineBase
    {
      public:
        using EngineBase::EngineBase;
        void visit(const VarianceSwap &vs) override;
        void visit(const VolatilitySwap &vs) override;
    };

} // namespace quantModeling

#endif
