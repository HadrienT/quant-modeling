#ifndef QM_SRC_ENGINES_XVA_PATH_ADJUSTMENTS_HPP
#define QM_SRC_ENGINES_XVA_PATH_ADJUSTMENTS_HPP

// The adjustments of one path when they read more than its value and its
// variation margin: initial margin (MVA, and the CVA and DVA under it), the
// regulatory capital (KVA), a hazard that follows the value (blueprint/wp/
// 23-xva.md § « #154 X8-A6 »). Internal to src/engines/xva; shared by the
// one-currency and the two-factor adjoint runs.
//
// These adjustments are not means of functions of one path: they hold numbers
// solved on all the paths together. The margin reads two regressions, the
// path-dependent hazard an a(t), the internal model's capital the expected
// exposure. Write c for all of them, solved by mean_p g_p(c, θ) = 0, and
// mean_p f_p(c, θ) for the adjustment. With the multipliers y that make
//
//     L_p(c, θ) = f_p(c, θ) + y · g_p(c, θ)
//
// stationary in c on the mean, d/dθ mean f = mean ∂L_p/∂θ with c and y held: a
// path is differentiated alone again, and the tape never sees two of them. The
// term added has mean zero, so mean L is the adjustment itself, and the
// dispersion of L_p is its error with the noise of c (the delta method).
//
// solve() runs the paths once in doubles, finds c and y, and leaves them here;
// evaluate_adjustments() then gives L_p in doubles or on a tape.

#include "adjoint_support.hpp"

#include "quantModeling/engines/xva/xva_risks.hpp"
#include "quantModeling/risk/capital_path.hpp"
#include "quantModeling/risk/collateral_path.hpp"
#include "quantModeling/risk/initial_margin_path.hpp"
#include "quantModeling/risk/xva.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <vector>

namespace quantModeling::xva_adjoint
{
    /// The share of its notional an option counts for in SA-CCR on a path.
    template <class T>
    struct OptionWeight
    {
        T value;
    };
    template <class T>
    T capital_option_weight(const CapitalPathOption &, const OptionWeight<T> &w)
    {
        return w.value;
    }

    /// value + Σ_i slope[i] (x[i] - its value): in doubles, the value; on the
    /// tape, a function whose derivatives were worked out by hand.
    inline double tangent(double value, const double *, const Real *, std::size_t)
    {
        return value;
    }
    inline Number tangent(double value, const Number *x, const Real *slope, std::size_t count)
    {
        constexpr std::size_t kArgs = 7;
        // The chain's value sits in its first node: a node is a sum.
        Number sum(value);
        std::size_t used = 0;
        const Number *args[kArgs + 1];
        double partials[kArgs + 1];
        const auto flush = [&]
        {
            // The slots left take the sum itself, for nothing.
            for (std::size_t k = used; k < kArgs; ++k)
            {
                args[k] = &sum;
                partials[k] = 0.0;
            }
            args[kArgs] = &sum;
            partials[kArgs] = 1.0;
            sum = Number::from_partials(value, args, partials);
            used = 0;
        };
        for (std::size_t i = 0; i < count; ++i)
        {
            if (slope[i] == 0.0)
                continue;
            args[used] = &x[i];
            partials[used] = slope[i];
            if (++used == kArgs)
                flush();
        }
        if (used > 0)
            flush();
        return sum;
    }

    /// The inputs of a run that only these adjustments have, in the order of
    /// XvaRisks::factors, after all the others; those not asked for are not
    /// inputs.
    struct ExtraInputs
    {
        int margin_spread = -1, cost_of_capital = -1, counterparty_b = -1, own_b = -1;
    };

    /// What does not depend on the inputs of the run, and what solve() found.
    struct PathAdjustments
    {
        /// The margin of the regression (DimSettings), scaled when `anchored`
        /// to the amounts given for today, which are held.
        bool margin = false, anchored = false;
        Real anchor_received = 0.0, anchor_posted = 0.0;
        /// XvaRiskInputs::margin_smoothing.
        Real margin_smoothing = 0.0;
        /// A hazard of the counterparty, of the bank, that follows the value.
        bool counterparty_hazard = false, own_hazard = false;
        /// Under these hazards: every adjustment, or the CVA and DVA alone.
        bool everywhere = false;
        bool capital = false, internal_model = false;
        ExtraInputs extra;

