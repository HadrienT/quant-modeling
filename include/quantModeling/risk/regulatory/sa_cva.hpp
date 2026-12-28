#ifndef QM_RISK_REGULATORY_SA_CVA_HPP
#define QM_RISK_REGULATORY_SA_CVA_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/risk/regulatory/ba_cva.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <vector>

/**
 * @file sa_cva.hpp
 * @brief The standardised approach for CVA risk (Basel framework, MAR50.42 to
 *        MAR50.77), for what a netting set of interest-rate, FX and equity
 *        trades needs: the interest-rate delta and vega of every currency
 *        (MAR50.54 to 50.58) and the counterparty credit spread delta
 *        (blueprint/wp/23-xva.md §14.13, lot X8), and the foreign-exchange
 *        and equity delta and vega (MAR50.59 to 50.62, 50.70 to 50.73;
 *        issue #173).
 *
 * The capital is computed from the **sensitivities of the regulatory CVA** —
 * the unilateral CVA, the bank's own default left out (MAR50.3) — to
 * prescribed risk factors. The text allows them to be computed by adjoint
 * differentiation (MAR50.47, FAQ1). For each risk class,
 *
 *   WS_k = RW_k s_k,
 *   K_b  = sqrt(Σ_k WS_k² + Σ_k Σ_{l≠k} ρ_kl WS_k WS_l + R Σ_k (WS_k^hdg)²)   (MAR50.53),
 *   K    = m_CVA sqrt(Σ_b K_b² + Σ_b Σ_{c≠b} γ_bc S_b S_c),
 *
 * with S_b = max(-K_b, min(K_b, Σ_k WS_k)) (MAR50.53(3)), and the classes
 * add up (MAR50.43, 50.45). One currency is one bucket for the interest rates:
 * K = m_CVA K_b. A second currency is a second bucket, γ = 50 % with the first
 * (MAR50.54, 50.55). The CVA of one counterparty is in one bucket of the
 * credit spreads; a hedge on another name brings that name's factors, in its
 * own bucket, and a hedge on a qualified index those of bucket 8 (MAR50.63 to
 * 50.65).
 *
 * Every class takes the sensitivities of the **eligible hedges** (MAR50.37 to
 * 50.39): the change of their value for the bank. They net against the
 * CVA's (MAR50.52), and the term in R = 0.01 keeps a perfect hedge from
 * bringing the capital to zero (MAR50.53(1)). An instrument is a hedge of the
 * credit spread or of the exposure as a whole transaction (MAR50.37): the
 * caller gives all its sensitivities, the interest-rate one of a CDS included.
 *
 * What the text has no factor for has no sensitivity here: a dividend yield, a
 * correlation (MAR50.54 to 50.77 name neither).
 *
 * The FX and equity classes have one risk factor per bucket (MAR50.61(1),
 * 50.62(1), 50.72(1), 50.73(1)): a bucket is a currency other than the
 * reporting one (MAR50.59), or an equity bucket of Table 11 (MAR50.70). With
 * one factor, K_b = sqrt(WS_b² + R (WS_b^hdg)²) and S_b = WS_b, where
 * WS_b = RW_b (s_b^CVA - s_b^hdg) (MAR50.51, 50.52: the CVA counted positive,
 * the hedge's value from the bank's side).
 *
 * The aggregation formulas of MAR50.51 to 50.53 are images in the corpus
 * copy of the text (only their prose is transcribed); the formulas above are
 * those of the published standard, consistent with that prose.
 *
 * Every figure below is read from the text; the paragraph is quoted next to
 * it.
 */

namespace quantModeling::sa_cva
{

