#include <gtest/gtest.h>

#include "quantModeling/utils/special_functions.hpp"
#include "support/short_rate_oracle.hpp"

#include <cmath>

// The incomplete gamma and non-central chi-square of the CIR bond option
// (#515): closed-form special cases, complements, and the test oracle's
// independent summation (validated against 40-digit mpmath in WP 34 lot 11).

namespace quantModeling
{
    namespace orc = test_support::rates;

    TEST(SpecialFunctions, IncompleteGammaClosedFormsAndComplement)
    {
        // P(1, x) = 1 - e^{-x}; P(1/2, x) = erf(sqrt x).
        for (const double x : {1e-8, 0.3, 1.0, 2.5, 10.0, 40.0})
        {
            // the prefactor e^{a ln x - x} carries eps |ln x| of relative error
            EXPECT_NEAR(regularized_gamma_p(1.0, x), -std::expm1(-x), 5e-15 * -std::expm1(-x)) << x;
            EXPECT_NEAR(regularized_gamma_q(1.0, x), std::exp(-x), 1e-14 * std::exp(-x)) << x;
            EXPECT_NEAR(regularized_gamma_p(0.5, x), std::erf(std::sqrt(x)), 1e-15) << x;
            EXPECT_NEAR(regularized_gamma_q(0.5, x), std::erfc(std::sqrt(x)), 1e-13 * std::erfc(std::sqrt(x))) << x;
        }
        for (const double a : {0.3, 2.0, 7.5, 150.0})
            for (const double x : {0.1, 1.0, a, a + 1.0, 3.0 * a})
                EXPECT_NEAR(regularized_gamma_p(a, x) + regularized_gamma_q(a, x), 1.0, 2e-15) << a << " " << x;
        EXPECT_THROW(regularized_gamma_p(0.0, 1.0), InvalidInput);
        EXPECT_THROW(regularized_gamma_q(1.0, -1.0), InvalidInput);
    }

    TEST(SpecialFunctions, NonCentralChiSquareAgainstTheOracleAndItsLimits)
    {
        // lambda = 0 with k = 2 is the exponential: 1 - e^{-x/2}.
        for (const double x : {0.01, 1.0, 5.0, 30.0})
            EXPECT_NEAR(noncentral_chi2_cdf(x, 2.0, 0.0), -std::expm1(-0.5 * x), 1e-15) << x;
        // The oracle, from small to very large non-centrality (short CIR
        // expiries), where it is reliable: above 1e-12 (its sum stops on the
        // weight alone, which a far tail needs past). CDF and complement add
        // up to one, the weights being normalised by their own sum.
        const double ks[] = {0.5, 4.0, 40.0};
        const double lambdas[] = {0.1, 10.0, 400.0, 5e4};
        for (const double k : ks)
            for (const double lambda : lambdas)
                for (const double q : {0.2, 0.8, 1.0, 1.25, 2.0})
                {
                    const double x = q * (k + lambda);
                    const double ref = orc::noncentral_chi2_cdf(x, k, lambda);
                    const double cdf = noncentral_chi2_cdf(x, k, lambda);
                    const double ccdf = noncentral_chi2_ccdf(x, k, lambda);
                    // The oracle writes its exponents directly: its weights
                    // e^{j ln m - m - ln j!} carry eps m of error (6e-13 at
                    // lambda = 5e4, where they no longer add up to one) and its
                    // gamma prefactor eps a ln a (1.5e-13 at k = 40, lambda =
                    // 400, where the library is 6e-16 from mpmath, pinned below).
                    const double a = 0.5 * (k + lambda) + 1.0;
                    const double oracle_error = 1e-14 + 2e-16 * (0.5 * lambda + a * std::log(a));
                    if (ref > 1e-12)
                    {
                        EXPECT_NEAR(cdf, ref, oracle_error * ref) << k << " " << lambda << " " << x;
                    }
                    EXPECT_NEAR(cdf + ccdf, 1.0, 5e-15) << k << " " << lambda << " " << x;
                }
        // Both tails against a 60-digit mpmath sum (2026-12-10), each side to
        // relative precision; 8e-3321 underflows to 0.
        struct Tail
        {
            double k, lambda, q, cdf, ccdf;
        };
        const Tail tails[] = {
            {0.5, 400, 0.2, 1.3402215297820081e-28, 1.0},
            {0.5, 400, 0.8, 0.018441040213396882, 0.98155895978660312},
            {0.5, 400, 2.0, 0.99999999999999995, 4.6892101852468808e-17},
            {4, 400, 1.0, 0.50993530600013646, 0.49006469399986354},
            {40, 400, 1.25, 0.99465444085940877, 0.0053455591405912319},
            {0.5, 5e4, 0.2, 0.0, 1.0},
            {40, 400, 352.0 / 440.0, 0.012374385133722320112, 0.98762561486627767989},
        };
        for (const Tail &t : tails)
        {
            const double x = t.q * (t.k + t.lambda);
            EXPECT_NEAR(noncentral_chi2_cdf(x, t.k, t.lambda), t.cdf, 2e-14 * t.cdf) << t.k << " " << t.lambda;
            EXPECT_NEAR(noncentral_chi2_ccdf(x, t.k, t.lambda), t.ccdf, 2e-14 * t.ccdf) << t.k << " " << t.lambda;
        }
        EXPECT_EQ(noncentral_chi2_cdf(0.0, 3.0, 1.0), 0.0);
        EXPECT_EQ(noncentral_chi2_ccdf(-1.0, 3.0, 1.0), 1.0);
    }
} // namespace quantModeling
