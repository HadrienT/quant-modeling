#include "script_sensitivities.hpp"

#include "quantModeling/aad/number.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/risk/simm_math.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <limits>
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

        ScriptSettings smoothed(Real width)
        {
            ScriptSettings s;
            s.fuzzy = true;
            s.default_eps = width;
            s.bytecode = false; // replay() walks the tree
            return s;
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
         * given the past, so what is estimated stays.
         */
        void take_off_noise(std::vector<Real> &effect, const std::vector<Real> &noise, const Real *from, std::size_t stride,
                            Real variance)
        {
            const std::size_t N = effect.size();
            if (N < 200 || !(variance > 0.0))
                return;
            Real mean = 0.0, spread = 0.0;
            for (std::size_t p = 0; p < N; ++p)
                mean += from[p * stride] / static_cast<Real>(N);
            for (std::size_t p = 0; p < N; ++p)
                spread += std::pow(from[p * stride] - mean, 2) / static_cast<Real>(N);
            const Real scale = spread > 1e-20 ? 1.0 / std::sqrt(spread) : 0.0, unit = 1.0 / std::sqrt(variance);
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
            for (std::size_t p = 0; p < N; ++p)
            {
                const Row r = row(p);
                normal.noalias() += r * r.transpose();
                right += r * effect[p];
            }
            normal.diagonal().array() += 1e-9 * static_cast<Real>(N);
            const Row beta = normal.ldlt().solve(right);
            if (!beta.allFinite())
                return;
            for (std::size_t p = 0; p < N; ++p)
                effect[p] -= beta.tail<3>().dot(row(p).tail<3>());
        }
    } // namespace

    ScriptSensitivityPaths::ScriptSensitivityPaths(const std::string &script, const ValuationContext &ctx,
                                                   const HullWhiteCurveModel &model,
                                                   const scripting::ExercisePolicy &policy, Real smoothing)
        : script_(script), ctx_(ctx), model_(model), policy_(policy), smoothing_(smoothing), table_(simm::margin_table())
    {
        if (!(smoothing_ > 0.0))
            throw InvalidInput("script sensitivities: the smoothing width must be positive");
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
        return (maturity_.size() + 4 * events_.size() + kTargets) * sizeof(Real);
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
                                     const std::vector<Real> &flows, Time terminal)
    {
        const std::size_t E = events_.size(), M = maturity_.size();
        if (state.size() != paths * E || weight.size() != paths * E || flows.size() != paths * E)
            throw InvalidInput("script sensitivities: the paths do not match the script's events");
        paths_ = paths;
        terminal_ = terminal;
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

        {
            const TapeScope scope;
            ScriptedProduct<Number> product(script_, ctx_, smoothed(smoothing_));
            if (!policy_.empty())
                product.set_exercise_policy(policy_);
            Scenario<Number> scenario;
            allocate_scenario(scenario, defline_, product.n_underlyings());
            for (Sample<Number> &sample : scenario)
            {
                sample.initialize();
                std::fill(sample.spots.begin(), sample.spots.end(), Number(std::numeric_limits<Real>::quiet_NaN()));
            }
            std::vector<Number> cumulative;
            Number::tape->mark();
            for (std::size_t p = 0; p < paths; ++p)
            {
                Number::tape->rewind_to_mark();
                const Real *x = state_.data() + p * E, *D = weight.data() + p * E;
                for (std::size_t e = 0; e < E; ++e)
                    for (std::size_t k = first_[e] + 1; k < first_[e + 1]; ++k)
                        scenario[e].discounts[k - first_[e] - 1] = Number(model_.zcb(events_[e], maturity_[k], x[e]));
                product.replay(scenario, cumulative);
                Number total = cumulative[0] * D[0];
                for (std::size_t e = 1; e < E; ++e)
                    total += (cumulative[e] - cumulative[e - 1]) * D[e];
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
                        const Number &df = scenario[e].discounts[k - first_[e] - 1];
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
            const std::vector<Real> effect = effects(steps[e], e, state_.data() + e - 1, E);
            for (std::size_t p = 0; p < paths; ++p)
                interval_[p * E + e] = effect[p];
        }
    }

    std::vector<Real> ScriptSensitivityPaths::effects(const Step &step, std::size_t event, const Real *from,
                                                      std::size_t stride) const
    {
        const std::size_t E = events_.size();
        std::vector<Real> effect(paths_), noise(paths_);
        for (std::size_t p = 0; p < paths_; ++p)
        {
            const std::size_t at = p * E + event;
            noise[p] = state_[at] - step.decay * from[p * stride] - step.drift;
            effect[p] = on_state_[at] * (noise[p] + 2.0 * step.own) + on_variance_[at] * 2.0 * step.variance;
        }
        take_off_noise(effect, noise, from, stride, step.variance);
        return effect;
    }

    std::vector<Real> ScriptSensitivityPaths::targets(Time t, const std::vector<Real> &state,
                                                      const std::vector<Real> &weight) const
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
        const std::vector<Real> first = effects(step(t, events_[next]), next, state.data(), 1);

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