        /// Whether a run solves something on all its paths.
        bool solved() const { return margin || counterparty_hazard || own_hazard || internal_model; }
        bool any() const { return margin || counterparty_hazard || own_hazard || capital; }
        bool hazard() const { return counterparty_hazard || own_hazard; }
        /// How many of XvaOutput the run differentiates.
        std::size_t outputs() const
        {
            return margin || capital ? kXvaOutputs : static_cast<std::size_t>(XvaOutput::Mva);
        }

        std::size_t dates = 0; ///< of the grid
        std::vector<Time> times;
        /// The reporting dates and their lagged dates (-1: today), as indices
        /// into the grid.
        std::vector<int> reporting, lagged;
        /// The length each reporting date stands for (weights_of_dates()).
        std::vector<Real> steps;

        // ── Solved on the paths ─────────────────────────────────────────

        /// The regressions of the margin, and today's margin unscaled.
        InitialMarginTable regression;
        Real margin_today = 0.0;
        /// The longest period that starts today, whose moves size
        /// margin_today: its date on the grid, and their mean square.
        int from_today = -1;
        Real mean_square = 0.0;
        /// a(t_i) of each party (HazardCalibration).
        std::vector<Real> counterparty_a, own_a;
        /// SA-CCR, and the options whose weight is the path's: `option` of a
        /// CapitalPathOption counts them.
        CapitalPathTable sa_ccr;
        std::size_t options = 0;
        /// SA-CCR: today's exchange rate, and per reporting date the slopes of
        /// sa_ccr's add-ons and of its capital per unit of exposure in the
        /// ratio of the exchange rate to it (capital_follows_spot); empty
        /// where no notional moves.
        Real spot = 1.0;
        std::vector<Real> spot_unmargined, spot_margined, spot_rate;
        /// Internal model: E[D(t_r) max(V - C - IM, 0)].
        std::vector<Real> expected_exposure;
        /// Internal model: the capital's rates, affine in the maturity.
        Real default_rate_one = 0.0, default_rate_slope = 0.0, cva_rate_one = 0.0;

        /// The multipliers of one adjustment; empty where it reads nothing
        /// solved.
        struct Multipliers
        {
            /// Per term of regression's means: of φ e and of φ (e² - σ²).
            std::vector<Real> mean, variance;
            /// Per reporting date: of e² - its average.
            std::vector<Real> average;
            /// Of the square of the moves from today - mean_square.
            Real today = 0.0;
            /// Per grid date, of D (q - ρ q₋).
            std::vector<Real> counterparty, own;
        };
        std::array<Multipliers, kXvaOutputs> multipliers;
        /// Of D max(V - C - IM, 0) - expected_exposure, in the KVA.
        std::vector<Real> on_exposure;
    };

    /// The probability each reporting date weighs its loss with, per output,
    /// and the probability that both parties are alive there times the length
    /// the date stands for.
    template <class T>
    struct DefaultWeights
    {
        std::vector<T> cva, dva, unilateral, alive;
    };

    /// What the adjustments of a path read of the inputs, recorded before the
    /// mark.
    template <class T>
    struct AdjustmentSetup
    {
        T lgd_c, lgd_i, spread_b, spread_l, margin_spread, cost_of_capital, counterparty_b, own_b;
        /// The market's survival on the reporting dates, and of each period
        /// of the grid given its start.
        std::vector<T> survival_c, survival_i, period_c, period_i;
        /// The weights of the market's survivals.
        DefaultWeights<T> weights;
        /// The netting set's value today, before collateral.
        T value_today;
        /// The exchange rate over PathAdjustments::spot: one, with a slope.
        T spot_ratio;
        /// Internal model: the KVA of the expected exposures as they are.
        T capital_cost;
    };

    /// One path as the engine gives it: rows on the grid, but for `exposure`,
    /// on the reporting dates.
    template <class T>
    struct PathRows
    {
        /// The value of the netting set, its cash flows, the discount weight.
        std::vector<T> value, flow, weight;
        /// V - C(t - MPoR), before any initial margin.
        std::vector<T> exposure;
        /// Per option of the capital and grid date up to its expiry: the
        /// weight's underlying price; and how much of it was exercised.
        std::vector<T> underlying, exercised;

        void resize(const PathAdjustments &a)
        {
            value.resize(a.dates);
            flow.resize(a.dates);
            weight.resize(a.dates);
            exposure.resize(a.reporting.size());
            underlying.resize(a.options * a.dates);
            exercised.resize(a.options);
        }
    };

