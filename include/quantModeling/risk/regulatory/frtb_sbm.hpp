#ifndef QM_RISK_REGULATORY_FRTB_SBM_HPP
#define QM_RISK_REGULATORY_FRTB_SBM_HPP

#include "quantModeling/risk/regulatory/frtb_sbm_rules.hpp"

#include <array>
#include <string>
#include <vector>

/**
 * @file frtb_sbm.hpp
 * @brief The sensitivities-based method of the FRTB standardised approach
 *        (Basel MAR21.1 to 21.101; CRR and UK Articles 325d to 325ay; US
 *        §§ .206 to .209), from given
 *        sensitivities (blueprint/wp/37-frtb-sa.md, lot 1).
 *
 * For delta and vega, in each risk class (MAR21.4, Art. 325f):
 *
 *   WS_k = RW_k s_k, the sensitivities to one factor netted first,
 *   K_b  = sqrt(max(0, Σ_k WS_k² + Σ_k Σ_{l≠k} ρ_kl WS_k WS_l)),
 *   K    = sqrt(Σ_b K_b² + Σ_b Σ_{c≠b} γ_bc S_b S_c),   S_b = Σ_k WS_k,
 *
 * and when that last sum is negative, S_b = max(min(Σ_k WS_k, K_b), -K_b).
 *
 * Outside the correlation trading portfolio, the charge of the "other sector"
 * bucket of tranches is added to K, except in the US (MAR21.71, Art. 325ao(2)).
 *
 * For curvature (MAR21.5, Art. 325g), with CVR_k± the loss beyond delta in the
 * upward and the downward shock and ψ(x, y) = 0 when both are negative, else 1:
 *
 *   K_b± = sqrt(max(0, Σ_k max(CVR_k±, 0)² + Σ_k Σ_{l≠k} ρ_kl CVR_k± CVR_l± ψ)),
 *   K_b  = max(K_b+, K_b-), S_b = Σ_k CVR_k of the side selected,
 *   K    = sqrt(max(0, Σ_b K_b² + Σ_b Σ_{c≠b} γ_bc S_b S_c ψ(S_b, S_c))),
 *
 * where ρ and γ are the squares of the delta ones (MAR21.100, 21.101); in the
 * US, two curves of a currency are two factors, at 99.8 %.
 *
 * Everything is computed three times, with the correlations as prescribed,
 * times 1.25 capped at 1, and max(2ρ - 1, 0.75ρ) (MAR21.6, Art. 325h(2)); the
 * classes and the three measures add up within a scenario and the requirement
 * is the largest of the three sums (MAR21.7, Art. 325h(3) and (4)).
 *
 * The three credit spread classes share the formulas and the shape of their
 * factors. What a name is differs: the issuer; the tranche, whose own spread is
 * the factor, outside the correlation trading portfolio (MAR21.10, 21.62 to
 * 21.70, Art. 325n(5), 325am to 325ao); the issuer under the tranche, or an index as
 * a whole, inside it (MAR21.11, 21.34(2), 21.58 to 21.61, Art. 325n(3), 325ak,
 * 325al). Two tranches are one name when they overlap by more than 80 % of their
 * notional (MAR21.68(1)): the caller's decision.
 *
 * Apart: the default risk charge (frtb_drc.hpp, frtb_securitisation.hpp), the
 * residual risk add-on (frtb_rrao.hpp), the look-through of indices and funds
 * (frtb_look_through.hpp).
 */

namespace quantModeling::frtb
{

    /// What a delta or a vega sensitivity is to, inside its risk class.
    enum class Factor
    {
        None,      ///< Commodity, FX, and the vega of credit and equity.
        Yield,     ///< GIRR: a tenor of a risk-free yield curve, or a rate volatility.
        Inflation, ///< GIRR: an inflation curve, flat.
        Basis,     ///< GIRR: a cross-currency basis curve, flat.
        Bond,      ///< CSR delta: the bond-inferred curve of the issuer.
        Cds,       ///< CSR delta: the CDS-inferred curve of the issuer.
        Spot,      ///< Equity delta: the spot price.
        Repo,      ///< Equity delta: the repo rate.
    };

