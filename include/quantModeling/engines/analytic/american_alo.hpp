#ifndef ENGINE_ANALYTIC_AMERICAN_ALO_HPP
#define ENGINE_ANALYTIC_AMERICAN_ALO_HPP

// American vanilla options under Black-Scholes with a dividend yield, by the
// spectral collocation of the exercise boundary of Andersen, Lake and
// Offengenden, "High Performance American Option Pricing" (2016), kbase
// `andersen-lake-offengenden-2016-american-option-pricing` (issue #486).
//
// The put's boundary B(tau) solves the integral equation B = K e^{-(r-q) tau}
// N / D (eq. 17), with fixed point system A (eqs. 21-22) or B (eqs. 23-24),
// iterated by Jacobi-Newton (eq. 41) on the n + 1 Chebyshev extrema in
// sqrt(tau), the boundary carried as H(sqrt tau) = ln(B / X)^2 (eq. 49). The
// price is the European put plus the early exercise premium of eq. (55).
// Calls go through McDonald-Schroder symmetry: C(S, K, r, q) = P(K, S, q, r).
//
// tests/support/american_put_alo.hpp is an independent oracle of the same
// paper, written for the tests; this file shares no code with it.

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"

#include <string>
#include <vector>

namespace quantModeling
{
    /// The quadrature rule of the boundary and price integrals (Section 5.6).
    /// Tanh-sinh is the default: in the paper's variable y (eq. 43) the
    /// boundary's argument tau (1 - y)(3 + y) / 4 puts a square root
    /// singularity at y = 1, which Gauss-Legendre resolves only algebraically
    /// (measured: 1e-6 at best with l = 51, against 1e-9 for tanh-sinh with l = 41).
    enum class AloQuadrature
    {
        GaussLegendre,
        TanhSinh
    };

    /// The fixed point system of the boundary equation. System A is about
    /// ten times more precise for a given node count, but it cycles when the
    /// drift r - q dominates the volatility (Section 6.2; measured from r - q
    /// about 10 sigma^2). Auto iterates system A and, when A still cycles at
    /// its smallest step or has not converged in m iterations, system B with
    /// 4 m iterations; B is then good to about 1e-7.
    enum class AloSystem
    {
        Auto,
        A,
        B
    };

    /// The discretisation of the scheme, in the paper's notation (Section
    /// 5.5): l quadrature nodes for the boundary integrals, n + 1 Chebyshev
    /// nodes for the boundary, at most m Jacobi-Newton iterations (fewer when
    /// the boundary moves by less than `tolerance` relative to X), p nodes
    /// for the price integrals. With tanh-sinh, l and p are node counts of a
    /// rule truncated at |t| = 3.2, step h = 6.4 / (l - 1).
    struct AloSettings
    {
        int l = 61;
        int m = 64;
        int n = 32;
        int p = 121;
        AloQuadrature quadrature = AloQuadrature::TanhSinh;
        AloSystem system = AloSystem::Auto;
        Real tolerance = 1e-10;

        /// The engine's default. Against the test oracle (tests/testAmericanAlo.cpp):
        /// 2.7e-12 on Longstaff-Schwartz's 20 puts, 5e-10 at worst on 1,800
        /// puts of ALO's Table 8 ranges (r != q); about 2 ms per price.
        static AloSettings high_precision() { return AloSettings{}; }
        /// 6.1e-7 at worst on the same 1,800 puts, about 0.3 ms per price.
        static AloSettings fast() { return AloSettings{31, 64, 16, 61, AloQuadrature::TanhSinh, AloSystem::Auto, 1e-7}; }
    };

    /// A converged put boundary on [0, tau_max]: B(tau) = X exp(-sqrt(H(sqrt
    /// tau))), H a Chebyshev series on [0, sqrt(tau_max)].
    struct AloBoundary
    {
        Real X = 0.0; ///< B(0+) = K min(1, r / q)
        Real sqrt_tau_max = 0.0;
        std::vector<Real> a;             ///< Chebyshev coefficients of H
        int iterations = 0;              ///< Jacobi-Newton iterations run
        AloSystem system = AloSystem::A; ///< the system that converged (A or B)
        bool converged = false;          ///< reached the tolerance within m iterations

        Real H(Real sqrt_tau) const;
        Real operator()(Real tau) const;
    };

    /// An American put or call price, with the greeks the price
    /// representation gives without re-solving the boundary.
    struct AloResult
    {
        Real price = 0.0;
        Real delta = 0.0;           ///< d price / d spot, from eq. (55) with B held fixed (B does not depend on S)
        Real gamma = 0.0;           ///< d2 price / d spot2, likewise
        Real theta = 0.0;           ///< -d price / d maturity, from the Black-Scholes PDE in the continuation region
        bool exercised = false;     ///< spot inside the exercise region: price = intrinsic
        bool early_exercise = true; ///< false when early exercise is never optimal (European price)
        AloSystem system = AloSystem::A;
        int iterations = 0;
        Real boundary = 0.0; ///< exercise boundary at the option's maturity (0 without early exercise)
    };

    /// The put's exercise boundary for r > 0, sigma > 0, tau_max > 0.
    AloBoundary alo_put_boundary(Real K, Real r, Real q, Real sigma, Real tau_max,
                                 const AloSettings &settings = AloSettings::high_precision());

    /// The American put or call: price, delta, gamma and theta. Early exercise
    /// of a put is never optimal when r <= 0 and q >= r (of a call when q <= 0
    /// and r >= q): the European price is returned. The double-boundary regime
    /// q < r <= 0 of the put (r < q <= 0 of the call) is refused (InvalidInput).
    AloResult alo_american(bool is_call, Real S, Real K, Real T, Real r, Real q, Real sigma,
                           const AloSettings &settings = AloSettings::high_precision());

    /// The American price alone.
    Real alo_american_price(bool is_call, Real S, Real K, Real T, Real r, Real q, Real sigma,
                            const AloSettings &settings = AloSettings::high_precision());

    /// American vanilla options under Black-Scholes (a flat ILocalVolModel)
    /// by Andersen-Lake-Offengenden. Delta, gamma and theta come from the
    /// price representation (eq. 55 and the PDE); vega and rho are central
    /// differences of the converged price, the boundary re-solved at each
    /// bump.
    class BSAmericanAloEngine final : public EngineBase
    {
      public:
        explicit BSAmericanAloEngine(PricingContext ctx, AloSettings settings = AloSettings::high_precision());

        void visit(const VanillaOption &opt) override;

      private:
        AloSettings settings_;
    };
} // namespace quantModeling

#endif