    /// What evaluate_adjustments() writes on the way.
    template <class T>
    struct AdjustmentRows
    {
        std::vector<T> received, posted;       ///< the margins, per reporting date
        std::vector<T> alive_c, alive_i;       ///< the survivals, per grid date
        std::vector<T> reported_c, reported_i; ///< and per reporting date
        DefaultWeights<T> weights;             ///< of these survivals
        std::vector<T> residual;
        std::vector<Real> on_value, on_flow;
    };

    /// A regression by buckets at v, and its slope.
    struct FitAt
    {
        Real value = 0.0, slope = 0.0;
    };
    template <class Coefficients>
    FitAt polynomial_at(const InitialMarginTable &t, std::size_t bucket, Real v, const Coefficients &beta)
    {
        FitAt out;
        const Real z = (v - t.center[bucket]) / t.scale[bucket];
        for (int j = t.term_first[bucket]; j < t.term_first[bucket] + t.terms[bucket]; ++j)
        {
            const std::size_t at = static_cast<std::size_t>(j);
            const int power = t.power[at];
            Real below = 1.0; // z^(power - 1)
            for (int d = 1; d < power; ++d)
                below *= z;
            out.value += beta[at] * (power > 0 ? below * z : 1.0);
            if (power > 0)
                out.slope += beta[at] * power * below / t.scale[bucket];
        }
        return out;
    }
    inline std::size_t bucket_at(const InitialMarginTable &t, int first, int count, Real v)
    {
        int b = first;
        while (b < first + count - 1 && !(v < t.edge[static_cast<std::size_t>(b)]))
            ++b;
        return static_cast<std::size_t>(b);
    }

    /**
     * The margin's regressions at reporting date r on a path worth v at the
     * lagged date.
     *
     * Where the fitted variance is not positive the margin takes the average
     * one a: it jumps by q √a there, and the regression moves that boundary
     * with the inputs. As for an exercise, the jump becomes a ramp: with
     * u = variance / a, the standard deviation is √a times
     *
     *   1 (u <= 0),   (1 - u/k) + (u/k) √u (0 < u < k),   √u (u >= k),
     *
     * k = `smoothing`; 0 keeps the jump.
     */
    struct MarginFit
    {
        FitAt drift, variance;
        /// The bucket of the drift; none without a regression.
        std::size_t bucket = 0;
        /// The slopes of the standard deviation in the fitted variance and in
        /// the average.
        Real on_variance = 0.0, on_average = 0.0;
        /// |drift| + q × the standard deviation, unscaled, and its slope in v.
        FitAt margin;
    };
    inline MarginFit margin_fit(const InitialMarginTable &t, std::size_t r, Real v, Real smoothing)
    {
        MarginFit out;
        if (t.mean_buckets[r] > 0)
        {
            out.bucket = bucket_at(t, t.mean_first[r], t.mean_buckets[r], v);
            out.drift = polynomial_at(t, out.bucket, v, t.beta);
        }
        if (t.variance_buckets[r] > 0)
            out.variance = polynomial_at(t, bucket_at(t, t.variance_first[r], t.variance_buckets[r], v), v, t.beta);
        const Real average = t.average_variance[r], fitted = out.variance.value;
        Real sd = 0.0;
        if (!(fitted > 0.0))
        {
            sd = std::sqrt(average);
            out.on_average = average > 0.0 ? 0.5 / sd : 0.0;
        }
        else if (fitted >= smoothing * average)
        {
            sd = std::sqrt(fitted);
            out.on_variance = 0.5 / sd;
        }
        else
        {
            const Real root = std::sqrt(average), u = fitted / average, part = u / smoothing;
            const Real ramp = (1.0 - part) + part * std::sqrt(u);
            const Real slope = (1.5 * std::sqrt(u) - 1.0) / smoothing;
            sd = root * ramp;
            out.on_variance = slope / root;
            out.on_average = (0.5 * ramp - u * slope) / root;
        }
        out.margin.value = std::abs(out.drift.value) + t.quantile * sd;
        out.margin.slope = out.drift.value > 0.0 ? out.drift.slope : (out.drift.value < 0.0 ? -out.drift.slope : 0.0);
        out.margin.slope += t.quantile * out.on_variance * out.variance.slope;
        return out;
    }

