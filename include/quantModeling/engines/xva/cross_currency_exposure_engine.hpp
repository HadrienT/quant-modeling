#ifndef QM_ENGINES_XVA_CROSS_CURRENCY_EXPOSURE_ENGINE_HPP
#define QM_ENGINES_XVA_CROSS_CURRENCY_EXPOSURE_ENGINE_HPP

#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/exposure_program.hpp"
#include "quantModeling/engines/xva/future_value.hpp"
#include "quantModeling/engines/xva/regression_future_value.hpp"
#include "quantModeling/engines/xva/xva_risks.hpp"
#include "quantModeling/instruments/base.hpp"
#include "quantModeling/instruments/fx/cross_currency_basis_swap.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"
#include "quantModeling/models/rates/multi_asset_hull_white.hpp"
#include "quantModeling/models/rates/smile_map.hpp"
#include "quantModeling/risk/exposure_paths.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <memory>
#include <string>
#include <vector>

namespace quantModeling
{

    namespace xva
    {
        /**
         * @brief A trade of the two-currency engine in flat terms: the cash
         *        flows known today in each currency and the European options
         *        on the exchange rate it is made of, for one unit of it. What
         *        the adjoint run differentiates (§14.17): it replays the
         *        valuation on a differentiable number, which a virtual
         *        `evaluate_path` on doubles cannot do.
         */
        struct TwoFactorTerms
        {
            struct Flow
            {
                Time time;
                Real amount; ///< > 0 received by the bank
            };
            struct Option
            {
                Real strike;
                Time expiry;
                bool call;
                Real notional; ///< in units of the foreign currency (or of the asset)
                /// The share it is written on, as a function of the simulated
                /// one; nullptr when it is the simulated one.
                std::shared_ptr<const SmileMap> smile = nullptr;
            };
            /// An option on the spot that can be exercised early, fitted: the
            /// European of `terms` and what the regressions add to it
            /// (make_early_exercise_option).
            struct EarlyExercise
            {
                Option terms;
                /// Per grid date up to the expiry.
                std::vector<bool> exercisable;
                std::vector<BucketedRegression> premium;
                /// Whether the foreign rate is a regressor.
                bool foreign_moves;
                /// Today, for one unit: what early exercise adds to the
                /// European; or exercised at once, and worth its payoff.
                Real premium_today;
                bool exercised_today;
            };
            std::vector<Flow> domestic, foreign;
            std::vector<Option> options;
            std::vector<EarlyExercise> early;
            /// The rate trades of one currency (swaps, European swaptions),
            /// in the terms of the one-currency engine: each is read on its
            /// own currency's rate, a foreign one converted at the spot.
            ExposureProgram domestic_program, foreign_program;
        };
    } // namespace xva

    /// One path of the model on the exposure grid: the state of each rate
    /// and the spot (domestic per foreign), date by date.
    struct CrossCurrencyPath
    {
        const Real *domestic;
        const Real *foreign;
        const Real *spot;
        /// The same path on every date it was simulated at
        /// (CrossCurrencyFutureValue::bind_monitoring), when those are more
        /// than the exposure dates; nullptr when they are the same.
        const CrossCurrencyPath *monitored = nullptr;
    };

    /**
     * @brief Independent paths of the rates and of one asset (or of the
     *        exchange rate), on which the trades valued by regression are
     *        fitted before the main simulation: PilotPaths
     *        (engines/xva/future_value.hpp) with three factors. Drawn under
     *        the pricing measure on streams the run never draws. An asset's
     *        pilot does not know the other assets of the netting set.
     */
    struct CrossCurrencyPilot
    {
        std::size_t paths = 0;
        /// The first dates of the exposure grid.
        std::vector<Time> times;
        /// Element (path p, date i) is at `p * dates() + i`.
        std::vector<Real> domestic, foreign, spot;
        /// 1 / numeraire: P_d(0, T*) / P_d(t_i, T*).
        std::vector<Real> deflator;

        std::size_t dates() const { return times.size(); }
        CrossCurrencyPath path(std::size_t p) const
        {
            const std::size_t row = p * dates();
            return {domestic.data() + row, foreign.data() + row, spot.data() + row};
        }
    };

