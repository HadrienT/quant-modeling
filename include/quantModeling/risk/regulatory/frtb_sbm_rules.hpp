#ifndef QM_RISK_REGULATORY_FRTB_SBM_RULES_HPP
#define QM_RISK_REGULATORY_FRTB_SBM_RULES_HPP

#include "quantModeling/core/types.hpp"

#include <array>
#include <cstddef>
#include <map>
#include <optional>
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
 * readings. They all live here: Basel, the EU, the UK and the US are each a
 * function returning a RuleSet, and the engine branches on no jurisdiction.
 *
 * Sources: Basel framework, MAR21 (version in force from 2023-01-01, published
 * 2026-03-23); Regulation (EU) No 575/2013 (CRR), consolidated 2026-06-26,
 * Articles 325c to 325ay; Delegated Regulation (EU) 2022/2058, Annexes I and
 * II; Delegated Regulation (EU) 2026/1221. For the default risk and the
 * residual risks: MAR22 and MAR23 (in force from 2023-01-01); CRR Articles
 * 325u to 325y; Delegated Regulations (EU) 2022/2257 and 2022/2328. UK: PRA Rulebook,
 * CRR Firms: (CRR) Instrument 2026, PRA2026/1 (PS1/26, appendix 1, 14 January
 * 2026), Market Risk: Advanced Standardised Approach (CRR) Part. US: final rule
 * of the OCC, the Federal Reserve and the FDIC of 10 December 2026 (OCC Bulletin
 * 2026-63), common rule sections .202 and .206 to .211. Every figure is quoted
 * with its paragraph where it is set (frtb_sbm_rules.cpp).
 *
 * Securitisations: Basel CRE40 to CRE44; CRR Articles 254 to 269; UK:
 * Securitisation (CRR) Part of the PRA Rulebook as of 1 January 2027; US
 * §§ .130 to .133.
 */

namespace quantModeling::frtb
{

    /// The risk classes of MAR21.1(1), Art. 325d(1), US § .206(a)(1).
    enum class RiskClass
    {
        Girr,                 ///< General interest rate risk.
        CsrNonSecuritisation, ///< Credit spread risk, non-securitisations.
        Equity,
        Commodity,
        Fx,
        CsrSecuritisationNonCtp, ///< Credit spread risk of tranches outside the correlation trading portfolio.
        CsrSecuritisationCtp,    ///< Credit spread risk of the names under the correlation trading portfolio.
    };
    inline constexpr std::size_t risk_class_count = 7;
    inline constexpr std::array<RiskClass, risk_class_count> risk_classes{
        RiskClass::Girr, RiskClass::CsrNonSecuritisation, RiskClass::Equity, RiskClass::Commodity, RiskClass::Fx,
        RiskClass::CsrSecuritisationNonCtp, RiskClass::CsrSecuritisationCtp};

    /// "GIRR", "CSR_NON_SEC", "EQUITY", "COMMODITY", "FX", "CSR_SEC_NON_CTP",
    /// "CSR_SEC_CTP".
    const char *name(RiskClass risk_class);
    /// @throws InvalidInput on an unknown name; for the default risk charge or
    ///         the residual risk add-on, the message says that it is outside
    ///         the sensitivities-based method.
    RiskClass risk_class_from_name(const std::string &name);

    struct GirrRules
    {
        std::vector<Time> tenors;
        std::vector<Real> risk_weights; ///< One per tenor.
        Real flat_risk_weight = 0.0;    ///< Inflation and cross-currency basis.
        /// Currencies whose weights are divided by sqrt(2).
        std::set<std::string> liquid_currencies;
        /// Whether the reporting currency is one of them whatever it is. Not in
        /// the US, whose list is closed (§ .209(b)(1)(iv)).
        bool reporting_currency_is_liquid = true;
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
        /// Curvature correlation of two curves of one currency, used as it is
        /// (not squared), where the text makes each curve a factor. Empty: one
        /// factor per currency, all its curves moving together.
        std::optional<Real> curvature_curve_correlation;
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
        Real name_correlation = 0.0; ///< Between two issuers of the bucket, or two tranches.
        bool other_sector = false;   ///< Aggregated by the sum of absolute values.
    };

    /// One of the three credit spread classes.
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
        /// The charge of the "other sector" bucket is added to that of the
        /// others (MAR21.71, Art. 325ao(2)), instead of entering the root with
        /// no correlation.
        bool other_sector_added = false;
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
        /// The text itself says so (US, § .209(c)(3)(ii)(A)): not an option.
        bool girr_delta_correlation_prescribed = false;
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