    /// The margins of the path, received and posted, on each reporting date.
    template <class T>
    void path_margins(const PathAdjustments &a, const PathRows<T> &path, AdjustmentRows<T> &w)
    {
        const std::size_t m = a.reporting.size();
        w.received.resize(m);
        w.posted.resize(m);
        for (std::size_t r = 0; r < m; ++r)
        {
            const int lagged = a.lagged[r];
            if (lagged < 0)
            {
                w.received[r] = T(a.anchored ? a.anchor_received : a.margin_today);
                w.posted[r] = T(a.anchored ? a.anchor_posted : a.margin_today);
                continue;
            }
            const std::size_t at = static_cast<std::size_t>(lagged);
            const FitAt fit = margin_fit(a.regression, r, value_of(path.value[at]), a.margin_smoothing).margin;
            const T raw = tangent(fit.value, &path.value[at], &fit.slope, 1);
            if (a.anchored)
            {
                w.received[r] = raw * (a.anchor_received / a.margin_today);
                w.posted[r] = raw * (a.anchor_posted / a.margin_today);
            }
            else
                w.received[r] = w.posted[r] = raw;
        }
    }

    /// exp(-Σ λ Δt), λ = exp(a + b V), at every grid date.
    template <class T>
    void path_survival(const PathAdjustments &a, const std::vector<Real> &level, const T &b, const std::vector<T> &value,
                       std::vector<T> &alive)
    {
        using std::exp;
        alive.resize(a.dates);
        T cumulated(0.0);
        Time previous = 0.0;
        for (std::size_t i = 0; i < a.dates; ++i)
        {
            cumulated = cumulated + (a.times[i] - previous) * exp(level[i] + b * value[i]);
            alive[i] = exp(-cumulated);
            previous = a.times[i];
        }
    }

    /// The weights of the two parties' survivals on the reporting dates. Of
    /// a path's own, the CVA and the DVA alone unless `everywhere`: a hazard
    /// that follows the value moves nothing else then (XvaInputs).
    template <class T>
    void default_weights(const PathAdjustments &a, const std::vector<T> &counterparty, const std::vector<T> &own,
                         bool everywhere, DefaultWeights<T> &w)
    {
        const std::size_t m = a.reporting.size();
        w = {};
        std::vector<T> cva, dva, unilateral;
        for (std::size_t r = 0; r < m; ++r)
        {
            const T before_c = r == 0 ? T(1.0) : counterparty[r - 1], before_i = r == 0 ? T(1.0) : own[r - 1];
            cva.push_back(T(before_i * (before_c - counterparty[r])));
            dva.push_back(T(before_c * (before_i - own[r])));
            if (!everywhere)
                continue;
            unilateral.push_back(T(before_c - counterparty[r]));
            w.alive.push_back(T(a.steps[r] * counterparty[r] * own[r]));
        }
        w.cva = weights_of_dates(cva);
        w.dva = weights_of_dates(dva);
        w.unilateral = weights_of_dates(unilateral);
    }

