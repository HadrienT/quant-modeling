#include "quantModeling/engines/mc/swaption_lsm.hpp"

#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/rates/cheyette_sim_model.hpp"
#include "quantModeling/models/rates/cheyette_sv_sim_model.hpp"
#include "quantModeling/scripting/exercise.hpp"
#include "quantModeling/utils/philox.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <string>

namespace quantModeling
{
    namespace
    {
        /// What the rule sees at a date: the swap's value, then the model's
        /// volatility when it is a state of its own.
        using Regressors = std::array<double, 2>;

        /// Whether to exercise at one date.
        struct ExerciseRule
        {
            enum class Kind
            {
                InTheMoney, ///< whenever the swap is worth > 0: the last date
                Fitted,     ///< and its value beats the regression's continuation
                Never
            };
            Kind kind = Kind::InTheMoney;
            std::size_t n = 1; ///< regressors read
            Regressors lo{}, hi{};
            scripting::ExerciseRegression gain;

            bool operator()(Regressors v) const
            {
                if (kind == Kind::Never || !(v[0] > 0.0))
                    return false;
                if (kind == Kind::InTheMoney)
                    return true;
                // Held at the pilot's extremes beyond them: a polynomial
                // extrapolates to anything.
                for (std::size_t i = 0; i < n; ++i)
                    v[i] = std::clamp(v[i], lo[i], hi[i]);
                return gain.gain(v.data(), n) > 0.0;
            }
        };

        /// The swaption as a simulatable product: the first date whose rule
        /// exercises pays the swap's value.
        class SimulatedSwaption final : public ISimulatableProduct<Real>
        {
          public:
            SimulatedSwaption(const InterestRateSwap &swap, const std::vector<Time> &exercise_times,
                              const MultiCurve &curves, bool stochastic_vol)
                : timeline_(exercise_times), rules_(exercise_times.size()), regressors_(stochastic_vol && exercise_times.size() > 1 ? 2 : 1)
            {
                for (const Time t : exercise_times)
                {
                    // One bond per date: a coupon ends where the next starts.
                    std::map<Time, Real> bonds;
                    for (const BondCashflow &c : swap_as_bonds(swap, t, curves))
                        bonds[c.time] += c.amount;
                    SampleDef def;
                    std::vector<Real> amounts;
                    for (const auto &[time, amount] : bonds)
                    {
                        def.discount_mats.push_back(time);
                        amounts.push_back(amount);
                    }
                    def.inst_vol = regressors_ == 2;
                    defline_.push_back(std::move(def));
                    amounts_.push_back(std::move(amounts));
                }
            }

            const TimeLine &timeline() const override { return timeline_; }
            const std::vector<SampleDef> &defline() const override { return defline_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }

            Real swap_value(const Scenario<Real> &path, std::size_t e) const
            {
                Real v = 0.0;
                for (std::size_t k = 0; k < amounts_[e].size(); ++k)
                    v += amounts_[e][k] * path[e].discounts[k];
                if (!std::isfinite(v) || !std::isfinite(path[e].numeraire))
                    throw InvalidInput("simulate_swaption: the model's bonds or numeraire are not finite on a path");
                return v;
            }

            std::size_t regressors() const { return regressors_; }
            Regressors state(const Scenario<Real> &path, std::size_t e) const
            {
                return {swap_value(path, e), regressors_ == 2 ? path[e].inst_vol : 0.0};
            }

            void payoffs(const Scenario<Real> &path, std::vector<Real> &out) const override
            {
                out.assign(1, 0.0);
                for (std::size_t e = 0; e < timeline_.size(); ++e)
                {
                    const Regressors v = state(path, e);
                    if (!rules_[e](v))
                        continue;
                    out[0] = v[0] / path[e].numeraire;
                    return;
                }
            }

            /// payoffs() only reads the product: any thread may call it.
            std::unique_ptr<PayoffState> make_payoff_state() const override { return std::make_unique<PayoffState>(); }

            void set_rule(std::size_t e, ExerciseRule rule) { rules_[e] = std::move(rule); }

          private:
            TimeLine timeline_;
            std::vector<SampleDef> defline_;
            std::vector<std::vector<Real>> amounts_;
            std::vector<ExerciseRule> rules_;
            std::size_t regressors_;
            std::vector<std::string> labels_{"value"};
        };

