#ifndef QM_RISK_WRONG_WAY_RISK_HPP
#define QM_RISK_WRONG_WAY_RISK_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/risk/exposure_paths.hpp"

#include <cmath>
#include <cstddef>
#include <functional>
#include <vector>

namespace quantModeling
{

    /**
     * @file wrong_way_risk.hpp
     * @brief Wrong-way risk by the model of Hull & White (2012), "CVA and
     *        wrong-way risk" (blueprint/wp/23-xva.md §8, lot X6): the
     *        counterparty's hazard rate depends on the value of the netting
     *        set,
     *
     *   λ(t) = exp(a(t) + b V(t)).
     *
     * b > 0 is wrong-way risk: the counterparty is more likely to default in
     * the scenarios where it owes the bank more. b < 0 is right-way risk.
     * b = 0 is the independence every other figure of the library assumes.
     *
     * a(t) is not a free parameter: as in the paper, at each date it is the
     * one value for which the market's credit quote is repriced. On the grid,
     * λ is constant over (t_{i-1}, t_i] at exp(a_i + b V(t_i)), the survival
     * of path p is q_i(p) = q_{i-1}(p) exp(-λ_i(p) Δt_i), and a_i solves,
     * date after date, with D_i(p) the path's discount weight,
     *
     *   mean_p D_i q_i / mean_p D_i q_{i-1} = S(t_i) / S(t_{i-1}).
     *
     * Each side is the CDS of the period (t_{i-1}, t_i] settled at t_i: its
     * protection is worth E[D_i (q_{i-1} - q_i)] and its premium E[D_i q_i],
     * so the ratio fixes its spread, whatever b. A CDS over several periods is
     * a mean of these spreads weighted by the risky annuity: with the flat
     * hazard the site reads from a rating's spread it is repriced (to the
     * inequality of the grid's steps, 1e-6 of it).
     * So b moves default probability between scenarios without changing what
     * the market pays for it, and b = 0 gives every path the market curve.
     *
     * Two other conditions, and why not them (#896). The plain mean of q_i at
     * S(t_i), used until then, averages under the measure of the simulation
     * and misprices the CDS: with b > 0 on a payer swap the paths that default
     * are those of high rates, whose discount weights are not the average
     * ones. The risky bond, mean_p D_i q_i = S(t_i) mean_p D_i, leaves the
     * CDS off its quote too, the hazard making up for the rate the survivors
     * earn; and on few paths it has no solution on some dates a day apart,
     * where the noise of the covariance between survival and discounting
     * exceeds the default probability of the day.
     *
     * The paper's hazard is a function of any variable the simulation
     * generates, V being the one it works out. The other one here is the
     * level of rates R(t) (#154 C2, ExposurePaths::rate_level),
     *
     *   λ(t) = exp(a(t) + b V(t) + c R(t)),
     *
     * c > 0 a name that suffers when rates rise, a borrower at floating rate
     * for instance. It is a statement about the name, not about the trades:
     * the same c is wrong-way for a payer swap and right-way for a receiver,
     * where b > 0 is wrong-way for both. a(t) is solved as above, so it
     * absorbs whatever part of R is known today: only its dispersion counts.
     *
     * Like collateral, a post-processing of the cube (ADR-X2).
     */

    /// What the logarithm of the hazard rate depends on, besides time.
    struct HazardDrivers
    {
        /// b, per unit of currency of the netting set's value.
        Real value = 0.0;
        /// c, per unit of rate: 100 bp more multiply the hazard by
        /// exp(0.01 c).
        Real rates = 0.0;

        bool any() const { return value != 0.0 || rates != 0.0; }
    };

    /// The counterparty's survival on each path, under λ = exp(a + b V + c R).
    struct PathwiseSurvival
    {
        std::vector<Time> times;
        std::size_t paths = 0;
        HazardDrivers drivers;
        /// a(t_i); empty when nothing drives the hazard (nothing to solve).
        std::vector<Real> a;
        /// survival[p * times.size() + i] = q_i(p): the probability, in the
        /// scenario of path p, that the counterparty has not defaulted by t_i.
        std::vector<Real> survival;

        std::size_t dates() const { return times.size(); }
        /// Survival at the date before i (1 before the first date).
        Real before(std::size_t p, std::size_t i) const
        {
            return i == 0 ? 1.0 : survival[p * dates() + i - 1];
        }
    };

    /**
     * @brief Solves a(t) on the paths of the cube and returns the survival
     *        of every path.
     *
     * @param paths  a risk-neutral simulation.
     * @param trades the netted trades whose value V drives the hazard; empty
     *               means all. The value is the trades' own, before
     *               collateral: what the counterparty owes is what is tied
     *               to its distress, whatever was posted against it.
     * @param b      per unit of currency: λ is multiplied by exp(b ΔV) when
     *               the value rises by ΔV.
     * @throws InvalidInput on a historical or empty cube, a non-finite b, or
     *         a date at which no a(t) gives the market's default probability: a survival
     *         curve that rises, or a b so large that all the default
     *         probability of the period would have to sit on a handful of
     *         paths.
     */
    PathwiseSurvival wrong_way_survival(const ExposurePaths &paths,
                                        const std::vector<std::size_t> &trades,
                                        const CreditCurve &counterparty, Real b);

