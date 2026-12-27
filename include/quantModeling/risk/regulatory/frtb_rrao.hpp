#ifndef QM_RISK_REGULATORY_FRTB_RRAO_HPP
#define QM_RISK_REGULATORY_FRTB_RRAO_HPP

#include "quantModeling/risk/regulatory/frtb_sbm_rules.hpp"

#include <string>
#include <vector>

/**
 * @file frtb_rrao.hpp
 * @brief The residual risk add-on of the FRTB standardised approach (Basel
 *        MAR23; CRR Art. 325u with Delegated Regulation (EU) 2022/2328; UK
 *        Art. 325u; US § .211):
 *        1 % of the gross notional of an instrument on an exotic underlying,
 *        0.1 % of that of an instrument with another residual risk
 *        (blueprint/wp/37-frtb-sa.md, lot 3).
 *
 * The caller says which residual risks an instrument bears; the rule set says
 * what each costs and what exempts it. The hedges of the CRR's Art. 325u(4a)
 * need a supervisor's permission and are the caller's to leave out, as are the
 * further exclusions of US § .211(b)(2)(ii) to (vi).
 */

namespace quantModeling::frtb
{

    struct ResidualRisk
    {
        const char *name;
        bool exotic;   ///< An exotic underlying (MAR23.3, Art. 325u(2)(a)).
        bool relieved; ///< No add-on from 2027 to 2029 unless another risk calls for it (Art. 495p).
    };
    /// Every residual risk, with its paragraph (frtb_rrao.cpp).
    const std::vector<ResidualRisk> &residual_risks();

    struct ResidualInstrument
    {
        Real notional = 0.0; ///< Gross, positive.
        /// Names of residual_risks(). None: no add-on.
        std::vector<std::string> risks;
        bool listed = false;    ///< On a (recognised) exchange.
        bool clearable = false; ///< Eligible for central clearing.
        /// Exactly matched by another transaction (MAR23.7, Art. 325u(4)(c)).
        bool back_to_back = false;
        /// An option without path-dependent pay-off, or with two underlyings or
        /// fewer (US § .211(b)(1)(iii)); refused where the text has no such case.
        bool simple_option = false;
    };

    /// @throws InvalidInput on an unknown risk or a notional that is not
    ///         positive and finite.
    Real residual_risk_weight(const RuleSet &rules, const ResidualInstrument &instrument);
    /// Σ weight x gross notional (MAR23.8, Art. 325u(3)).
    Real residual_risk_add_on(const RuleSet &rules, const std::vector<ResidualInstrument> &instruments);

} // namespace quantModeling::frtb

#endif // QM_RISK_REGULATORY_FRTB_RRAO_HPP
