#ifndef QM_TESTS_SUPPORT_EARLY_EXERCISE_CVA_HPP
#define QM_TESTS_SUPPORT_EARLY_EXERCISE_CVA_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/credit_curve.hpp"
#include "quantModeling/risk/xva.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace quantModeling::testing_support
{
    /// An option exercised early on a share of known rate, yield and volatility.
    struct EarlyExerciseTerms
    {
        Real spot, rate, yield, vol, strike;
        bool call;
    };

    /**
     * @brief The bilateral CVA (< 0) of that option, bought, exercisable on
     *        every date of `dates`, the last one its expiry: no simulation,
     *        no regression.
     *
     * Backward on the logarithm of the share, two functions at once: V, the
     * option not exercised, and U, the CVA still to come on it. With X the
     * payoff, V is e^{-rΔ} E[max(X, V)] at the next date; U is what the
     * default losses of the date take of V, plus e^{-rΔ} E[U] on the side of
     * the next date's boundary that does not exercise — nothing is left on the
     * other. The expectations integrate the piecewise-linear functions
     * against the Gaussian cell by cell, the boundary's cell cut where the
     * boundary lies.
     */
    inline Real early_exercise_cva(const EarlyExerciseTerms &o, const std::vector<Time> &dates,
                                   const CreditCurve &counterparty, const CreditCurve &own, Real lgd)
    {
        using Function = std::vector<Real>;
        const std::size_t n = dates.size();
        constexpr std::ptrdiff_t kHalf = 800, kNodes = 2 * kHalf + 1;
        const Real step = 7.0 * o.vol * std::sqrt(dates.back()) / static_cast<Real>(kHalf);
        const Real lo = std::log(o.spot) - step * static_cast<Real>(kHalf); // today's price is a node
        const auto at = [&](std::ptrdiff_t j)
        { return lo + step * static_cast<Real>(j); };

        std::vector<Real> losses;
        for (std::size_t i = 0; i < n; ++i)
        {
            const Time before = i == 0 ? 0.0 : dates[i - 1];
            losses.push_back(-lgd * own.survival(before) *
                             (counterparty.survival(before) - counterparty.survival(dates[i])));
        }
        const std::vector<Real> weight = weights_of_dates(losses);

        Function payoff(kNodes), option(kNodes, 0.0), cva(kNodes, 0.0);
        const Function nothing(kNodes, 0.0);
        for (std::ptrdiff_t j = 0; j < kNodes; ++j)
            payoff[static_cast<std::size_t>(j)] = o.call ? std::exp(at(j)) - o.strike : o.strike - std::exp(at(j));

        for (std::size_t i = n; i-- > 0;)
        {
            // The boundary of date i, in steps from the first node: a call is
            // exercised above it, a put below.
            Real boundary = o.call ? static_cast<Real>(kNodes) : -1.0;
            for (std::ptrdiff_t j = 0; j + 1 < kNodes; ++j)
            {
                const std::size_t k = static_cast<std::size_t>(j);
                const Real here = payoff[k] - option[k], next = payoff[k + 1] - option[k + 1];
                if ((here > 0.0) != (next > 0.0))
                    boundary = static_cast<Real>(j) + here / (here - next);
            }
            const Function &below = o.call ? option : payoff, &above = o.call ? payoff : option;
            const Function &cva_below = o.call ? cva : nothing, &cva_above = o.call ? nothing : cva;

            const Time dt = dates[i] - (i == 0 ? 0.0 : dates[i - 1]);
            const Real sd = o.vol * std::sqrt(dt) / step;
            const Real mean = (o.rate - o.yield - 0.5 * o.vol * o.vol) * dt / step;
            // ∫ over [a, b], in steps from the node, of the line worth f0 at c
            // and f1 at c + 1: its weights on f0 and f1.
            const auto line = [&](Real a, Real b, Real c, Real &w0, Real &w1)
            {
                const Real za = (a - mean) / sd, zb = (b - mean) / sd;
                const Real mass = norm_cdf(zb) - norm_cdf(za);
                const Real first = mean * mass - sd * (norm_pdf(zb) - norm_pdf(za));
                w1 = first - c * mass;
                w0 = mass - w1;
            };
            const std::ptrdiff_t reach = static_cast<std::ptrdiff_t>(std::ceil(8.0 * sd + std::abs(mean))) + 1;
            std::vector<Real> w0(static_cast<std::size_t>(2 * reach)), w1(w0);
            for (std::ptrdiff_t c = -reach; c < reach; ++c)
            {
                const std::size_t k = static_cast<std::size_t>(c + reach);
                const Real x = static_cast<Real>(c);
                line(x, x + 1.0, x, w0[k], w1[k]);
            }
            const std::ptrdiff_t cut = static_cast<std::ptrdiff_t>(std::floor(boundary));
            const Real discount = std::exp(-o.rate * dt);
            Function option_before(kNodes, 0.0), cva_before(kNodes, 0.0);
            const std::ptrdiff_t from = i == 0 ? kHalf : 0, to = i == 0 ? kHalf + 1 : kNodes;
            for (std::ptrdiff_t j = from; j < to; ++j)
            {
                Real v = 0.0, u = 0.0;
                for (std::ptrdiff_t c = std::max<std::ptrdiff_t>(0, j - reach); c < std::min(kNodes - 1, j + reach); ++c)
                {
                    const std::size_t k = static_cast<std::size_t>(c), w = static_cast<std::size_t>(c - j + reach);
                    if (c != cut)
                    {
                        const Function &f = c < cut ? below : above, &g = c < cut ? cva_below : cva_above;
                        v += w0[w] * f[k] + w1[w] * f[k + 1];
                        u += w0[w] * g[k] + w1[w] * g[k + 1];
                        continue;
                    }
                    const Real x = static_cast<Real>(c - j), y = boundary - static_cast<Real>(j);
                    Real a0, a1, b0, b1;
                    line(x, y, x, a0, a1);
                    line(y, x + 1.0, x, b0, b1);
                    v += a0 * below[k] + a1 * below[k + 1] + b0 * above[k] + b1 * above[k + 1];
                    u += a0 * cva_below[k] + a1 * cva_below[k + 1] + b0 * cva_above[k] + b1 * cva_above[k + 1];
                }
                option_before[static_cast<std::size_t>(j)] = discount * v;
                cva_before[static_cast<std::size_t>(j)] =
                    discount * u + (i == 0 ? 0.0 : weight[i - 1] * discount * v);
            }
            option = std::move(option_before);
            cva = std::move(cva_before);
        }
        return cva[static_cast<std::size_t>(kHalf)];
    }
} // namespace quantModeling::testing_support

#endif // QM_TESTS_SUPPORT_EARLY_EXERCISE_CVA_HPP
