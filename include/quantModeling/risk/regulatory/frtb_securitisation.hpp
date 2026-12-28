#ifndef QM_RISK_REGULATORY_FRTB_SECURITISATION_HPP
#define QM_RISK_REGULATORY_FRTB_SECURITISATION_HPP

#include "quantModeling/risk/regulatory/frtb_drc.hpp"

#include <limits>
#include <string>
#include <utility>
#include <vector>

/**
 * @file frtb_securitisation.hpp
 * @brief The default risk of securitisations in the FRTB standardised approach,
 *        outside the correlation trading portfolio (Basel MAR22.27 to 22.35; CRR
 *        and UK Art. 325z, 325aa; US § .210(c)) and inside it (MAR22.36 to
 *        22.45; Art. 325ab to 325ad; US § .210(d)), and the banking book's risk
 *        weights they are charged with (Basel CRE40 to CRE44; CRR and UK Art. 254
 *        to 269; US §§ .132, .133) (blueprint/wp/37-frtb-sa.md §14).
 *
 * The weight of a tranche [A, D] of a pool whose capital charge is K, with
 * a = -1 / (p K), u = D - K and l = max(A - K, 0):
 *
 *   K_SSFA = (e^{a u} - e^{a l}) / (a (u - l)),
 *   RW     = 1250 %                                              if D <= K,
 *          = 12.5 K_SSFA                                         if A >= K,
 *          = 12.5 ((K - A) + (D - K) K_SSFA) / (D - A)           otherwise,
 *
 * not under a floor. The maturity is one year in the internal and external
 * ratings-based approaches: the migrations are in the credit spread risk already
 * (MAR22.34(1), Art. 325aa(2)). The UK does not say it of the standardised
 * approach with p from the pool: SecuritisedPool::maturity.
 *
 * The jump-to-default is the market value, with no loss given default: the
 * weights hold it (MAR22.27, Art. 325z(1)). It is 8 % of the weight that
 * multiplies it.
 *
 * The caller's:
 *  - the approach, by the hierarchy of the text and at the level of the pool
 *    (CRE40.41 to 40.47, Art. 254), and 1250 % where none can be used;
 *  - the points A and D and the capital charge of the pool (CRE40.46, 41.3 to
 *    41.7, 44.2 to 44.15; Art. 255, 256), and a pool of securitisations and other
 *    assets, whose K is an average (CRE41.17, Art. 269(4));
 *  - not here: the internal ratings-based approach for a mixed pool, whose p
 *    rests on K_IRB and formula on K_POOL (CRE40.46, 44.19; Art. 259(3), (7)),
 *    or for a pool of retail and wholesale exposures, whose p is an average
 *    (CRE44.18, Art. 259(2); so too for the UK's p from the pool,
 *    Art. 261(1A));
 *  - an unrated junior tranche not under the next more senior rated one
 *    (CRE41.15);
 *  - the securitisations of non-performing loans (CRE45, Art. 269a, US
 *    § .132(l)), which have weights of their own, and the UK's of one loan
 *    (Art. 260A, 262A);
 *  - decomposing positions that replicate one another (MAR22.30, 22.39,
 *    Art. 325z(3) and (4), 325ac(4)): each is given here as it is left.
 */

namespace quantModeling::frtb
{

    struct Tranche
    {
        Real attachment = 0.0; ///< Share of the pool lost before the tranche is.
        Real detachment = 0.0; ///< Share of the pool lost when nothing is left of it.
        bool senior = false;
        /// Simple, transparent and comparable (CRE40.67) or standardised
        /// (Art. 243).
        bool simple = false;
        bool resecuritisation = false;
    };

    struct SecuritisedPool
    {
        static constexpr Real absent = std::numeric_limits<Real>::quiet_NaN();

        /// Capital charge of the pool as if it had not been securitised, 8 % of
        /// its average weight: K_SA, or K_IRB with the expected losses. In the UK
        /// also K_SAE, without the exposures in default (Art. 261(2)(i)).
        Real capital_charge = 0.0;
        /// Standardised approach: W, the share in default (CRE41.6, 41.7). Of a
        /// pool of securitisations it is 0, but in the US that of its other
        /// assets (§ .133(b)(1)).
        Real delinquent_share = 0.0;
        /// Standardised approach: the share whose status is not known, of which
        /// `capital_charge` and `delinquent_share` are then the complement's.
        Real unknown_share = 0.0;
        /// For p by the formula: effective number of exposures, average loss
        /// given default.
        Real effective_number = absent;
        Real loss_given_default = absent;
        bool retail = false;
        /// UK, for p from the pool only: M_T, between one and five years
        /// (Art. 257). Art. 325aa(2) sets one year for Art. 259 and 263, not 261.
        Time maturity = absent;
    };