    /**
     * The adjustments of a path from its exposure, its margins and the
     * weights of the reporting dates (risk/xva_report.hpp): `defaults` for the
     * CVA and the DVA, `running` for the others.
     */
    template <class T>
    void combine(const PathAdjustments &a, const AdjustmentSetup<T> &s, const PathRows<T> &path,
                 const std::vector<T> &received, const std::vector<T> &posted, const DefaultWeights<T> &defaults,
                 const DefaultWeights<T> &running, std::array<T, kXvaOutputs> &out)
    {
        for (T &o : out)
            o = T(0.0);
        const auto to = [&out](XvaOutput o) -> T &
        { return out[static_cast<std::size_t>(o)]; };
        const std::size_t m = a.reporting.size();
        const CapitalPathView capital = view(a.sa_ccr);

        for (std::size_t r = 0; r < m; ++r)
        {
            const std::size_t i = static_cast<std::size_t>(a.reporting[r]);
            const T &D = path.weight[i], &x = path.exposure[r];
            // Funding reads the exposure under variation margin alone.
            const T alive = running.alive[r] * D;
            if (x > 0.0)
                to(XvaOutput::Fca) -= s.spread_b * alive * x;
            else if (x < 0.0)
                to(XvaOutput::Fba) -= s.spread_l * alive * x;

            T left(0.0);
            if (!a.margin)
                left = x;
            else if (x > received[r])
                left = x - received[r];
            else if (x < -value_of(posted[r]))
                left = x + posted[r];
            if (left > 0.0)
            {
                const T loss = s.lgd_c * D * left;
                to(XvaOutput::Cva) -= loss * defaults.cva[r];
                to(XvaOutput::CvaUnilateral) -= loss * running.unilateral[r];
            }
            else if (left < 0.0)
                to(XvaOutput::Dva) -= s.lgd_i * D * left * defaults.dva[r];

            if (a.margin)
                to(XvaOutput::Mva) -= s.margin_spread * alive * posted[r];
            if (!a.capital)
                continue;
            if (a.internal_model)
            {
                if (left > 0.0)
                    to(XvaOutput::Kva) += a.on_exposure[r] * D * left;
                continue;
            }
            const T held = a.margin ? received[r] : T(0.0);
            const Real rate = a.sa_ccr.default_rate[r] + a.sa_ccr.cva_rate[r];
            if (!a.spot_unmargined.empty())
            {
                // No option is read on the path here (plan_adjustments()).
                const T move = s.spot_ratio - 1.0, net = x - held;
                const T unmargined = a.sa_ccr.add_on_unmargined[r] + move * a.spot_unmargined[r];
                T ead(0.0);
                if (a.sa_ccr.margined)
                    ead = sa_ccr::margined_ead(net, unmargined, T(a.sa_ccr.largest_uncalled - held),
                                               T(a.sa_ccr.add_on_margined[r] + move * a.spot_margined[r]));
                else
                    ead = sa_ccr::unmargined_ead(net, unmargined);
                to(XvaOutput::Kva) -= s.cost_of_capital * (rate + move * a.spot_rate[r]) * alive * ead;
                continue;
            }
            const T ead = capital_path_ead(
                capital, static_cast<int>(r), x, held,
                [&](const CapitalPathOption &o)
                {
                    const std::size_t k = static_cast<std::size_t>(o.option);
                    if (o.mode == CapitalPathOption::Exercised)
                        return OptionWeight<T>{path.exercised[k]};
                    // Φ(d) and its slope in the price.
                    const T &price = path.underlying[k * a.dates + i];
                    const Real p = value_of(price), shifted = p + o.shift;
                    Real slope = 0.0;
                    if (shifted > 0.0)
                    {
                        const Real sd = o.sigma * std::sqrt(o.exercise);
                        const Real d = std::log(shifted / (o.strike + o.shift)) / sd + 0.5 * sd;
                        slope = std::exp(-0.5 * d * d) / (2.5066282746310002 * shifted * sd);
                    }
                    return OptionWeight<T>{tangent(quantModeling::capital_option_weight(o, p), &price, &slope, 1)};
                });
            to(XvaOutput::Kva) -= s.cost_of_capital * rate * alive * ead;
        }
        if (a.internal_model)
        {
            Real held = 0.0;
            for (std::size_t r = 0; r < m; ++r)
                held += a.on_exposure[r] * a.expected_exposure[r];
            to(XvaOutput::Kva) += s.capital_cost - held;
        }
    }

    /// Adds y · g of the margin's regressions to each adjustment.
    template <class T>
    void add_margin_conditions(const PathAdjustments &a, const AdjustmentSetup<T> &s, const PathRows<T> &path,
                               AdjustmentRows<T> &w, std::array<T, kXvaOutputs> &out)
    {
        const std::size_t m = a.reporting.size();
        const Real today = value_of(s.value_today);
        // The move over (lagged, date]: the change of value and the flows.
        const auto move = [&](int lagged, int date)
        {
            Real x = value_of(path.value[static_cast<std::size_t>(date)]) -
                     (lagged < 0 ? today : value_of(path.value[static_cast<std::size_t>(lagged)]));
            for (int j = lagged + 1; j <= date; ++j)
                x += value_of(path.flow[static_cast<std::size_t>(j)]);
            return x;
        };
        for (std::size_t o = 0; o < kXvaOutputs; ++o)
        {
            const PathAdjustments::Multipliers &y = a.multipliers[o];
            if (y.average.empty())
                continue;
            w.on_value.assign(a.dates, 0.0);
            w.on_flow.assign(a.dates, 0.0);
            Real sum = 0.0, on_today = 0.0;
            const auto through_move = [&](int lagged, int date, Real slope)
            {
                w.on_value[static_cast<std::size_t>(date)] += slope;
                (lagged < 0 ? on_today : w.on_value[static_cast<std::size_t>(lagged)]) -= slope;
                for (int j = lagged + 1; j <= date; ++j)
                    w.on_flow[static_cast<std::size_t>(j)] += slope;
            };
            for (std::size_t r = 0; r < m; ++r)
            {
                const int lagged = a.lagged[r];
                if (lagged < 0)
                    continue;
                const Real v = value_of(path.value[static_cast<std::size_t>(lagged)]);
                const MarginFit fit = margin_fit(a.regression, r, v, a.margin_smoothing);
                const Real e = move(lagged, a.reporting[r]) - fit.drift.value;
                FitAt mean, variance;
                if (a.regression.mean_buckets[r] > 0)
                {
                    mean = polynomial_at(a.regression, fit.bucket, v, y.mean);
                    variance = polynomial_at(a.regression, fit.bucket, v, y.variance);
                }
                const Real excess = e * e - fit.variance.value;
                sum += mean.value * e + variance.value * excess +
                       y.average[r] * (e * e - a.regression.average_variance[r]);
                const Real on_e = mean.value + 2.0 * e * (variance.value + y.average[r]);
                through_move(lagged, a.reporting[r], on_e);
                w.on_value[static_cast<std::size_t>(lagged)] +=
                    mean.slope * e + variance.slope * excess - variance.value * fit.variance.slope -
                    on_e * fit.drift.slope;
            }
            if (y.today != 0.0)
            {
                const Real x = move(-1, a.from_today);
                sum += y.today * (x * x - a.mean_square);
                through_move(-1, a.from_today, 2.0 * x * y.today);
            }
            out[o] += tangent(sum, path.value.data(), w.on_value.data(), a.dates) +
                      tangent(0.0, path.flow.data(), w.on_flow.data(), a.dates) +
                      tangent(0.0, &s.value_today, &on_today, 1);
        }
    }

