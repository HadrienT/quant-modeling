#ifndef QM_RISK_REGULATORY_FRTB_SBM_RULES_HPP
#define QM_RISK_REGULATORY_FRTB_SBM_RULES_HPP

#include "quantModeling/core/types.hpp"

#include <array>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

/**
 * @file frtb_sbm_rules.hpp
 * @brief The parameters of the FRTB standardised approach, as data: one
 *        RuleSet per text
 *        (blueprint/wp/37-frtb-sa.md).
 *
 * The aggregation (frtb_sbm.hpp) is the same in every jurisdiction; what
 * differs is the buckets, the risk weights, the correlations and a few
 * readings. They all live here, so that a UK or a US rule set is a function
 * returning a RuleSet, with no change to the engine.
 *
 * Sources: Basel framework, MAR21 (version in force from 2023-01-01, published
 * 2026-03-23); Regulation (EU) No 575/2013 (CRR), consolidated 2026-06-26,
 * Articles 325c to 325ay; Delegated Regulation (EU) 2022/2058, Annexes I and
 * II; Delegated Regulation (EU) 2026/1221. For the default risk and the
 * residual risks: MAR22 and MAR23 (in force from 2023-01-01); CRR Articles
 * 325u to 325y; Delegated Regulations (EU) 2022/2257 and 2022/2328. Every figure is quoted with its
 * paragraph where it is set (frtb_sbm_rules.cpp).
 */

namespace quantModeling::frtb
{

    /// The risk classes of MAR21.1(1) this lot covers. The two securitisation
    /// classes are refused by name (risk_class_from_name).
    enum class RiskClass
    {
        Girr,                 ///< General interest rate risk.
        CsrNonSecuritisation, ///< Credit spread risk, non-securitisations.
        Equity,
        Commodity,
        Fx,
    };
    inline constexpr std::size_t risk_class_count = 5;
    inline constexpr std::array<RiskClass, risk_class_count> risk_classes{
        RiskClass::Girr, RiskClass::CsrNonSecuritisation, RiskClass::Equity, RiskClass::Commodity, RiskClass::Fx};

    /// "GIRR", "CSR_NON_SEC", "EQUITY", "COMMODITY", "FX".
    const char *name(RiskClass risk_class);
    /// @throws InvalidInput on an unknown name; for a securitisation class,
    ///         the default risk charge or the residual risk add-on, the
    ///         message says that it is outside the sensitivities-based method
    ///         implemented here.
    RiskClass risk_class_from_name(const std::string &name);

    struct GirrRules
    {
        std::vector<Time> tenors;
        std::vector<Real> risk_weights; ///< One per tenor.
        Real flat_risk_weight = 0.0;    ///< Inflation and cross-currency basis.
        /// Currencies whose weights are divided by sqrt(2); the reporting
        /// currency is always one of them.
        std::set<std::string> liquid_currencies;
        Real theta = 0.0;             ///< Decay of the tenor correlation.
        Real correlation_floor = 0.0; ///< Its floor.
        /// Basel sets the tenor correlations by a table printed to 0.1 %
        /// (MAR21.46); the CRR by the formula itself (Art. 325af(2)).
        bool tenor_correlation_rounded_to_table = false;
        Real curve_correlation = 0.0;     ///< Two curves of one currency.
        Real inflation_correlation = 0.0; ///< Inflation against the yield curve.
        Real basis_correlation = 0.0;     ///< Cross-currency basis against anything.
        /// Whether all inflation curves of a currency net to one factor.
        bool one_inflation_factor = false;
        Real cross_bucket = 0.0;
    };

    enum class CreditQuality
    {
        InvestmentGrade,
        HighYieldOrNotRated,
        None, ///< Not a differentiating consideration for the bucket.
    };

    struct CsrBucket
    {
        std::string id;
        Real risk_weight = 0.0;
        /// Weight of a covered bond of the best quality, where the bucket has
        /// one (equal to risk_weight elsewhere).
        Real best_quality_risk_weight = 0.0;
        std::size_t sector = 0; ///< Row of CsrRules::sector_correlations.
        CreditQuality quality = CreditQuality::None;
        Real name_correlation = 0.0; ///< Between two issuers of the bucket.
        bool other_sector = false;   ///< Aggregated by the sum of absolute values.
    };

    struct CsrRules
    {
        std::vector<Time> tenors;
        std::vector<CsrBucket> buckets;
        std::vector<std::vector<Real>> sector_correlations;
        Real tenor_correlation = 0.0;
        Real basis_correlation = 0.0;
        /// Factor of the cross-bucket correlation when two buckets have
        /// different credit qualities (never applied with a None bucket).
        Real rating_correlation = 0.0;
    };

    struct EquityBucket
    {
        std::string id;
        Real spot_risk_weight = 0.0;
        Real repo_risk_weight = 0.0;
        Real vega_risk_weight = 0.0;
        Real name_correlation = 0.0;
        bool index = false;
        bool other_sector = false;
    };