    /// The buckets of the default risk charge, over all the texts: each has
    /// the ones of DefaultRules::risk_weights.
    enum class DefaultBucket
    {
        Corporate,
        Sovereign,       ///< US: non-US sovereigns; the US is out of the charge.
        LocalGovernment, ///< Local governments and municipalities.
        PseGse,          ///< US: public sector entities, and senior debt of government-sponsored enterprises.
        Defaulted,       ///< US: defaulted positions, whoever the obligor is.
    };
    inline constexpr std::array<DefaultBucket, 5> default_buckets{
        DefaultBucket::Corporate, DefaultBucket::Sovereign, DefaultBucket::LocalGovernment, DefaultBucket::PseGse,
        DefaultBucket::Defaulted};

    /// Senior debt whose loss given default the US text sets apart.
    enum class IssuerClass
    {
        Ordinary,
        UsPse,         ///< Public sector entity of the United States or of a state.
        GseGuaranteed, ///< Debt of a GSE that GSEs guarantee.
    };

    /// Default risk of non-securitisations (frtb_drc.hpp).
    struct DefaultRules
    {
        /// By seniority: covered bond, senior, non-senior, equity.
        std::array<Real, 4> loss_given_default{};
        /// Of the issuer classes the text sets apart; a class that is not here
        /// is refused.
        std::map<IssuerClass, Real> issuer_loss_given_default;
        /// Of a position already defaulted, whatever its seniority or issuer;
        /// empty where the text says nothing of it.
        std::optional<Real> defaulted_loss_given_default;
        /// By bucket, then by credit quality category. A bucket that is not
        /// here does not exist in the text.
        std::map<DefaultBucket, std::map<std::string, Real>> risk_weights;
        /// The 0 % weight is for sovereigns only.
        bool zero_weight_for_sovereigns_only = false;
        Time maturity_floor = 0.25;
        /// Whether the floor also holds for an exposure that another one of the
        /// obligor can offset. Said by Basel. Art. 325x(3) CRR opens with "where
        /// no offsetting is possible", but EBA Q&A 2024_7129 (final, 13
        /// September 2024) answers "regardless of whether offsetting is
        /// possible or not".
        bool floor_when_offsetting = true;
        /// A share may take the maturity of the derivative it hedges
        /// (Art. 495q(a); US § .210(a)(2)(iii)(A)(1)).
        bool shares_may_follow_hedged = false;
        /// So may a bond that can be delivered into it (US § .210(a)(2)(iii)(A)(2)).
        bool bonds_may_follow_hedged = false;
        /// An equity derivative may be put at three months (Art. 495q(b); UK
        /// Art. 325x(4)).
        bool equity_derivatives_may_be_at_floor = false;
    };

    /// Residual risk add-on (frtb_rrao.hpp).
    struct ResidualRules
    {
        Real exotic_weight = 0.0;
        Real other_weight = 0.0;
        /// Listing or central clearing also exempts an exotic underlying.
        bool listing_exempts_exotic = false;
        bool temporary_relief = false; ///< Art. 495p.
        /// Options without path-dependent pay-offs, or with two underlyings or
        /// fewer, bear no other residual risk (US § .211(b)(1)(iii)).
        bool simple_options_exempt = false;
    };

    /// Risk weights of the banking book's securitisation framework, for a
    /// tranche of one year, and what the default risk of securitisations adds to
    /// them (frtb_securitisation.hpp).
    struct SecuritisationRules
    {
        // Standardised approach (SEC-SA).
        Real sa_p = 0.0; ///< Supervisory parameter p.
        /// Of a simple, transparent and comparable (Basel) or standardised (EU,
        /// UK) securitisation; empty where the text sets none apart.
        std::optional<Real> sa_simple_p;
        Real sa_resecuritisation_p = 0.0;
        /// The other assets of a pool of securitisations may be delinquent (US);
        /// the other texts set W to 0.
        bool resecuritisation_delinquency = false;
        /// The bank may take p from the pool, by the formula of the internal
        /// ratings-based approach, between these two bounds (UK).
        std::optional<std::pair<Real, Real>> sa_formula_bounds, sa_simple_formula_bounds;
        /// Share of the pool whose delinquency status may be unknown, above
        /// which the weight is 1250 %; empty where the text says nothing of it.
        std::optional<Real> unknown_delinquency_limit;

        Real floor = 0.0;
        Real simple_senior_floor = 0.0;
        Real resecuritisation_floor = 0.0;

        /// Internal ratings-based approach (SEC-IRBA): A, B, C, D, E of p. In
        /// order: wholesale senior granular, senior not granular, junior
        /// granular, junior not granular, retail senior, retail junior.
        /// Empty where the text has no such approach.
        std::vector<std::array<Real, 5>> p_coefficients;
        Real irba_p_floor = 0.0;
        Real granular_from = 0.0; ///< Effective number of exposures.

        /// External ratings-based approach (SEC-ERBA), one-year column: senior,
        /// junior, simple senior, simple junior, by rating. Empty where the
        /// text has no such approach.
        std::map<std::string, std::array<Real, 4>> ratings;
        /// Short-term ratings: ordinary, simple.
        std::map<std::string, std::array<Real, 2>> short_ratings;