    enum class Measure
    {
        Delta,
        Vega,
    };

    /**
     * @brief One delta or vega sensitivity, in the reporting currency and as
     *        the text defines it: the change of value divided by the size of
     *        the shift (MAR21.19 to 21.24), or vega times the implied
     *        volatility (MAR21.25). Entries on the same factor are netted.
     *
     * A field without a meaning for the class and measure is refused when it is
     * set, so that a misfiled entry does not pass. Two fields are accepted and
     * not used, because a position carries them and the text drops the
     * dimension: the curve of a rate vega (MAR21.8(4)) and the location of a
     * commodity vega (MAR21.94 FAQ1).
     *
     * The unit of `amount`, in the reporting currency:
     *  - GIRR, CSR and equity repo delta: change of value for 1 bp, divided by
     *    0.0001 (Art. 325r(1), (2), (4)), i.e. per 100 % of rate;
     *  - equity spot, commodity and FX delta: change for 1 %, divided by 0.01;
     *  - vega: ∂V/∂σ times σ (MAR21.25), whatever the convention of σ.
     */
    struct Sensitivity
    {
        RiskClass risk_class = RiskClass::Girr;
        Measure measure = Measure::Delta;
        /// GIRR: the currency. CSR, equity, commodity: the bucket's number in
        /// the rule set (the CRR numbers credit buckets differently from
        /// Basel). FX delta: the currency, against the reporting one. FX vega:
        /// the pair, "EUR_USD", in any order.
        std::string bucket;
        Factor factor = Factor::None;
        /// GIRR yield or inflation delta: the curve. GIRR basis: "USD" or
        /// "EUR", what the basis is over. CSR and equity: the issuer or index.
        /// Commodity: the commodity.
        std::string name;
        /// Delta: the tenor of a yield curve, a credit spread or a commodity,
        /// in years. Vega: the maturity of the option. One of the prescribed
        /// tenors: assigning a sensitivity to them is the caller's work.
        Time tenor = 0.0;
        /// GIRR vega of a yield: residual maturity of the underlying at the
        /// option's expiry (MAR21.8(4)(b)).
        Time underlying_tenor = 0.0;
        /// Commodity delta: the delivery location (MAR21.13(1)(a)).
        std::string location;
        /// CSR delta of a covered bond of the best quality: rated AA- or
        /// higher (MAR21.53, footnote 17), credit quality step 1
        /// (Art. 325ah(1), bucket 10). No effect in the other buckets.
        bool best_quality_covered_bond = false;
        Real amount = 0.0;
    };

    /// CVR_k+ and CVR_k- of one position on one curvature risk factor, a loss
    /// being positive (MAR21.5(2)). Entries on the same factor are netted.
    struct CurvatureExposure
    {
        RiskClass risk_class = RiskClass::Girr;
        std::string bucket; ///< As Sensitivity::bucket for a delta.
        /// Issuer or commodity; empty for FX and GIRR. In the US, the curve of a
        /// GIRR exposure, or empty for all of a currency when the bank has
        /// elected one curve per currency (§ .209(d)(1)).
        std::string name;
        /// Losses in the reporting currency.
        Real up = 0.0;
        Real down = 0.0;
        /// FX: the instrument does not reference the reporting currency, so
        /// its CVR is divided by 1.5 (MAR21.98, Art. 325q(5)).
        bool fx_without_reporting_currency = false;
    };

    struct CurvatureLoss
    {
        Real up = 0.0;
        Real down = 0.0;
    };
    /// One instrument revalued under the two shocks of a curvature factor.
    struct Revaluation
    {
        Real value = 0.0;
        Real value_up = 0.0;
        Real value_down = 0.0;
        Real risk_weight = 0.0; ///< The size of the shock, curvature_risk_weight().
        Real delta = 0.0;       ///< Delta sensitivity, summed over the tenors of a curve.
    };
    /// MAR21.5(2) for one instrument. Zero when the value is linear in the factor.
    CurvatureLoss curvature_loss(const Revaluation &r);

