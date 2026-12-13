#ifndef ENGINE_ANALYTIC_VARIANCE_SWAP_HPP
#define ENGINE_ANALYTIC_VARIANCE_SWAP_HPP

#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/equity/variance_swap.hpp"

namespace quantModeling
{

    /**
     * Analytic engines of the variance and volatility swaps, fresh or
     * seasoned (issues 504, 506, 573).
     *
     * Variance swap: E[A (R + sum (c_i + X_i)^2)] with X_i the ln-returns to
     * come, c_1 = ln(S_0 / S_last) the known part of the straddling return
     * (0 for the others), R the realised sum. Each return's first two
     * moments are the model's, exactly, so the discrete strike is exact for
     * the schedule; continuous monitoring takes E[int v] plus the jumps'
     * lambda T (a^2 + b^2).
     *
     * Volatility swap: E[sqrt(Y)], Y = A (R + F), by the Laplace transform
     * E[sqrt(Y)] = (1 / (2 sqrt(pi))) int_0^inf (1 - E[e^{-sY}]) s^{-3/2} ds
     * (Broadie and Jain 2008, eq. 3.4); the realised part is the factor
     * e^{-sAR} of the transform. With s = e^{2y} the integrand
     * (1 - L) e^{-y} decays exponentially both ways and is analytic in a
     * strip, so the trapezoidal rule on y converges geometrically in its
     * step. Continuous monitoring under every model here; discrete under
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
