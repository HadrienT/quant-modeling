#include "script_sensitivities.hpp"

#include "quantModeling/aad/number.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/risk/simm_math.hpp"
#include "quantModeling/scripting/branching_evaluator.hpp"
#include "quantModeling/utils/stats.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <utility>

namespace quantModeling
{
    namespace
    {
        using aad::Number;

        constexpr Real kTimeEps = 1e-10;

        /// A tape of its own for the length of a run.
        struct TapeScope
        {
            aad::Tape tape;
            aad::Tape *previous;
            TapeScope()
                : previous(Number::tape) { Number::tape = &tape; }
            ~TapeScope() { Number::tape = previous; }
            TapeScope(const TapeScope &) = delete;
            TapeScope &operator=(const TapeScope &) = delete;
        };

        ScriptSettings on_the_tree()
        {
            ScriptSettings s;
            s.bytecode = false; // replay() walks the tree
            return s;
        }

        /// A script, its evaluator and the scenario it reads.
        template <class T>
        struct Runner
        {
            ScriptedProduct<T> product;
            scripting::BranchingEvaluator<T> evaluator;
            Scenario<T> scenario;
            std::vector<T> cumulative;

            Runner(const std::string &script, const ValuationContext &ctx, const std::vector<SampleDef> &defline,
                   const scripting::ExercisePolicy &policy)
                : product(script, ctx, on_the_tree())
            {
                if (!policy.empty())
                    product.set_exercise_policy(policy);
                product.prepare(evaluator);
                allocate_scenario(scenario, defline, product.n_underlyings());
                for (Sample<T> &sample : scenario)
                {
                    sample.initialize();
                    std::fill(sample.spots.begin(), sample.spots.end(), T(std::numeric_limits<Real>::quiet_NaN()));
                }
            }
            void run() { product.replay(scenario, cumulative, evaluator); }
        };

        /// What a path pays, each flow times the weight of its date.
        Real weighted(const std::vector<Real> &cumulative, const Real *weight)
        {
            Real total = cumulative[0] * weight[0];
            for (std::size_t e = 1; e < cumulative.size(); ++e)
                total += (cumulative[e] - cumulative[e - 1]) * weight[e];
            return total;
        }

        /// The same of the path just run, with one threshold crossed.
        Real turned(Runner<Real> &runner, std::size_t event, Real distance, Real tolerance, const Real *weight)
        {
            const std::string what = "script sensitivities: the script cannot be run with one of its conditions "
                                     "turned, on a path close to it, so what crossing it is worth is not known: ";
            runner.evaluator.turn(event, distance, tolerance);
            try
            {
                runner.run();
            }
            catch (const InvalidInput &e)
            {
                throw InvalidInput(what + e.what());
            }
            runner.evaluator.turn_nothing();
            const Real paid = weighted(runner.cumulative, weight);
            if (!std::isfinite(paid))
                throw InvalidInput(what + "it guards an amount that is not a number on its other side (a log or a "
                                          "square root?); bound the argument with max()");
            return paid;
        }

        std::array<Real, simm::vertices> shares(const simm::MarginTable &table, Time years)
        {
            std::array<Real, simm::vertices> on{};
            simm::spread_on_vertices(table, on.data(), years, 1.0);
            return on;
        }