    /**
     * @brief What a trade is worth, in **domestic currency**, at each date
     *        of one path of the two-currency model: the seam of
     *        engines/xva/future_value.hpp with three factors instead of one
     *        (blueprint/wp/23-xva.md §14.15, lot X10).
     *
     * After bind() the object is const and touches no shared state: paths
     * are valued from several threads at once.
     */
    class CrossCurrencyFutureValue
    {
      public:
        virtual ~CrossCurrencyFutureValue() = default;

        /// Dates the grid has to contain: fixings, payments, exercise.
        virtual std::vector<Time> event_times() const = 0;
        /// Dates between two events where the exposure bends more than the
        /// grid's own dates show (exposure_grid()).
        virtual std::vector<Time> shape_times() const { return {}; }
        /// Last date at which the trade can still pay.
        virtual Time maturity() const = 0;
        /// Value today, in domestic currency, in closed form.
        virtual Real value_today() const = 0;
        /// Called once, before any path, with the final grid.
        virtual void bind(const std::vector<Time> &grid) = 0;

        // ── A payoff that reads the path between two exposure dates ─────

        /// Dates the path has to be simulated at, without being exposure
        /// dates: the fixings of a barrier or of an average. The engine
        /// simulates them and keeps no value there, so that a daily
        /// barrier costs no memory in the cube. A payment date is one of
        /// event_times().
        virtual std::vector<Time> monitoring_times() const { return {}; }
        /// Called after bind(), with the dates of CrossCurrencyPath::
        /// monitored: the exposure dates and every trade's monitoring dates.
        virtual void bind_monitoring(const std::vector<Time> & /*simulated*/) {}
        /// True when a value depends on what the spot was before its date
        /// (beyond an exercise, early_exercise()).
        virtual bool reads_past() const { return false; }

        /**
         * @brief The values and cash flows of one path at every grid date.
         * @param values    value at each date of the flows strictly after it.
         * @param cashflows the flow of each date, > 0 received, or nullptr.
         */
        virtual void evaluate_path(const CrossCurrencyPath &path, std::size_t dates, Real *values,
                                   Real *cashflows) const = 0;

        /// Appends the trade to `terms`, for one unit of it.
        /// @return false, leaving `terms` untouched, when the trade has no
        ///         such description: its sensitivities are not computed.
        virtual bool describe(xva::TwoFactorTerms & /*terms*/) const { return false; }

        /// The underlying price P of an option's SA-CCR supervisory delta
        /// (CRE52.40, #154 B5), as FutureValue::underlying_price: the spot
        /// of an option on the exchange rate or the asset, the forward swap
        /// rate of a swaption, in its own currency's units.
        virtual bool has_underlying_price() const { return false; }
        virtual Real underlying_price(std::size_t /*i*/, const CrossCurrencyPath & /*path*/) const
        {
            return 0.0;
        }
        virtual Real underlying_price_today() const { return 0.0; }
        /// underlying_price() at every date of a path.
        virtual void underlying_prices(const CrossCurrencyPath &path, std::size_t dates, Real *out) const
        {
            for (std::size_t i = 0; i < dates; ++i)
                out[i] = underlying_price(i, path);
        }

        /// Whether that price is the path's spot, or the share a smile makes
        /// of it (follows_smile()), and moves with it.
        virtual bool underlying_is_the_spot() const { return false; }
        /// Whether it is written on a function of the spot that gives it the
        /// market's smile (make_smile_option).
        virtual bool follows_smile() const { return false; }

        // ── Valuation by regression (lot X4) ────────────────────────────

        /// True when the values are a regression that fit() must estimate
        /// first, after bind() and before value_today() and any path. The
        /// trades of a netting set are fitted side by side.
        virtual bool needs_pilot() const { return false; }
        /// Fits the trade on independent paths of its own asset. The pilot
        /// may stop before the end of the grid, not before maturity().
        virtual void fit(const CrossCurrencyPilot & /*pilot*/) {}
        /// For a trade that reads monitoring dates, of which the pilot keeps
        /// none: called before the pilot is drawn, then with each of its
        /// paths, from several threads at once.
        virtual void start_pilot(std::size_t /*paths*/) {}
        virtual void observe_pilot(std::size_t /*p*/, const CrossCurrencyPath & /*path*/) {}
        /// The memory, in bytes, of what observe_pilot() keeps until fit().
        virtual std::size_t pilot_memory(std::size_t /*paths*/) const { return 0; }
        /// The most memory, in bytes, fit() works in, the pilot apart.
        virtual std::size_t fit_memory(std::size_t /*paths*/) const { return 0; }
        /// Monte-Carlo standard error of value_today(); 0 for a closed form.
        virtual Real value_today_error() const { return 0.0; }