        /// The average weight of the pool caps that of a senior tranche, itself
        /// not under this.
        Real senior_cap_floor = 0.0;

        // Default risk of the correlation trading portfolio.
        /// The charge of a bucket is floored at 0 before the sum (UK).
        bool ctp_bucket_floored = false;
        /// A product without tranches is also multiplied by its loss given
        /// default (US).
        bool ctp_loss_given_default = false;
    };

    /// Look-through of indices and funds (frtb_look_through.hpp).
    struct LookThroughRules
    {
        /// An index may be one sensitivity only if it passes the tests below. In
        /// the US it is a choice without a condition.
        bool index_conditions = true;
        std::size_t minimum_constituents = 0;
        Real largest_constituent = 0.0; ///< Largest share allowed.
        Real largest_tenth = 0.0;       ///< Largest share of a tenth of the constituents.
        bool largest_tenth_inclusive = false;
        Real minimum_capitalisation = 0.0;
        std::string capitalisation_currency;
        /// Share of one sector that puts an index in the bucket of this sector.
        Real sector_share = 0.75;
        bool sector_share_inclusive = false;     ///< "At least", not "more than".
        bool ctp_sector_share_inclusive = false; ///< The same for an index of the correlation trading portfolio.
        /// Share of large, advanced (equity) or investment grade (credit)
        /// constituents for the first of the two index buckets.
        Real equity_quality_share = 0.75; ///< "At least".
        Real credit_quality_share = 0.75;
        bool credit_quality_inclusive = true; ///< "At least", not "a majority".
        std::string equity_index_buckets[2];
        std::string credit_index_buckets[2];
        /// An index of the correlation trading portfolio may be looked through.
        bool ctp_may_look_through = false;
        /// In a default, each constituent loses its own loss given default (US)
        /// and not all of its value.
        bool default_at_loss_given_default = false;

        /// Share of a fund, by value, that must be seen to look through it. The
        /// part not seen is then a share of its own.
        Real fund_visible_share = 1.0;
        /// The part of a fund that is seen may be looked through, and does not
        /// have to be.
        bool fund_partial_is_choice = false;
        /// A fund may be its index even if it can be looked through.
        bool fund_index_is_choice = true;
        /// Largest difference of return with the index a fund tracks; empty
        /// where the text gives no figure.
        std::optional<Real> tracking_difference;
        bool fund_needs_daily_quotes = true; ///< And the mandate, when it is not looked through.
        bool fund_third_party_weight = false;
        std::string fund_quality;              ///< Default risk of a fund taken as one share.
        bool fund_sensitivities_apart = false; ///< No offset with the rest of the portfolio.
        bool fund_default_apart = false;
        /// The mandate can raise the default risk weight (MAR22.8).
        bool fund_weight_from_mandate = false;
    };

    struct RuleSet
    {
        std::string name;
        /// First day of a text that is not in force yet, last day of a
        /// temporary one, ISO 8601; empty for the others. Information:
        /// capital() takes no date and does not check it.
        std::string applies_from, applies_to;
        GirrRules girr;
        CsrRules csr;
        CsrRules csr_non_ctp; ///< Tranches outside the correlation trading portfolio.
        CsrRules csr_ctp;     ///< The correlation trading portfolio.
        EquityRules equity;
        CommodityRules commodity;
        FxRules fx;
        VegaRules vega;
        Erm2Rules erm2;
        DefaultRules default_risk;
        ResidualRules residual_risk;
        SecuritisationRules securitisation;
        LookThroughRules look_through;
        /// Factor of the final requirement of the sensitivities-based method.
        Real multiplier = 1.0;
    };

    /// The rules of one of the three credit spread classes.
    /// @throws InvalidInput for another class.
    const CsrRules &credit_rules(const RuleSet &rules, RiskClass risk_class);

    /// Basel framework, MAR21.
    const RuleSet &basel_mar21();
    /// Regulation (EU) No 575/2013, Articles 325c to 325ay.
    const RuleSet &eu_crr();
    /// The same with the temporary relief of Delegated Regulation (EU)
    /// 2026/1221, from 2027-01-01 to 2029-12-31: the 0.9 multiplier of
    /// Art. 495s(1) and the EU ETS tenor correlation of Art. 495r.
    const RuleSet &eu_crr_relief_2026();
    /// United Kingdom: PRA2026/1, in force from 2027-01-01.
    const RuleSet &uk_pra_2027();
    /// United States: final rule of 10 December 2026, effective 2028-01-01. It
    /// covers the sensitivities, default risk and residual risk of §§ .206 to
    /// .211, without the add-ons of § .204.
    const RuleSet &us_final_2028();
    /// "BASEL", "EU", "EU_RELIEF", "UK" or "US".
    /// @throws InvalidInput on another name.
    const RuleSet &rule_set(const std::string &name);

} // namespace quantModeling::frtb

#endif // QM_RISK_REGULATORY_FRTB_SBM_RULES_HPP
