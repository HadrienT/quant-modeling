#ifndef QM_RISK_REGULATORY_FRTB_LOOK_THROUGH_HPP
#define QM_RISK_REGULATORY_FRTB_LOOK_THROUGH_HPP

#include "quantModeling/risk/regulatory/frtb_drc.hpp"
#include "quantModeling/risk/regulatory/frtb_sbm.hpp"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

/**
 * @file frtb_look_through.hpp
 * @brief Indices and funds in the FRTB standardised approach: as their
 *        constituents, or as one name (Basel MAR21.31 to 21.38, 22.5, 22.8; CRR
 *        and UK Art. 325i, 325j; US § .205(d) and (e))
 *        (blueprint/wp/37-frtb-sa.md §14).
 *
 * An index is looked through: the bank holds its constituents, which net with
 * the same names held alone. For delta and curvature, a large and diversified
 * index may instead be one name, in the bucket of a sector when most of it is
 * there, or in an index bucket; for vega that is open to any index. Whichever is
 * chosen holds for delta and curvature together and through time (MAR21.32,
 * 21.34(3); Art. 325i(4), (5)): the caller's.
 *
 * Nothing is priced here. Where the value is not linear in the index, the
 * revaluation is a function of the caller's.
 */

namespace quantModeling::frtb
{

    struct IndexConstituent
    {
        std::string name;
        Real weight = 0.0;  ///< Share of the index.
        std::string bucket; ///< In the risk class of the index and the rule set.
        /// Equity: large market capitalisation and advanced economy. Credit:
        /// investment grade.
        bool upper_quality = false;
        // For the default risk only, as in DefaultExposure.
        DefaultBucket default_bucket = DefaultBucket::Corporate;
        std::string quality;
        bool zero_weight = false;
        Seniority seniority = Seniority::Senior; ///< Of a credit index; a share is EQUITY.
    };

    struct Index
    {
        std::string name;
        /// Equity, CsrNonSecuritisation, or CsrSecuritisationCtp for an index of
        /// the correlation trading portfolio.
        RiskClass risk_class = RiskClass::Equity;
        std::vector<IndexConstituent> constituents; ///< Weights that add up to 1.
        bool listed = false;                        ///< Listed, widely recognised and accepted.
        /// Of all the constituents, in the currency of the threshold:
        /// LookThroughRules::capitalisation_currency.
        Real capitalisation = 0.0;
    };

    /**
     * @brief Why the index cannot be one name for delta and curvature, or an
     *        empty string if it can (MAR21.31; Art. 325i(2), (3)).
     *
     * An index of the correlation trading portfolio is always one name
     * (MAR21.34(2), Art. 325i(1)(a)), except by the choice of Art. 495t. In the US
     * the choice has no condition (§ .205(d)(1)(i)).
     *
     * "The largest 10 % of constituents" is a tenth of their number, rounded up:
     * said by Art. 325i(3)(d), and read so for MAR21.31(4).
     */
    std::string single_name_refusal(const RuleSet &rules, const Index &index);

    /// The bucket of the index taken as one name (MAR21.33, 21.38, 21.34 FAQ1;
    /// Art. 325i(1)(c), (2); US § .205(d)(1)(i)(B)).
    std::string index_bucket(const RuleSet &rules, const Index &index);

    /**
     * @brief A delta sensitivity to the index, shared between its constituents
     *        by their weights.
     *
     * Exact for an equity index, whose return is the weighted sum of theirs. For
     * a credit index it takes one duration for all: give the sensitivities by
     * name instead if they differ much.
     *
     * @throws InvalidInput for a vega: the volatility of an index is not a sum
     *         of those of its constituents.
     */
    std::vector<Sensitivity> look_through(const RuleSet &rules, const Index &index, const Sensitivity &to_index);

    /// The value of a position after a move of the index: relative for equity, of
    /// its spread for credit.
    using IndexRevalue = std::function<Real(Real move)>;
    /// The curvature losses of a position, constituent by constituent: each moves
    /// alone by the risk weight of its bucket, and the index by its share of that.
    /// `delta`: the sensitivity to the index, summed over the tenors.
    std::vector<CurvatureExposure> look_through_curvature(const RuleSet &rules, const Index &index, Real value,
                                                          Real delta, const IndexRevalue &revalue);

    /// The value of a position when one constituent alone defaults and loses
    /// this share of its value.
    using DefaultRevalue = std::function<Real(const IndexConstituent &constituent, Real loss)>;
    /**
     * @brief The jumps-to-default of a position, constituent by constituent: its
     *        value less that when this one alone defaults, with no recovery
     *        (MAR22.5 FAQ1, Art. 325ac(1)(a) in the correlation trading portfolio;
     *        read so for Art. 325v(3)), or with its own loss given default in the
     *        US (§ .205(d)(3)(i)).
     */
    std::vector<DefaultExposure> look_through_default(const RuleSet &rules, const Index &index, Real value,
                                                      Time maturity, const DefaultRevalue &revalue);

    /// How a position in a fund may be charged.
    enum class FundTreatment
    {
        LookThrough, ///< Its positions, for the bank's share and with the fund's leverage.
        /// The positions that are seen, and the rest as OtherSectorEquity
        /// (Art. 495o(1), UK Art. 325j(1)(a)) or, in the US, as any of the
        /// treatments of a fund not looked through.
        PartialLookThrough,
        TrackedIndex,      ///< The index, see single_name_refusal().
        MandatePortfolio,  ///< The costliest portfolio the mandate allows, with the supervisor's approval; alone.
        ThirdPartyWeight,  ///< UK Art. 325j(1)(b)(iii).
        OtherSectorEquity, ///< One share: fund_as_equity().
        BankingBook,       ///< None of these: MAR21.37, Art. 104(8), UK Art. 325j(1)(c).
    };
    const char *name(FundTreatment treatment);

    struct FundFacts
    {
        Real visible_share = 0.0; ///< Of the value of the fund, the part whose positions are known.
        bool tracks_index = false;
        /// Difference of annual return with the index over twelve months, fees
        /// left out.
        Real tracking_difference = 0.0;
        bool mandate_known = false; ///< US: or the latest quarterly disclosure of its holdings (§ .205(e)(3)(ii)(B)).
        bool daily_quotes = false;
    };
    /// The treatments the text opens, in the order of FundTreatment
    /// (MAR21.35 to 21.37; Art. 325j with 104(8) and 495o; US § .205(e)).
    std::vector<FundTreatment> fund_treatments(const RuleSet &rules, const FundFacts &fund);

    /// A fund as one share of the "other sector" bucket.
    struct FundAsEquity
    {
        Sensitivity delta;        ///< Bucket 11.
        DefaultExposure exposure; ///< Unrated; sub-speculative in the US.
        /// To be charged in calls of their own: no offset nor diversification
        /// with the other positions (Art. 325j(1a)(b); MAR22.8).
        bool sensitivities_apart = false;
        bool default_apart = false;
    };
    FundAsEquity fund_as_equity(const RuleSet &rules, const std::string &fund, Real value);

    /**
     * @brief The default risk weight of a fund taken as one share whose mandate
     *        allows mostly high yield or distressed names (MAR22.8).
     *
     * @param limits The largest share of the fund by quality: "DEFAULTED", "CCC",
     *        "B", "BB". The fund is filled in that order, and the rest of it is
     *        unrated.
     * @throws InvalidInput under the other texts, which keep the weight as it is.
     */
    Real fund_default_weight(const RuleSet &rules, const std::map<std::string, Real> &limits);

} // namespace quantModeling::frtb

#endif // QM_RISK_REGULATORY_FRTB_LOOK_THROUGH_HPP
