#ifndef QM_RISK_REGULATORY_FRTB_DRC_HPP
#define QM_RISK_REGULATORY_FRTB_DRC_HPP

#include "quantModeling/risk/regulatory/frtb_sbm_rules.hpp"

#include <array>
#include <limits>
#include <string>
#include <vector>

/**
 * @file frtb_drc.hpp
 * @brief The default risk charge of the FRTB standardised approach for
 *        non-securitisations (Basel MAR22.9 to 22.26; CRR Art. 325v to 325y),
 *        from the values of the positions (blueprint/wp/37-frtb-sa.md, lot 3).
 *
 * Exposure by exposure, the gross jump-to-default is the loss (positive) or the
 * gain (negative) on the default of the obligor beyond what the value already
 * holds: LGD x notional + P&L (+ adjustment), floored at 0 for a long exposure
 * and capped at 0 for a short one. It is scaled by the maturity below a year.
 * Within an obligor a short offsets a long of the same or a higher seniority.
 * Then, in each of the three buckets,
 *
 *   HBR   = Σ long / (Σ long + Σ |short|),            not risk-weighted,
 *   DRC_b = max(Σ RW long - HBR Σ RW |short|, 0),
 *
 * and the buckets add up.
 *
 * It prices nothing: the values, before and after the default, are the
 * caller's. Securitisations, in the correlation trading portfolio or not, are
 * refused: their weights come from the banking book's securitisation framework
 * (MAR22.34, Art. 325aa(1)), which the library does not have. An index or a fund
 * enters by its constituents (MAR22.5, Art. 325v(3)); the split is the
 * caller's.
 *
 * The caller also has to:
 *  - name as obligor the legal entity that issued the instrument or that it
 *    refers to, never the group (EBA Q&A 2024_7230);
 *  - for a guaranteed bond, name the guarantor only if the guarantee meets the
 *    requirements for credit risk mitigation (MAR22.19(2));
 *  - leave out both legs of a derivative and the share or bond that hedges it
 *    when they can be closed out together at the first expiry with no exposure
 *    left: their net jump is zero (Art. 325x(5), MAR22.18 FAQ);
 *  - charge a fund that is not looked through as an unrated share in a call of
 *    its own: it neither offsets nor diversifies (MAR22.8).
 */

namespace quantModeling::frtb
{

    enum class DefaultBucket
    {
        Corporate,
        Sovereign,
        LocalGovernment,
    };
    inline constexpr std::array<DefaultBucket, 3> default_buckets{DefaultBucket::Corporate, DefaultBucket::Sovereign,
                                                                  DefaultBucket::LocalGovernment};
    /// "CORPORATE", "SOVEREIGN", "LOCAL_GOVERNMENT".
    const char *name(DefaultBucket bucket);
    /// @throws InvalidInput on an unknown name; for a securitisation, the
    ///         message says why it is not covered.
    DefaultBucket default_bucket_from_name(const std::string &name);

    /// From the most senior to the least.
    enum class Seniority
    {
        CoveredBond,
        Senior,
        NonSenior,
        Equity,
    };
    inline constexpr std::size_t seniority_count = 4;

    enum class DefaultInstrument
    {
        Bond,             ///< `notional`: the face value.
        Cds,              ///< `notional`: positive when protection is sold.
        Equity,           ///< A share: its value is its notional.
        EquityDerivative, ///< `value_at_zero`: its value if the share is worth 0.
        DebtDerivative,   ///< `value_at_zero`, `value_at_recovery`: if the debt recovers 0, and 1 - LGD.
        Unlinked,         ///< Pay-off not linked to a recovery; `value_at_zero`: in default.
    };

    struct DefaultExposure
    {
        static constexpr Real absent = std::numeric_limits<Real>::quiet_NaN();

        std::string obligor;
        DefaultBucket bucket = DefaultBucket::Corporate;
        /// A category of DefaultRules::risk_weights: "AAA" to "CCC" under
        /// Basel, "CQS1" to "CQS6" under the CRR, "UNRATED", "DEFAULTED".
        std::string quality;
        /// The 0 % weight of the credit risk rules applies: MAR22.7, at
        /// national discretion; Art. 325y(2).
        bool zero_weight = false;
        Seniority seniority = Seniority::Senior;
        DefaultInstrument instrument = DefaultInstrument::Bond;
        /// Market value of the position for the bank, signed.
        Real value = 0.0;
        /// Bond and CDS, signed. A field without a meaning for the instrument
        /// is refused when it is set, as a missing one is.
        Real notional = absent;
        Real value_at_zero = absent;
        Real value_at_recovery = absent;
        /// Years; of the derivative, not of its underlying (MAR22.17,
        /// Art. 325x(4)). None for a share.
        Time maturity = absent;
        /// Share only, with DefaultOptions::shares_follow_hedged: the maturity
        /// of the derivative it hedges (Art. 495q(a)).
        Time hedged_maturity = absent;
    };

    /// The choices the texts leave to the bank.
    struct DefaultOptions
    {
        /// Maturity of a share: a year or more, or three months (MAR22.16, Art. 325x(4)).
        bool shares_at_three_months = false;
        /// Art. 495q(b), refused under the other texts.
        bool equity_derivatives_at_three_months = false;
    };

    struct DefaultBucketCharge
    {
        Real net_long = 0.0;  ///< Σ net long JTD, not risk-weighted.
        Real net_short = 0.0; ///< Σ |net short JTD|.
        Real hedge_benefit_ratio = 0.0;
        Real requirement = 0.0;
    };

    struct DefaultCharge
    {
        std::array<DefaultBucketCharge, 3> buckets; ///< In the order of default_buckets.
        Real requirement = 0.0;
        const DefaultBucketCharge &of(DefaultBucket b) const { return buckets[static_cast<std::size_t>(b)]; }
    };

    /// Loss given default (MAR22.12, Art. 325w(3) and (6)).
    Real loss_given_default(const RuleSet &rules, Seniority seniority);
    /// Gross jump-to-default before the scaling by the maturity: positive when
    /// the default costs, negative when it gains.
    Real gross_jump_to_default(const RuleSet &rules, const DefaultExposure &exposure);

    /**
     * @brief Default risk charge of the non-securitisations of a portfolio.
     * @throws InvalidInput on an unknown quality, a seniority the instrument
     *         cannot have, a field missing or without a meaning, an obligor in
     *         two buckets, a choice the text does not offer, or an amount that
     *         is not finite.
     */
    DefaultCharge default_charge(const RuleSet &rules, const std::vector<DefaultExposure> &exposures,
                                 const DefaultOptions &options = {});

} // namespace quantModeling::frtb

#endif // QM_RISK_REGULATORY_FRTB_DRC_HPP
