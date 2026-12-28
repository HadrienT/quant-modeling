#include "quantModeling/risk/regulatory/frtb_look_through.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling::frtb
{
    namespace
    {
        [[noreturn]] void refuse(const std::string &what)
        {
            throw InvalidInput("FRTB look-through: " + what);
        }

        /// Sums of published weights: a share this close to a threshold is at it.
        constexpr Real rounding = 1e-9;

        void check(const RuleSet &rules, const Index &index)
        {
            if (index.name.empty())
                refuse("an index needs a name");
            if (index.risk_class != RiskClass::Equity && index.risk_class != RiskClass::CsrNonSecuritisation &&
                index.risk_class != RiskClass::CsrSecuritisationCtp)
                refuse("index '" + index.name + "': an index is of equity or of credit, not of " + name(index.risk_class));
            if (index.constituents.empty())
                refuse("index '" + index.name + "': its constituents are not known");
            Real sum = 0.0;
            for (const IndexConstituent &c : index.constituents)
            {
                if (c.name.empty() || !(c.weight > 0.0))
                    refuse("index '" + index.name + "': a constituent needs a name and a positive weight");
                curvature_risk_weight(rules, "EUR", index.risk_class, c.bucket); // validates the bucket
                sum += c.weight;
            }
            if (!(std::abs(sum - 1.0) <= 1e-6))
                refuse("index '" + index.name + "': the weights add up to " + std::to_string(sum) + ", not to 1");
        }

        bool reaches(Real share, Real threshold, bool inclusive)
        {
            return inclusive ? share >= threshold - rounding : share > threshold + rounding;
        }

        void check_can_look_through(const RuleSet &rules, const Index &index)
        {
            check(rules, index);
            if (index.risk_class == RiskClass::CsrSecuritisationCtp && !rules.look_through.ctp_may_look_through)
                refuse("index '" + index.name + "': an index of the correlation trading portfolio is one risk factor "
                                                "(MAR21.34(2), Art. 325i(1)(a))");
        }

        std::string other_sector_bucket(const std::vector<EquityBucket> &buckets)
        {
            for (const EquityBucket &b : buckets)
                if (b.other_sector)
                    return b.id;
            refuse("no other sector bucket");
        }
    } // namespace

    std::string single_name_refusal(const RuleSet &rules, const Index &index)
    {
        const LookThroughRules &r = rules.look_through;
        check(rules, index);
        if (index.risk_class == RiskClass::CsrSecuritisationCtp || !r.index_conditions)
            return "";
        if (!index.listed)
            return "the index is not listed and widely recognised";
        const std::size_t n = index.constituents.size();
        if (n < r.minimum_constituents)
            return "fewer than " + std::to_string(r.minimum_constituents) + " constituents";
        std::vector<Real> weights;
        for (const IndexConstituent &c : index.constituents)
            weights.push_back(c.weight);
        std::sort(weights.rbegin(), weights.rend());
        if (reaches(weights.front(), r.largest_constituent, false))
            return "one constituent is too large a part of the index";
        Real tenth = 0.0;
        for (std::size_t i = 0; i < (n + 9) / 10; ++i)
            tenth += weights[i];
        // "less than 60 %" (MAR21.31(4)); "no more than 60 %" (Art. 325i(3)(d)).
        if (reaches(tenth, r.largest_tenth, !r.largest_tenth_inclusive))
            return "the largest tenth of the constituents is too large a part of the index";
        if (!(index.capitalisation >= r.minimum_capitalisation))
            return "the capitalisation is under " + std::to_string(std::lround(r.minimum_capitalisation / 1e9)) +
                   " billion " + r.capitalisation_currency;
        return "";
    }

    std::string index_bucket(const RuleSet &rules, const Index &index)
    {
        const LookThroughRules &r = rules.look_through;
        check(rules, index);
        const bool ctp = index.risk_class == RiskClass::CsrSecuritisationCtp;
        std::map<std::string, Real> sectors;
        Real upper = 0.0;
        for (const IndexConstituent &c : index.constituents)
        {
            sectors[c.bucket] += c.weight;
            upper += c.upper_quality ? c.weight : 0.0;
        }
        for (const auto &[bucket, share] : sectors)
            if (reaches(share, r.sector_share, ctp ? r.ctp_sector_share_inclusive : r.sector_share_inclusive))
                return bucket;
        if (ctp) // no index buckets there: MAR21.34 FAQ1
        {
            for (const CsrBucket &b : rules.csr_ctp.buckets)
                if (b.other_sector)
                    return b.id;
        }
        if (index.risk_class == RiskClass::Equity)
            return r.equity_index_buckets[reaches(upper, r.equity_quality_share, true) ? 0 : 1];
        return r.credit_index_buckets[reaches(upper, r.credit_quality_share, r.credit_quality_inclusive) ? 0 : 1];
    }

    std::vector<Sensitivity> look_through(const RuleSet &rules, const Index &index, const Sensitivity &to_index)
    {
        check_can_look_through(rules, index);
        if (to_index.risk_class != index.risk_class)
            refuse("index '" + index.name + "': the sensitivity is of another risk class");
        if (to_index.measure != Measure::Delta)
            refuse("index '" + index.name + "': a vega to the index is one sensitivity, see index_bucket()");
        std::vector<Sensitivity> out;
        for (const IndexConstituent &c : index.constituents)
        {
            Sensitivity s = to_index;
            s.name = c.name;
            s.bucket = c.bucket;
            s.amount = c.weight * to_index.amount;
            out.push_back(std::move(s));
        }
        return out;
    }

    std::vector<CurvatureExposure> look_through_curvature(const RuleSet &rules, const Index &index, Real value,
                                                          Real delta, const IndexRevalue &revalue)
    {
        check_can_look_through(rules, index);
        std::vector<CurvatureExposure> out;
        for (const IndexConstituent &c : index.constituents)
        {
            // Neither class reads the reporting currency.
            const Real shock = c.weight * curvature_risk_weight(rules, "EUR", index.risk_class, c.bucket);
            const CurvatureLoss loss = curvature_loss({value, revalue(shock), revalue(-shock), shock, delta});
            out.push_back({index.risk_class, c.bucket, c.name, loss.up, loss.down});
        }
        return out;
    }

    std::vector<DefaultExposure> look_through_default(const RuleSet &rules, const Index &index, Real value,
                                                      Time maturity, const DefaultRevalue &revalue)
    {
        check(rules, index);
        if (index.risk_class == RiskClass::CsrSecuritisationCtp)
            refuse("index '" + index.name + "': the default risk of the correlation trading portfolio is a charge of its "
                                            "own (frtb_securitisation.hpp)");
        std::vector<DefaultExposure> out;
        for (const IndexConstituent &c : index.constituents)
        {
            DefaultExposure x;
            x.obligor = c.name;
            x.bucket = c.default_bucket;
            x.quality = c.quality;
            x.zero_weight = c.zero_weight;
            x.seniority = index.risk_class == RiskClass::Equity ? Seniority::Equity : c.seniority;
            const Real loss = rules.look_through.default_at_loss_given_default ? loss_given_default(rules, x) : 1.0;
            // The difference of two values, to which no loss given default applies.
            x.instrument = DefaultInstrument::Unlinked;
            x.value = value;
            x.value_at_zero = revalue(c, loss);
            x.maturity = maturity;
            out.push_back(std::move(x));
        }
        return out;
    }

    const char *name(FundTreatment treatment)
    {
        switch (treatment)
        {
            case FundTreatment::LookThrough:
                return "LOOK_THROUGH";
            case FundTreatment::PartialLookThrough:
                return "PARTIAL_LOOK_THROUGH";
            case FundTreatment::TrackedIndex:
                return "TRACKED_INDEX";
            case FundTreatment::MandatePortfolio:
                return "MANDATE_PORTFOLIO";
            case FundTreatment::ThirdPartyWeight:
                return "THIRD_PARTY_WEIGHT";
            case FundTreatment::OtherSectorEquity:
                return "OTHER_SECTOR_EQUITY";
            case FundTreatment::BankingBook:
                return "BANKING_BOOK";
        }
        refuse("unknown treatment of a fund");
    }

    std::vector<FundTreatment> fund_treatments(const RuleSet &rules, const FundFacts &fund)
    {
        const LookThroughRules &r = rules.look_through;
        if (!(fund.visible_share >= 0.0 && fund.visible_share <= 1.0))
            refuse("the visible share of a fund must be in [0, 1]");
        if (!std::isfinite(fund.tracking_difference))
            refuse("the tracking difference of a fund is not finite");
        std::vector<FundTreatment> out;
        const bool whole = fund.visible_share == 1.0;
        // Art. 495o(1), UK Art. 325j(1)(a): at least half; US § .205(e)(1): any portion.
        const bool part = !whole && fund.visible_share > 0.0 && fund.visible_share >= r.fund_visible_share;
        if (whole)
            out.push_back(FundTreatment::LookThrough);
        if (part)
            out.push_back(FundTreatment::PartialLookThrough);
        // MAR21.35(2), Art. 325j(2): below 1 %; US § .205(e)(3)(i): no figure, and
        // for what cannot be looked through.
        if (fund.tracks_index && (r.fund_index_is_choice || !whole) && (!r.tracking_difference || std::abs(fund.tracking_difference) < *r.tracking_difference))
            out.push_back(FundTreatment::TrackedIndex);
        // The rest is for funds that cannot be looked through (MAR21.36, Art. 104(8)(b)).
        if (!whole && (!part || r.fund_partial_is_choice))
        {
            const bool quoted = fund.daily_quotes || !r.fund_needs_daily_quotes;
            const bool followed = quoted && fund.mandate_known;
            if (followed)
                out.push_back(FundTreatment::MandatePortfolio);
            if (followed && r.fund_third_party_weight)
                out.push_back(FundTreatment::ThirdPartyWeight);
            if (followed || !r.fund_needs_daily_quotes)
                out.push_back(FundTreatment::OtherSectorEquity);
        }
        if (out.empty())
            out.push_back(FundTreatment::BankingBook);
        return out;
    }

    FundAsEquity fund_as_equity(const RuleSet &rules, const std::string &fund, Real value)
    {
        const LookThroughRules &r = rules.look_through;
        if (fund.empty() || !std::isfinite(value))
            refuse("a fund needs a name and a finite value");
        FundAsEquity out;
        out.delta.risk_class = RiskClass::Equity;
        out.delta.bucket = other_sector_bucket(rules.equity.buckets);
        out.delta.factor = Factor::Spot;
        out.delta.name = fund;
        out.delta.amount = value; // linear: [V(1.01) - V(1)] / 1 %
        out.exposure.obligor = fund;
        out.exposure.quality = r.fund_quality;
        out.exposure.seniority = Seniority::Equity;
        out.exposure.instrument = DefaultInstrument::Equity;
        out.exposure.value = value;
        out.sensitivities_apart = r.fund_sensitivities_apart;
        out.default_apart = r.fund_default_apart;
        return out;
    }

    Real fund_default_weight(const RuleSet &rules, const std::map<std::string, Real> &limits)
    {
        if (!rules.look_through.fund_weight_from_mandate)
            refuse("the rule set " + rules.name + " does not take the weight of a fund from its mandate");
        const auto &weights = rules.default_risk.risk_weights.at(DefaultBucket::Corporate);
        Real left = 1.0, weight = 0.0;
        std::size_t read = 0;
        for (const char *quality : {"DEFAULTED", "CCC", "B", "BB"})
        {
            const auto it = limits.find(quality);
            if (it == limits.end())
                continue;
            ++read;
            if (!(it->second >= 0.0 && it->second <= 1.0))
                refuse("the limit of a mandate must be in [0, 1]");
            const Real share = std::min(it->second, left);
            weight += share * weights.at(quality);
            left -= share;
        }
        if (read != limits.size())
            refuse("a mandate's limits are by DEFAULTED, CCC, B and BB");
        return weight + left * weights.at(rules.look_through.fund_quality);
    }

} // namespace quantModeling::frtb