    /// The tenors of the risk-free yield, in years (MAR50.56).
    inline constexpr std::array<Time, 5> interest_rate_tenors{1.0, 2.0, 5.0, 10.0, 30.0};
    /// Their risk weights, Table 3 of MAR50.56 (specified currencies).
    inline constexpr std::array<Real, 5> interest_rate_risk_weights{0.0111, 0.0093, 0.0074, 0.0074, 0.0074};
    /// Their correlations, Table 4 of MAR50.56.
    inline constexpr std::array<std::array<Real, 5>, 5> interest_rate_correlations{{
        {1.00, 0.91, 0.72, 0.55, 0.31},
        {0.91, 1.00, 0.87, 0.72, 0.45},
        {0.72, 0.87, 1.00, 0.91, 0.68},
        {0.55, 0.72, 0.91, 1.00, 0.83},
        {0.31, 0.45, 0.68, 0.83, 1.00},
    }};
    /// The risk weight of the interest-rate volatilities (MAR50.58).
    inline constexpr Real interest_rate_vega_risk_weight = 1.0;
    /// Whether the five tenors apply to a currency that is not the reporting
    /// one: USD, EUR, GBP, AUD, CAD, SEK or JPY (MAR50.56).
    bool is_specified_currency(const std::string &currency);
    /// The risk weight of the parallel shift of the yield curve, the single
    /// delta factor of any other currency (MAR50.57(3)).
    inline constexpr Real parallel_shift_risk_weight = 0.0158;
    /// Cross-bucket correlation between two currencies (MAR50.55).
    inline constexpr Real interest_rate_cross_bucket_correlation = 0.5;

    /// The tenors of the counterparty's credit spread (MAR50.65).
    inline constexpr std::array<Time, 5> credit_spread_tenors{0.5, 1.0, 3.0, 5.0, 10.0};
    /// Correlation between two tenors of the same name (MAR50.65).
    inline constexpr Real credit_spread_tenor_correlation = 0.90;
    /// Correlation between two names that are distinct but legally related, and
    /// between two names that are not (MAR50.65, buckets 1 to 7).
    inline constexpr Real credit_spread_related_name_correlation = 0.90;
    inline constexpr Real credit_spread_other_name_correlation = 0.50;
    /// Correlation between two series of one index, and between two indices
    /// (MAR50.65, bucket 8).
    inline constexpr Real credit_index_series_correlation = 0.90;
    inline constexpr Real credit_index_other_correlation = 0.80;
    /// Correlation between investment grade and high yield or not rated
    /// (MAR50.65).
    inline constexpr Real credit_spread_quality_correlation = 0.80;
    /// Number of buckets of the class, Table 5 of MAR50.63; the last one holds
    /// the qualified indices.
    inline constexpr int credit_spread_bucket_count = 8;

    /// The hedging-disallowance parameter R (MAR50.53(1)).
    inline constexpr Real hedging_disallowance = 0.01;

    /// Risk weight of every exchange rate against the reporting currency
    /// (MAR50.61(3)).
    inline constexpr Real fx_delta_risk_weight = 0.11;
    /// Risk weight of the FX volatilities (MAR50.62(3)).
    inline constexpr Real fx_vega_risk_weight = 1.0;
    /// Cross-bucket correlation between two currencies (MAR50.60).
    inline constexpr Real fx_cross_bucket_correlation = 0.6;

    /// Number of equity buckets, Table 11 of MAR50.70: 1 to 8 large caps by
    /// region and sector, 9 and 10 small caps, 11 the other sector, 12 and 13
    /// qualified indices.
    inline constexpr int equity_bucket_count = 13;
    /// Equity delta risk weights by bucket, Table 12 of MAR50.72(3)
    /// (index 0 is bucket 1).
    inline constexpr std::array<Real, 13> equity_delta_risk_weights{0.55, 0.60, 0.45, 0.55, 0.30, 0.35, 0.40,
                                                                    0.50, 0.70, 0.50, 0.70, 0.15, 0.25};
    /// Equity vega risk weight of a bucket (MAR50.73(3)): 78 % for the large
    /// market-cap buckets (1 to 8 and 12), 100 % for the others.
    Real equity_vega_risk_weight(int bucket);
    /// Equity cross-bucket correlation γ_bc (MAR50.71): 15 % within buckets
    /// 1 to 10, 75 % between 12 and 13, 45 % between 12 or 13 and 1 to 10,
    /// 0 with bucket 11.
    Real equity_cross_bucket_correlation(int b, int c);