        /// True for an option whose **only** payment is the one of its
        /// exercise, which can come before maturity(): once it has paid,
        /// nothing is left of the trade.
        virtual bool early_exercise() const { return false; }

        /// What the trade is called in a message.
        virtual std::string name() const { return "a trade"; }
    };

    /**
     * @brief A trade made of cash flows known today in each currency — an FX
     *        forward, a fixed-for-fixed cross-currency swap. At t,
     *
     *   V(t) = Σ_{T_j > t} c_d,j P_d(t, T_j) + S(t) Σ_{T_j > t} c_f,j P_f(t, T_j),
     *
     * exact given the state: every bond is a closed form of its rate.
     *
     * A European `VanillaOption` is an option on the exchange rate, settled
     * in cash in domestic currency on `notional` units, bought: Black's
     * formula on the forward of each path, with the variance that forward
     * still has to accumulate. With make_asset_model it is an option on an
     * asset under a stochastic rate (lot X14).
     *
     * A cash-or-nothing `DigitalOption` is in closed form too: its cash
     * times P_d(t, T) Φ(±d_2) on the same forward and variance. It pays
     * where the spot ends strictly beyond the strike.
     *
     * An American or Bermudan `VanillaOption` is the same with an early
     * exercise, valued by regression (make_early_exercise_option).
     *
     * A `CrossCurrencyBasisSwap` pays a floating rate in each currency
     * (make_cross_currency_basis_swap).
     *
     * @throws UnsupportedInstrument for anything else.
     */
    std::unique_ptr<CrossCurrencyFutureValue>
    make_cross_currency_future_value(const Instrument &instrument,
                                     const CrossCurrencyHullWhiteModel &model);

    /**
     * @brief A float-for-float cross-currency swap (#154 M4), in closed form
     *        given the path.
     *
     * A leg whose notional is constant is the floating leg of a swap of its
     * own currency and its notional at maturity: the one-currency engine's
     * future values, the foreign one converted at the spot.
     *
     * With a resetting notional the domestic leg is a chain of loans, each of
     * N_f S(s) from s to e. One not begun yet is worth at t, per unit of N_f,
     *
     *   S(t) P_f(t, s) [ β − 1 + m τ (P_d(t, e) / P_d(t, s)) exp(C(t)) ],
     *
     * β the deterministic basis between the curve its index projects on and
     * the one it is discounted on (1 when they are the same), m the spread
     * and C the convexity of a spot paid late (CrossCurrencyHullWhiteModel::
     * late_payment_convexity). On one curve and without a spread the loans to
     * come are therefore worth nothing: only the running one is left, and
     * the leg is worth about its notional at every date.
     *
     * @throws InvalidInput on terms that are not a swap, or a running first
     *         period without its fixings.
     */
    std::unique_ptr<CrossCurrencyFutureValue>
    make_cross_currency_basis_swap(const CrossCurrencyBasisSwap &swap,
                                   const CrossCurrencyHullWhiteModel &model);

    /// The spread on the foreign leg at which the swap is worth nothing
    /// today, the rest of its terms being as given: its par basis.
    Real par_cross_currency_basis(CrossCurrencyBasisSwap swap, const CrossCurrencyHullWhiteModel &model);