        /**
         * Takes off `effect` its least-squares combination of the noise of
         * the interval (z, z² − its mean, z times the state it starts from),
         * next to a quadratic of that state: none of them has an expectation
         * given the past, so what is estimated stays. One fit per group of
         * paths, `group` being known where the interval starts.
         */
        void take_off_noise(std::vector<Real> &effect, const std::vector<Real> &noise, const Real *from,
                            std::size_t stride, Real variance, const std::vector<std::size_t> &group)
        {
            if (!(variance > 0.0))
                return;
            const Real unit = 1.0 / std::sqrt(variance);
            for (std::size_t g = 0; g <= *std::max_element(group.begin(), group.end()); ++g)
            {
                std::vector<std::size_t> paths;
                for (std::size_t p = 0; p < group.size(); ++p)
                    if (group[p] == g)
                        paths.push_back(p);
                if (paths.size() < 200)
                    continue;
                const Real count = static_cast<Real>(paths.size());
                Real mean = 0.0, spread = 0.0;
                for (const std::size_t p : paths)
                    mean += from[p * stride] / count;
                for (const std::size_t p : paths)
                    spread += std::pow(from[p * stride] - mean, 2) / count;
                const Real scale = spread > 1e-20 ? 1.0 / std::sqrt(spread) : 0.0;
                using Row = Eigen::Matrix<Real, 6, 1>;
                const auto row = [&](std::size_t p)
                {
                    const Real u = scale * (from[p * stride] - mean), z = unit * noise[p];
                    Row r;
                    r << 1.0, u, u * u, z, z * z - 1.0, z * u;
                    return r;
                };
                Eigen::Matrix<Real, 6, 6> normal = Eigen::Matrix<Real, 6, 6>::Zero();
                Row right = Row::Zero();
                for (const std::size_t p : paths)
                {
                    const Row r = row(p);
                    normal.noalias() += r * r.transpose();
                    right += r * effect[p];
                }
                normal.diagonal().array() += 1e-9 * count;
                const Row beta = normal.ldlt().solve(right);
                if (!beta.allFinite())
                    continue;
                for (const std::size_t p : paths)
                    effect[p] -= beta.tail<3>().dot(row(p).tail<3>());
            }
        }
    } // namespace

    ScriptSensitivityPaths::ScriptSensitivityPaths(const std::string &script, const ValuationContext &ctx,
                                                   const HullWhiteCurveModel &model,
                                                   const scripting::ExercisePolicy &policy, Real smoothing)
        : script_(script), ctx_(ctx), model_(model), policy_(policy), smoothing_(smoothing), table_(simm::margin_table())
    {
        if (!(smoothing_ > 0.0))
            throw InvalidInput("script sensitivities: the width of the kernel must be positive");
        const ScriptedProduct<Real> product(script_, ctx_);
        events_ = product.timeline();
        defline_ = product.defline();
        first_.push_back(0);
        for (std::size_t e = 0; e < events_.size(); ++e)
        {
            maturity_.push_back(events_[e]);
            maturity_.insert(maturity_.end(), defline_[e].discount_mats.begin(), defline_[e].discount_mats.end());
            first_.push_back(maturity_.size());
        }
    }

    std::size_t ScriptSensitivityPaths::memory_per_path() const
    {
        return (maturity_.size() + 7 * events_.size() + kTargets) * sizeof(Real);
    }

    void ScriptSensitivityPaths::clear()
    {
        paths_ = 0;
        for (std::vector<Real> *v : {&state_, &amounts_, &on_state_, &on_variance_, &interval_})
            *v = {};
    }

    ScriptSensitivityPaths::Step ScriptSensitivityPaths::step(Time s, Time t) const
    {
        const auto move = model_.transition(s, t, terminal_);
        // y(u) = e^{−2a(u−s)} y(s) + ∫_s^u σ² …: ∫_s^t e^{−a(t−u)} of the
        // first term is decay G(s, t) y(s), the rest is the interval's own.
        const Real carry = move.decay * model_.G(s, t);
        return {move.decay, move.drift, move.drift - carry * model_.y(s), carry, move.variance};
    }