    /// m_CVA (MAR50.41).
    inline constexpr Real default_multiplier = 1.0;

    /// Risk weight of a counterparty's credit spread, Table 7 of MAR50.65:
    /// by sector, and by investment grade against high yield or not rated.
    Real credit_spread_risk_weight(ba_cva::Sector sector, ba_cva::CreditQuality quality);

    /// The same for a qualified index, bucket 8 of Table 7.
    Real credit_index_risk_weight(ba_cva::CreditQuality quality);
    /// The bucket of a sector, 1 to 7 (Table 5 of MAR50.63).
    int credit_spread_bucket(ba_cva::Sector sector);
    /// Cross-bucket correlation γ_bc of the counterparty credit spreads, Table 6
    /// of MAR50.64. @throws InvalidInput outside 1 to 8.
    Real credit_spread_cross_bucket_correlation(int b, int c);

    /**
     * @brief The sensitivities to the interest rates of one currency other
     *        than the reporting one (MAR50.54): same units as those of the
     *        reporting currency. For a currency that is not specified
     *        (is_specified_currency()) the capital takes the sum of `delta`,
     *        the sensitivity to a parallel shift (MAR50.57). Entries with the
     *        same currency are added.
     */
    struct InterestRateSensitivity
    {
        std::string currency;
        std::array<Real, 5> delta{};
        Real vega = 0.0;
        /// Those of the eligible hedges' value.
        std::array<Real, 5> delta_hedge{};
        Real vega_hedge = 0.0;
    };

    /**
     * @brief The sensitivity of an eligible hedge's value to the credit
     *        spreads of its reference name: > 0 at each tenor for protection
     *        bought. Entries with the same name are added.
     */
    struct CreditSpreadHedge
    {
        /// The reference name; empty: the counterparty itself, whose sector
        /// and quality are then read instead of the two below.
        std::string name;
        /// Legally related to the counterparty (MAR50.65). Two names related
        /// to the counterparty are taken as related to each other.
        bool legally_related = false;
        ba_cva::Sector sector = ba_cva::Sector::Other;
        ba_cva::CreditQuality quality = ba_cva::CreditQuality::HighYieldOrNotRated;
        /// Per unit of spread, by tenor (credit_spread_tenors).
        std::array<Real, 5> delta{};
    };

    /**
     * @brief The same on a qualified index in bucket 8 (MAR50.63). One with
     *        more than 75 % of its constituents in one sector belongs to that
     *        sector's bucket, as a single name (MAR50.50): give it as a
     *        CreditSpreadHedge. One that is not qualified is looked through.
     */
    struct CreditIndexHedge
    {
        std::string index; ///< "CDX.NA.IG"
        std::string series;
        ba_cva::CreditQuality quality = ba_cva::CreditQuality::HighYieldOrNotRated;
        std::array<Real, 5> delta{};
    };

    /**
     * @brief The sensitivities to the FX risk factors of one currency other
     *        than the reporting one (MAR50.59): the change of the aggregate CVA
     *        (or of the eligible hedges' value) for a 1 % relative shift of the
     *        spot rate, or of all its volatilities, divided by 0.01
     *        (MAR50.61(2), 50.62(2)). Entries with the same currency are added.
     */
    struct FxSensitivity
    {
        std::string currency;
        Real delta = 0.0;
        Real vega = 0.0;
        Real delta_hedge = 0.0;
        Real vega_hedge = 0.0;
    };

    /**
     * @brief The sensitivities to the equity risk factors of one bucket of
     *        Table 11 (MAR50.70): every reference name of the bucket shifted
     *        together by 1 % relative, the change divided by 0.01
     *        (MAR50.72(2), 50.73(2)). Entries with the same bucket are added.
     */
    struct EquitySensitivity
    {
        int bucket = 11; ///< 1 to 13, the text's numbering.
        Real delta = 0.0;
        Real vega = 0.0;
        Real delta_hedge = 0.0;
        Real vega_hedge = 0.0;
    };