    enum class Scenario
    {
        Low,
        Medium,
        High,
    };
    inline constexpr std::array<Scenario, 3> scenarios{Scenario::Low, Scenario::Medium, Scenario::High};
    /// MAR21.6, Art. 325h(2).
    Real scenario_correlation(Real correlation, Scenario scenario);

    struct BucketCharge
    {
        std::string bucket;
        Real k = 0.0; ///< K_b.
        Real s = 0.0; ///< S_b as used across buckets.
        /// Curvature: the upward scenario is the one selected (MAR21.5(3)(a)).
        bool upward = false;
    };

    struct Charge
    {
        Real value = 0.0;
        /// Delta and vega: S_b was replaced by its alternative (MAR21.4(5)(b)).
        bool alternative_s = false;
        /// The sum over the buckets was negative and the charge was taken as 0.
        /// Prescribed for curvature (MAR21.5(4)); for delta and vega, where it
        /// means that the alternative S_b did not help, the text says nothing
        /// (WP 37 §5, reading 8).
        bool floored = false;
        std::vector<BucketCharge> buckets;
    };

    struct ClassCharges
    {
        Charge delta;
        Charge vega;
        Charge curvature;
        Real total() const { return delta.value + vega.value + curvature.value; }
    };

    struct ScenarioCharges
    {
        std::array<ClassCharges, risk_class_count> classes; ///< In the order of risk_classes.
        Real total = 0.0;
        const ClassCharges &of(RiskClass c) const { return classes[static_cast<std::size_t>(c)]; }
    };

    struct Capital
    {
        std::array<ScenarioCharges, 3> scenarios; ///< In the order of frtb::scenarios.
        Scenario binding = Scenario::Medium;
        /// The largest of the three totals, times the rule set's multiplier.
        Real requirement = 0.0;
        const ScenarioCharges &of(Scenario s) const { return scenarios[static_cast<std::size_t>(s)]; }
    };

    /**
     * @brief The sensitivities-based requirement of a portfolio.
     * @param reporting_currency The bank's reporting currency (or its base
     *        currency, MAR21.14(1)(b)); the FX buckets are against it, and its
     *        interest rates take the reduced weights (MAR21.44).
     * @throws InvalidInput on an unknown bucket, a tenor that is not a
     *         prescribed one, a missing name, a factor or a field that does not
     *         belong to the class, a code that is not a currency of ISO 4217 (the
     *         ERM II bands included), or a charge that is not finite.
     */
    Capital capital(const RuleSet &rules, const std::string &reporting_currency,
                    const std::vector<Sensitivity> &sensitivities, const std::vector<CurvatureExposure> &curvature);

    /// The size of the curvature shock of a bucket: relative for equity,
    /// commodity and FX, a parallel shift for GIRR and CSR; the highest delta
    /// risk weight of the bucket (MAR21.98, 21.99 and its FAQ1).
    Real curvature_risk_weight(const RuleSet &rules, const std::string &reporting_currency, RiskClass risk_class,
                               const std::string &bucket);

    /// The prescribed correlation of two delta factors of one bucket, before
    /// any scenario. @throws InvalidInput when the buckets differ.
    Real delta_correlation(const RuleSet &rules, const Sensitivity &a, const Sensitivity &b);
    /// The same for two vega factors (MAR21.93, 21.94).
    Real vega_correlation(const RuleSet &rules, const Sensitivity &a, const Sensitivity &b);
    /// γ_bc of delta and vega, before any scenario.
    Real cross_bucket_correlation(const RuleSet &rules, RiskClass risk_class, const std::string &b,
                                  const std::string &c);

} // namespace quantModeling::frtb

#endif // QM_RISK_REGULATORY_FRTB_SBM_HPP