    void ScriptSensitivityPaths::run(std::size_t paths, std::vector<Real> state, const std::vector<Real> &weight,
                                     const std::vector<Real> &flows, Time terminal, std::vector<std::size_t> regimes)
    {
        const std::size_t E = events_.size(), M = maturity_.size();
        if (state.size() != paths * E || weight.size() != paths * E || flows.size() != paths * E)
            throw InvalidInput("script sensitivities: the paths do not match the script's events");
        paths_ = paths;
        terminal_ = terminal;
        if (regimes.empty())
            regimes.assign(paths * E, 0);
        state_ = std::move(state);
        amounts_.assign(paths * M, 0.0);
        on_state_.assign(paths * E, 0.0);
        on_variance_.assign(paths * E, 0.0);
        interval_.assign(paths * E, 0.0);

        std::vector<Step> steps(E);
        for (std::size_t e = 1; e < E; ++e)
            steps[e] = step(events_[e - 1], events_[e]);
        std::vector<Real> to_bond(M), to_numeraire(E);
        for (std::size_t e = 0; e < E; ++e)
        {
            for (std::size_t k = first_[e]; k < first_[e + 1]; ++k)
                to_bond[k] = model_.G(events_[e], maturity_[k]);
            to_numeraire[e] = model_.G(events_[e], terminal_);
        }

        // The hard script on every path, and how dispersed each comparison is:
        // the width of the kernel its jump is seen through.
        Runner<Real> plain(script_, ctx_, defline_, policy_);
        const auto read = [&](auto &runner, std::size_t p)
        {
            using T = typename std::decay_t<decltype(runner.cumulative)>::value_type;
            for (std::size_t e = 0; e < E; ++e)
                for (std::size_t k = first_[e] + 1; k < first_[e + 1]; ++k)
                    runner.scenario[e].discounts[k - first_[e] - 1] =
                        T(model_.zcb(events_[e], maturity_[k], state_[p * E + e]));
        };
        struct Dispersion
        {
            Real count = 0.0, mean = 0.0, squares = 0.0;
            /// Paths above the threshold, below it and exactly on it.
            std::size_t above = 0, below = 0, on = 0;
            /// The distances of the first paths that are not on it.
            std::vector<Real> near;
        };
        constexpr std::size_t kNear = 4000;
        std::map<const scripting::NodeComparison *, Dispersion> gaps;
        for (std::size_t p = 0; p < paths; ++p)
        {
            read(plain, p);
            plain.run();
            for (const auto &condition : plain.evaluator.met())
            {
                Dispersion &d = gaps[condition.node];
                const Real off = condition.gap - d.mean;
                d.count += 1.0;
                d.mean += off / d.count;
                d.squares += off * (condition.gap - d.mean);
                ++(condition.gap > 0.0 ? d.above : condition.gap < 0.0 ? d.below
                                                                       : d.on);
                if (condition.gap != 0.0 && d.near.size() < kNear)
                    d.near.push_back(std::abs(condition.gap));
            }
        }
        // `smoothing_` standard deviations, or, where a few paths far away
        // make the deviation (a gap set to 1000 when it does not apply), the
        // distance within which a Gaussian gap centred on 0 would have the
        // same share of its paths.
        struct Kernel
        {
            Real width = 0.0, scale = 1.0;
        };
        std::map<const scripting::NodeComparison *, Kernel> kernels;
        for (auto &[node, d] : gaps)
        {
            if (d.near.empty())
                continue;
            Real width = smoothing_ * std::sqrt(d.squares / d.count);
            const Real share = 2.0 * norm_cdf(smoothing_) - 1.0;
            const auto nearest = d.near.begin() + static_cast<std::ptrdiff_t>(
                                                      std::min(share, 1.0) * static_cast<Real>(d.near.size() - 1));
            std::nth_element(d.near.begin(), nearest, d.near.end());
            if (*nearest > 1e-9 * width)
                width = std::min(width, *nearest);
            // A floored or capped variable (v = max(x, 0), then v > 0) stays on
            // its threshold on one side, where its derivative is zero: the
            // other side carries the whole kernel.
            const bool one_sided = d.on > 0 && (d.above == 0 || d.below == 0);
            kernels[node] = {width, one_sided ? 2.0 : 1.0};
        }
        gaps.clear();

        {
            const TapeScope scope;
            Runner<Number> tape(script_, ctx_, defline_, policy_);
            Number::tape->mark();
            std::vector<std::pair<std::size_t, Real>> jumps;
            for (std::size_t p = 0; p < paths; ++p)
            {
                const Real *D = weight.data() + p * E;
                // On a path close to a comparison, δ(gap) (what is paid if it
                // holds less what is paid if not), in place of the derivative
                // of its indicator to the gap.
                jumps.clear();
                if (!kernels.empty())
                {
                    read(plain, p);
                    plain.run();
                    const Real paid = weighted(plain.cumulative, D);
                    const auto met = plain.evaluator.met();
                    for (std::size_t c = 0; c < met.size(); ++c)
                    {
                        const auto [width, scale] = kernels[met[c].node];
                        const Real u = met[c].gap / width;
                        if (!(width > 0.0) || !(std::abs(u) < 1.0))
                            continue;
                        const Real distance = std::abs(met[c].gap), tolerance = 1e-9 * width;
                        // The same threshold, crossed already.
                        if (std::any_of(met.begin(), met.begin() + static_cast<std::ptrdiff_t>(c),
                                        [&](const auto &earlier)
                                        { return earlier.event == met[c].event &&
                                                 std::abs(std::abs(earlier.gap) - distance) <= tolerance; }))
                            continue;
                        const Real gained = paid - turned(plain, met[c].event, distance, tolerance, D);
                        // Epanechnikov's kernel.
                        jumps.emplace_back(c, (met[c].held == met[c].above ? 1.0 : -1.0) * gained * scale * 0.75 *
                                                  (1.0 - u * u) / width);
                    }
                }

                Number::tape->rewind_to_mark();
                read(tape, p);
                tape.run();
                Number total = tape.cumulative[0] * D[0];
                for (std::size_t e = 1; e < E; ++e)
                    total += (tape.cumulative[e] - tape.cumulative[e - 1]) * D[e];
                for (const auto &[c, jump] : jumps)
                    if (c < tape.evaluator.met().size())
                        total += tape.evaluator.met()[c].gap * jump;
                total.propagate_to_mark();

                Real *amount = amounts_.data() + p * M;
                for (std::size_t e = 0; e < E; ++e)
                {
                    const Real paid = D[e] * flows[p * E + e];
                    amount[first_[e]] += paid;
                    on_state_[p * E + e] = paid * to_numeraire[e];
                    on_variance_[p * E + e] = 0.5 * paid * to_numeraire[e] * to_numeraire[e];
                    for (std::size_t k = first_[e] + 1; k < first_[e + 1]; ++k)
                    {
                        const Number &df = tape.scenario[e].discounts[k - first_[e] - 1];
                        const Real on_log = df.adjoint() * df.value();
                        amount[k] += on_log;
                        amount[first_[e]] -= on_log;
                        on_state_[p * E + e] -= on_log * to_bond[k];
                        on_variance_[p * E + e] -= 0.5 * on_log * to_bond[k] * to_bond[k];
                    }
                }
                for (std::size_t e = E - 1; e-- > 0;)
                {
                    const Step &next = steps[e + 1];
                    on_variance_[p * E + e] += next.decay * next.decay * on_variance_[p * E + e + 1] +
                                               next.carry * on_state_[p * E + e + 1];
                    on_state_[p * E + e] += next.decay * on_state_[p * E + e + 1];
                }
            }
        }
        for (std::size_t e = 1; e < E; ++e)
        {
            std::vector<std::size_t> group(paths);
            for (std::size_t p = 0; p < paths; ++p)
                group[p] = regimes[p * E + e - 1];
            const std::vector<Real> effect = effects(steps[e], e, state_.data() + e - 1, E, group);
            for (std::size_t p = 0; p < paths; ++p)
                interval_[p * E + e] = effect[p];
        }
    }

