#ifndef QM_RISK_SIMM_PARAMETERS_HPP
#define QM_RISK_SIMM_PARAMETERS_HPP

#include "quantModeling/core/types.hpp"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quantModeling::simm
{

    /**
     * @file simm_parameters.hpp
     * @brief The parameters of the ISDA SIMM, one set per version of the
     *        methodology (blueprint/wp/38-simm.md §3).
     *
     * ISDA recalibrates SIMM regularly (Gregory, The xVA Challenge, §9.4.4).
     * A version is a data file, src/risk/simm_parameters/isda-simm-<version>.json,
     * where every table carries the number of the paragraph it was read from;
     * scripts/gen_simm_parameters.py turns all of them into
     * src/risk/simm_parameters.cpp. Nothing is read from disk at run time.
     *
     * Versions stay side by side: a margin computed under one is computed
     * again, to the bit, by naming it (the replay of an xVA does), whatever
     * the default has become since. A published version's file is never
     * edited, except to correct a transcription.
     */

    /// The version a calculation uses when none is named: what the site
    /// shows. Changing it moves every margin displayed
    /// (blueprint/wp/38-simm.md §7 says by how much).
    inline constexpr const char *default_version = "2.8+2512";

    /// The vertices of a yield curve (§14): 2w, 1m, 3m, 6m, 1y, 2y, 3y, 5y,
    /// 10y, 15y, 20y, 30y. The expiries of a vega too (§10a, §10b).
    inline constexpr std::size_t vertices = 12;

    /// The currency groups of the interest rate class (§33, §75).
    enum class CurrencyGroup
    {
        RegularWellTraded, ///< USD, EUR, GBP
        RegularLessTraded,
        LowVolatility, ///< JPY
        HighVolatility ///< every currency not listed
    };
    inline constexpr std::size_t currency_groups = 4;

    /// What depends on the currency: its risk weights (§33) and its
    /// concentration thresholds (§74, §81).
    struct CurrencyParameters
    {
        /// RW_k, per vertex: the move of the yield, in basis points, the
        /// margin covers.
        std::array<Real, vertices> risk_weight;
        /// T_b: net PV01 (USD per basis point) above which the delta is
        /// scaled up.
        Real delta_concentration_threshold;
        /// VT_b: net vega exposure (USD) above which the vega is scaled up.
        Real vega_concentration_threshold;
    };

    /// The interest rate class within one currency and one sub-curve: what
    /// every version here carries, and all the per-path SIMM reads.
    struct RatesParameters
    {
        /// In years, with the convention of §11a: 12m is 365 days, 1m is
        /// 365/12 days, 2w is 14 days.
        std::array<Time, vertices> vertex_years;
        std::array<std::array<Real, vertices>, vertices> correlation; ///< §36
        Real vega_risk_weight;                                        ///< VRW, §35
        Real historical_volatility_ratio;                             ///< HVR, §34
        /// Indexed by CurrencyGroup.
        std::array<CurrencyParameters, currency_groups> groups;
        /// The currencies of the first three groups; the others are in the
        /// fourth.
        std::array<std::vector<std::string>, 3> currencies;

        CurrencyGroup group_of(const std::string &currency) const;
    };

    /// What the interest rate class adds beyond one currency and one
    /// sub-curve.
    struct RatesPortfolioParameters
    {
        Real inflation_risk_weight;            ///< §33
        Real cross_currency_basis_risk_weight; ///< §33
        Real sub_curve_correlation;            ///< φ, §36
        Real inflation_correlation;            ///< with any yield or its volatility, §36
        Real cross_currency_basis_correlation; ///< with any yield or inflation, §36
        Real currency_correlation;             ///< γ, §37
    };

    /// A risk class whose risk factors sit in numbered buckets: credit
    /// (qualifying or not), equity, commodity. Vectors are per bucket, the
    /// residual bucket last when there is one.
    struct BucketedParameters
    {
        std::size_t buckets; ///< numbered from 1, without the residual one
        bool residual;       ///< a "Residual" bucket exists
        std::vector<Real> risk_weight;
        std::vector<Real> vega_risk_weight;
        std::vector<Real> delta_concentration_threshold; ///< USD per bp or per %
        std::vector<Real> vega_concentration_threshold;  ///< USD
        /// ρ between two risk factors of the same name: the issuer's or the
        /// group's (credit); 1 where a name is one risk factor.
        std::vector<Real> same_name_correlation;
        std::vector<Real> other_name_correlation;
        std::vector<std::vector<Real>> bucket_correlation; ///< γ, non-residual
        /// HVR (§10c); 1 for credit, which has none.
        Real historical_volatility_ratio;
    };

    /// The two groups of the FX class (§67, §68), by index.
    inline constexpr std::size_t fx_regular = 0, fx_high = 1;

    struct FxParameters
    {
        std::vector<std::string> high_volatility;                        ///< §67
        std::array<std::array<Real, 2>, 2> risk_weight;                  ///< [currency][calculation currency], §69
        Real historical_volatility_ratio;                                ///< §70
        Real vega_risk_weight;                                           ///< §71
        std::array<std::array<std::array<Real, 2>, 2>, 2> correlation;   ///< [calculation currency][k][l], §72
        Real vega_correlation;                                           ///< volatility and curvature, §73
        std::array<std::vector<std::string>, 2> categories;              ///< 1 and 2, the others are in 3 (§80)
        std::array<Real, 3> delta_concentration_threshold;               ///< per category, §79
        std::array<std::array<Real, 3>, 3> vega_concentration_threshold; ///< per pair of categories, §86

        std::size_t volatility_group(const std::string &currency) const;
        /// 0, 1, 2 for the categories 1, 2, 3.
        std::size_t category(const std::string &currency) const;
    };

    inline constexpr std::size_t risk_classes = 6;

    /// Everything beyond the rates of one currency: what a SIMM of a whole
    /// portfolio needs (risk/simm_portfolio.hpp).
    struct PortfolioParameters
    {
        RatesPortfolioParameters rates;
        BucketedParameters credit_qualifying;
        Real base_correlation_risk_weight; ///< §41
        Real base_correlation_correlation; ///< between index families, §42
        BucketedParameters credit_non_qualifying;
        BucketedParameters equity;
        BucketedParameters commodity;
        FxParameters fx;
        /// ψ between risk classes, in the order of RiskClass (§88).
        std::array<std::array<Real, risk_classes>, risk_classes> risk_class_correlation;
    };

    struct ParameterSet
    {
        std::string version;
        std::string effective_date; ///< ISO
        std::string calibration;
        std::string source;
        RatesParameters rates;
        /// Empty for a version transcribed for the rates of one currency
        /// only (2.8+2512): a portfolio that needs more is refused under it.
        std::optional<PortfolioParameters> portfolio;
    };

    /// Every version, oldest first (generated).
    const std::vector<ParameterSet> &parameter_sets();

    /// @throws InvalidInput on an unknown version, naming the known ones.
    const ParameterSet &parameter_set(std::string_view version = default_version);

} // namespace quantModeling::simm

#endif // QM_RISK_SIMM_PARAMETERS_HPP
