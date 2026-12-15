// An option on a forward under shifted SABR through the pricer registry
// (issue #632): Hagan et al. 2002's expansion (Analytic) and the model's own
// 2D PDE (PDEFiniteDifference, issue #500). The PDE's accuracy itself is
// tested in testSABRLiterature.cpp (SABRPde2D); here the registry route is
// held to the same references and the adapter to the model's identities.

#include <gtest/gtest.h>

#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/pricers/registry.hpp"

#include <cmath>
#include <vector>

namespace quantModeling
{
    namespace
    {
        // BENCHOP-SLV (von Sydow et al. 2019) problem 1, set I: T = 2, F0 =
        // 0.5, alpha = 0.5, nu = 0.4, beta = 0.5, rho = 0, strikes F0
        // exp(0.1 sqrt(T) delta), delta = -1, 0, 1. Exact prices (inverse
        // Laplace, to ~1e-14), the same as testSABRLiterature.cpp's kSetI.
        constexpr Real kT = 2.0, kF0 = 0.5;
        const SABRParams kSetI{0.5, 0.5, 0.0, 0.4};
        constexpr Real kSetIValue[3] = {0.221383196830866, 0.193836689413803, 0.166240814653231};
        // Set II: T = 10, F0 = 0.07, alpha = 0.4, nu = 0.8, beta = 0.5,
        // rho = -0.6. BENCHOP's reference (an ADI on 890 x 445 x 445, ~1e-6).
        constexpr Real kT2 = 10.0, kF02 = 0.07;
        const SABRParams kSetII{0.4, 0.5, -0.6, 0.8};
        constexpr Real kSetIIValue[3] = {0.052450313614407, 0.046585753491306, 0.039291470612989};

        Real strike(Real F0, Real T, int i)
        {
            return F0 * std::exp(0.1 * std::sqrt(T) * (i - 1));
        }

        PricingResult run(EngineKind engine, const ForwardOptionSABRInput &in)
        {
            return default_registry().price({InstrumentKind::ForwardOption, ModelKind::SABR, engine, in});
        }

        ForwardOptionSABRInput option(Real F, Real K, Real T, const SABRParams &p, bool call = true)
        {
            ForwardOptionSABRInput in{};
            in.forward = F;
            in.strike = K;
            in.expiry = T;
            in.sabr = p;
            in.is_call = call;
            return in;
        }
    } // namespace

    TEST(ForwardOptionSABR, PdeThroughTheRegistryPricesBenchopSetIWithinItsTolerance)
    {
        // The tolerance is SABRPde2D.IsSecondOrderOnBenchopSlvSetI's: 1 bp of
        // implied vol at the default grid (measured 0.73 bp at most).
        for (int i = 0; i < 3; ++i)
        {
            const Real K = strike(kF0, kT, i);
            const auto r = run(EngineKind::PDEFiniteDifference, option(kF0, K, kT, kSetI));
            const Real vol = black76_implied_vol(r.npv, kF0, K, kT, 1.0);
            const Real exact = black76_implied_vol(kSetIValue[i], kF0, K, kT, 1.0);
            EXPECT_NEAR(vol, exact, 1e-4) << "i=" << i;
            EXPECT_NE(r.diagnostics.find("2D PDE"), std::string::npos);
        }
    }

    TEST(ForwardOptionSABR, PdeHoldsBenchopSetIIWhereHaganDoesNot)
    {
        // At T = 10, nu = 0.8 the expansion drifts: Hagan is +17 % to +36 %
        // off BENCHOP's set II (issue #500), the PDE within 5e-6 (its
        // tolerance in SABRPde2D.MatchesBenchopSlvSetIIWithinItsReferenceAccuracy).
        for (int i = 0; i < 3; ++i)
        {
            const auto in = option(kF02, strike(kF02, kT2, i), kT2, kSetII);
            const Real pde = run(EngineKind::PDEFiniteDifference, in).npv;
            const Real hagan = run(EngineKind::Analytic, in).npv;
            EXPECT_NEAR(pde, kSetIIValue[i], 5e-6) << "i=" << i;
            EXPECT_GT(hagan / kSetIIValue[i] - 1.0, 0.15) << "i=" << i;
        }
    }

    TEST(ForwardOptionSABR, PutCallParityOnTheForwardAndTheNumeraire)
    {
        // C - P = numeraire * notional * (F - K), the shift cancelling: what
        // the adapter builds the put with, checked on both engines with a
        // shift, an annuity and a notional so that a misplaced factor shows.
        for (EngineKind e : {EngineKind::Analytic, EngineKind::PDEFiniteDifference})
        {
            auto c = option(0.02, 0.025, 5.0, {0.01, 0.5, -0.3, 0.4});
            c.shift = 0.03;
            c.numeraire = 4.3;
            c.notional = 1e6;
            auto p = c;
            p.is_call = false;
            const Real call = run(e, c).npv, put = run(e, p).npv;
            EXPECT_NEAR(call - put, 4.3 * 1e6 * (0.02 - 0.025), 1e-9 * 1e6);
            EXPECT_GT(put, 0.0);
        }
    }

    TEST(ForwardOptionSABR, PdeCallIsDecreasingAndConvexInTheStrike)
    {
        // No-arbitrage in the strike (Merton 1973; Breeden-Litzenberger): dC/dK
        // in [-1, 0] and d2C/dK2 >= 0, on the PDE's prices of the long-dated,
        // high vol-of-vol set II, where Hagan's density can turn negative.
        std::vector<Real> calls;
        const Real h = 0.002;
        for (int j = 0; j < 9; ++j)
            calls.push_back(run(EngineKind::PDEFiniteDifference, option(kF02, 0.05 + h * j, kT2, kSetII)).npv);
        for (std::size_t j = 1; j < calls.size(); ++j)
        {
            const Real slope = (calls[j] - calls[j - 1]) / h;
            EXPECT_LT(slope, 0.0) << j;
            EXPECT_GT(slope, -1.0) << j;
            if (j + 1 < calls.size())
            {
                EXPECT_GE(calls[j - 1] - 2.0 * calls[j] + calls[j + 1], -1e-9) << j;
            }
        }
    }

    TEST(ForwardOptionSABR, ShiftedInputIsTheUnshiftedModelOnShiftedLevels)
    {
        auto shifted = option(-0.002, 0.001, 3.0, {0.012, 0.5, -0.2, 0.35});
        shifted.shift = 0.02;
        const auto plain = option(0.018, 0.021, 3.0, {0.012, 0.5, -0.2, 0.35});
        // -0.002 + 0.02 and 0.018 differ in the last bits: rounding only.
        for (EngineKind e : {EngineKind::Analytic, EngineKind::PDEFiniteDifference})
        {
            const Real a = run(e, shifted).npv, b = run(e, plain).npv;
            EXPECT_NEAR(a, b, 1e-10 * b);
        }
    }

    TEST(ForwardOptionSABR, RejectsAForwardBelowMinusTheShift)
    {
        auto in = option(-0.01, 0.01, 1.0, {0.01, 0.5, 0.0, 0.3});
        in.shift = 0.005;
        EXPECT_THROW(run(EngineKind::PDEFiniteDifference, in), InvalidInput);
        EXPECT_THROW(run(EngineKind::Analytic, in), InvalidInput);
    }

} // namespace quantModeling