        /// Fits the rule of every date but the last; returns how many dates were
        /// too rarely in the money to learn one, and never exercise.
        int fit_rules(SimulatedSwaption &product, ISimulationModel<Real> &model, std::uint64_t seed,
                      const SwaptionLsmSettings &lsm, ThreadPool *pool)
        {
            const std::size_t dates = product.timeline().size();
            const auto P = static_cast<std::size_t>(lsm.pilot_paths);
            model.init(product.timeline(), product.defline());
            const std::size_t dim = model.sim_dim();
            std::vector<Regressors> state(dates * P);
            std::vector<double> numeraire(dates * P);
            run_in_chunks(pool, P, 2048,
                          [&](std::size_t first, std::size_t last)
                          {
                              const auto m = model.clone();
                              m->init(product.timeline(), product.defline());
                              Scenario<Real> path;
                              allocate_scenario(path, product.defline(), m->n_underlyings());
                              std::vector<double> z(dim);
                              // A stream the pricing never draws.
                              PhiloxGaussianSource source(~seed);
                              for (std::size_t p = first; p < last; ++p)
                              {
                                  source.set_path(p);
                                  for (double &g : z)
                                      g = source.next();
                                  m->generate_path(z, path);
                                  for (std::size_t e = 0; e < dates; ++e)
                                  {
                                      state[e * P + p] = product.state(path, e);
                                      numeraire[e * P + p] = path[e].numeraire;
                                  }
                              }
                          });

            // What each path pays from the next date on, deflated.
            std::vector<double> later(P);
            for (std::size_t p = 0; p < P; ++p)
                later[p] = std::max(state[(dates - 1) * P + p][0], 0.0) / numeraire[(dates - 1) * P + p];

            const std::size_t n_regressors = product.regressors();
            const std::size_t columns = scripting::monomials(n_regressors, lsm.degree).size();
            std::vector<double> rows, gains;
            int without_rule = 0;
            for (std::size_t e = dates - 1; e-- > 0;)
            {
                const Regressors *v = state.data() + e * P;
                const double *n = numeraire.data() + e * P;
                rows.clear();
                gains.clear();
                for (std::size_t p = 0; p < P; ++p)
                    if (v[p][0] > 0.0)
                    {
                        // In money of the date: the bank account, which
                        // depends on the path and not on the state, drops out.
                        rows.insert(rows.end(), v[p].begin(), v[p].begin() + static_cast<std::ptrdiff_t>(n_regressors));
                        gains.push_back(v[p][0] - later[p] * n[p]);
                    }
                ExerciseRule rule;
                if (gains.size() < 20 * columns)
                {
                    rule.kind = ExerciseRule::Kind::Never;
                    ++without_rule;
                }
                else
                {
                    rule.kind = ExerciseRule::Kind::Fitted;
                    rule.n = n_regressors;
                    std::copy_n(rows.begin(), n_regressors, rule.lo.begin());
                    rule.hi = rule.lo;
                    for (std::size_t i = 0; i < rows.size(); ++i)
                    {
                        const std::size_t k = i % n_regressors;
                        rule.lo[k] = std::min(rule.lo[k], rows[i]);
                        rule.hi[k] = std::max(rule.hi[k], rows[i]);
                    }
                    rule.gain = scripting::fit_exercise_regression(rows.data(), gains.size(), n_regressors, gains.data(), lsm.degree);
                }
                for (std::size_t p = 0; p < P; ++p)
                    if (rule(v[p]))
                        later[p] = v[p][0] / n[p];
                product.set_rule(e, std::move(rule));
            }
            return without_rule;
        }
    } // namespace