    std::vector<Real> ScriptSensitivityPaths::effects(const Step &step, std::size_t event, const Real *from,
                                                      std::size_t stride, const std::vector<std::size_t> &group) const
    {
        const std::size_t E = events_.size();
        std::vector<Real> effect(paths_), noise(paths_);
        for (std::size_t p = 0; p < paths_; ++p)
        {
            const std::size_t at = p * E + event;
            noise[p] = state_[at] - step.decay * from[p * stride] - step.drift;
            effect[p] = on_state_[at] * (noise[p] + 2.0 * step.own) + on_variance_[at] * 2.0 * step.variance;
        }
        take_off_noise(effect, noise, from, stride, step.variance, group);
        return effect;
    }

    std::vector<Real> ScriptSensitivityPaths::targets(Time t, const std::vector<Real> &state,
                                                      const std::vector<Real> &weight,
                                                      std::vector<std::size_t> regime) const
    {
        const std::size_t E = events_.size(), M = maturity_.size();
        std::vector<Real> out(paths_ * kTargets, 0.0);
        const auto next = static_cast<std::size_t>(std::upper_bound(events_.begin(), events_.end(), t + kTimeEps) -
                                                   events_.begin());
        if (next == E)
            return out;

        // A bond to T moves the yield at the vertices around it, by T − t
        // times its amount: at a vertex, a bond of (T − t) / vertex of it.
        std::vector<std::array<Real, kVertices>> on(M);
        for (std::size_t k = first_[next]; k < M; ++k)
        {
            on[k] = shares(table_, maturity_[k] - t);
            for (std::size_t v = 0; v < kVertices; ++v)
                on[k][v] *= (maturity_[k] - t) / table_.vertex_years[v];
        }

        // From intervals to expiries. A European on event l moves by its
        // vega times the mean of the intervals' moves weighted by their
        // shares of the variance ν(t, l): W_k = ν_k e^{2a t_k} Σ_{l≥k}
        // vega_l e^{−2a t_l} / ν(t, l), hence vega_l = h_l (S_l − S_{l+1})
        // with S_k = W_k / (ν_k e^{2a t_k}) and h_l = e^{2a t_l} ν(t, l).
        const Real a = model_.mean_reversion();
        std::vector<std::array<Real, kVertices>> on_interval(E);
        std::array<Real, kVertices> before{};
        Real known = 0.0; // Σ of ν_k e^{2a (t_k − t)}
        for (std::size_t l = next; l < E; ++l)
        {
            const Real own = step(l == next ? t : events_[l - 1], events_[l]).variance *
                             std::exp(2.0 * a * (events_[l] - t));
            known += own;
            const std::array<Real, kVertices> share = shares(table_, events_[l] - t);
            for (std::size_t v = 0; v < kVertices; ++v)
            {
                const Real h = share[v] * known;
                on_interval[l][v] = (h - before[v]) / own;
                before[v] = h;
            }
        }
        if (regime.empty())
            regime.assign(paths_, 0);
        const std::vector<Real> first = effects(step(t, events_[next]), next, state.data(), 1, regime);

        for (std::size_t p = 0; p < paths_; ++p)
        {
            Real *row = out.data() + p * kTargets;
            const Real *amount = amounts_.data() + p * M;
            for (std::size_t k = first_[next]; k < M; ++k)
                for (std::size_t v = 0; v < kVertices; ++v)
                    row[v] += amount[k] * on[k][v];
            for (std::size_t l = next; l < E; ++l)
            {
                const Real effect = l == next ? first[p] : interval_[p * E + l];
                for (std::size_t v = 0; v < kVertices; ++v)
                    row[kVertices + v] += effect * on_interval[l][v];
            }
            for (std::size_t k = 0; k < kTargets; ++k)
                row[k] /= weight[p];
        }
        return out;
    }
} // namespace quantModeling
