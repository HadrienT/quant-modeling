#include <gtest/gtest.h>

#include "quantModeling/engines/mc/rough_kernel_factors.hpp"
#include "quantModeling/models/equity/rough_bergomi_sim_model.hpp"
#include "quantModeling/models/equity/sabr.hpp" // black76_call_price
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/rng.hpp"

#include <cmath>
#include <span>
#include <vector>

// The rough kernel as a few exponentials (issue #949): the fit, the scheme
// built on it, and rough Bergomi stepped with it against the hybrid scheme's
// direct sum on the same normals.

namespace quantModeling
{
    namespace
    {
        std::vector<double> normals(std::size_t n, std::uint64_t seed)
        {
            RngFactory factory(seed);
            Pcg32 rng = factory.make(0);
            std::vector<double> z(n);
            for (double &x : z)
                x = inverse_normal_cdf(uniform01(rng));
            return z;
        }

        /// One path's spot and instantaneous vol at the dates.
        struct Path
        {
            Scenario<Real> samples;
            explicit Path(std::size_t dates)
                : samples(dates) {}
        };

        RoughBergomiSimModel<Real> model(int terms, Real eta = 1.9, Real rho = -0.7, Real H = 0.1)
        {
            RoughBergomiSimModel<Real> m(100.0, 0.02, 0.01, ForwardVarianceCurve{{0.25, 1.0}, {0.04, 0.05}}, eta, rho, H,
                                         365);
            m.set_kernel_terms(terms);
            return m;
        }

        Real implied_vol(Real forward, Real strike, Real t, Real undiscounted_call)
        {
            Real lo = 1e-4, hi = 3.0;
            for (int i = 0; i < 80; ++i)
            {
                const Real mid = 0.5 * (lo + hi);
                (black76_call_price(forward, strike, t, 1.0, mid) < undiscounted_call ? lo : hi) = mid;
            }
            return 0.5 * (lo + hi);
        }
    } // namespace

    TEST(RoughKernelFactors, TheFitImprovesWithEveryTermAndSixHoldTheKernelOverYears)
    {
        for (const Real H : {0.02, 0.1, 0.3})
        {
            Real previous = 1.0;
            for (int terms = 1; terms <= 6; ++terms)
            {
                const mc::RoughKernelFactors f = mc::fit_rough_kernel(H, 1095, terms);
                ASSERT_EQ(f.rate.size(), static_cast<std::size_t>(terms));
                EXPECT_LT(f.relative_error, 0.7 * previous) << "H " << H << ", " << terms << " terms";
                previous = f.relative_error;
                for (std::size_t m = 1; m < f.rate.size(); ++m)
                    EXPECT_GT(f.rate[m], f.rate[m - 1]);
            }
            EXPECT_LT(previous, 1.5e-3);
            // The pointwise error, over the range the fit is asked for.
            const mc::RoughKernelFactors f = mc::fit_rough_kernel(H, 1095, 6);
            for (Real u = 1.0; u <= 1095.0; u *= 1.1)
            {
                Real k = 0.0;
                for (std::size_t m = 0; m < f.rate.size(); ++m)
                    k += f.weight[m] * std::exp(-f.rate[m] * u);
                EXPECT_NEAR(k / std::pow(u, H - 0.5), 1.0, 0.02) << "u " << u;
            }
        }
    }

    TEST(RoughKernelFactors, AGridOfAFewStepsNeedsNoMoreTermsThanLags)
    {
        EXPECT_TRUE(mc::fit_rough_kernel(0.1, 1, 6).rate.empty());
        for (std::size_t n : {1u, 2u, 3u, 5u, 10u})
        {
            const mc::RoughFactorScheme s = mc::rough_factor_scheme(0.1, 1.0 / 365.0, n, 6);
            ASSERT_EQ(s.terms(), 6u);
            ASSERT_EQ(s.variance.size(), n + 1);
            for (std::size_t i = 1; i <= n; ++i)
                EXPECT_NEAR(s.variance[i] / std::pow(static_cast<Real>(i) / 365.0, 0.2), 1.0, 0.03) << n << " steps, " << i;
        }
    }