    /**
     * @brief An option on the spot (an asset's price, or the exchange rate)
     *        that can be exercised early, settled in cash, **bought**: the
     *        regression of lot X4 on the state of this engine.
     *
     * Each path carries its exercise state. At an exercise date t the holder
     * compares the payoff with the value of waiting and exercises when the
     * payoff is worth more (Longstaff & Schwartz 2001): it is paid at once
     * and the trade is worth nothing from then on.
     *
     * **What is regressed is the early-exercise premium alone**, the option
     * less the European on the same expiry, which has a closed form E(t) on
     * every path. With τ the date the rule exercises,
     *
     *   V(t) = E(t) + E[(X_τ − E(τ)) D(τ) / D(t) | F_t]:
     *
     * the discounted European is a martingale, so replacing its simulated
     * payoff by E(t) changes no expectation and takes its noise out. Where
     * early exercise is never worth it the premium is 0 on every pilot path
     * and the value is the European's, exactly.
     *
     * Regressors: ln(S(t) / K), in equal buckets because the premium decays
     * from the exercise boundary, and the domestic rate's state x_d(t), which
     * sets what waiting costs — the forward of the European is a function
     * of both. The foreign rate's state joins them when that rate moves (a
     * real currency, not an asset's known yield). The three make the state
     * of the model, which is Markov: the value is a function of nothing else.
     *
     * An **American** is exercised on the dates of the exposure grid up to
     * its expiry: weekly for a month, monthly to two years, quarterly
     * beyond, plus the events of the other trades. It is worth less than
     * the option of continuous exercise, by what those dates miss. A
     * **Bermudan** has its own dates, which are put on the grid; the last one
     * is its expiry.
     *
     * value_today() is the mean over the pilot, with the error it has
     * (value_today_error()); an American worth more exercised at once is
     * worth its payoff.
     *
     * @param smile the share it is written on (make_smile_option), or none.
     * @throws InvalidInput on terms that are not an option.
     */
    std::unique_ptr<CrossCurrencyFutureValue>
    make_early_exercise_option(const VanillaOption &option, const CrossCurrencyHullWhiteModel &model,
                               const AmcSettings &settings = {}, std::shared_ptr<const SmileMap> smile = nullptr);

    /**
     * @brief An option on the spot valued on the smile, whatever the volatility
     *        the spot is simulated with: a `VanillaOption`, European
     *        or exercised early, or a cash-or-nothing `DigitalOption`, written
     *        on the share `smile` makes of the simulated one (SmileMap).
     *
     * A European is worth its own implied volatility, a strip of closed forms on
     * every path. An option exercised
     * early pays, at a date t, on the share seen from its last date,
     * SmileMap::expected_forward() P_d(t, T) / P_f(t, T): its premium is
     * regressed as in make_early_exercise_option(). It is worth the American of
     * that share, which has the whole smile, not that of a share with the one
     * volatility of its strike. A digital is struck where
     * the share crosses its strike, so its value has the slope of the smile.
     * Their underlying price (CRE52.40) is that share.
     *
     * The options of one expiry must share one map, or a spread of them could
     * leave the bounds of its payoff. A trade on the simulated spot itself (a
     * forward, a script) is on another share than they are: it does not offset
     * them exactly.
     *
     * A jump at default is refused by the engine: the map is that of a share
     * without a jump.
     *
     * @throws InvalidInput unless `smile` is given, with the expiry of the option.
     * @throws UnsupportedInstrument for anything else than an option.
     */
    std::unique_ptr<CrossCurrencyFutureValue>
    make_smile_option(const Instrument &instrument, const CrossCurrencyHullWhiteModel &model,
                      std::shared_ptr<const SmileMap> smile, const AmcSettings &settings = {});

    /// The map of the smile `quotes` at `expiry` for the options of `model`.
    std::shared_ptr<const SmileMap> make_smile_map(const std::vector<SmileQuote> &quotes, Time expiry,
                                                   const CrossCurrencyHullWhiteModel &model);

    /// A trade of one currency, valued on that currency's rate by the
    /// one-currency engine's own future value. A foreign one is converted at
    /// the spot of the path and of the date.
    /// @throws UnsupportedInstrument for a trade valued by regression.
    std::unique_ptr<CrossCurrencyFutureValue>
    in_domestic_currency(std::unique_ptr<FutureValue> trade);
    std::unique_ptr<CrossCurrencyFutureValue> in_foreign_currency(std::unique_ptr<FutureValue> trade,
                                                                  Real spot_today);

