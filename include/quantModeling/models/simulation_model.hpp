#ifndef QM_MODELS_SIMULATION_MODEL_HPP
#define QM_MODELS_SIMULATION_MODEL_HPP

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/core/types.hpp"

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace quantModeling
{
    class ForwardCurve; // market/forward_curve.hpp

    /**
     * @brief A model that can simulate scenarios for the timeline architecture.
     *
     * Lifecycle:
     *  1. init(product_timeline, defline) — once. The model merges the product
     *     timeline with its own discretisation steps into sim_timeline() and
     *     precomputes per-step coefficients.
     *  2. generate_path(gaussians, path) — per Monte-Carlo path. `gaussians`
     *     has sim_dim() entries; `path` is pre-sized to defline.size() samples
     *     (see allocate_scenario). The model writes spots / discounts /
     *     forwards / numeraire at each event date.
     *  3. clone() — one independent copy per worker thread.
     *
     * Templated on the number type T so the same class serves double pricing
     * and an AAD tape type (blueprint/wp/17-aad.md §6.2): with T = aad::Number,
     * parameters() exposes non-owning pointers to whichever of the model's own
     * members are differentiable parameters (a spot, a flat rate, a local-vol
     * grid point...), so a Monte-Carlo engine can put them on the tape and
     * read their adjoints back as model risks, without knowing anything about
     * the specific model.
     */
    /**
     * @brief Which of a model's per-path gaussians are Brownian increments,
     *        and on which time grid (blueprint/wp/19-gpu.md §2.4).
     *
     * The gaussians come in `times.size()` consecutive blocks of `stride`,
     * one block per drawing step, in time order; the first `factors` entries
     * of each block are the step's independent Brownian increments, scaled
     * to N(0,1) (correlation, if any, is applied by the model afterwards);
     * the remaining `stride - factors` are other draws (jump counts and
     * sizes). An empty layout (factors == 0) means "no Brownian structure to
     * exploit": the engine then feeds the draws in plain time order.
     */
    struct BrownianLayout
    {
        std::vector<Time> times; ///< end of each drawing step, strictly increasing, > 0
        std::size_t factors = 0;
        std::size_t stride = 0;
        /// Draws after the blocks that belong to no step (jumps drawn once per
        /// date): only the Brownian bridge reads past them (bridges()).
        std::size_t tail = 0;

        bool empty() const { return factors == 0 || times.empty(); }
        /// The layout describes exactly `dim` gaussians.
        bool covers(std::size_t dim) const
        {
            return tail == 0 && bridges(dim);
        }
        /// The same with the tail: what a bridge over the blocks needs, which
        /// leaves the tail's coordinates as they are.
        bool bridges(std::size_t dim) const
        {
            return !empty() && stride >= factors && times.size() * stride + tail == dim;
        }
    };

    struct DeviceModel; // models/device_model.hpp
    namespace mc
    {
        enum class VarianceScheme : int; // models/equity/path_steps.hpp
    }

    /// Throws when the defline asks for continuous barrier monitoring
    /// (survivalAbove / survivalBelow, WP 26 P2): a model that does not
    /// compute the bridge survival probabilities calls it from init(), so
    /// that a script never reads survivals nobody filled.
    inline void refuse_step_monitors(const std::vector<SampleDef> &defline, const char *model)
    {
        for (const SampleDef &def : defline)
            if (!def.monitors.empty())
                throw InvalidInput(std::string(model) +
                                   " does not compute quantities over its steps: survivalAbove() / survivalBelow() "
                                   "need Black-Scholes or local vol, knockOutAbove() / knockOutBelow() "
                                   "Black-Scholes, local vol, Heston or SLV, "
                                   "lastStepCall() / lastStepPut() / lastStepDigital() Black-Scholes, local vol, "
                                   "Heston or SLV");
    }

    /// Throws when the defline asks for a bridge survival (survivalAbove /
    /// survivalBelow): for a model that computes the last-step expectations
    /// but not the survivals (Heston, SLV).
    inline void refuse_bridge_survivals(const std::vector<SampleDef> &defline, const char *model)
    {
        for (const SampleDef &def : defline)
            for (const StepMonitor &b : def.monitors)
                if (b.kind == StepQuantity::Survival)
                    throw InvalidInput(std::string(model) +
                                       " does not monitor barriers between dates: survivalAbove() / survivalBelow() "
                                       "need Black-Scholes or local vol");
    }

    /// Throws when the defline asks for a conditioned knock-out
    /// (knockOutAbove / knockOutBelow, issue #369): for a model whose step
    /// into a date is not lognormal given the path (rough Bergomi, jumps,
    /// Hull-White's equity).
    inline void refuse_knock_outs(const std::vector<SampleDef> &defline, const char *model)
    {
        for (const SampleDef &def : defline)
            for (const StepMonitor &b : def.monitors)
                if (b.kind == StepQuantity::KnockOut)
                    throw InvalidInput(std::string(model) +
                                       " does not condition its steps on a knock-out: knockOutAbove() / "
                                       "knockOutBelow() need Black-Scholes, local vol, Heston or SLV");
    }

    /// Checks the barriers a model that monitors them is asked for: each one
    /// on an asset it simulates.
    inline void check_barrier_assets(const std::vector<SampleDef> &defline, std::size_t n_assets, const char *model)
    {
        for (const SampleDef &def : defline)
            for (const StepMonitor &b : def.monitors)
                if (b.asset >= n_assets)
                    throw InvalidInput(std::string(model) + ": a barrier on asset " + std::to_string(b.asset) +
                                       ", but the model simulates " + std::to_string(n_assets) + " asset(s)");
    }

    /**
     * @brief A path given everything it draws but y, the terminal value of
     *        W_perp / sqrt(T): over step k, with L_k the volatility's part
     *        that reads the spot at the step's start,
     *
     *   ln S += drift_k - L_k^2 half_var_k
     *           + L_k (shock_k + perp_k (base_k + y direction_k)).
     *
     * The model fills it (ISimulationModel::set_log_spot_line) and alone
     * reads the coefficients, as T and as their values.
     */
    template <class T>
    struct LogSpotLine
    {
        template <class N>
        struct Step
        {
            N half_var, shock, perp;
            N covariance; ///< what else L_k reads of the frozen path (SLV: the step's spot-variance covariance)
        };
        std::vector<Step<T>> steps;
        std::vector<Step<double>> values;
        std::vector<double> base; ///< W_perp's draws less their terminal value's share
        double y = 0.0;           ///< the draws' own
    };

    template <class T = Real>
    struct ISimulationModel
    {
        virtual ~ISimulationModel() = default;

        virtual std::size_t n_underlyings() const = 0;

        virtual void init(const TimeLine &product_timeline,
                          const std::vector<SampleDef> &defline) = 0;

        virtual const TimeLine &sim_timeline() const = 0;
        virtual std::size_t sim_dim() const = 0;

        virtual void generate_path(std::span<const double> gaussians,
                                   Scenario<T> &path) const = 0;

        virtual std::unique_ptr<ISimulationModel<T>> clone() const = 0;

        /// Whether generate_path() fills Sample::monitored for the barriers
        /// of the defline (WP 26 P2). A model that returns false refuses a
        /// defline with barriers in init() (refuse_step_monitors).
        virtual bool monitors_barriers() const { return false; }

        /**
         * @brief Multilevel Monte Carlo (blueprint/wp/26-performance.md §8.3):
         *        split every step of the model's own grid into `r` equal
         *        steps. Called before init(). A model that discretises in
         *        time (log-Euler local vol) accepts any r >= 1 and returns
         *        true; a model with no time-step bias, or not yet able to,
         *        keeps the default and accepts only r = 1. The coupling of
         *        two levels is the engine's (engines/mc/mlmc.hpp), through
         *        brownian_layout(): the model only steps on its grid.
         */
        virtual bool set_refinement(int r) { return r == 1; }

        /**
         * @brief Multilevel Monte Carlo: condition the coarse path's step
         *        quantities on the fine path (Giles & Szpruch 2012, §3.3-3.5;
         *        blueprint/wp/26-performance.md §26).
         *
         * For each drawing step k of this (coarse) model, `half[k]` is the
         * part of its normalised Brownian draw z_k (factor 0) that the fine
         * level's first sub-step carries, and `share[k]` that sub-step's
         * share of the step: z_k = half[k] + sqrt(1 - share[k]) z', z' an
         * independent N(0, 1). A model that returns true computes its bridge
         * survivals through the midpoint the fine path fixes, and its
         * lastStep* expectations given half[k], on the next generate_path()
         * calls -- the conditional expectations of the same estimators, so
         * every level keeps its mean (tower property) and the corrections
         * lose the O(h^1/2) terms of conditioning the fine and the coarse
         * path at different times. Empty spans: unconditional again. The
         * spans must outlive the calls. Called after init(); the default
         * declines.
         */
        virtual bool condition_on_fine_half_steps(std::span<const double> /*half*/,
                                                  std::span<const double> /*share*/)
        {
            return false;
        }

        /**
         * @brief Numerical smoothing (engines/mc/numerical_smoothing.hpp,
         *        issue #748): ln S of asset 0 at the first `log_spot.size()`
         *        events on the path of `gaussians`, and its derivatives when
         *        the gaussians move along `direction`
         *        (d ln S / dy of the path of gaussians + y direction, at
         *        y = 0). Both spans have the same size. After init().
         *
         * False when the model does not provide it, the default. The spots
         * are generate_path()'s, to rounding.
         */
        virtual bool log_spot_tangent(std::span<const double> /*gaussians*/, std::span<const double> /*direction*/,
                                      std::span<double> /*log_spot*/, std::span<double> /*dlog_spot*/) const
        {
            return false;
        }

        /**
         * @brief Analytic preintegration (engines/mc/preintegration.hpp,
         *        issue #747): get ready to write the path along the spot's
         *        own Brownian motion W_perp, the part independent of
         *        everything else the model draws.
         *
         * After every init() (on the tape before the mark, under AAD). False
         * when, given the other draws, ln S is not affine in W_perp -- a
         * volatility that depends on the spot -- or when the spot has no such
         * part (|rho| = 1): the default.
         */
        virtual bool prepare_affine_log_spot() { return false; }

        /**
         * @brief One path of `gaussians` (sim_dim() of them) with the terminal
         *        value y = W_perp(T) / sqrt(T) left free: ln S = log_spot[e] +
         *        slope[e] y at event e, `y` receiving the draws' own value,
         *        independent of log_spot and slope.
         *
         * The law of generate_path()'s path, not its values: under Heston's
         * Euler scheme the two gaussians of a step are read as W_perp's and
         * the variance's, where generate_path() reads the spot's and the
         * rest of the variance's. add_path_score() is then this path's.
         * After prepare_affine_log_spot().
         */
        virtual void affine_log_spot(std::span<const double> /*gaussians*/, std::span<T> /*log_spot*/,
                                     std::span<T> /*slope*/, double & /*y*/) const
        {
            throw InvalidInput("affine_log_spot: this model's log-spot is not affine in a Brownian motion of its own");
        }

        /**
         * @brief Preintegration where the volatility reads the spot
         *        (engines/mc/line_preintegration.hpp, issue #747): get ready
         *        to run the path along W_perp, the part of the spot's
         *        Brownian motion independent of the variance's.
         *
         * After every init() (on the tape before the mark, under AAD). False
         * when the model does not provide it, the default.
         */
        virtual bool prepare_log_spot_line() { return false; }

        /// One path of `gaussians` with y = W_perp(T) / sqrt(T) left free:
        /// all it draws but y, in `line` (line.y: the draws' own value). The
        /// law of generate_path()'s path, as affine_log_spot().
        virtual void set_log_spot_line(std::span<const double> /*gaussians*/, LogSpotLine<T> & /*line*/) const
        {
            throw InvalidInput("set_log_spot_line: this model does not provide it");
        }

        /// The spots at the first spot.size() events on the line's path at y.
        virtual void spots_on_line(const LogSpotLine<T> & /*line*/, const T & /*y*/, std::span<T> /*spot*/) const
        {
            throw InvalidInput("spots_on_line: this model does not provide it");
        }

        /// The same path in plain doubles: ln S and d ln S / dy.
        virtual void log_spot_on_line(const LogSpotLine<T> & /*line*/, double /*y*/, std::span<double> /*log_spot*/,
                                      std::span<double> /*slope*/) const
        {
            throw InvalidInput("log_spot_on_line: this model does not provide it");
        }

        /// Whether the model simulates the product's dates exactly, with no
        /// time step between them (Black-Scholes): its discretisation bias
        /// is then 0 (WP 26 §9.4). False by default -- a model that steps on
        /// a grid of its own, even one it does not expose, must not claim
        /// it.
        virtual bool exact_between_dates() const { return false; }

        /// Whether Sample::inst_vol is a state of its own -- a stochastic
        /// volatility -- and not a constant or a function of the spot and the
        /// date: a script's exercise rule that reads vol() then has two
        /// variables to learn instead of one (fit_exercise_policy, #691).
        virtual bool stochastic_vol() const { return false; }

        /// Valid after init(). Models without Brownian increments to reorder
        /// (or not yet described) keep the default: no bridge.
        virtual BrownianLayout brownian_layout() const { return {}; }

        /// Valid after init(): describe this model as plain data for the GPU
        /// script engine (blueprint/wp/19-gpu.md §4). False when the device
        /// cannot simulate it (another model, a term structure of rates, a
        /// jump, an AAD number type): the caller then stays on the CPU.
        virtual bool describe_device(DeviceModel &) const { return false; }

        /// Heston and SLV: step the variance of a price run (T = Real) by
        /// `scheme` (#317). False when the model has no such choice. A model
        /// differentiated (T = aad::Number) always steps by Euler.
        virtual bool set_variance_scheme(mc::VarianceScheme /*scheme*/) { return false; }

        /// Step on `curve`'s carry and discount on its DF(t) (WP 32 F2),
        /// before init(). The model's own rate and dividend then become
        /// parallel shifts over the curve: zero prices on the curve itself.
        /// A model on a curve runs on the CPU (describe_device refuses it
        /// until F4). False when the model cannot take a curve.
        virtual bool set_forward_curve(const ForwardCurve & /*curve*/) { return false; }

        /// E[S_asset(t) / N(t)], the deflated spot's mean, when the model's
        /// discretisation keeps it a martingale -- what the generic control
        /// variates need (blueprint/wp/19-gpu.md §2.5). False when unknown.
        virtual bool deflated_spot_mean(std::size_t /*asset*/, Time /*t*/, Real & /*mean*/) const
        {
            return false;
        }

        /// Whether the simulated variance v reverts to its mean exactly:
        /// E[v(u) | state at t] = theta + (v(t) - theta) e^{-kappa (u - t)}
        /// for any two dates of the grid, as Heston's own does. Andersen's QE
        /// step matches that mean, a full-truncation Euler step does not.
        /// The other martingale the exercise rule's regressions hedge with
        /// (fit_exercise_policy, #782). False when unknown.
        virtual bool variance_reversion(Real & /*kappa*/, Real & /*theta*/) const { return false; }

        /// That variance, from a sample's spot and inst_vol at t.
        virtual Real variance_state_at(Time /*t*/, Real /*spot*/, Real inst_vol) const { return inst_vol * inst_vol; }

        /// The likelihood-ratio part of the risks (#495). A parameter that
        /// moves a draw the tape cannot follow -- a jump intensity, which
        /// sets a Poisson count decided by a plain double -- has
        ///   dE[f]/dtheta = E[pathwise derivative] + E[f * dlog p(path)/dtheta],
        /// and only the first term is on the tape. When has_path_score() is
        /// true, add_path_score() adds the score dlog p/dtheta_j of the last
        /// generate_path() or affine_log_spot() to `score[j]` (j indexes parameters()), and the
        /// first-order adjoint engines add f times it to each risk. Second
        /// order would need the score's own derivatives: those engines refuse
        /// such a model.
        virtual bool has_path_score() const { return false; }
        virtual void add_path_score(std::span<Real> /*score*/) const {}
        /// Whether those engines weigh the score by f less its mean over the
        /// batch's earlier paths, rather than by f: the score's mean is 0, so
        /// the risk is the same, without the noise of the payoff's level (a
        /// note repaying 100 has its put's errors).
        virtual bool centres_path_score() const { return false; }

        /// Non-owning pointers to the model's own differentiable parameters.
        /// A book trap to reproduce exactly: these pointers are invalidated
        /// by copying the model (the copy's own members live at different
        /// addresses) -- every model recomputes them in its constructor
        /// *and* in a hand-written copy constructor via set_param_pointers(),
        /// or clone() silently hands back a model whose parameters still
        /// point into the original, and a parallel run computes wrong
        /// sensitivities without ever crashing.
        virtual const std::vector<T *> &parameters() const = 0;
        virtual const std::vector<std::string> &parameter_labels() const = 0;
        std::size_t num_params() const { return parameters().size(); }

        /// Registers every parameter as a fresh tape leaf. A no-op for
        /// T = Real; called once per simulate_aad() run, before init(), so
        /// the model's precomputations are themselves recorded in terms of
        /// these leaves (blueprint §7.1).
        void put_parameters_on_tape() const
        {
            if constexpr (std::is_same_v<T, aad::Number>)
                for (T *p : parameters())
                    p->put_on_tape();
        }
    };

} // namespace quantModeling

#endif // QM_MODELS_SIMULATION_MODEL_HPP