    /// Adds y · g of one party's a(t), g_i = D_i (q_i - ρ_i q_{i-1}).
    template <class T>
    void add_hazard_conditions(const PathAdjustments &a, const std::vector<T> &alive, const std::vector<T> &period,
                               const std::vector<T> &weight, std::vector<Real> PathAdjustments::Multipliers::*which,
                               std::vector<T> &residual, std::array<T, kXvaOutputs> &out)
    {
        residual.resize(a.dates);
        for (std::size_t i = 0; i < a.dates; ++i)
            residual[i] = i == 0 ? T(weight[0] * (alive[0] - period[0]))
                                 : T(weight[i] * (alive[i] - period[i] * alive[i - 1]));
        for (std::size_t o = 0; o < kXvaOutputs; ++o)
        {
            const std::vector<Real> &y = a.multipliers[o].*which;
            if (y.empty())
                continue;
            Real sum = 0.0;
            for (std::size_t i = 0; i < a.dates; ++i)
                sum += y[i] * value_of(residual[i]);
            out[o] += tangent(sum, residual.data(), y.data(), a.dates);
        }
    }

    /// L_p of every adjustment, from the path in `path`.
    template <class T>
    void evaluate_adjustments(const PathAdjustments &a, const AdjustmentSetup<T> &s, const PathRows<T> &path,
                              AdjustmentRows<T> &w, std::array<T, kXvaOutputs> &out)
    {
        if (a.margin)
            path_margins(a, path, w);
        const auto reported = [&a](const std::vector<T> &alive, std::vector<T> &to) -> const std::vector<T> &
        {
            to.clear();
            for (const int i : a.reporting)
                to.push_back(alive[static_cast<std::size_t>(i)]);
            return to;
        };
        if (a.counterparty_hazard)
            path_survival(a, a.counterparty_a, s.counterparty_b, path.value, w.alive_c);
        if (a.own_hazard)
            path_survival(a, a.own_a, s.own_b, path.value, w.alive_i);
        if (a.hazard())
            default_weights(a, a.counterparty_hazard ? reported(w.alive_c, w.reported_c) : s.survival_c,
                            a.own_hazard ? reported(w.alive_i, w.reported_i) : s.survival_i, a.everywhere, w.weights);
        combine(a, s, path, w.received, w.posted, a.hazard() ? w.weights : s.weights,
                a.hazard() && a.everywhere ? w.weights : s.weights, out);
        if (a.margin)
            add_margin_conditions(a, s, path, w, out);
        if (a.counterparty_hazard)
            add_hazard_conditions(a, w.alive_c, s.period_c, path.weight, &PathAdjustments::Multipliers::counterparty,
                                  w.residual, out);
        if (a.own_hazard)
            add_hazard_conditions(a, w.alive_i, s.period_i, path.weight, &PathAdjustments::Multipliers::own,
                                  w.residual, out);
    }

