// Options on the min and the max of three assets when one hardly moves (#819).
//
// Johnson's 1987 formula then calls the trivariate normal CDF with a
// correlation within sd^2 of 1, sd = vol sqrt(T): the quadrature used to
// bisect the rounding of its own integrand, 12 million panels at a vol of
// 1e-3 with the strike at the forward. Held here: the work, by its count of
// evaluations (never by a time); the prices, against 40-digit values and the
// closed form at zero vol; the CDF itself, against true values on hostile
// arguments, never against its own error estimate.
//
// Rounding. When ln S_i or ln(S_i / S_j) has a small standard deviation sd at
// the maturity, Johnson's formula holds it through a correlation 1 - O(sd^2),
// whose rounding moves sd by about 1.1e-16 / sd and the price by about
// max(F, K) times that. `tolerance` below is half of it; the errors here are
// under half of what it allows.

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/multi_asset.hpp"
#include "quantModeling/utils/gauss_kronrod.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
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
            // the rounding of four probabilities, and half the correlations'
            return F * (1e-15 + (sd > 0.0 ? 0.55e-16 / sd : 0.0));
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
        constexpr std::array<double, 2> unit = {0.0, 1.0};
        const auto smooth = gauss_kronrod_adaptive([](double x)
                                                   { return std::exp(x); }, unit, 1e-14, 1e-10);
        EXPECT_NEAR(smooth.value, std::expm1(1.0), 1e-15);
        EXPECT_LE(smooth.error_estimate, 1e-14);
        EXPECT_EQ(smooth.evaluations, 15);
        // A step and an integrable singularity: bisection finds them.
        const auto step = gauss_kronrod_adaptive([](double x)
                                                 { return x < 0.3 ? 0.0 : 1.0; }, unit, 1e-14, 1e-10);
        EXPECT_NEAR(step.value, 0.7, 1e-14);
        EXPECT_LT(step.evaluations, kMostEvaluations);
        const auto root = gauss_kronrod_adaptive([](double x)
                                                 { return 0.5 / std::sqrt(x); }, unit, 1e-8, 1e-8);
        EXPECT_NEAR(root.value, 1.0, 1e-8);
        // Noise of 1e-9 at every scale, far above the tolerance: it stops at
        // its cap, and throws when the estimate is above what it may return.
        std::uint64_t state = 819;
        const auto noise = [&state](double x)
        {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            return x + 1e-9 * static_cast<double>(state >> 11) * 0x1p-53;
        };
        const auto capped = gauss_kronrod_adaptive(noise, unit, 1e-14, 1e-9);
        EXPECT_EQ(capped.evaluations, kMostEvaluations);
        EXPECT_GT(capped.error_estimate, 1e-14);
        EXPECT_NEAR(capped.value, 0.5, 1e-9);
        EXPECT_THROW(gauss_kronrod_adaptive(noise, unit, 1e-14, 1e-13), PricingError);
        EXPECT_THROW(gauss_kronrod_adaptive([inf](double x)
                                            { return x < 0.5 ? x : inf - inf; }, unit, 1e-14, 1e-10),
                     PricingError);
    }

    TEST(GaussKronrodAdaptive, TheStartPanelsShowWhatTheNodesMiss)
    {
        // A step in the last 1e-5 of the interval, past the last node: from
        // one panel the value is 0 and so is the estimate. From panels that
        // shrink towards the end it is found.
        const auto f = [](double x)
        { return x < 1.0 - 1e-5 ? 0.0 : 1.0; };
        const auto blind = gauss_kronrod_adaptive(f, std::array<double, 2>{0.0, 1.0}, 1e-14, 1e-10);
        EXPECT_EQ(blind.value, 0.0);
        EXPECT_EQ(blind.error_estimate, 0.0);
        std::vector<double> edges = {0.0};
        for (double z = 0.0625; z > 1e-7; z *= 0.0625)
            edges.push_back(1.0 - z);
        edges.push_back(1.0);
        const auto seen = gauss_kronrod_adaptive(f, edges, 1e-14, 1e-10);
        EXPECT_NEAR(seen.value, 1e-5, 1e-14);
        // the cap holds from any start
        std::vector<double> many;
        for (int i = 0; i <= kMaxPanels; ++i)
            many.push_back(i);
        EXPECT_EQ(gauss_kronrod_adaptive(f, many, 0.0, 1e300).evaluations, 15 * kMaxPanels);
        many.push_back(kMaxPanels + 1.0);
        EXPECT_THROW(gauss_kronrod_adaptive(f, many, 0.0, 1e300), InvalidInput);
        EXPECT_THROW(gauss_kronrod_adaptive(f, std::array<double, 1>{0.0}, 0.0, 1.0), InvalidInput);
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

    TEST(MinMaxLowVol, ThePriceCarriesItsQuadraturesEstimates)
    {
        // At least the one of P(all < K) x K, the last of its four CDFs, and in
        // money: 10 times the amounts, 10 times the estimate.
        const LognormalAssets a = three({100.0, 95.0, 108.0}, {0.2, 0.25, 0.3}, {0.7, 0.6, 0.65});
        const double K = 100.0;
        std::array<double, 3> h;
        for (std::size_t i = 0; i < 3; ++i)
            h[i] = (std::log(K / a.forwards[i]) + 0.5 * a.vols[i] * a.vols[i]) / a.vols[i];
        const auto all = analytic::trivariate_normal_quadrature(h[0], h[1], h[2], 0.7, 0.6, 0.65);
        const auto p = min_max_option_quadrature(a, K, true, true);
        ASSERT_GT(all.error_estimate, 0.0);
        EXPECT_GT(p.error_estimate, K * all.error_estimate);
        EXPECT_GE(p.evaluations, all.evaluations + 3 * 15);
        LognormalAssets b = a;
        for (double &F : b.forwards)
            F *= 10.0;
        b.discount = 0.5;
        const auto q = min_max_option_quadrature(b, 10.0 * K, true, true);
        EXPECT_NEAR(q.error_estimate, 5.0 * p.error_estimate, 1e-3 * q.error_estimate + 1e-15);
        // what the header promises of a CDF that stops at its cap
        EXPECT_LE(analytic::kTrivariateWorstError, 1e-10);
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

    TEST(MinMaxLowVol, ThreeCorrelationsThatRoundToOne)
    {
        // Two assets that hardly move and a very volatile one: in the leg of
        // the third, the correlations of ln S_3, ln(S_3 / S_1) and ln(S_3 /
        // S_2) are within 3e-17 of 1. The leg is then the normal CDF of the
        // smallest bound, whichever of the three it is.
        for (const std::array<double, 2> F : {std::array<double, 2>{90.0, 100.0}, {100.0, 90.0}})
            for (const double K : {80.0, 95.0, 105.0})
                for (std::size_t at = 0; at < 3; ++at) // the volatile asset's place
                    for (const bool on_max : {true, false})
                        for (const bool call : {true, false})
                        {
                            std::array<double, 3> f = {F[0], F[1], 0.0}, v = {1.1e-8, 2.2e-8, 0.0}, zero = {};
                            f[2] = f[at], v[2] = v[at];
                            f[at] = 97.0, v[at] = zero[at] = 3.0;
                            const LognormalAssets a = three(f, v, {0.3, 0.2, -0.1}), still = three(f, zero, {0.3, 0.2, -0.1});
                            EXPECT_NEAR(min_max_option(a, K, call, on_max), min_max_option(still, K, call, on_max),
                                        100.0 * 3.3e-8 + tolerance(a, K))
                                << F[0] << " " << K << " " << at << " " << on_max << call;
                        }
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

    // P(X1 < h1, X2 < h2, X3 < h3) as the integral over one variable of the
    // bivariate CDF of the two others given it: no Plackett. The variable
    // integrated is one of the closest pair (the largest |r|). Gauss-Legendre
    // panels shrink by 4 towards every point where the conditional CDF may turn
    // sharply: where a conditional bound crosses 0, and where the two bounds
    // cross. The arguments are formed in long double. Its own error, against
    // 33-digit values of 20,000 hostile cases: 8.6e-15 at most.
    double conditioned_cdf(double h1, double h2, double h3, double r12, double r13, double r23)
    {
        using L = long double;
        static const auto rule = [] { // Gauss-Legendre of 16 points, by Newton
            std::array<std::array<double, 2>, 16> g{};
            for (int i = 0; i < 16; ++i)
            {
                L z = std::cos(std::numbers::pi_v<L> * (i + 0.75L) / 16.5L), slope = 0.0L;
                for (int it = 0; it < 50; ++it)
                {
                    L p0 = 1.0L, p1 = z;
                    for (int k = 2; k <= 16; ++k)
                    {
                        const L p2 = (static_cast<L>(2 * k - 1) * z * p1 - static_cast<L>(k - 1) * p0) / static_cast<L>(k);
                        p0 = p1;
                        p1 = p2;
                    }
                    slope = 16.0L * (z * p1 - p0) / (z * z - 1.0L);
                    z -= p1 / slope;
                }
                g[static_cast<std::size_t>(i)] = {static_cast<double>(z),
                                                  static_cast<double>(2.0L / ((1.0L - z * z) * slope * slope))};
            }
            return g;
        }();
        if (std::abs(r23) > std::abs(r12) && std::abs(r23) > std::abs(r13))
        {
            std::swap(h1, h2);
            std::swap(r13, r23);
        }
        const auto left = [](L r)
        { return (1.0L - std::abs(r)) * (1.0L + std::abs(r)); };
        const L v2 = left(r12), v3 = left(r13), s2 = std::sqrt(v2), s3 = std::sqrt(v3);
        const L c = static_cast<L>(r23) - static_cast<L>(r12) * r13, det = std::max(v2 * v3 - c * c, 0.0L);
        const double rho = std::clamp(static_cast<double>(c / (s2 * s3)), -1.0, 1.0);
        const double lo = -9.0, hi = std::min(h1, 9.0);
        if (hi <= lo)
            return 0.0;
        std::vector<double> edges = {hi};
        for (int i = -9; i < 9; ++i)
            edges.push_back(i);
        const auto towards = [&edges](L at, L width)
        {
            edges.push_back(static_cast<double>(at));
            for (L w = 0.25L * std::max(width, 1e-17L); w < 20.0L; w *= 4.0L)
                for (const L x : {at - w, at + w})
                    edges.push_back(static_cast<double>(x));
        };
        if (r12 != 0.0)
            towards(h2 / static_cast<L>(r12), s2 / std::abs(r12));
        if (r13 != 0.0)
            towards(h3 / static_cast<L>(r13), s3 / std::abs(r13));
        for (const L sign : {1.0L, -1.0L})
            if (const L slope = r12 * s3 - sign * r13 * s2; slope != 0.0L)
                towards((h2 * s3 - sign * h3 * s2) / slope, std::sqrt(det) / std::abs(slope));
        for (double &x : edges)
            x = std::clamp(x, lo, hi);
        std::sort(edges.begin(), edges.end());
        double sum = 0.0;
        for (std::size_t i = 0; i + 1 < edges.size(); ++i)
        {
            const double mid = 0.5 * (edges[i] + edges[i + 1]), half = 0.5 * (edges[i + 1] - edges[i]);
            if (half > 0.0)
                for (const auto &[node, weight] : rule)
                {
                    const L x = mid + static_cast<L>(half) * node;
                    const double y2 = static_cast<double>((h2 - r12 * x) / s2);
                    const double y3 = static_cast<double>((h3 - r13 * x) / s3), xd = static_cast<double>(x);
                    if (y2 > -9.0 && y3 > -9.0)
                        sum += half * weight * std::exp(-0.5 * xd * xd) *
                               analytic::bivariate_normal_cdf(std::min(y2, 40.0), std::min(y3, 40.0), rho);
                }
        }
        return sum / std::sqrt(2.0 * std::numbers::pi);
    }

    TEST(MinMaxLowVol, TheTrivariateCdfNextToASingularMatrix)
    {
        // Here all of Plackett's integrand sits in a layer at the end of its
        // path, past the last node: one panel, or any number of wide ones,
        // gives the CDF without it and an estimate of 0. 36-digit values
        // (mpmath).
        const double cases[][7] = {
            {0.3433976112373348, -0.25046665125958517, -0.3816015917348553, -0.9997979431542514, -0.9999614913520143, 0.9995830350732815, 1.30095471287210936e-9},
            {4.214630219821691, -0.43128762665618486, -3.1596874121464387, 0.3346154194671918, -0.9320978133715246, -0.6532203825776217, 2.13754545921634707e-8},
            {-1.5784062699817902, -0.3178686799238018, 3.1330128936576447, -0.9034425205687889, -0.9260351716842934, 0.6748111075737112, 8.05908915697439418e-8},
            {-3.715314485107364, -0.29567802644240593, 3.697798024472729, 0.35295551448565654, -0.9990062261797859, -0.394262727445852, 1.4779155743692778e-6},
            {0.33804419579901157, -0.3964086793798752, -0.3479261371681596, -0.9998858194452458, -0.999996413875076, 0.9999227008791917, 2.20745911607507323e-8},
            {-3.7002238729865042, -3.707212507472588, -0.3479261371681596, 0.964024016027804, 0.14837056584881278, 0.4056586227811074, 0.0000540263230667535851},
            {5.434282062274139e-06, -0.38625404709388433, -4.731176827605959e-05, -0.7494458724842299, -0.8913287673087633, 0.9681094287721876, 0.050012340706691157},
            {0.38624997441037956, -0.38625404709388433, -0.38620824430681006, -0.9999999999566169, -0.9999999997713986, 0.9999999995290476, 4.89026238181943006e-7},
            {4.253943809507762e-05, -4.731176827605959e-05, -0.38620824430681006, -0.9983215163624546, 0.9809724138573657, -0.9681017395053496, 0.00203934314774202829},
            {8.07757904051663e-05, 0.0017987174838877491, -0.0010329491532259814, -0.9999996736491954, -0.9999998756219203, 0.9999991516676706, 5.0571640661062622e-7},
            {-0.08352837768848376, 0.07941696388170937, -0.08068344928040672, -0.9999980786773882, 0.9999991372282315, -0.9999997871362767, 2.26959667435441038e-6},
            {-0.00027347549978582364, -0.00030211637413073237, 3.279376990272517e-05, -0.9999999394065333, -0.9999999858085387, 0.9999999834892705, 1.91518544022093237e-6},
            {-0.11108789523243054, -0.11198380656672402, 0.11041532971041487, 0.9999999061409871, -0.9999999264681931, -0.9999996685765093, 2.11645961269234743e-6},
            // a conditional variance of 0.004 to 0.03: found by hill climbing on the
            // error of the first path, 4e-13 to 1e-12 there
            {3.9134044986750363, -0.7712411486892706, -0.6918838226862328, -0.16015009944909242, -0.13784529213164876, 0.9997446736682831, 0.220261075276688711},
            {-4.525976057639279, 4.326523605007566, 3.6670167401008524, -0.998549397046383, -0.9873389809529809, 0.993442884068392, 7.1389016218946393e-14},
            {4.554086211245271, -0.01790439083072393, 4.447465207094858, -0.10980099206287364, 0.898013053257247, 0.33279280783725573, 0.492855737171490912},
            {2.5219288596772773, 3.4449467774677323, 1.7788850093309112, 0.14346810276536814, -0.2724743135449885, 0.9105826102712989, 0.956558832149254705},
        };
        for (const auto &c : cases)
        {
            const auto p = analytic::trivariate_normal_quadrature(c[0], c[1], c[2], c[3], c[4], c[5]);
            EXPECT_NEAR(p.value, c[6], 1e-15) << c[0] << " " << c[3] << " " << c[4] << " " << c[5];
            EXPECT_NEAR(conditioned_cdf(c[0], c[1], c[2], c[3], c[4], c[5]), c[6], 5e-15) << c[0]; // the next test's truth
            EXPECT_LE(p.evaluations, 300);
        }
        // a bound so far that its square overflows
        EXPECT_NEAR(analytic::trivariate_normal_cdf(1e300, 0.2, -0.3, 0.5, 0.3, 0.4),
                    analytic::bivariate_normal_cdf(0.2, -0.3, 0.4), 1e-15);
    }

    TEST(MinMaxLowVol, NearSingularLegsAndNearTwins)
    {
        // 36-digit values of Johnson's formula (mpmath), every argument formed
        // at 36 digits. The first six are legs next to a singular matrix. In
        // the others two or three assets are near twins: the vol of their
        // ratio, their correlations and ln(F_i / F_j) are the small difference
        // of ordinary numbers. The first has legs whose matrix, singular up to
        // rounding, `trivariate_normal_cdf` would refuse.
        struct Case
        {
            const char *name;
            LognormalAssets a;
            double K, max_call, max_put, min_call, min_put;
        };
        const Case cases[] = {
            {"two slow, one volatile", three({100.0, 100.0, 100.0}, {1.0868564124548278e-05, 0.7724999488207591, 8.507887619015523e-05}, {-0.7494397054256475, -0.8635764758414797, 0.9809765649454492}), 100.0, 30.0695539623817422, 0.0000264117697376090973, 0.0000193591341535475191, 30.0691689189645656},
            {"two slow, near -1", three({93.03627837701282, 100.0, 100.0}, {0.4750565050900904, 1.064298804104454e-05, 0.00013234761917310856}, {-0.96338378457016, 0.9981615844623198, -0.97784857564642}), 100.0, 14.8452929047107111, 4.35832472160258734e-6, 4.12584880451159175e-7, 21.8085792569234837},
            {"an out-of-reach max put", three({96.57433407443779, 100.0, 100.0}, {0.011243020158690898, 0.69613447680751, 0.0018851855446717647}, {0.3670538494985812, 0.9749135997549777, 0.15101849533047088}), 100.70017841873106, 26.9675611426854797, 0.457303379100276101, 2.86460243973238678e-6, 29.0507842444872967},
            {"the largest miss, -1.3e-7", three({100.0, 106.3576980084292, 97.79569399779253}, {0.6867952224746696, 0.014650170307086305, 0.014058998165651364}, {0.3534906126904197, -0.8996454356485712, -0.7264450801344449}), 100.0, 30.8160875975976664, -2.40741243048404482e-35, 3.79919595059602973e-9, 28.1601863765485766},
            {"three close to a plane", three({108.74564038242107, 100.0, 100.0}, {0.03327075594075394, 1.1021088386335096e-05, 4.989710455865901e-05}, {0.7420095696795558, -0.9243195371906764, -0.9416873356508257}), 100.0, 8.7522551717718942, 0.0, 0.0000105427873104939826, 0.00893978919479480836},
            {"a worthless min call", three({99.18946476305122, 100.0, 100.0}, {2.6041191129821456e-05, 0.4713853058670013, 0.0001173699672875132}, {-0.6581363643554519, 0.7115064665483891, -0.9971992944777115}), 100.0, 18.6375652410939823, 0.000141047448511152403, 2.31792763926475915e-37, 18.9660144674926473},
            {"twins, 1 - 1e-10", three({100.0, 100.0002, 108.0}, {0.2, 0.200002, 0.3}, {0.9999999999, 0.3, 0.3}), 100.0, 20.5510622334330083, 3.48620097887783335, 4.21763679650165764, 13.2823978472941056},
            {"twins, 1 - 1e-8", three({100.0, 100.002, 108.0}, {0.2, 0.20002, 0.3}, {0.99999999, 0.3, 0.30001}), 100.0, 20.5520847769728213, 3.48601312134685429, 4.21759653892823333, 13.2827014383893956},
            {"twins, 1 - 1e-6", three({100.0, 100.02, 108.0}, {0.2, 0.2002, 0.3}, {0.999999, 0.3, 0.3001}), 100.0, 20.5623550062527855, 3.48411635780043076, 4.21718728843609587, 13.2857541691400711},
            {"triplets, 1 - 1e-10", three({100.0, 100.0001, 99.9999}, {0.3, 0.300002, 0.299999}, {0.9999999999, 0.9999999998, 0.99999999985}), 100.0, 11.9237489134204961, 11.9234100329275603, 11.9233402792391265, 11.9236912370570083},
            {"triplets, 1 - 1e-8", three({100.0, 100.00001, 99.99999}, {0.001, 0.00100001, 0.00099999}, {0.99999999, 0.99999998, 0.999999985}), 100.0, 0.0399008866775319026, 0.0398880319150630841, 0.0398868715880303066, 0.0399010781292379468},
        };
        for (const Case &c : cases)
        {
            const double tol = tolerance(c.a, c.K);
            EXPECT_NEAR(min_max_option(c.a, c.K, true, true), c.max_call, tol) << c.name;
            EXPECT_NEAR(min_max_option(c.a, c.K, false, true), c.max_put, tol) << c.name;
            EXPECT_NEAR(min_max_option(c.a, c.K, true, false), c.min_call, tol) << c.name;
            EXPECT_NEAR(min_max_option(c.a, c.K, false, false), c.min_put, tol) << c.name;
        }
        // Two assets, both overloads. The first pair moves by 1e-7, its ratio
        // by 1.4e-13.
        struct Pair
        {
            double F2, v1, v2, rho;
            std::array<double, 4> value; // max call, max put, min call, min put
        };
        const Pair pairs[] = {
            {99.99999999998809, 7.752643494254892e-08, 7.752643494254892e-08, 0.999999999998478, {3.09285797867453602e-6, 3.0928565707993994e-6, 3.09285061645555766e-6, 3.09286393302694562e-6}},
            {100.0002, 0.2, 0.200002, 0.9999999999, {7.96576532289612818, 7.96550471087870729, 7.96555694446478887, 7.96561755648220312}},
        };
        for (const Pair &c : pairs)
        {
            const LognormalAssets two{{100.0, c.F2}, {c.v1, c.v2}, {1.0, c.rho, c.rho, 1.0}, 1.0, 1.0};
            const double tol = 100.0 * (1e-15 + 1.1e-16 / c.v1);
            for (std::size_t i = 0; i < 4; ++i)
            {
                const bool call = i % 2 == 0, on_max = i < 2;
                EXPECT_NEAR(min_max_option(two, 100.0, call, on_max), c.value[i], tol) << c.rho << " " << i;
                EXPECT_NEAR(min_max_option(100.0, c.F2, c.v1, c.v2, c.rho, 100.0, 1.0, 1.0, call, on_max), c.value[i], tol)
                    << c.rho << " " << i;
            }
        }
    }

    TEST(MinMaxLowVol, TheTrivariateCdfOnHostileArguments)
    {
        // True values, not estimates: the quadrature once returned wrong and
        // even negative values with an estimate of 0. The correlations are
        // drawn as angles of three unit vectors, from 1e-8 to pi / 2 of each
        // other, and as close to one plane; the bounds a few conditional
        // standard deviations from where the events meet; one correlation in
        // five one rounding away; every sign and order.
        std::mt19937_64 gen(819);
        const auto U = [&](double lo, double hi)
        { return lo + (hi - lo) * static_cast<double>(gen() >> 11) * 0x1p-53; };
        const auto small = [&](double lo)
        { return std::pow(10.0, U(lo, 0.0)); };
        const double pi = std::numbers::pi;
        long most = 0;
        double worst = 0.0;
        for (int done = 0; done < 6000;)
        {
            const auto angle = [&]
            { return U(0.0, 1.0) < 0.35 ? 0.5 * pi * U(0.0, 1.0) : small(-7.8); };
            const double al = angle(), ga = U(0.0, 1.0) < 0.3 ? al * small(-3.0) : angle(), u = U(0.0, 1.0);
            const double turn = u < 0.2 ? pi * U(0.0, 1.0) : (u < 0.6 ? small(-8.0) : pi - small(-8.0));
            const auto sq = [](double x)
            { return x * x; };
            std::array<double, 3> r = {1.0 - 2.0 * sq(std::sin(0.5 * al)),
                                       1.0 - 2.0 * sq(std::sin(0.5 * (al - ga))) -
                                           2.0 * std::sin(al) * std::sin(ga) * sq(std::sin(0.5 * turn)),
                                       1.0 - 2.0 * sq(std::sin(0.5 * ga))}; // r12, r13, r23
            if (U(0.0, 1.0) < 0.2)
            {
                double &x = r[gen() % 3];
                x = std::nextafter(x, U(-1.0, 1.0) * 3.0);
            }
            std::array<double, 3> h;
            h[1] = U(0.0, 1.0) < 0.3 ? 0.0 : U(-4.0, 4.0);
            h[0] = U(0.0, 1.0) < 0.15 ? h[1] : r[0] * h[1] + std::sin(al) * U(-6.0, 6.0);
            h[2] = U(0.0, 1.0) < 0.15 ? h[1] : r[2] * h[1] + std::sin(ga) * U(-6.0, 6.0);
            const long double a = r[0], b = r[1], c = r[2], top = std::max({std::abs(a), std::abs(b), std::abs(c)});
            const double det = static_cast<double>(1.0L - a * a - b * b - c * c + 2.0L * a * b * c);
            if (!(top < 1.0L) || !(det > 1e-18 + 1e-15 * static_cast<double>(1.0L - top * top))) // or its rounding
                continue;
            if (U(0.0, 1.0) < 0.5) // the three events nearly meet
            {
                const double left = 1.0 - r[1] * r[1];
                h[1] = ((r[0] - r[2] * r[1]) * h[0] + (r[2] - r[0] * r[1]) * h[2]) / left +
                       std::sqrt(det / left) * U(-8.0, 8.0);
            }
            if (gen() % 2)
                h[0] = -h[0], r[0] = -r[0], r[1] = -r[1];
            if (gen() % 2)
                h[2] = -h[2], r[2] = -r[2], r[1] = -r[1];
            std::array<std::size_t, 3> o = {0, 1, 2};
            std::shuffle(o.begin(), o.end(), gen);
            const auto rho = [&](std::size_t i, std::size_t j)
            { return r[o[i] + o[j] - 1]; }; // (0, 1), (0, 2), (1, 2) at 0, 1, 2
            ++done;
            const double h1 = h[o[0]], h2 = h[o[1]], h3 = h[o[2]], r12 = rho(0, 1), r13 = rho(0, 2), r23 = rho(1, 2);
            const auto p = analytic::trivariate_normal_quadrature(h1, h2, h3, r12, r13, r23);
            const double truth = conditioned_cdf(h1, h2, h3, r12, r13, r23);
            most = std::max(most, p.evaluations);
            worst = std::max(worst, std::abs(p.value - truth));
            EXPECT_NEAR(p.value, truth, 1e-14) << h1 << " " << h2 << " " << h3 << " " << r12 << " " << r13 << " " << r23;
            EXPECT_LE(p.error_estimate, 3e-15);
        }
        EXPECT_LE(most, kMostEvaluations);
        RecordProperty("most_evaluations", std::to_string(most));
        RecordProperty("worst_error_e18", std::to_string(worst * 1e18));
    }

    // Issue #847: products of the bounds overflowed from about 1e39 and gave
    // NaN. A normal CDF does not move beyond 40: the value at any larger bound
    // is the one at 1e3, and an infinite bound is a large one.
    TEST(NormalCdfLargeBounds, AreTheValuesAtAThousand)
    {
        const double inf = std::numeric_limits<double>::infinity();
        const double huge[] = {1e30, 1e38, 1e39, 1e77, 1e154, 1e160, 1e300, 1.7e308, inf};
        const double factors[][2] = {{1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
        for (const double b : huge)
        {
            for (const double rho : {-1.0, -0.99999, -0.95, -0.92, -0.5, 0.0, 0.5, 0.92, 0.95, 0.99999, 1.0})
            {
                for (const auto &s : factors)
                    EXPECT_NEAR(analytic::bivariate_normal_cdf(s[0] * b, s[1] * b, rho),
                                analytic::bivariate_normal_cdf(s[0] * 1e3, s[1] * 1e3, rho), 1e-15)
                        << s[0] * b << " " << s[1] * b << " " << rho;
                for (const double x : {-2.0, 0.0, 0.3})
                    for (const double s : {-1.0, 1.0})
                    {
                        const double at = analytic::bivariate_normal_cdf(s * 1e3, x, rho);
                        EXPECT_NEAR(at, s > 0.0 ? 0.5 * std::erfc(-x / std::sqrt(2.0)) : 0.0, 1e-15) << x << " " << rho;
                        EXPECT_NEAR(analytic::bivariate_normal_cdf(s * b, x, rho), at, 1e-15) << s * b << " " << x << " " << rho;
                        EXPECT_NEAR(analytic::bivariate_normal_cdf(x, s * b, rho), at, 1e-15) << s * b << " " << x << " " << rho;
                    }
            }
            // An ordinary matrix, one near singular, both signs.
            const double R[][3] = {{0.5, 0.3, 0.4}, {-0.5, 0.3, -0.4}, {0.99999, 0.3, 0.3}, {-0.99999, 0.3, -0.3}, {0.99, 0.98, 0.975}};
            for (const auto &r : R)
                for (int k = 0; k < 27; ++k)
                {
                    const auto bounds = [k](double size)
                    {
                        const std::array<double, 3> v = {-size, size, 0.3};
                        return std::array<double, 3>{v[k % 3], v[k / 3 % 3], v[k / 9]};
                    };
                    const auto h = bounds(b), t = bounds(1e3);
                    EXPECT_NEAR(analytic::trivariate_normal_cdf(h[0], h[1], h[2], r[0], r[1], r[2]),
                                analytic::trivariate_normal_cdf(t[0], t[1], t[2], r[0], r[1], r[2]), 1e-14)
                        << h[0] << " " << h[1] << " " << h[2] << " | " << r[0] << " " << r[1] << " " << r[2];
                }
        }
        EXPECT_NEAR(analytic::trivariate_normal_cdf(1e160, 1e160, 0.3, 0.5, 0.3, 0.4), 0.6179114221889526, 1e-15);
    }

    // Issue #848: the message names the input, in both overloads.
    TEST(MinMaxOption, RefusesAStrikeThatIsNotFinite)
    {
        const auto refused = [](const auto &price)
        {
            try
            {
                price();
                ADD_FAILURE() << "priced";
            }
            catch (const InvalidInput &e)
            {
                EXPECT_NE(std::string(e.what()).find("a finite strike"), std::string::npos) << e.what();
            }
        };
        const double inf = std::numeric_limits<double>::infinity();
        for (const double K : {std::numeric_limits<double>::quiet_NaN(), inf, -inf})
            for (const bool call : {true, false})
                for (const bool on_max : {true, false})
                {
                    refused([&]
                            { min_max_option(100.0, 95.0, 0.2, 0.25, 0.5, K, 1.0, 0.97, call, on_max); });
                    refused([&]
                            { min_max_option(issue(0.2), K, call, on_max); });
                    refused([&]
                            { min_max_option(issue(0.0), K, call, on_max); });
                }
    }
} // namespace quantModeling
