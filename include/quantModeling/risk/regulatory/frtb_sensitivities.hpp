#ifndef QM_RISK_REGULATORY_FRTB_SENSITIVITIES_HPP
#define QM_RISK_REGULATORY_FRTB_SENSITIVITIES_HPP

#include "quantModeling/risk/market_factors.hpp"
#include "quantModeling/risk/regulatory/frtb_sbm.hpp"

#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

/**
 * @file frtb_sensitivities.hpp
 * @brief From the derivatives of a value in its market inputs to the
 *        sensitivities and curvature losses the FRTB standardised approach is
 *        fed with (MAR21.8 to 21.30; CRR Art. 325l to 325t;
 *        blueprint/wp/37-frtb-sa.md, lot 2).
 *
 * Nothing is priced here: the derivatives are given, and a curvature shock is
 * handed to a function of the caller's. The definitions are derivatives scaled
 * by a unit, so an adjoint gives them (MAR21.16 FAQ1 accepts a formulation
 * very close to the prescribed shift):
 *
 *   rates, spreads, repo   [V(r + 1 bp) - V(r)] / 1 bp      -> dV/dr
 *   equity, commodity, FX  [V(1.01 x) - V(x)] / 1 %         -> x dV/dx
 *   vega                   [V(1.01 σ) - V(σ)] / 1 %         -> σ dV/dσ
 *
 * (Art. 325r, 325s(1); MAR21.19 to 21.25.) The value must be in the reporting
 * currency.
 */

namespace quantModeling::frtb
{
    /// The prescribed tenors that carry a sensitivity at `t`, and its share on
    /// each: linear interpolation (Art. 325l(1), MAR21.8 footnote 3), the first
    /// or the last tenor outside them. The shares add up to 1.
    std::vector<std::pair<Time, Real>> assign_to_tenors(const std::vector<Time> &prescribed, Time t);

    /// What the regulation needs to know of a name and no price tells.
    struct FactorClasses
    {
        struct Issuer
        {
            std::string bucket;
            std::string name;            ///< The issuer itself, one for its bonds and its CDS.
            Factor curve = Factor::Bond; ///< Bond or Cds.
            bool best_quality_covered_bond = false;
        };
        std::map<std::string, std::string> equity_buckets; ///< By equity.
        std::map<std::string, Issuer> issuers;             ///< By issuer of the market.
        std::map<std::string, std::string> commodity_buckets;
    };

    /**
     * @brief The delta and vega sensitivities of one trade.
     *
     * Vega only for an instrument with optionality, which a derivative in a
     * volatility implies (MAR21.2, Art. 325e(2)). The curve of a rate
     * sensitivity is named as in the market.
     *
     * @throws InvalidInput on a name `classes` does not know.
     */
    std::vector<Sensitivity> sensitivities(const RuleSet &rules, const std::vector<FactorRisk> &risks,
                                           const FactorClasses &classes);

    /// The value of the trade after a move, in the reporting currency.
    using Revalue = std::function<Real(const MarketShock &)>;

    /**
     * @brief The curvature losses of one trade with optionality, by full
     *        revaluation under the prescribed shocks (MAR21.5(2), 21.98, 21.99;
     *        Art. 325g(1), 325ax(4) to (6)).
     *
     * One factor per currency of rates (every curve of it moved in parallel),
     * per issuer (every tenor), per equity spot, per commodity (every tenor)
     * and per foreign currency; none for inflation and cross-currency basis
     * rates, nor for repo rates (Art. 325l(8), 325m(3), 325o(4), 325q(3)). In the US that is
     * the election of § .209(d)(1), one curve per currency, and not the default
     * of one factor per curve (§ .208(b)(3)). A currency that
     * the trade reads through two foreign ones is divided by 1.5: it does not
     * reference the reporting currency (Art. 325q(5)). With one foreign
     * currency there is nothing to divide: the pair of an FX option contains the
     * reporting currency, and any other value is linear in the rate.
     */
    std::vector<CurvatureExposure> curvature(const RuleSet &rules, const std::string &reporting_currency, Real value,
                                             const std::vector<FactorRisk> &risks, const FactorClasses &classes,
                                             const Revalue &revalue);

} // namespace quantModeling::frtb

#endif // QM_RISK_REGULATORY_FRTB_SENSITIVITIES_HPP