    /**
     * The KVA of the internal models method as a function of the expected
     * exposures (internal_model_capital(), risk/capital.hpp) and of the
     * inputs: E[D max(V - C - IM, 0)] in `exposure`, `bond` P(0, t_r).
     */
    template <class T, class E>
    T internal_model_cost(const PathAdjustments &a, const std::vector<E> &exposure, const std::vector<T> &bond,
                          const AdjustmentSetup<T> &s)
    {
        constexpr Real kTimeEps = 1e-10;
        const std::size_t m = a.reporting.size();
        const auto time = [&a](std::size_t r)
        { return a.times[static_cast<std::size_t>(a.reporting[r])]; };
        // Σ_{k >= r} EE*_k (t_k - t_{k-1}): the exposures beyond a year.
        std::vector<T> after(m + 1, T(0.0));
        for (std::size_t r = m; r-- > 1;)
            after[r] = after[r + 1] + exposure[r] * (time(r) - time(r - 1));
        T cost(0.0);
        for (std::size_t i = 0; i + 1 < m; ++i)
        {
            const Time from = time(i), horizon = std::min(1.0, time(m - 1) - from), end = from + horizon;
            T effective = exposure[i] / bond[i], area(0.0), first_year(0.0), beyond(0.0);
            Time previous = from;
            for (std::size_t k = i + 1; k < m; ++k)
            {
                const Time upper = std::min(time(k), end);
                if (upper > previous)
                {
                    const T ee = exposure[k] / bond[k];
                    if (ee > effective)
                        effective = ee;
                    area += effective * (upper - previous);
                    first_year += effective * bond[k] * (upper - previous);
                }
                if (time(k) > end + kTimeEps)
                {
                    beyond = exposure[k] * (time(k) - std::max(previous, end)) + after[k + 1];
                    break;
                }
                previous = time(k);
            }
            // The maturity, floored at one year; the default charge caps it at
            // five, the CVA charge does not.
            T default_rate(a.default_rate_one), cva_rate(a.cva_rate_one);
            if (first_year > 0.0 && beyond > 0.0)
            {
                const T longer = beyond / first_year;
                if (longer < 4.0)
                    default_rate = a.default_rate_one + a.default_rate_slope * longer;
                else
                    default_rate = T(a.default_rate_one + 4.0 * a.default_rate_slope);
                cva_rate = a.cva_rate_one * (1.0 + longer);
            }
            cost -= a.steps[i] * s.survival_c[i] * s.survival_i[i] * (default_rate + cva_rate) *
                    internal_model_alpha * area / horizon * bond[i];
        }
        return T(cost * s.cost_of_capital);
    }

    /// Fills the set-up. `p` holds the credit and funding inputs and `extra`,
    /// `f` the hazard times; log_discount(t) is ln P(0, t) of the reporting
    /// currency.
    template <class T, class F, class P, class LogDiscount>
    void build_adjustments(const PathAdjustments &a, const F &f, const P &p, const LogDiscount &log_discount,
                           const T &value_today, AdjustmentSetup<T> &s)
    {
        using std::exp;
        s.lgd_c = p.lgd_c;
        s.lgd_i = p.lgd_i;
        s.spread_b = p.spread_b;
        s.spread_l = p.spread_l;
        const auto extra = [&p](int at)
        { return at < 0 ? T(0.0) : T(p.extra[static_cast<std::size_t>(at)]); };
        s.margin_spread = extra(a.extra.margin_spread);
        s.cost_of_capital = extra(a.extra.cost_of_capital);
        s.counterparty_b = extra(a.extra.counterparty_b);
        // The bank defaults more where it owes: exp(a - b V).
        s.own_b = T(-extra(a.extra.own_b));
        for (const int i : a.reporting)
        {
            const Time t = a.times[static_cast<std::size_t>(i)];
            s.survival_c.push_back(T(exp(log_survival(f.hazard_times_c, p.hazard_c, t))));
            s.survival_i.push_back(T(exp(log_survival(f.hazard_times_i, p.hazard_i, t))));
        }
        default_weights(a, s.survival_c, s.survival_i, true, s.weights);
        const auto periods = [&a](const std::vector<Time> &times, const std::vector<T> &hazards, std::vector<T> &to)
        {
            Time previous = 0.0;
            for (const Time t : a.times)
            {
                to.push_back(T(exp(log_survival(times, hazards, t) - log_survival(times, hazards, previous))));
                previous = t;
            }
        };
        if (a.counterparty_hazard)
            periods(f.hazard_times_c, p.hazard_c, s.period_c);
        if (a.own_hazard)
            periods(f.hazard_times_i, p.hazard_i, s.period_i);
        s.value_today = value_today;
        s.spot_ratio = T(1.0); // the two-currency engine records its own
        s.capital_cost = T(0.0);
        if (a.internal_model && !a.expected_exposure.empty())
        {
            std::vector<T> bond;
            for (const int i : a.reporting)
                bond.push_back(T(exp(log_discount(a.times[static_cast<std::size_t>(i)]))));
            s.capital_cost = internal_model_cost(a, a.expected_exposure, bond, s);
        }
    }

