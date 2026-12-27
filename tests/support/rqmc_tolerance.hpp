#pragma once
// A z-score threshold for a standard error estimated from RQMC replicates
// (issue #494).
//
// Under Sobol (the default sampler) the engines estimate a price's standard
// error from the spread of B independent randomised-QMC replicates, so
// (estimate - truth) / std error follows a Student t with B - 1 degrees of
// freedom, not a Gaussian. Hok and Kucherenko 2022 ("The importance of being
// scrambled", §2) say so: for few replicates the normal quantile is replaced
// by Student's t on K - 1 degrees of freedom; Owen 2026 ("Randomized
// quasi-Monte Carlo integration", §5.6) reports L'Ecuyer et al. 2023, where
// Student's t intervals from R in {10, 20, 30} replicates never failed their
// coverage over 2,400 test cases. Our own study (300 seeds, 3 Heston cases,
// benchmarks/results/2026-12-15-rqmc-se-study.csv) finds the same: the SE is
// unbiased and |z| > 3 in 0.89 % of the runs against 0.90 % for t(15).
//
// rqmc_z(3.5, 16) is therefore the threshold that fails a correct engine as
// rarely as 3.5 standard errors would with an exact standard error
// (p = 4.65e-4, two-sided): 4.4526 at 16 replicates, not 3.5, which fails it
// with probability 0.32 %.

#include <cmath>
#include <numbers>
#include <stdexcept>

namespace quantModeling::test_support
{
    /// P(|T| < t) for a Student t with an integer dof >= 1 (Abramowitz and
    /// Stegun 26.7.3 and 26.7.4: a finite series in cos(theta), exact).
    inline double student_t_central(double t, int dof)
    {
        const double theta = std::atan(t / std::sqrt(static_cast<double>(dof)));
        const double s = std::sin(theta), c = std::cos(theta), c2 = c * c;
        if (dof % 2 == 1)
        {
            double sum = 0.0;
            if (dof > 1)
            {
                double term = c;
                sum = term;
                for (int k = 3; k <= dof - 2; k += 2)
                {
                    term *= c2 * (k - 1) / k;
                    sum += term;
                }
            }
            return 2.0 / std::numbers::pi * (theta + s * sum);
        }
        double term = 1.0, sum = 1.0;
        for (int k = 2; k <= dof - 2; k += 2)
        {
            term *= c2 * (k - 1) / k;
            sum += term;
        }
        return s * sum;
    }

    /// The threshold, in standard errors estimated from `replicates`
    /// independent RQMC replicates, with the same two-sided tail probability
    /// as `z` standard errors under a Gaussian (issue #494).
    inline double rqmc_z(double z, int replicates = 16)
    {
        if (replicates < 2)
            throw std::invalid_argument("rqmc_z: at least 2 replicates");
        const int dof = replicates - 1;
        const double tail = std::erfc(z / std::numbers::sqrt2); // P(|Z| > z)
        double lo = z, hi = z;
        while (1.0 - student_t_central(hi, dof) > tail)
            hi *= 2.0;
        for (int i = 0; i < 200 && hi - lo > 1e-12 * hi; ++i)
        {
            const double mid = 0.5 * (lo + hi);
            (1.0 - student_t_central(mid, dof) > tail ? lo : hi) = mid;
        }
        return 0.5 * (lo + hi);
    }
} // namespace quantModeling::test_support
