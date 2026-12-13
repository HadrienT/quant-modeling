#include <gtest/gtest.h>

#include "quantModeling/utils/special_functions.hpp"
#include "support/short_rate_oracle.hpp"

#include <cmath>

// The incomplete gamma and non-central chi-square of the CIR bond option
// (#515): closed-form special cases, complements, and the test oracle's
// independent summation (long double, validated against 60-digit mpmath, #543).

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
        // expiries), each side against its own sum, tails included: the
        // oracle sums in long double with normalised weights and a stop on
        // the bound of what it leaves out, and is within 2e-16 of a 60-digit
        // mpmath sum on this whole grid (#543). What is left is the library's
        // own rounding: a far tail e^{-E} known to a few eps E (its gamma
        // prefactor's exponent; the pinned tail at E = 64 below holds it to
        // 1.4 eps E), and eps sqrt(m) from the weight recurrence across the
        // Poisson bulk.
        const double ks[] = {0.5, 1.0, 4.0, 40.0}; // k = 1: Feller violated in CIR (#544)
        const double lambdas[] = {0.1, 10.0, 400.0, 5e4};
        constexpr double eps = 2.2e-16;
        for (const double k : ks)
            for (const double lambda : lambdas)
                for (const double q : {0.2, 0.8, 1.0, 1.25, 2.0})
                {
                    const double x = q * (k + lambda);
                    const double ref = orc::noncentral_chi2_cdf(x, k, lambda);
                    const double cref = orc::noncentral_chi2_ccdf(x, k, lambda);
                    const double cdf = noncentral_chi2_cdf(x, k, lambda);
                    const double ccdf = noncentral_chi2_ccdf(x, k, lambda);
                    const double bulk = 4e-15 + eps * std::sqrt(0.5 * lambda);
                    if (ref > 1e-300)
                    {
                        EXPECT_NEAR(cdf, ref, (bulk + 2.0 * eps * std::abs(std::log(ref))) * ref) << k << " " << lambda << " " << x;
                    }
                    else
                    {
                        EXPECT_LE(cdf, 1e-300) << k << " " << lambda << " " << x;
                    }
                    if (cref > 1e-300)
                    {
                        EXPECT_NEAR(ccdf, cref, (bulk + 2.0 * eps * std::abs(std::log(cref))) * cref) << k << " " << lambda << " " << x;
                    }
                    else
                    {
                        EXPECT_LE(ccdf, 1e-300) << k << " " << lambda << " " << x;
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
            // the oracle, to the rounding of the pinned values
            EXPECT_NEAR(orc::noncentral_chi2_cdf(x, t.k, t.lambda), t.cdf, 4e-16 * t.cdf) << t.k << " " << t.lambda;
            EXPECT_NEAR(orc::noncentral_chi2_ccdf(x, t.k, t.lambda), t.ccdf, 4e-16 * t.ccdf) << t.k << " " << t.lambda;
        }
        EXPECT_EQ(noncentral_chi2_cdf(0.0, 3.0, 1.0), 0.0);
        EXPECT_EQ(noncentral_chi2_ccdf(-1.0, 3.0, 1.0), 1.0);
    }

    // #517: the exact CIR step draws r by this quantile. Round trip on both
    // tails, at degrees of freedom below and above 2 (Feller broken or not)
    // and non-centralities up to 400.
    TEST(SpecialFunctions, NonCentralChiSquareQuantileInvertsTheCdfOnBothTails)
    {
        for (const Real k : {0.2, 1.0, 2.0, 7.4, 40.0})
            for (const Real lambda : {0.0, 0.5, 10.0, 211.0, 400.0})
                for (const Real z : {-7.0, -3.0, -1.0, -1e-3, 0.0, 0.4, 2.0, 5.0, 8.0})
                {
                    const Real x = noncentral_chi2_quantile_from_normal(z, k, lambda);
                    ASSERT_TRUE(x >= 0.0 && std::isfinite(x)) << k << " " << lambda << " " << z;
                    const Real side = z > 0.0 ? noncentral_chi2_ccdf(x, k, lambda) : noncentral_chi2_cdf(x, k, lambda);
                    const Real want = 0.5 * std::erfc(std::abs(z) / std::sqrt(2.0));
                    EXPECT_NEAR(side, want, 1e-13 * want) << "k=" << k << " lambda=" << lambda << " z=" << z;
                }
        EXPECT_THROW(noncentral_chi2_quantile_from_normal(0.0, 0.0, 1.0), InvalidInput);
    }

    TEST(SpecialFunctions, NonCentralChiSquarePdfIsTheCdfsSlope)
    {
        for (const Real k : {0.6, 3.0, 22.2})
            for (const Real lambda : {0.0, 4.0, 211.0})
                for (const Real x : {0.05, 1.0, 5.0, 30.0, 250.0})
                {
                    // The slope of the smaller side, which keeps its digits,
                    // Richardson-extrapolated (error O(h^4)).
                    const bool low = noncentral_chi2_cdf(x, k, lambda) < 0.5;
                    const auto diff = [&](Real h)
                    {
                        return low ? (noncentral_chi2_cdf(x + h, k, lambda) - noncentral_chi2_cdf(x - h, k, lambda)) /
                                         (2.0 * h)
                                   : (noncentral_chi2_ccdf(x - h, k, lambda) - noncentral_chi2_ccdf(x + h, k, lambda)) /
                                         (2.0 * h);
                    };
                    const Real h = 1e-3 * x;
                    const Real slope = (4.0 * diff(0.5 * h) - diff(h)) / 3.0;
                    const Real pdf = noncentral_chi2_pdf(x, k, lambda);
                    EXPECT_NEAR(pdf, slope, 1e-7 * std::max(pdf, Real(1e-300)) + 1e-14)
                        << "k=" << k << " lambda=" << lambda << " x=" << x;
                }
    }

    // #605: the CIR conditional discount takes ln I_nu(x) - x at arguments
    // from 1e-3 to several thousand. Against the standard library where it
    // does not overflow, the half-integer closed form at any x, and mpmath
    // where neither applies (index -0.6, the Feller-broken range; index 499).
    TEST(SpecialFunctions, ScaledBesselIMatchesTheStandardLibraryAndMpmath)
    {
        for (const Real nu : {0.0, 0.4, 1.0, 3.7, 20.0})
            for (const Real x : {1e-3, 0.5, 5.0, 40.0, 53.9, 54.1, 120.0, 600.0})
            {
                const Real want = std::log(std::cyl_bessel_i(nu, x)) - x;
                EXPECT_NEAR(log_bessel_i_scaled(nu, x), want, 2e-15 * (x + nu) + 2e-14 * std::max(Real(1.0), std::abs(want)))
                    << "nu=" << nu << " x=" << x;
            }
        // I_{1/2}(x) = sqrt(2 / (pi x)) sinh x.
        for (const Real x : {1e-3, 1.0, 30.0, 60.0, 5e3, 5e5})
        {
            const Real want = 0.5 * std::log(2.0 / (M_PI * x)) + std::log(-std::expm1(-2.0 * x) / 2.0);
            EXPECT_NEAR(log_bessel_i_scaled(0.5, x), want, 2e-14 * std::max(Real(1.0), std::abs(want))) << x;
        }
        // ln I_nu(x) - x from mpmath at 40 digits (2026-12-13). The series
        // carries an absolute error of a few eps times its largest log-term,
        // of order x + nu, hence the bound: 1e-10 at x = 5e5, index 499.
        struct Ref
        {
            Real nu, x, value;
        };
        const Ref refs[] = {
#include "support/bessel_i_scaled_refs.inc"
        };
        for (const Ref &r : refs)
            EXPECT_NEAR(log_bessel_i_scaled(r.nu, r.x), r.value,
                        2e-15 * (r.x + std::abs(r.nu)) + 2e-14 * std::max(Real(1.0), std::abs(r.value)))
                << "nu=" << r.nu << " x=" << r.x;
        EXPECT_THROW(log_bessel_i_scaled(-1.0, 1.0), InvalidInput);
        EXPECT_THROW(log_bessel_i_scaled(0.5, 0.0), InvalidInput);
    }

    // The difference ln I_nu(x e^l) - ln I_nu(x), each of order x, to the
    // relative precision of the difference itself where l is small: the
    // CIR one-day step (index 499, x = 4e5) carried 8.6e-11 relative on its
    // discount when formed from two logarithms (#605).
    TEST(SpecialFunctions, BesselIRatioKeepsTheDigitsOfASmallDifference)
    {
        struct Ref
        {
            Real nu, x, l, value;
        };
        const Ref refs[] = {
#include "support/bessel_i_ratio_refs.inc"
        };
        for (const Ref &r : refs)
        {
            const Real got = log_bessel_i_ratio(r.nu, r.x, r.l);
            const Real tol = std::abs(r.l) > 0.1 ? 2e-15 * r.x + 1e-14 : 5e-13 * std::abs(r.value) + 1e-300;
            EXPECT_NEAR(got, r.value, tol) << "nu=" << r.nu << " x=" << r.x << " l=" << r.l;
        }
        EXPECT_EQ(log_bessel_i_ratio(3.0, 10.0, 0.0), 0.0);
    }
} // namespace quantModeling