    /// Checks what the run asks for beyond the variation margin, and what of
    /// it depends on the grid. `on_path`: per trade, the index of an option
    /// among those whose SA-CCR weight the paths give, or -1; `expiries`: its
    /// expiry on the grid, read where `on_path` gives one.
    PathAdjustments plan_adjustments(const XvaRiskInputs &inputs, const std::vector<Time> &times,
                                     const CollateralPlan &collateral, const std::vector<int> &on_path,
                                     const std::vector<Time> &expiries);

    /// Registers the inputs only these adjustments have, after all the others.
    template <class Add>
    void add_extra_inputs(const Add &add, const XvaRiskInputs &inputs, PathAdjustments &a, std::vector<Real> &extra)
    {
        const auto input = [&](bool asked, XvaRiskFactor factor, Real level, const char *label, int &at)
        {
            if (!asked)
                return;
            at = static_cast<int>(extra.size());
            extra.push_back(level);
            add(factor, 0.0, label);
        };
        input(a.margin, XvaRiskFactor::InitialMarginSpread, inputs.initial_margin_spread, "initial margin spread",
              a.extra.margin_spread);
        input(a.capital, XvaRiskFactor::CostOfCapital, inputs.cost_of_capital, "cost of capital",
              a.extra.cost_of_capital);
        input(a.counterparty_hazard, XvaRiskFactor::WrongWayB, inputs.wrong_way_b, "counterparty wrong-way parameter",
              a.extra.counterparty_b);
        input(a.own_hazard, XvaRiskFactor::OwnWrongWayB, inputs.own_wrong_way_b, "own wrong-way parameter",
              a.extra.own_b);
    }

    /// One path of the engine in doubles.
    using PathReader = std::function<void(std::size_t path, PathRows<Real> &rows)>;

    /// What solve() needs of the run besides its paths.
    struct SolveInputs
    {
        const XvaRiskInputs &risk;
        /// The paths [first_path, first_path + paths).
        std::size_t first_path, paths;
        std::size_t memory_limit;
        /// P(0, t) on the grid.
        std::vector<Real> discount;
    };

    /**
     * What solving on the paths adds to the errors of the sensitivities.
     *
     * L_p holds the noise of c to first order in the adjustment, not in its
     * derivatives: these move with c and with the multipliers y, which are
     * estimates too, and a sensitivity to a hazard rate under wrong-way risk
     * is y times a mean, nearly the same on every path. So the run is solved
     * again on each of a few groups of paths, and `result` is given
     * a batch a group: the group's mean plus how much what it solved moves the
     * sensitivities, measured on the run's first paths -- the same for every
     * group, and few, since this is a smooth function of c and y. The
     * sensitivities do not move.
     *
     * `held` is what `adjoint(paths)` reads, and is as it was on return;
     * `solve(first, count)` solves it on a range of paths.
     */
    void add_noise_of_solving(PathAdjustments &held, XvaRisks &result,
                              const std::function<void(std::size_t first, std::size_t count)> &solve,
                              const std::function<XvaRisks(std::size_t paths)> &adjoint);

    /**
     * Runs every path in doubles, solves the margin's regressions, a(t) and
     * the expected exposure on them, and the multipliers of every adjustment.
     * `setup(a)` builds the AdjustmentSetup in doubles, called again once the
     * expected exposure is known; `reader()` gives each task a reader of its
     * own.
     */
    void solve_adjustments(PathAdjustments &a, const SolveInputs &in,
                           const std::function<AdjustmentSetup<Real>()> &setup,
                           const std::function<PathReader()> &reader, ThreadPool *pool);

} // namespace quantModeling::xva_adjoint

#endif // QM_SRC_ENGINES_XVA_PATH_ADJUSTMENTS_HPP