    /// The same with every driver of the hazard. With `rates` alone the
    /// survival does not depend on `trades`.
    /// @throws InvalidInput also when `rates` is not zero on a cube that did
    ///         not keep the level of rates.
    PathwiseSurvival wrong_way_survival(const ExposurePaths &paths,
                                        const std::vector<std::size_t> &trades,
                                        const CreditCurve &counterparty, const HazardDrivers &drivers);

    /// S(t_i) / S(t_{i-1}), t_{-1} = 0: what the discounted survival of the
    /// period is solved for. 1 once the market survival has underflowed.
    inline Real period_survival(const CreditCurve &curve, const std::vector<Time> &times, std::size_t i)
    {
        const Real before = i == 0 ? 1.0 : curve.survival(times[i - 1]);
        return before > 0.0 ? curve.survival(times[i]) / before : 1.0;
    }

    /// A solved a(t) with what it was solved on: the survival of every path
    /// on the simulation grid, the discount weights of the same cube
    /// (ExposurePaths::discount_weight), and the market curve.
    struct HazardCalibration
    {
        const PathwiseSurvival &survival;
        const std::vector<Real> &discount;
        const CreditCurve &counterparty;
    };

    /// What the calibration of a(t) adds to a mean over the paths read
    /// through their survival (hazard_calibration_influence()).
    struct HazardCalibrationInfluence
    {
        /// Per grid date, the derivative of the mean with respect to
        /// S(t_i) / S(t_{i-1}), which a_i is solved against.
        std::vector<Real> to_period_survival;
        /// Per path, what it adds to the mean through the fitted a(t); its
        /// mean over the paths is zero, the calibration's residual.
        std::vector<Real> path;
    };

    /**
     * @brief The noise of the calibration of a(t), path by path (#154 C4).
     *
     * a(t) is solved on the same paths the CVA is averaged on:
     * mean_p g_i(p) = 0, g_i = D_i (q_i - ρ_i q_{i-1}) with ρ_i = S(t_i) /
     * S(t_{i-1}), date after date. So a mean (1/N) Σ_p L_p(q(p))
     * is a function of sample means, not a sample mean, and the dispersion
     * of L_p alone, with a(t) taken as known, is not its error. Linearised
     * (the delta method, Glasserman 2003 §4.1.4, eq. 4.26), with y_i the
     * multipliers that make the Lagrangian mean_p L_p - Σ_i y_i mean_p g_i(p)
     * stationary in every a_i, path p's share is
     *
     *   L_p - Σ_i y_i g_i(p),
     *
     * of the same mean and with the estimator's dispersion: the form of a
     * control variate whose expectation, zero, is known (eq. 4.1), here
     * imposed on the sample by the calibration instead of subtracted.
     * With h_i = λ_i Δt_i and d_i = ∂L/∂q_i, backward over the dates,
     * w_{n+1} = 0 and (a_i scales every survival from t_i on by -h_i)
     *
     *   y_i = Σ_p (d_i q_i + w_{i+1}) h_i / Σ_p D_i q_i h_i,
     *   w_i = d_i q_i + w_{i+1} - y_i g_i,
     *
     * one pass over the matrix, whatever the number of dates.
     *
     * @param calibration  the calibrated survival, on the simulation grid
     *                     (wrong_way_survival()), and what it was solved on.
     * @param slope        slope(i, d) writes ∂L_p / ∂q_i(p) to d[p], for
     *                     every path, at grid date i.
     * @return zeros when nothing drives the hazard: nothing was calibrated.
     */
    HazardCalibrationInfluence
    hazard_calibration_influence(const HazardCalibration &calibration,
                                 const std::function<void(std::size_t i, std::vector<Real> &d)> &slope);

    /**
     * @brief What the calibration of a(t) adds, path by path, to the sum
     *
     *   Σ_r A_r(p) (q_{r-1} - q_r) + B_r(p) q_{r-1}
     *
     * over reporting dates `times`, which are dates of the grid a(t) was
     *        solved on (hazard_calibration_influence(); #154 C4, #781).
     *
     * @param terms terms(p, r) gives {A_r(p), B_r(p)}.
     * @throws InvalidInput when a reporting date is not on the grid.
     */
    template <class Terms>
    std::vector<Real> wrong_way_calibration_noise(const HazardCalibration &calibration,
                                                  const std::vector<Time> &times, const Terms &terms)
    {
        const PathwiseSurvival &full = calibration.survival;
        const std::size_t m = times.size();
        // The reporting date each grid date is, m for those that are not.
        std::vector<std::size_t> at(full.dates(), m);
        std::size_t i = 0;
        for (std::size_t r = 0; r < m; ++r)
        {
            while (i < full.dates() && full.times[i] < times[r] - 1e-10)
                ++i;
            if (i == full.dates() || std::abs(full.times[i] - times[r]) > 1e-10)
                throw InvalidInput("wrong-way risk: a reporting date is not on the simulation grid");
            at[i] = r;
        }
        return hazard_calibration_influence(
                   calibration,
                   [&](std::size_t date, std::vector<Real> &d)
                   {
                       const std::size_t r = at[date];
                       for (std::size_t p = 0; p < d.size(); ++p)
                       {
                           if (r == m)
                           {
                               d[p] = 0.0;
                               continue;
                           }
                           d[p] = -terms(p, r).first;
                           if (r + 1 < m)
                           {
                               const auto [next_a, next_b] = terms(p, r + 1);
                               d[p] += next_a + next_b;
                           }
                       }
                   })
            .path;
    }

} // namespace quantModeling

#endif // QM_RISK_WRONG_WAY_RISK_HPP
