#ifndef QM_SCRIPTING_MODEL_ADVICE_HPP
#define QM_SCRIPTING_MODEL_ADVICE_HPP

#include "quantModeling/core/results.hpp"
#include "quantModeling/models/equity/heston.hpp"
#include "quantModeling/scripting/visitors/script_analyzer.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace quantModeling::scripting
{

    enum class ModelKind
    {
        BlackScholesFlatVol, ///< one constant vol: no smile, no skew dynamics
        LocalVolSurface,     ///< Dupire surface: today's vanilla smile, exact
        Heston,              ///< calibrated stochastic vol: its own forward smile, today's smile up to the fit error
        StochasticLocalVol,  ///< Heston dynamics x leverage: today's smile exact, Heston's forward smile
        Bates,               ///< Heston plus jumps: its own forward smile, today's smile up to the fit error
        JumpDiffusion        ///< Merton or Kou: a constant vol plus jumps, a smile that flattens with maturity
    };

    /// The models whose variance is a CIR process, with a Feller condition.
    inline bool has_cir_variance(ModelKind m) noexcept
    {
        return m == ModelKind::Heston || m == ModelKind::StochasticLocalVol || m == ModelKind::Bates;
    }

    /// The name price_script and make_script_model use for each model.
    inline const char *model_name(ModelKind m) noexcept
    {
        switch (m)
        {
            case ModelKind::BlackScholesFlatVol:
                return "black_scholes";
            case ModelKind::LocalVolSurface:
                return "local_vol";
            case ModelKind::Heston:
                return "heston";
            case ModelKind::StochasticLocalVol:
                return "slv";
            case ModelKind::Bates:
                return "bates";
            case ModelKind::JumpDiffusion:
                return "merton"; // or "kou": one kind for the advice
        }
        return "black_scholes";
    }

    struct Advice
    {
        std::string code;
        std::string severity; ///< "warning" | "info"
        std::string message;
    };

    /**
     * @brief What to tell the user when the model they chose cannot capture
     *        what the script's price depends on.
     *
     * Only structural mismatches are reported (see ScriptAnalysis): never a
     * guess about how large the pricing error is. `surface_max_T` is the
     * longest maturity a calibrated surface covers (ignored, and pass 0,
     * for a model without one); `event_horizon` is the script's last event.
     */
    inline std::vector<Advice> advise(const ScriptAnalysis &a, ModelKind model,
                                      double event_horizon, double surface_max_T)
    {
        std::vector<Advice> out;
        const bool smile_sensitive = a.nonlinear_in_spot || a.spot_threshold_test;

        const bool multi_asset = a.n_underlyings > 1;

        if (multi_asset)
        {
            if (smile_sensitive && model == ModelKind::BlackScholesFlatVol)
                out.push_back(
                    {"flat_vol_smile", "warning",
                     "The script reads several underlyings, each simulated "
                     "with one flat volatility: the skew of each asset is not "
                     "captured, and worst-of or barrier payoffs are the most "
                     "sensitive to it. Multi-asset local vol, one Dupire "
                     "surface per asset, needs a stored option chain for "
                     "every underlying."});
            out.push_back(
                {"correlation", "info",
                 "The price depends on the joint law of the underlyings: the "
                 "correlation matrix is an input (historical, or typed), not "
                 "implied from market prices. Worst-of and best-of payoffs "
                 "are the most sensitive to it."});
        }
        else if (model == ModelKind::BlackScholesFlatVol && smile_sensitive)
        {
            out.push_back(
                {"flat_vol_smile", "warning",
                 a.spot_threshold_test
                     ? "The script tests spot against a level (a barrier, "
                       "digital or trigger shape) but the model has one flat "
                       "volatility: these payoffs are the most sensitive to "
                       "skew, which a flat vol cannot represent. Price with "
                       "model='auto' (or 'local_vol') and a ticker to use the "
                       "market surface."
                     : "The payoff is nonlinear in spot, so its price depends "
                       "on the smile at the relevant strikes, but the model "
                       "has one flat volatility, which matches the market at "
                       "one strike and maturity only. Price with "
                       "model='auto' (or 'local_vol') and a ticker to use the "
                       "market surface."});
        }

        if (model == ModelKind::Heston && smile_sensitive)
        {
            out.push_back(
                {"heston_fit", "info",
                 "Heston has five parameters for the whole surface, so it "
                 "reprices today's vanillas only up to its calibration error "
                 "(reported with the model). local_vol and slv reprice them "
                 "exactly."});
        }

        if ((model == ModelKind::Bates || model == ModelKind::JumpDiffusion) && smile_sensitive)
        {
            out.push_back(
                {"jump_fit", "info",
                 model == ModelKind::Bates
                     ? "Bates reprices today's vanillas only up to its calibration error (reported with the "
                       "model). Vanillas barely separate how often the spot jumps from how far: the "
                       "calibration's profile shows the other jump frequencies that fit about as well, and a "
                       "barrier or a digital may price differently under them."
                     : "One constant vol plus jumps, for the whole surface: the smile comes from the jumps "
                       "alone and flattens with maturity faster than the market's, so today's vanillas are "
                       "repriced only up to the calibration error (reported with the model), larger than "
                       "Bates's on an index."});
        }

        if (a.path_dependent)
        {
            const char *msg = nullptr;
            switch (model)
            {
                case ModelKind::LocalVolSurface:
                    msg = multi_asset
                              ? "The payoff depends on spot at several dates jointly "
                                "(a running quantity or a trigger carried across "
                                "events). Local vol reproduces each asset's vanilla "
                                "smile exactly, but the forward smiles it implies are "
                                "flatter than what markets typically show: treat "
                                "forward-skew risk as approximate. Stochastic-local "
                                "vol is single-asset only."
                              : "The payoff depends on spot at several dates jointly "
                                "(a running quantity or a trigger carried across "
                                "events). Local vol reproduces today's vanilla smile "
                                "exactly, but the forward smile it implies is flatter "
                                "than what markets typically show: treat forward-skew "
                                "risk as approximate. model='slv' adds calibrated "
                                "stochastic-vol dynamics.";
                    break;
                case ModelKind::Heston:
                    msg = "The payoff depends on spot at several dates jointly, "
                          "so on the forward smile. Heston carries one, from its "
                          "calibrated vol of vol and correlation, but its "
                          "marginals match today's surface only up to the "
                          "calibration error; model='slv' keeps these dynamics "
                          "and makes the marginals exact.";
                    break;
                case ModelKind::StochasticLocalVol:
                    msg = "The payoff depends on spot at several dates jointly, "
                          "so on the forward smile. SLV reprices today's "
                          "vanillas and takes its forward smile from the "
                          "calibrated Heston dynamics at full vol of vol: no "
                          "mixing fraction is applied, since calibrating one "
                          "needs exotic quotes (barriers, forward-starts) that "
                          "are not stored. Forward-skew risk rests on that "
                          "choice.";
                    break;
                case ModelKind::Bates:
                    msg = "The payoff depends on spot at several dates jointly, "
                          "so on the forward smile. Bates carries one, from its "
                          "calibrated vol of vol and from its jumps, which keep "
                          "short forward smiles steep; its marginals match "
                          "today's surface only up to the calibration error.";
                    break;
                case ModelKind::JumpDiffusion:
                    msg = "The payoff depends on spot at several dates jointly, "
                          "so on the forward smile. Returns are independent from "
                          "one period to the next in this model: its forward "
                          "smile is today's smile of the same length, never "
                          "higher or lower with the market's volatility.";
                    break;
                case ModelKind::BlackScholesFlatVol:
                    msg = "The payoff depends on spot at several dates jointly "
                          "(a running quantity or a trigger carried across "
                          "events), so it depends on the forward smile, which "
                          "a flat-vol model does not have.";
                    break;
            }
            out.push_back({"forward_smile", "info", msg});
        }

        const bool has_surface = model == ModelKind::LocalVolSurface ||
                                 model == ModelKind::StochasticLocalVol;
        if (has_surface && surface_max_T > 0.0 &&
            event_horizon > surface_max_T + 1e-9)
        {
            char buf[256];
            std::snprintf(buf, sizeof buf,
                          "The script has events out to T=%.2f years but the "
                          "calibrated surface stops at T=%.2f: local vol is "
                          "held flat beyond it (extrapolated, not observed).",
                          event_horizon, surface_max_T);
            out.push_back({"surface_extrapolated", "warning", buf});
        }

        if (a.knock_outs_on_thresholds)
            out.push_back({"knock_outs_as_thresholds", "info",
                           "A knock-out level depends on the path other than as a number times one fixing "
                           "still to come (a sum, two fixings, a variable set later), so the model cannot "
                           "condition its steps on it: the knock-outs are priced as the thresholds they "
                           "stand for, the spot tested at each date. Their greeks are those of a hard threshold: "
                           "turn on Fuzzy to smooth them."});

        return out;
    }

    /// What the caller can calibrate for this pricing.
    struct ModelAvailability
    {
        bool market_surface = false; ///< a stored option chain -> SVI + Dupire (local_vol)
        bool stochastic = false;     ///< a Heston fit and an SLV leverage on that surface
    };

    struct Recommendation
    {
        ModelKind model = ModelKind::BlackScholesFlatVol;
        std::string code;   ///< stable key for the reason (UI, tests)
        std::string reason; ///< why this model, in one or two sentences
    };

    /**
     * @brief The simplest model that captures everything the script's price
     *        depends on, among those the caller can calibrate.
     *
     * The rule a desk applies, read off the script's structure: a payoff
     * that depends on each date's spot separately (vanillas, digitals, a sum
     * of Europeans) depends only on the marginals, which local vol
     * reproduces exactly from today's surface -- a stochastic model would
     * add cost, not accuracy. A payoff carrying state across dates (a
     * barrier, an average, a knock-in) depends on the forward smile, hence
     * SLV: Dupire-exact marginals plus stochastic-vol dynamics. A script
     * mixing both (a vanilla and a barrier) gets the one model its most
     * demanding part needs, since the parts cannot be priced under two laws
     * of spot and stay consistent; the calibrated model still reprices the
     * vanilla part.
     *
     * Heston alone is never recommended: it reprices today's vanillas only
     * up to its fit error, and SLV keeps its dynamics without that error.
     * It remains available to a caller who asks for it.
     */
    inline Recommendation recommend(const ScriptAnalysis &a, const ModelAvailability &avail)
    {
        if (a.n_underlyings > 1 && avail.market_surface)
            return {ModelKind::LocalVolSurface, "multi_asset_local_vol",
                    "The script reads several underlyings, so they are "
                    "simulated jointly: each asset on the Dupire surface of its "
                    "own stored option chain, which reprices its vanillas and "
                    "keeps its skew, their drivers correlated by the matrix "
                    "given (historical: no correlation product is stored to "
                    "imply it from)."};
        if (a.n_underlyings > 1)
            return {ModelKind::BlackScholesFlatVol, "multi_asset",
                    "The script reads several underlyings, so they are "
                    "simulated jointly: correlated Black-Scholes, each asset at "
                    "its own volatility, with the correlation matrix given. "
                    "Multi-asset local vol needs a stored option chain for "
                    "every underlying."};

        if (!avail.market_surface)
            return {ModelKind::BlackScholesFlatVol, "no_market_data",
                    "No market surface to calibrate (no ticker with a stored "
                    "option chain): one flat volatility, as typed, is the "
                    "only model available."};

        if (a.barrier_monitoring)
            return {ModelKind::LocalVolSurface, "barrier_monitoring",
                    "The script monitors a barrier between dates with "
                    "survivalAbove / survivalBelow, which needs the model's "
                    "volatility on every step: local vol on the market surface "
                    "provides it "
                    "and reprices today's vanillas exactly. Stochastic-local "
                    "vol does not monitor barriers between dates yet, so the "
                    "forward smile is local vol's, flatter than markets "
                    "typically show."};

        if (a.path_dependent)
        {
            if (avail.stochastic)
                return {ModelKind::StochasticLocalVol, "path_dependent",
                        "The payoff carries state across dates (a running "
                        "quantity, a trigger or a barrier), so its price "
                        "depends on the forward smile. Stochastic-local vol: "
                        "Heston dynamics calibrated to the surface give the "
                        "forward smile, and the leverage function makes every "
                        "vanilla of today's surface reprice exactly."};
            return {ModelKind::LocalVolSurface, "stochastic_unavailable",
                    "The payoff carries state across dates, so it depends on "
                    "the forward smile, which stochastic-local vol would "
                    "capture; its calibration is not available for this "
                    "surface, so local vol is used: exact on today's "
                    "vanillas, flatter forward smile."};
        }

        if (a.nonlinear_in_spot || a.spot_threshold_test)
            return {ModelKind::LocalVolSurface, "terminal_smile",
                    "The payoff depends on spot at each date separately "
                    "(its marginal law), so today's surface prices it "
                    "exactly and local vol reproduces that surface. A "
                    "stochastic model would add cost, not accuracy."};

        return {ModelKind::LocalVolSurface, "linear_payoff",
                "The payoff is linear in spot: its price depends only on "
                "forwards, and every model calibrated to them agrees. Local "
                "vol on the market surface is used for its spot and "
                "dividend."};
    }

    /**
     * @brief Removes the pathwise risks to the variance parameters (v0,
     *        kappa, theta, xi, rho) when they do not exist, and says why.
     *
     * The pathwise derivative of the variance path carries the adjoint of
     * sqrt(v), 1 / (2 sqrt(v)), on every step. Near zero the law of v_t has
     * a density in v^(2 kappa theta / xi^2 - 1), so E[1/v] -- the variance of
     * that adjoint -- is infinite once the Feller ratio 2 kappa theta / xi^2
     * falls below 1: in the continuous limit dv_t/dv0 contains the integral
     * of dW / sqrt(v), which then diverges. The variance floor of the scheme
     * keeps the numbers finite, not meaningful: on a fit with ratio 0.18 the
     * estimate of dP/dv0 came out at -5e8 +- 6e8 for a price of 39. The price
     * itself depends smoothly on these parameters; only the pathwise
     * estimator fails. The spot, rate, dividend and leverage risks do not
     * pass through 1 / sqrt(v) and are kept.
     *
     * Heston, Bates and SLV only (rough Bergomi's rho is another parameter). Since
     * issue #311 the scripted route replaces them by bumps with common random
     * numbers (replace_variance_parameter_risks); this stays its fallback
     * when the bumped runs cannot be paired.
     */
    inline std::optional<Advice> withhold_variance_parameter_risks(RiskReport &risks, const HestonParams &h,
                                                                   ModelKind model)
    {
        if (!has_cir_variance(model))
            return std::nullopt;
        const double feller = h.xi > 0.0 ? 2.0 * h.kappa * h.theta / (h.xi * h.xi) : 1e300;
        if (feller >= 1.0)
            return std::nullopt;
        static constexpr std::array<const char *, 5> names{"v0", "kappa", "theta", "xi", "rho"};
        RiskReport kept;
        for (std::size_t i = 0; i < risks.labels.size(); ++i)
        {
            const bool variance = std::find_if(names.begin(), names.end(), [&](const char *n)
                                               { return risks.labels[i] == n; }) != names.end();
            if (variance)
                continue;
            kept.labels.push_back(risks.labels[i]);
            kept.values.push_back(risks.values[i]);
            kept.std_errors.push_back(risks.std_errors[i]);
        }
        if (kept.labels.size() == risks.labels.size())
            return std::nullopt;
        risks = std::move(kept);
        char buf[512];
        std::snprintf(buf, sizeof buf,
                      "No risk to the variance parameters (v0, kappa, theta, xi, rho): "
                      "the calibrated variance breaks the Feller condition (2 kappa theta "
                      "/ xi^2 = %.2f, below 1), so it spends time near zero, where the "
                      "pathwise derivative of its square root has infinite variance. "
                      "The spot, rate, dividend%s risks are unaffected.",
                      feller, model == ModelKind::StochasticLocalVol ? " and leverage" : "");
        return Advice{"variance_parameter_risks_withheld", "info", buf};
    }

    /// The same for Bates on several underlyings, whose variance parameters
    /// carry their asset's index ("v0[1]"): those of the assets below Feller.
    /// They are not bumped instead: ten pricings an asset would not fit.
    inline std::optional<Advice> withhold_asset_variance_risks(RiskReport &risks,
                                                               const std::vector<HestonParams> &assets)
    {
        std::vector<std::string> dropped;
        std::string which;
        for (std::size_t i = 0; i < assets.size(); ++i)
        {
            const HestonParams &h = assets[i];
            if (2.0 * h.kappa * h.theta >= h.xi * h.xi)
                continue;
            const std::string index = "[" + std::to_string(i) + "]";
            for (const char *name : {"v0", "kappa", "theta", "xi", "rho"})
                dropped.push_back(name + index);
            which += (which.empty() ? "" : ", ") + std::to_string(i);
        }
        RiskReport kept;
        for (std::size_t i = 0; i < risks.labels.size(); ++i)
        {
            if (std::find(dropped.begin(), dropped.end(), risks.labels[i]) != dropped.end())
                continue;
            kept.labels.push_back(risks.labels[i]);
            kept.values.push_back(risks.values[i]);
            kept.std_errors.push_back(risks.std_errors[i]);
        }
        if (kept.labels.size() == risks.labels.size())
            return std::nullopt;
        risks = std::move(kept);
        return Advice{"variance_parameter_risks_withheld", "info",
                      "No risk to the variance parameters (v0, kappa, theta, xi, rho) of underlying " + which +
                          ": its calibrated variance breaks the Feller condition, so it spends time near zero, where "
                          "the pathwise derivative of its square root has infinite variance. The spot, rate, "
                          "dividend and jump risks are unaffected."};
    }

    /// Whether withhold_variance_parameter_risks would remove risks: Heston,
    /// Bates or SLV below Feller, with at least one of v0, kappa, theta, xi, rho
    /// among the labels.
    inline bool variance_parameter_risks_unreliable(const RiskReport &risks, const HestonParams &h,
                                                    ModelKind model)
    {
        RiskReport copy = risks;
        return withhold_variance_parameter_risks(copy, h, model).has_value();
    }

    /**
     * @brief Replaces the pathwise risks to v0, kappa, theta, xi, rho by
     *        their central finite differences with common random numbers
     *        (issue #311, variance_parameter_risks_crn), and says so.
     *
     * For when variance_parameter_risks_unreliable: the pathwise estimator
     * has infinite variance there, a bumped price does not (its difference
     * quotient is bounded for a fixed bump). `labels`, `values` and
     * `std_errors` are the bumped risks; an entry of `risks` with one of
     * these labels takes its value and error, the others are left alone.
     */
    inline Advice replace_variance_parameter_risks(RiskReport &risks, const HestonParams &h,
                                                   const std::vector<std::string> &labels,
                                                   const std::vector<Real> &values,
                                                   const std::vector<Real> &std_errors, double relative_bump,
                                                   double rho_bump)
    {
        for (std::size_t i = 0; i < risks.labels.size(); ++i)
            for (std::size_t j = 0; j < labels.size(); ++j)
                if (risks.labels[i] == labels[j])
                {
                    risks.values[i] = values[j];
                    risks.std_errors[i] = std_errors[j];
                }
        const double feller = h.xi > 0.0 ? 2.0 * h.kappa * h.theta / (h.xi * h.xi) : 1e300;
        char buf[640];
        std::snprintf(buf, sizeof buf,
                      "The risks to the variance parameters (v0, kappa, theta, xi, rho) are finite "
                      "differences, not the adjoint: the calibrated variance breaks the Feller "
                      "condition (2 kappa theta / xi^2 = %.2f, below 1), where their pathwise "
                      "estimator has infinite variance. Each is a central difference with common "
                      "random numbers (the parameter bumped by %g %% up and down, rho by %g, on the "
                      "same Sobol points), its standard error the spread of the paired replicates.",
                      feller, 100.0 * relative_bump, rho_bump);
        return Advice{"variance_parameter_risks_by_finite_differences", "info", buf};
    }

    /// lastStepDigital under Heston or SLV whose calibrated variance breaks
    /// Feller (#372): the digital's probability over the last step is
    /// N(d2) with d2 ~ log(F/K) / (sigma sqrt(h)), so its pathwise delta
    /// carries 1 / (sigma sqrt(h)), and sigma = sqrt(v) spends time near
    /// zero. That delta has infinite variance: on SPY's fit it came out at
    /// 0.39 +- 0.23, then 0.18 +- 0.02, against 0.25 to 0.27 smoothed. The
    /// spot, rate and dividend risks are then withheld rather than shown;
    /// the price is unaffected.
    inline std::optional<Advice> withhold_last_step_digital_greeks(RiskReport &risks,
                                                                   const ScriptAnalysis &a,
                                                                   const HestonParams &h, ModelKind model)
    {
        if (!a.last_step_digital && !a.knock_out)
            return std::nullopt;
        // Bates: its jumps leave no closed form over the last step, so there is
        // no such division (the digital is the simulated spot's threshold).
        if (!has_cir_variance(model) || model == ModelKind::Bates)
            return std::nullopt;
        const double feller = h.xi > 0.0 ? 2.0 * h.kappa * h.theta / (h.xi * h.xi) : 1e300;
        if (feller >= 1.0 || risks.labels.empty())
            return std::nullopt;
        risks = RiskReport{};
        char buf[768];
        std::snprintf(buf, sizeof buf,
                      "No greeks: lastStepDigital's and knockOutAbove / Below's pathwise derivatives "
                      "divide by the volatility of the model's step into the date, and the calibrated "
                      "variance breaks the Feller "
                      "condition (2 kappa theta / xi^2 = %.2f, below 1), so that volatility comes "
                      "near zero and the greeks have infinite variance: neither their value nor "
                      "their error could be trusted. The price is unaffected. For greeks, price "
                      "with model='local_vol', or write the threshold "
                      "(if spot() > K then ...) and turn on Fuzzy.",
                      feller);
        return Advice{"last_step_digital_greeks_withheld", "warning", buf};
    }

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_MODEL_ADVICE_HPP