    /// The factors of every path, when the caller wants to look at them:
    /// element (path p, date i) is at `p * dates + i`.
    struct CrossCurrencyScenarios
    {
        std::vector<Real> domestic;
        std::vector<Real> foreign;
        std::vector<Real> spot;
        /// With several assets: the prices of the second one and after, in
        /// order (`spot` is the first one's, or the exchange rate).
        std::vector<std::vector<Real>> other_spots;
    };

    /**
     * @brief Exposure engine with two currencies: one-factor Hull-White
     *        rates in each and a lognormal exchange rate
     *        (models/rates/cross_currency_hull_white.hpp).
     *
     * It fills the same cube as the one-currency engine, in domestic
     * currency and under the domestic T*-forward measure, so that netting,
     * collateral, the exposure metrics and the xVA report apply unchanged.
     * The three factors move by exact Gaussian transitions.
     *
     * **The domestic rate moves exactly as it does alone**: it takes the
     * draws the one-currency engine takes, so a netting set of domestic
     * trades has the same cube here, bit for bit.
     *
     * With a MultiAssetHullWhiteModel (§14.19) the netting set holds options
     * on several assets, which move together. An asset's path does not
     * depend on the ones added after it: with a single asset the cube is
     * that of make_asset_model, bit for bit.
     *
     * When that model has a second currency, the netting set holds everything:
     * the exchange rate is asset 0, so the trades of the two-currency engine
     * keep their paths to the bit, and the shares follow it.
     *
     * **Under the historical measure**
     * (ExposureSimulationSettings::historical_currencies, #154 M2) both short
     * rates and the exchange rate move as they have, on the same draws, and
     * each trade is still priced on each path by this model; two currencies
     * without a share, and trades in closed form.
     *
     * On the CPU: no SIMM, no device. Closed forms, and two kinds of trades fitted on a
     * pilot drawn before the run (ExposureSimulationSettings::pilot_paths):
     * options with an early exercise, and payoff scripts on one asset
     * (engines/xva/spot_script_future_value.hpp); no rate trade valued by
     * regression.
     * The model must outlive the engine.
     */
    class CrossCurrencyExposureEngine
    {
      public:
        explicit CrossCurrencyExposureEngine(const CrossCurrencyHullWhiteModel &model);
        /// Several assets next to the domestic rate. add() is then on the
        /// first one, add_on_asset() on any, add_domestic() as usual. With a
        /// second currency add() and add_foreign() are those of two
        /// currencies, and the shares are assets 1 and after.
        explicit CrossCurrencyExposureEngine(const MultiAssetHullWhiteModel &model);

        /// Adds an FX trade (forward, cross-currency swap); a negative
        /// quantity is the opposite position. Returns its index in the cube.
        std::size_t add(const Instrument &instrument, Real quantity = 1.0);
        /// Adds a rate trade denominated in the domestic or the foreign
        /// currency (a swap, a European swaption).
        std::size_t add_domestic(const Instrument &instrument, Real quantity = 1.0);
        std::size_t add_foreign(const Instrument &instrument, Real quantity = 1.0);
        std::size_t add(std::unique_ptr<CrossCurrencyFutureValue> trade, Real quantity = 1.0);
        /// Adds an option on asset k (0 without several of them).
        /// @throws InvalidInput when there is no such asset.
        std::size_t add_on_asset(std::size_t asset, const Instrument &instrument, Real quantity = 1.0);
        /// The same for a trade built on that asset's model (asset_model(k)).
        std::size_t add_on_asset(std::size_t asset, std::unique_ptr<CrossCurrencyFutureValue> trade,
                                 Real quantity = 1.0);
        /// The model of asset k with the domestic rate.
        const CrossCurrencyHullWhiteModel &asset_model(std::size_t k) const;

        std::size_t trades() const { return trades_.size(); }

        /// The grid simulate() will use.
        std::vector<Time> grid(const ExposureGridSettings &settings = {}) const;