    /**
     * @brief The sensitivities of the regulatory CVA of one counterparty, as
     *        the text defines them: the change of the CVA for a small change
     *        of the factor, divided by the size of the change.
     */
    struct Sensitivities
    {
        /// To the risk-free yield of each tenor in the reporting currency (per
        /// unit of rate: the change for 1 bp divided by 0.0001, MAR50.56).
        std::array<Real, 5> interest_rate_delta{};
        /// To a simultaneous relative shift of all interest-rate volatilities
        /// (the change for 1 % divided by 0.01, MAR50.58).
        Real interest_rate_vega = 0.0;
        /// To the counterparty's credit spread of each tenor (per unit of
        /// spread, MAR50.65).
        std::array<Real, 5> credit_spread_delta{};
        ba_cva::Sector sector = ba_cva::Sector::Other;
        ba_cva::CreditQuality quality = ba_cva::CreditQuality::HighYieldOrNotRated;
        /// One entry per foreign currency the CVA depends on (MAR50.59).
        std::vector<FxSensitivity> fx;
        /// One entry per equity bucket the CVA depends on (MAR50.70).
        std::vector<EquitySensitivity> equity;
        /// One entry per foreign currency whose rates the CVA depends on
        /// (MAR50.54): its own bucket of the interest-rate class.
        std::vector<InterestRateSensitivity> foreign_interest_rate;
        /// Those of the eligible hedges' value to the rates of the reporting
        /// currency, in the units of the two members above.
        std::array<Real, 5> interest_rate_delta_hedge{};
        Real interest_rate_vega_hedge = 0.0;
        /// The eligible hedges of the credit spreads (MAR50.37 to 50.39).
        std::vector<CreditSpreadHedge> credit_hedges;
        std::vector<CreditIndexHedge> credit_index_hedges;
    };

    struct Capital
    {
        Real interest_rate_delta = 0.0;
        Real interest_rate_vega = 0.0;
        Real credit_spread_delta = 0.0;
        Real fx_delta = 0.0;
        Real fx_vega = 0.0;
        Real equity_delta = 0.0;
        Real equity_vega = 0.0;

        Real total() const
        {
            return interest_rate_delta + interest_rate_vega + credit_spread_delta + fx_delta + fx_vega +
                   equity_delta + equity_vega;
        }
    };

    /// @throws InvalidInput on a sensitivity that is not finite, a
    ///         multiplier below one, an equity bucket outside 1 to 13, an
    ///         FX or foreign interest-rate entry without a currency, an index
    ///         without a name, or one name with two sectors, qualities or
    ///         relations to the counterparty.
    Capital capital(const Sensitivities &s, Real multiplier = default_multiplier);

    /**
     * @brief Spreads sensitivities known at arbitrary tenors over the
     *        prescribed ones: a shift of the prescribed tenor T_k moves every
     *        point of the curve by the weight a linear interpolation between
     *        the prescribed tenors gives it (flat beyond the first and the
     *        last), so the sensitivity to T_k is the sum of the sensitivities
     *        weighted the same way.
     */
    template <std::size_t N>
    std::array<Real, N> to_tenors(const std::array<Time, N> &prescribed, const Time *tenors,
                                  const Real *sensitivities, std::size_t count)
    {
        std::array<Real, N> out{};
        for (std::size_t i = 0; i < count; ++i)
        {
            const Time t = tenors[i];
            if (t <= prescribed.front())
                out.front() += sensitivities[i];
            else if (t >= prescribed.back())
                out.back() += sensitivities[i];
            else
                for (std::size_t k = 1; k < N; ++k)
                    if (t <= prescribed[k])
                    {
                        const Real w = (t - prescribed[k - 1]) / (prescribed[k] - prescribed[k - 1]);
                        out[k - 1] += (1.0 - w) * sensitivities[i];
                        out[k] += w * sensitivities[i];
                        break;
                    }
        }
        return out;
    }

} // namespace quantModeling::sa_cva

#endif // QM_RISK_REGULATORY_SA_CVA_HPP
