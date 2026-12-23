// Options on the min and the max of three assets when one hardly moves (#819).
//
// Johnson's 1987 formula then calls the trivariate normal CDF with a
// correlation within sd^2 of 1, sd = vol sqrt(T): the quadrature used to
// bisect the rounding of its own integrand, 12 million panels at a vol of
// 1e-3 with the strike at the forward. Held here: the work, by its count of
// evaluations (never by a time); the prices, against 40-digit values and the
// closed form at zero vol.
//
// Rounding. When ln S_i or ln(S_i / S_j) has a small standard deviation sd at
// the maturity, Johnson's formula holds it through a correlation 1 - O(sd^2),
// whose rounding moves sd by about 1.1e-16 / sd and the price by at most F
// times that: `tolerance` below. Measured against mpmath on 160 random cases,
// sd down to 1e-9: at most 0.27 x 1.1e-16 F / sd.

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/multi_asset.hpp"
#include "quantModeling/utils/gauss_kronrod.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using analytic::LognormalAssets;
        using analytic::min_max_option;
        using analytic::min_max_option_quadrature;

        // 100 panels: 199 rules of 15 points
        constexpr long kMostEvaluations = 15 * 199;

        LognormalAssets three(std::array<double, 3> F, std::array<double, 3> v, std::array<double, 3> r, double T = 1.0,
                              double df = 1.0)
        {
            return {{F[0], F[1], F[2]}, {v[0], v[1], v[2]}, {1.0, r[0], r[1], r[0], 1.0, r[2], r[1], r[2], 1.0}, T, df};
        }
        constexpr std::array<double, 3> kIssueRho = {0.5, 0.2, -0.1};
        LognormalAssets issue(double v, double F1 = 100.0)
        {
            return three({F1, 95.0, 108.0}, {v, 0.25, 0.8 * v + 0.02}, kIssueRho, 1.0, 0.97);
        }

        double tolerance(const LognormalAssets &a, double K)
        {
            const double F = std::max({a.forwards[0], a.forwards[1], a.forwards[2], K});
            double var = std::numeric_limits<double>::infinity();
            for (std::size_t i = 0; i < 3; ++i)
            {
                const double u = a.vols[i], v = a.vols[(i + 1) % 3], rho = a.correlation[3 * i + (i + 1) % 3];
                var = std::min({var, u * u, (u - v) * (u - v) + 2.0 * (1.0 - rho) * u * v});
            }
            const double sd = std::sqrt(var * a.maturity);
            // the quadrature's 1e-14 on each of its four probabilities, and the correlation's rounding
            return F * (4e-14 + (sd > 0.0 ? 1.1e-16 / sd : 0.0));
        }
        double black(double F, double K, double sd, bool call)
        {
            const double d = std::log(F / K) / sd + 0.5 * sd;
            const auto N = [](double x)
            { return 0.5 * std::erfc(-x / std::sqrt(2.0)); };
            return call ? F * N(d) - K * N(d - sd) : K * N(sd - d) - F * N(-d);
        }
    } // namespace

    TEST(GaussKronrodAdaptive, ConvergesOrStopsAtItsCapAndSaysSo)
    {
        const double inf = std::numeric_limits<double>::infinity();
        const auto smooth = gauss_kronrod_adaptive([](double x)
                                                   { return std::exp(x); }, 0.0, 1.0, 1e-14, 1e-10);
        EXPECT_NEAR(smooth.value, std::expm1(1.0), 1e-15);
        EXPECT_LE(smooth.error_estimate, 1e-14);
        EXPECT_EQ(smooth.evaluations, 15);
        // A step and an integrable singularity: bisection finds them.
        const auto step = gauss_kronrod_adaptive([](double x)
                                                 { return x < 0.3 ? 0.0 : 1.0; }, 0.0, 1.0, 1e-14, 1e-10);
        EXPECT_NEAR(step.value, 0.7, 1e-14);
        EXPECT_LT(step.evaluations, kMostEvaluations);
        const auto root = gauss_kronrod_adaptive([](double x)
                                                 { return 0.5 / std::sqrt(x); }, 0.0, 1.0, 1e-8, 1e-8);
        EXPECT_NEAR(root.value, 1.0, 1e-8);
        // Noise of 1e-9 at every scale, far above the tolerance: it stops at
        // its cap, and throws when the estimate is above what it may return.
        std::uint64_t state = 819;
        const auto noise = [&state](double x)
        {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            return x + 1e-9 * static_cast<double>(state >> 11) * 0x1p-53;
        };
        const auto capped = gauss_kronrod_adaptive(noise, 0.0, 1.0, 1e-14, 1e-9);
        EXPECT_EQ(capped.evaluations, kMostEvaluations);
        EXPECT_GT(capped.error_estimate, 1e-14);
        EXPECT_NEAR(capped.value, 0.5, 1e-9);
        EXPECT_THROW(gauss_kronrod_adaptive(noise, 0.0, 1.0, 1e-14, 1e-13), PricingError);
        EXPECT_THROW(gauss_kronrod_adaptive([inf](double x)
                                            { return x < 0.5 ? x : inf - inf; }, 0.0, 1.0, 1e-14, 1e-10),
                     PricingError);
    }

    TEST(MinMaxLowVol, TheIssuesTableTakesAFewDozenPanels)
    {
        // The issue's table, both forwards, down to zero vol. Measured: 300
        // evaluations at most (20 panels over the price's four
        // probabilities); the quadrature took 15 x 12,227,054 at v = 1e-3.
        long most = 0;
        for (const double F1 : {100.0, 103.0})
            for (const double v : {0.2, 0.05, 0.005, 0.003, 0.002, 0.001, 1e-4, 1e-6, 1e-8, 1e-12, 0.0})
                for (const bool on_max : {true, false})
                    for (const bool call : {true, false})
                    {
                        const auto p = min_max_option_quadrature(issue(v, F1), 100.0, call, on_max);
                        most = std::max(most, p.evaluations);
                        EXPECT_LE(p.evaluations, 600) << F1 << " " << v << " " << on_max << call;
                        EXPECT_EQ(p.value, min_max_option(issue(v, F1), 100.0, call, on_max));
                    }
        RecordProperty("most_evaluations", std::to_string(most));
    }

    TEST(MinMaxLowVol, FortyDigitValues)
    {
        // Johnson's formula in mpmath at 40 digits, the trivariate CDF by
        // tanh-sinh quadrature over the angle, arguments computed at 40
        // digits too. Checked by a second method, two assets' normals
        // integrated numerically and Black on the third: they agree within
        // 6e-14, 3e-10 at the correlations 1e-10 from +-1 (its own error).
        struct Case
        {
            const char *name;
            LognormalAssets a;
            double max_call, max_put, min_call, min_put;
        };
        const double s = 1.0 - 1e-10;
        const Case cases[] = {
            {"the issue's, 1e-3", three({100.0, 95.0, 108.0}, {1e-3, 0.25, 0.8 * 1e-3 + 0.02}, kIssueRho), 12.991283683958917263, 5.7076152893878393346e-6, 0.024860199704659374479, 12.407328709576192738},
            {"the issue's, 1e-6", three({100.0, 95.0, 108.0}, {1e-6, 0.25, 0.8 * 1e-6 + 0.02}, kIssueRho), 12.986212788298227254, 3.7437831712100041719e-9, 0.000024894820940606197742, 12.401293453639925552},
            {"one sd beside the strike", three({100.1, 95.0, 108.0}, {1e-3, 0.25, 0.0208}, kIssueRho), 12.991285002812600423, 2.2833109121628447089e-6, 0.056459695900173454069, 12.401952635898562804},
            {"far", three({103.0, 95.0, 108.0}, {1e-3, 0.25, 0.0208}, kIssueRho), 12.995435584421731449, 0.0, 1.0602514080198077369, 12.401302025071729652},
            {"two slow, 1e-3", three({100.0, 100.0, 108.0}, {1e-3, 2e-3, 0.25}, kIssueRho), 14.87107155759858465, 0.012099640679059216189, 0.015802848815133577669, 6.8845230824361769354},
            {"two slow, 1e-6", three({100.0, 100.0, 108.0}, {1e-6, 2e-6, 0.25}, kIssueRho), 14.829145268622636937, 0.000012118074283916082392, 0.00001583487489109228661, 6.8291587423092224761},
            {"three slow, 1e-3", three({100.0, 100.0, 100.0}, {1e-3, 2e-3, 1.5e-3}, kIssueRho), 0.12924100682876507112, 0.0099915486220109331186, 0.0099642399346524736653, 0.1291698510365254733},
            {"three slow, 1e-6", three({100.0, 100.0, 100.0}, {1e-6, 2e-6, 1.5e-6}, kIssueRho), 0.00012920548339588235372, 9.9779040133300000765e-6, 9.9778767046375615014e-6, 0.00012920541224007530526},
            {"rho = 1 - 1e-10", three({100.0, 100.0, 100.0}, {0.2, 0.2, 0.3}, {s, 0.3, 0.3}), 16.489584049540001164, 4.3059197311556370648, 3.3995422910404357856, 15.583192861702653841},
            {"rho = -1 + 1e-10", three({100.0, 100.0, 100.0}, {0.2, 0.2, 0.3}, {-s, 0.3, -0.3}), 23.035088786634982737, 0.043817015262026059594, 0.0, 21.186687299846388146},
            {"singular but for 1e-9", three({100.0, 100.0, 100.0}, {0.2, 0.2, 0.2}, {0.6, 0.6, -0.28 + 1e-9}), 15.600542429345347265, 1.9139422571511379551, 1.3049498087031448884, 14.584227296911625416},
            {"T = 1e-8", three({100.0, 100.0, 100.0}, {0.2, 0.3, 0.25}, kIssueRho, 1e-8), 0.0020916021335131106948, 0.0001745370293538801779, 0.00017452907535008563954, 0.0020915821438277932661},
        };
        for (const Case &c : cases)
        {
            const double tol = tolerance(c.a, 100.0);
            EXPECT_NEAR(min_max_option(c.a, 100.0, true, true), c.max_call, tol) << c.name;
            EXPECT_NEAR(min_max_option(c.a, 100.0, false, true), c.max_put, tol) << c.name;
            EXPECT_NEAR(min_max_option(c.a, 100.0, true, false), c.min_call, tol) << c.name;
            EXPECT_NEAR(min_max_option(c.a, 100.0, false, false), c.min_put, tol) << c.name;
        }
    }

    TEST(MinMaxLowVol, AStillAssetIsAFloorOrACap)
    {
        // Zero vol: the asset is its forward F, and m' the min or max of the
        // other two (Stulz, the two-asset overload):
        //   (max(m', F) - K)^+ = (F - K)^+ + (m' - max(F, K))^+,
        //   (min(m', F) - K)^+ = (m' - K)^+ - (m' - F)^+ when F > K, else 0,
        // the puts by parity on E[m].
        const double F2 = 95.0, F3 = 108.0, s2 = 0.25, s3 = 0.4, r23 = -0.1, T = 1.5, df = 0.97;
        const auto pair = [&](double K, bool on_max)
        { return min_max_option(F2, F3, s2, s3, r23, K, T, df, true, on_max); };
        for (const double F : {60.0, 99.0, 100.0, 101.0, 150.0})
            for (int at = 0; at < 3; ++at) // its place among the assets
            {
                LognormalAssets a = at == 0   ? three({F, F2, F3}, {0.0, s2, s3}, {0.5, 0.2, r23}, T, df)
                                    : at == 1 ? three({F2, F, F3}, {s2, 0.0, s3}, {0.5, r23, 0.2}, T, df)
                                              : three({F2, F3, F}, {s2, s3, 0.0}, {r23, 0.5, 0.2}, T, df);
                for (const double K : {100.0, 80.0, 0.0})
                {
                    const double floor = df * std::max(F - K, 0.0);
                    const double cmax = floor + pair(std::max(F, K), true);
                    const double cmin = F > K ? pair(K, false) - pair(F, false) : 0.0;
                    const double emax = df * F + pair(F, true), emin = pair(0.0, false) - pair(F, false);
                    const double tol = 1e-13 * F3; // the two-asset CDF's rounding
                    EXPECT_NEAR(min_max_option(a, K, true, true), cmax, tol) << F << " " << K << " " << at;
                    EXPECT_NEAR(min_max_option(a, K, true, false), cmin, tol) << F << " " << K << " " << at;
                    EXPECT_NEAR(min_max_option(a, K, false, true), cmax - emax + df * K, tol) << F << " " << K;
                    EXPECT_NEAR(min_max_option(a, K, false, false), cmin - emin + df * K, tol) << F << " " << K;
                }
            }
        // Two still assets: Black on the third, between a floor and a cap.
        const LognormalAssets two = three({100.0, 103.0, 105.0}, {0.0, 0.0, 0.3}, kIssueRho, 1.0, df);
        EXPECT_NEAR(min_max_option(two, 100.0, true, true), df * (3.0 + black(105.0, 103.0, 0.3, true)), 1e-13 * F3);
        EXPECT_EQ(min_max_option(two, 100.0, true, false), 0.0);
        EXPECT_NEAR(min_max_option(two, 100.0, false, false), df * black(105.0, 100.0, 0.3, false), 1e-13 * F3);
        // Three: the intrinsic value.
        const LognormalAssets all = three({100.0, 103.0, 105.0}, {0.0, 0.0, 0.0}, kIssueRho, 1.0, df);
        EXPECT_NEAR(min_max_option(all, 101.0, true, true), df * 4.0, 1e-14 * F3);
        EXPECT_NEAR(min_max_option(all, 101.0, false, false), df * 1.0, 1e-14 * F3);
        EXPECT_EQ(min_max_option(all, 101.0, true, false), 0.0);
        EXPECT_EQ(min_max_option(all, 101.0, false, true), 0.0);
        EXPECT_THROW(min_max_option(three({100.0, 95.0, 108.0}, {-1e-12, 0.25, 0.3}, kIssueRho), 100.0, true, true),
                     InvalidInput);
    }

    TEST(MinMaxLowVol, FollowsItsVolDownToZero)
    {
        // The payoffs are 1-Lipschitz in each asset, so the price at vols v
        // is within the sum of E|S_i - F_i| <= F_i sqrt(exp(v_i^2 T) - 1) of
        // the price with those assets still: a wrong value cannot hide
        // between the vols of the other tests. The strike is at the still
        // asset's forward, beside it and far; one, two or three assets are
        // slow; the maturity is ordinary or a few seconds.
        long most = 0;
        for (const double v : {1e-2, 1e-3, 1e-4, 1e-5, 1e-6, 1e-7, 1.1e-8, 0.9e-8, 1e-12, 1e-200})
            for (const int slow : {1, 2, 3})
                for (const double k : {0.0, 1.0, -3.0, 1e3}) // (K / F1 - 1) / v
                    for (const std::array<double, 3> rho : {kIssueRho, {0.9999, 0.3, 0.31}, {-0.9999, 0.3, -0.31}})
                        for (const double T : {1.0, 1e-7})
                        {
                            const double K = 100.0 * (1.0 + std::min(k * v * std::sqrt(T), 0.3));
                            const std::array<double, 3> F = {100.0, slow > 1 ? 100.0 : 95.0, slow > 2 ? 100.0 : 108.0};
                            const LognormalAssets a = three(
                                F, {v, slow > 1 ? 2.0 * v : 0.25, slow > 2 ? 1.5 * v : 0.3}, rho, T);
                            const LognormalAssets still =
                                three(F, {0.0, slow > 1 ? 0.0 : 0.25, slow > 2 ? 0.0 : 0.3}, rho, T);
                            double bound = tolerance(a, K);
                            for (int i = 0; i < slow; ++i)
                            {
                                const std::size_t j = static_cast<std::size_t>(i);
                                bound += F[j] * std::sqrt(std::expm1(a.vols[j] * a.vols[j] * T));
                            }
                            for (const bool on_max : {true, false})
                                for (const bool call : {true, false})
                                {
                                    const auto p = min_max_option_quadrature(a, K, call, on_max);
                                    most = std::max(most, p.evaluations);
                                    EXPECT_NEAR(p.value, min_max_option(still, K, call, on_max), bound)
                                        << v << " " << slow << " " << k << " " << rho[0] << " " << T << " " << on_max
                                        << call;
                                }
                        }
        EXPECT_LE(most, 1600); // 780 measured
        RecordProperty("most_evaluations", std::to_string(most));
    }

    TEST(MinMaxLowVol, InclusionExclusionAndParity)
    {
        // max = the vanillas - the pairs' min + the min, on (x - K)^+: exact
        // identities, through Black and Stulz.
        for (const double v : {1e-2, 1e-3, 1e-5, 1e-7})
            for (const double K : {100.0, 100.0 * (1.0 + v), 90.0, 120.0})
                for (const bool two : {false, true})
                {
                    const LognormalAssets a =
                        three({100.0, two ? 100.0 : 95.0, 108.0}, {v, two ? 2.0 * v : 0.25, 0.3}, kIssueRho, 1.0, 0.97);
                    double expected = 0.0;
                    for (std::size_t i = 0; i < 3; ++i)
                    {
                        expected += 0.97 * black(a.forwards[i], K, a.vols[i], true);
                        const std::size_t j = (i + 1) % 3;
                        expected -= min_max_option(a.forwards[i], a.forwards[j], a.vols[i], a.vols[j],
                                                   a.correlation[3 * i + j], K, 1.0, 0.97, true, false);
                    }
                    const double cmax = min_max_option(a, K, true, true), cmin = min_max_option(a, K, true, false);
                    EXPECT_NEAR(cmax - cmin, expected, 2.0 * tolerance(a, K)) << v << " " << K << " " << two;
                    EXPECT_NEAR(cmax - min_max_option(a, K, false, true),
                                min_max_option(a, 0.0, true, true) - 0.97 * K, tolerance(a, K));
                    EXPECT_NEAR(cmin - min_max_option(a, K, false, false),
                                min_max_option(a, 0.0, true, false) - 0.97 * K, tolerance(a, K));
                }
    }

    TEST(MinMaxLowVol, TheTrivariateCdfHasAWorstCaseBound)
    {
        // Hostile arguments: correlations up to 1e-16 from +-1, matrices up
        // to 1e-16 from singular, the third bound within a few conditional
        // standard deviations of its conditional mean. The bound on the count
        // holds by construction; on a million such cases the most was 1,065,
        // and the tolerance was always met.
        std::mt19937_64 gen(819);
        const auto U = [&](double lo, double hi)
        { return lo + (hi - lo) * static_cast<double>(gen() >> 11) * 0x1p-53; };
        const auto near_one = [&]
        { return 1.0 - std::pow(10.0, U(-16.0, -1.0)); };
        const auto rho = [&]
        { return U(0.0, 1.0) < 0.4 ? U(-0.99, 0.99) : (U(0.0, 1.0) < 0.5 ? near_one() : -near_one()); };
        long most = 0;
        double worst = 0.0;
        for (int done = 0; done < 20000;)
        {
            const double a = rho(), b = rho(), w = std::sqrt((1.0 - a * a) * (1.0 - b * b));
            const double c = a * b + w * (U(0.0, 1.0) < 0.5 ? U(-1.0, 1.0) : (U(0.0, 1.0) < 0.5 ? 1.0 : -1.0) * near_one());
            const double det = 1.0 - a * a - b * b - c * c + 2.0 * a * b * c;
            if (!(det > 0.0) || !(std::max({std::abs(a), std::abs(b), std::abs(c)}) < 1.0))
                continue;
            ++done;
            const double x = U(-3.0, 3.0), y = a * x + std::sqrt(1.0 - a * a) * U(-1.0, 1.0) * std::pow(10.0, U(-3.0, 1.0));
            const double mean = ((b - a * c) * x + (c - a * b) * y) / (1.0 - a * a);
            const double z = mean + std::sqrt(det / (1.0 - a * a)) * U(-4.0, 4.0);
            const auto p = analytic::trivariate_normal_quadrature(x, y, z, a, b, c);
            most = std::max(most, p.evaluations);
            worst = std::max(worst, p.error_estimate);
            ASSERT_LE(p.evaluations, kMostEvaluations) << x << " " << y << " " << z << " " << a << " " << b << " " << c;
            ASSERT_GE(p.value, 0.0);
            ASSERT_LE(p.value, 1.0);
        }
        EXPECT_LE(most, 2000);
        EXPECT_LE(worst, 1e-14);
        RecordProperty("most_evaluations", std::to_string(most));
        RecordProperty("worst_estimate_e18", std::to_string(worst * 1e18));
    }
} // namespace quantModeling