        /**
         * @brief Runs the simulation.
         * @param scenarios when given, receives the factors of every path.
         * @throws InvalidInput without any trade, with zero paths, when the
         *         cube would exceed the memory limit, or when the settings
         *         ask for what this engine does not do (SIMM, the GPU; the
         *         historical measure of one rate, or that of two currencies
         *         with a share, a jump at default or a trade valued by
         *         regression).
         */
        ExposurePaths simulate(const ExposureSimulationSettings &settings = {},
                               ThreadPool *pool = nullptr,
                               CrossCurrencyScenarios *scenarios = nullptr);

        /**
         * @brief CVA, DVA, FCA, FBA and the unilateral CVA of the netting set
         *        with their sensitivities to every input of the model, by
         *        adjoint differentiation: the two-factor counterpart of
         *        HullWhiteExposureEngine::xva_risks (§14.17), on the scenarios
         *        of simulate().
         *
         * The inputs: the zero rates of both curves, a and σ of both rates,
         * the spot, its volatility, the three correlations, the hazard rates,
         * the losses given default and the funding spreads. With
         * make_asset_model the foreign curve is the dividend yield, and the
         * foreign rate's own a, σ and correlations mean nothing.
         *
         * With several assets, those of the first come first, in the places
         * they have when it is alone; each other asset then adds its
         * dividend yield, its price, its volatility and its correlation with
         * the rate, and each pair of assets its correlation
         * (XvaRiskFactor::CorrelationOfAssets). XvaRisks::assets says which
         * asset a factor belongs to. Next to a second currency, asset 0, each
         * share also adds its correlation with the foreign rate
         * (CorrelationForeignSpot).
         *
         * Covered: every trade the engine takes — known cash flows (FX
         * forwards, fixed-for-fixed cross-currency swaps), European options
         * on the exchange rate or the asset, swaps and European swaptions of
         * either currency, options exercised early — with or without
         * variation margin. A swaption's exercise is smoothed as in the
         * one-currency run (XvaRiskInputs::exercise_smoothing; one width per
         * rate trade, domestic ones first), and so is an early exercise (one
         * width per grid date up to the expiry of each such option, after
         * those), whose regressions are differentiated (xva_risks.hpp).
         *
         * @throws InvalidInput when simulate() would throw, when a currency
         *         has a projection curve of its own (its basis would have to
         *         be differentiated too), or on a trade without a
         *         description, such as a swap whose notional is reset.
         */
        XvaRisks xva_risks(ExposureSimulationSettings settings, const XvaRiskInputs &inputs,
                           ThreadPool *pool = nullptr);

        /// The same adjustments on plain doubles, without sensitivities: what
        /// xva_risks() is checked against by finite differences.
        XvaValues xva_values(ExposureSimulationSettings settings, const XvaRiskInputs &inputs,
                             ThreadPool *pool = nullptr);

      private:
        struct Trade
        {
            std::unique_ptr<CrossCurrencyFutureValue> value;
            Real quantity;
            std::size_t asset; ///< whose spot and yield it reads
        };

        std::size_t assets() const { return assets_ != nullptr ? assets_->assets() : 1; }
        const CrossCurrencyHullWhiteModel &asset(std::size_t k) const
        {
            return assets_ != nullptr ? assets_->asset(k) : model_;
        }

        /// The dates simulated: `times` and every trade's monitoring dates.
        std::vector<Time> simulated_dates(const std::vector<Time> &times) const;
        /// Fits the trades valued by regression, each on a pilot of its
        /// asset. Returns the paths of a pilot, 0 without such a trade.
        std::size_t fit_regressions(const ExposureSimulationSettings &settings,
                                    const std::vector<Time> &times, const std::vector<Time> &simulated,
                                    ThreadPool *pool);

        /// What a run of xva_risks() or xva_values() is set up with
        /// (src/engines/xva/cross_currency_xva_risks.cpp).
        struct RiskRun;
        void prepare_risk_run(ExposureSimulationSettings &settings, const XvaRiskInputs &inputs,
                              RiskRun &run, bool slopes, ThreadPool *pool);

        /// The two-currency model, or the first asset's.
        const CrossCurrencyHullWhiteModel &model_;
        const MultiAssetHullWhiteModel *assets_ = nullptr;
        std::vector<Trade> trades_;
    };

} // namespace quantModeling

#endif // QM_ENGINES_XVA_CROSS_CURRENCY_EXPOSURE_ENGINE_HPP