    SimulationMCResult simulate_swaption(const InterestRateSwap &swap, const std::vector<Time> &exercise_times,
                                         const MultiCurve &curves, ISimulationModel<Real> &model,
                                         const PricingSettings &settings, const SwaptionLsmSettings &lsm,
                                         ThreadPool *pool)
    {
        const std::size_t coefficients = lsm.degree < 1 ? 0 : scripting::monomials(model.stochastic_vol() ? 2 : 1, lsm.degree).size();
        if (coefficients == 0 || lsm.pilot_paths < 1000 * static_cast<int>(coefficients))
            throw InvalidInput("simulate_swaption: the rule needs a degree >= 1 and 1000 pilot paths per coefficient");
        std::vector<Time> dates;
        Time previous = 0.0;
        for (const Time t : exercise_times)
        {
            if (!(t - previous > TIMELINE_EPS))
                throw InvalidInput("simulate_swaption: exercise times must be increasing, more than an hour apart and from today");
            previous = t;
            if (!swap.tail_from(t).fixed_leg.empty())
                dates.push_back(t);
        }
        if (dates.empty())
        {
            SimulationMCResult nothing;
            nothing.labels = {"value"};
            nothing.values = nothing.std_errors = {0.0};
            nothing.diagnostics = "no exercise date with a coupon left";
            return nothing;
        }
        SimulatedSwaption product(swap, dates, curves, model.stochastic_vol());
        int without_rule = 0;
        if (dates.size() > 1)
            without_rule = fit_rules(product, model, static_cast<std::uint64_t>(settings.mc_seed > 0 ? settings.mc_seed : 1), lsm, pool);
        SimulationMCResult res = simulate<Real>(product, model, settings, pool);
        if (dates.size() > 1)
            res.diagnostics += "; Longstaff-Schwartz rule on " + std::to_string(dates.size()) + " dates, " +
                               std::to_string(lsm.pilot_paths) + " pilot paths (a lower bound)";
        if (without_rule > 0)
            res.diagnostics += "; no exercise on " + std::to_string(without_rule) +
                               " dates, too rarely in the money on the pilot to learn a rule";
        return res;
    }

    MultiCurve CheyetteSwaptionEngine::curves() const
    {
        if (const auto *sv = dynamic_cast<const CheyetteSvModel *>(ctx_.model.get()))
            return {sv->discount(), sv->projection()};
        const auto &m = require_model<CheyetteModel>("CheyetteSwaptionEngine");
        return {m.discount(), m.projection()};
    }

    void CheyetteSwaptionEngine::visit(const InterestRateSwap &swap)
    {
        const SwapValuation v = value_swap(swap, curves());
        res_ = PricingResult{};
        res_.npv = v.npv;
        res_.diagnostics = "Multi-curve swap, par rate " + std::to_string(v.par_rate * 1e2) + "%";
    }

    void CheyetteSwaptionEngine::visit(const Swaption &swaption)
    {
        if (swaption.swap.start() < swaption.expiry - 1e-10)
            throw InvalidInput("Cheyette swaption: the swap must start on or after the expiry");
        if (swaption.swap.fixed_leg.empty())
            throw InvalidInput("Cheyette swaption: the swap has no fixed leg");
        if (!(swaption.expiry > TIMELINE_EPS))
        {
            // Expiring now: the swap or nothing.
            visit(swaption.swap);
            res_.npv = std::max(res_.npv, 0.0);
            return;
        }
        visit(BermudanSwaption{swaption.swap, {swaption.expiry}});
    }

    void CheyetteSwaptionEngine::visit(const BermudanSwaption &bermudan)
    {
        const auto *sv = dynamic_cast<const CheyetteSvModel *>(ctx_.model.get());
        std::unique_ptr<ISimulationModel<Real>> sim;
        if (sv)
            sim = std::make_unique<CheyetteSvSimModel>(*sv);
        else
            sim = std::make_unique<CheyetteSimModel>(require_model<CheyetteModel>("CheyetteSwaptionEngine"));
        const int threads =
            ctx_.settings.mc_threads > 0 ? ctx_.settings.mc_threads : static_cast<int>(std::min<std::size_t>(available_cpus(), 16));
        ThreadPool pool;
        if (threads > 1)
            pool.start(static_cast<std::size_t>(threads - 1));
        const SimulationMCResult mc = simulate_swaption(bermudan.swap, bermudan.exercise_times, curves(), *sim, ctx_.settings, {},
                                                        threads > 1 ? &pool : nullptr);
        res_ = PricingResult{};
        res_.npv = mc.npv();
        res_.mc_std_error = mc.std_error();
        if (!sv)
            res_.discretisation_bias = 0.0; // CheyetteModel::Step is exact
        res_.diagnostics = (sv ? "Cheyette, stochastic volatility: " : "Cheyette, constant volatility: ") + mc.diagnostics;
    }

} // namespace quantModeling