    struct EquityRules
    {
        std::vector<EquityBucket> buckets;
        Real spot_repo_correlation = 0.0;
        Real cross_bucket = 0.0;           ///< Two sector buckets.
        Real cross_index_buckets = 0.0;    ///< Two index buckets.
        Real cross_index_and_sector = 0.0; ///< An index and a sector bucket.
    };

    struct CommodityBucket
    {
        std::string id;
        Real risk_weight = 0.0;
        Real name_correlation = 0.0;
        Real tenor_correlation = 0.0;
        bool other = false; ///< No correlation with the other buckets.
    };

    struct CommodityRules
    {
        std::vector<Time> tenors;
        std::vector<CommodityBucket> buckets;
        Real location_correlation = 0.0;
        Real cross_bucket = 0.0;
    };

    struct FxRules
    {
        Real risk_weight = 0.0;
        /// Any pair of these currencies has its weight divided by sqrt(2).
        std::set<std::string> liquid_currencies;
        /// Further such pairs, each in alphabetical order.
        std::set<std::pair<std::string, std::string>> liquid_pairs;
        Real cross_bucket = 0.0;
        /// Divisor of the CVR of an instrument that does not reference the
        /// reporting currency.
        Real curvature_scalar = 1.0;
    };

    struct VegaRules
    {
        std::vector<Time> tenors; ///< Option maturities and residual maturities.
        Real alpha = 0.0;         ///< Decay of the maturity correlation.
        Real risk_weight = 0.0;   ///< Every class but equity (EquityBucket).
        /// Two readings of the correlation of the vega of inflation, or of the
        /// cross-currency basis, with another GIRR vega. True: the option
        /// maturities times the delta correlation of the two factors (40 % and
        /// 0 %), as MAR21.94 has it for the other classes. It is the practice
        /// of most banks of the EBA's 2025 exercise, chosen as such by the
        /// maintainer, not the text. False, the letter of MAR21.93 and
        /// Art. 325ay(1): the option maturities alone (WP 37 §5, reading 3).
        bool girr_delta_correlation = true;
    };

    /// The exchange rate mechanism of the EU, which has rules of its own
    /// against the euro (Art. 325av(2) and (3), 325ag(2), 325bd(5a)). Empty
    /// in the other texts.
    struct Erm2Rules
    {
        /// Currency to its agreed fluctuation band (0.15 is the standard one).
        std::map<std::string, Real> bands;
        Real standard_band = 0.15;
        Real standard_risk_weight = 0.0; ///< Against the euro, standard band.
        Real cross_bucket = 0.0;         ///< GIRR, narrow band against the euro.
    };

    /// Default risk of non-securitisations (frtb_drc.hpp).
    struct DefaultRules
    {
        /// By seniority: covered bond, senior, non-senior, equity.
        std::array<Real, 4> loss_given_default{};
        std::map<std::string, Real> risk_weights; ///< By credit quality category.
        Time maturity_floor = 0.25;
        /// Whether the floor also holds for an exposure that another one of the
        /// obligor can offset. Said by Basel. Art. 325x(3) CRR opens with "where
        /// no offsetting is possible", but EBA Q&A 2024_7129 (final, 13
        /// September 2024) answers "regardless of whether offsetting is
        /// possible or not".
        bool floor_when_offsetting = true;
        /// The two maturity choices of Art. 495q.
        bool equity_maturity_choices = false;
    };

    /// Residual risk add-on (frtb_rrao.hpp).
    struct ResidualRules
    {
        Real exotic_weight = 0.0;
        Real other_weight = 0.0;
        /// Listing or central clearing also exempts an exotic underlying.
        bool listing_exempts_exotic = false;
        bool temporary_relief = false; ///< Art. 495p.
    };

    struct RuleSet
    {
        std::string name;
        /// First and last day of a temporary text, ISO 8601; empty for the
        /// others. Information: capital() takes no date and does not check it.
        std::string applies_from, applies_to;
        GirrRules girr;
        CsrRules csr;
        EquityRules equity;
        CommodityRules commodity;
        FxRules fx;
        VegaRules vega;
        Erm2Rules erm2;
        DefaultRules default_risk;
        ResidualRules residual_risk;
        /// Factor of the final requirement of the sensitivities-based method.
        Real multiplier = 1.0;
    };

    /// Basel framework, MAR21.
    const RuleSet &basel_mar21();
    /// Regulation (EU) No 575/2013, Articles 325c to 325ay.
    const RuleSet &eu_crr();
    /// The same with the temporary relief of Delegated Regulation (EU)
    /// 2026/1221, from 2027-01-01 to 2029-12-31: the 0.9 multiplier of
    /// Art. 495s(1) and the EU ETS tenor correlation of Art. 495r.
    const RuleSet &eu_crr_relief_2026();
    /// "BASEL", "EU" or "EU_RELIEF".
    /// @throws InvalidInput on another name.
    const RuleSet &rule_set(const std::string &name);

} // namespace quantModeling::frtb

#endif // QM_RISK_REGULATORY_FRTB_SBM_RULES_HPP