    // The compensator is the variance the scheme draws: the sum of the
    // squares of what each of the path's normals adds to I_i.
    TEST(RoughKernelFactors, TheVarianceIsTheOneTheStepsDraw)
    {
        const std::size_t n = 40;
        const mc::RoughFactorScheme s = mc::rough_factor_scheme(0.07, 0.01, n, 6);
        std::vector<Real> sum(n + 1, 0.0);
        for (std::size_t j = 1; j <= n; ++j)
            for (int which = 0; which < 2; ++which)
            {
                std::vector<Real> y(s.terms(), 0.0);
                for (std::size_t i = j; i <= n; ++i)
                {
                    const Real z0 = i == j && which == 0, z1 = i == j && which == 1;
                    Real value = s.near0 * z0 + s.near1 * z1;
                    for (std::size_t m = 0; m < y.size(); ++m)
                    {
                        const Real p = s.decay[m] * y[m];
                        value += p, y[m] = p + s.gain0[m] * z0 + s.gain1[m] * z1;
                    }
                    sum[i] += value * value;
                }
            }
        for (std::size_t i = 1; i <= n; ++i)
            EXPECT_NEAR(s.variance[i], sum[i], 1e-13);
    }

    // The same normals: path by path, the variance of the two schemes.
    TEST(RoughKernelFactors, ThePathsAreTheHybridSchemesToAFewThousandths)
    {
        const TimeLine dates{0.1, 0.5, 2.0};
        std::vector<SampleDef> defline(dates.size());
        for (SampleDef &d : defline)
            d.inst_vol = true;
        auto direct = model(0), factors = model(6);
        direct.init(dates, defline), factors.init(dates, defline);
        ASSERT_EQ(direct.sim_dim(), factors.sim_dim());
        std::vector<Real> squares(dates.size(), 0.0);
        const int paths = 400;
        for (int k = 0; k < paths; ++k)
        {
            const std::vector<double> z = normals(direct.sim_dim(), 100 + static_cast<std::uint64_t>(k));
            Path a(dates.size()), b(dates.size());
            direct.generate_path(z, a.samples), factors.generate_path(z, b.samples);
            for (std::size_t e = 0; e < dates.size(); ++e)
            {
                const Real d = 2.0 * std::log(b.samples[e].inst_vol / a.samples[e].inst_vol) / 1.9;
                squares[e] += d * d;
                EXPECT_NEAR(b.samples[e].spots[0] / a.samples[e].spots[0], 1.0, 0.03);
            }
        }
        // The Volterra integral's own size is t^H, 0.8 to 1.07.
        for (std::size_t e = 0; e < dates.size(); ++e)
            EXPECT_LT(std::sqrt(squares[e] / paths), 0.02) << "date " << dates[e];
    }

    TEST(RoughKernelFactors, TheSmileIsTheHybridSchemesWithinAFewBasisPoints)
    {
        const TimeLine dates{1.0};
        std::vector<SampleDef> defline(1);
        auto direct = model(0), factors = model(6);
        direct.init(dates, defline), factors.init(dates, defline);
        const std::vector<Real> strikes{70.0, 85.0, 100.0, 115.0};
        std::vector<Real> a(strikes.size(), 0.0), b = a;
        const int paths = 12000;
        for (int k = 0; k < paths; ++k)
        {
            std::vector<double> z = normals(direct.sim_dim(), 9000 + static_cast<std::uint64_t>(k));
            for (int mirror = 0; mirror < 2; ++mirror)
            {
                Path p(1), q(1);
                direct.generate_path(z, p.samples), factors.generate_path(z, q.samples);
                for (std::size_t s = 0; s < strikes.size(); ++s)
                {
                    a[s] += std::max(p.samples[0].spots[0] - strikes[s], 0.0) / (2.0 * paths);
                    b[s] += std::max(q.samples[0].spots[0] - strikes[s], 0.0) / (2.0 * paths);
                }
                for (double &x : z)
                    x = -x;
            }
        }
        const Real F = 100.0 * std::exp(0.01);
        for (std::size_t s = 0; s < strikes.size(); ++s)
            EXPECT_NEAR(implied_vol(F, strikes[s], 1.0, a[s]), implied_vol(F, strikes[s], 1.0, b[s]), 4e-4)
                << "strike " << strikes[s];
    }
} // namespace quantModeling