    /// Standardised approach, SEC-SA (CRE41; Art. 261, 262, 269; US § .133), as a
    /// fraction: 12.5 is 1250 %. `p_from_pool`: p by the formula, in the UK only.
    /// @throws InvalidInput on points out of order, a share out of [0, 1], or what
    ///         the text does not have.
    Real standardised_tranche_weight(const RuleSet &rules, const Tranche &tranche, const SecuritisedPool &pool,
                                     bool p_from_pool = false);
    /// Internal ratings-based approach, SEC-IRBA (CRE44; Art. 259, 260). Not in the US.
    Real internal_tranche_weight(const RuleSet &rules, const Tranche &tranche, const SecuritisedPool &pool);
    /// External ratings-based approach, SEC-ERBA (CRE42; Art. 263, 264). Not in the
    /// US. `rating`: "AAA" to "B-", "CCC", "BELOW_CCC" under Basel, "CQS1" to
    /// "CQS17", "OTHER" under the CRR and in the UK; short term "A-1" to "A-3" or
    /// "CQS1" to "CQS3", and "OTHER".
    Real external_tranche_weight(const RuleSet &rules, const Tranche &tranche, const std::string &rating,
                                 bool short_term = false);
    /// The average weight of the pool caps that of its senior tranche, even under
    /// the floor (CRE40.50, 40.51; Art. 267); not under 20 % in the US (§ .132(k)).
    Real senior_tranche_cap(const RuleSet &rules, const Tranche &tranche, Real weight, Real pool_average_weight);

    /// The points of an Nth-to-default on a basket (MAR22.38, Art. 325ac(3), US
    /// § .210(d)(1)(ii)).
    std::pair<Real, Real> nth_to_default_points(int n, int names);

    /// "ABCP", "AUTO", "RMBS", "CREDIT_CARDS", "CMBS", "CLO", "CDO_SQUARED", "SME",
    /// "STUDENT_LOANS", "OTHER_RETAIL", "OTHER_WHOLESALE" (MAR22.31(2)(a)).
    const std::vector<std::string> &securitised_asset_classes();
    /// "ASIA", "EUROPE", "NORTH_AMERICA", "OTHER" (MAR22.31(2)(b)).
    const std::vector<std::string> &securitised_regions();

    struct SecuritisationExposure
    {
        std::string pool;    ///< Two pools do not offset, nor two tranches of a pool.
        std::string tranche; ///< One name for the exposures that differ by the maturity only.
        /// "CORPORATE", with no region, or an asset class, with one.
        std::string asset_class;
        std::string region;
        /// Market value, positive when a default in the pool costs. Of a tranche
        /// held by a derivative, that of the tranche it transfers and not of the
        /// contract, which is about zero on the first day (WP 37 §14, reading 3).
        Real value = 0.0;
        Time maturity = DefaultExposure::absent;
        Real risk_weight = DefaultExposure::absent; ///< Of the banking book, 12.5 for 1250 %.
    };

    struct SecuritisationBucketCharge
    {
        std::string bucket; ///< "CORPORATE", "RMBS/EUROPE"; an index in the correlation trading portfolio.
        DefaultBucketCharge charge;
    };

    struct SecuritisationCharge
    {
        std::vector<SecuritisationBucketCharge> buckets; ///< In alphabetical order.
        Real requirement = 0.0;
    };

    /// Securitisations outside the correlation trading portfolio.
    /// @throws InvalidInput on an unknown bucket, a tranche with two weights or in
    ///         two buckets, a missing maturity or weight, a weight over 1250 %.
    SecuritisationCharge securitisation_default_charge(const RuleSet &rules,
                                                       const std::vector<SecuritisationExposure> &exposures);

    /// The correlation trading portfolio: its tranches, and the indices and
    /// single names that hedge them, which leave the charge of default_charge().
    struct CorrelationTradingExposure
    {
        std::string index; ///< The bucket: an index, or a bespoke basket of its own.
        /// One name for the exposures that differ by the maturity only: a series
        /// and a tranche, a series, an issuer.
        std::string name;
        Real value = 0.0; ///< As SecuritisationExposure::value.
        Time maturity = DefaultExposure::absent;
        /// Of a tranche or an Nth-to-default: the banking book's weight. Absent
        /// for a product without tranches, whose weight is that of
        /// non-securitisations, from the three fields below.
        Real risk_weight = DefaultExposure::absent;
        DefaultBucket bucket = DefaultBucket::Corporate;
        std::string quality{}; ///< As DefaultExposure::quality.
        /// US: its loss given default multiplies the weight (reading 4).
        Seniority seniority = Seniority::Senior;
        /// As DefaultExposure::zero_weight (MAR22.7, Art. 325ad(1)(a) with
        /// 325y(2)). In the US a sovereign, on the conditions of
        /// § .210(b)(3)(iv), which are the caller's to check.
        bool zero_weight = false;
    };

    /**
     * @brief The default risk of the correlation trading portfolio.
     *
     * The hedge benefit ratio is of the whole portfolio, not of a bucket, whose
     * charge may be negative; half of a negative one offsets the others:
     * max(Σ_b (max(DRC_b, 0) + 0.5 min(DRC_b, 0)), 0) (MAR22.44, 22.45,
     * Art. 325ad(3) and (4)). In the UK each bucket is floored at 0.
     */
    SecuritisationCharge correlation_trading_default_charge(const RuleSet &rules,
                                                            const std::vector<CorrelationTradingExposure> &exposures);

} // namespace quantModeling::frtb

#endif // QM_RISK_REGULATORY_FRTB_SECURITISATION_HPP
