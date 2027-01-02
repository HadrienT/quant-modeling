#include "quantModeling/risk/regulatory/frtb_sensitivities.hpp"

#include <algorithm>

namespace quantModeling::frtb
{
    namespace
    {
        template <class M>
        const typename M::mapped_type &classified(const M &classes, const std::string &name, const char *what)
        {
            const auto it = classes.find(name);
            if (it == classes.end())
                throw InvalidInput("FRTB: the " + std::string(what) + " '" + name + "' has no bucket");
            return it->second;
        }

        void add_vega(std::vector<Sensitivity> &out, const RuleSet &rules, const FactorRisk &r,
                      const FactorClasses &classes)
        {
            Sensitivity s;
            s.measure = Measure::Vega;
            for (const auto &[maturity, share] : assign_to_tenors(rules.vega.tenors, r.time))
            {
                s.tenor = maturity;
                s.amount = share * r.level * r.derivative;
                switch (r.volatility_of)
                {
                    case VolatilityOf::Equity:
                        s.risk_class = RiskClass::Equity;
                        s.bucket = classified(classes.equity_buckets, r.underlying, "equity");
                        s.name = r.underlying;
                        out.push_back(s);
                        break;
                    case VolatilityOf::Commodity:
                        s.risk_class = RiskClass::Commodity;
                        s.bucket = classified(classes.commodity_buckets, r.underlying, "commodity");
                        s.name = r.underlying;
                        out.push_back(s);
                        break;
                    case VolatilityOf::Credit:
                    {
                        const FactorClasses::Issuer &issuer = classified(classes.issuers, r.underlying, "issuer");
                        s.risk_class = RiskClass::CsrNonSecuritisation;
                        s.bucket = issuer.bucket;
                        s.name = issuer.name;
                        out.push_back(s);
                        break;
                    }
                    case VolatilityOf::Fx:
                        s.risk_class = RiskClass::Fx;
                        s.bucket = r.underlying;
                        out.push_back(s);
                        break;
                    case VolatilityOf::Rate:
                        s.risk_class = RiskClass::Girr;
                        s.factor = Factor::Yield;
                        s.bucket = r.underlying;
                        for (const auto &[residual, part] : assign_to_tenors(rules.vega.tenors, r.underlying_tenor))
                        {
                            s.underlying_tenor = residual;
                            s.amount = share * part * r.level * r.derivative;
                            out.push_back(s);
                        }
                        break;
                }
            }
        }
    } // namespace

    std::vector<std::pair<Time, Real>> assign_to_tenors(const std::vector<Time> &prescribed, Time t)
    {
        if (prescribed.empty() || !(t >= 0.0))
            throw InvalidInput("FRTB: a sensitivity needs a maturity to be assigned to a tenor");
        const auto above = std::lower_bound(prescribed.begin(), prescribed.end(), t);
        if (above == prescribed.end())
            return {{prescribed.back(), 1.0}};
        if (above == prescribed.begin() || *above == t)
            return {{*above, 1.0}};
        const Time low = *(above - 1), high = *above;
        const Real w = (t - low) / (high - low);
        return {{low, 1.0 - w}, {high, w}};
    }

    std::vector<Sensitivity> sensitivities(const RuleSet &rules, const std::vector<FactorRisk> &risks,
                                           const FactorClasses &classes)
    {
        std::vector<Sensitivity> out;
        for (const FactorRisk &r : risks)
        {
            Sensitivity s;
            s.name = r.name;
            switch (r.factor)
            {
                case MarketFactor::ZeroRate:
                    s.risk_class = RiskClass::Girr;
                    s.bucket = r.underlying;
                    s.factor = Factor::Yield;
                    for (const auto &[tenor, share] : assign_to_tenors(rules.girr.tenors, r.time))
                    {
                        s.tenor = tenor;
                        s.amount = share * r.derivative;
                        out.push_back(s);
                    }
                    break;
                case MarketFactor::CreditSpread:
                {
                    const FactorClasses::Issuer &issuer = classified(classes.issuers, r.name, "issuer");
                    s.risk_class = RiskClass::CsrNonSecuritisation;
                    s.bucket = issuer.bucket;
                    s.name = issuer.name;
                    s.factor = issuer.curve;
                    s.best_quality_covered_bond = issuer.best_quality_covered_bond;
                    for (const auto &[tenor, share] : assign_to_tenors(rules.csr.tenors, r.time))
                    {
                        s.tenor = tenor;
                        s.amount = share * r.derivative;
                        out.push_back(s);
                    }
                    break;
                }
                case MarketFactor::EquitySpot:
                case MarketFactor::RepoRate:
                    s.risk_class = RiskClass::Equity;
                    s.bucket = classified(classes.equity_buckets, r.name, "equity");
                    s.factor = r.factor == MarketFactor::EquitySpot ? Factor::Spot : Factor::Repo;
                    s.amount = r.factor == MarketFactor::EquitySpot ? r.level * r.derivative : r.derivative;
                    out.push_back(s);
                    break;
                case MarketFactor::FxSpot:
                    s.risk_class = RiskClass::Fx;
                    s.bucket = r.name;
                    s.name.clear();
                    s.amount = r.level * r.derivative;
                    out.push_back(s);
                    break;
                case MarketFactor::ImpliedVolatility:
                    add_vega(out, rules, r, classes);
                    break;
                case MarketFactor::InflationRate: // one flat factor, no tenor (MAR21.8(2), Art. 325l(5))
                    s.risk_class = RiskClass::Girr;
                    s.bucket = r.underlying;
                    s.factor = Factor::Inflation;
                    s.amount = r.derivative;
                    out.push_back(s);
                    break;
                case MarketFactor::CrossCurrencyBasis: // the same (MAR21.8(3), Art. 325l(6))
                    s.risk_class = RiskClass::Girr;
                    s.bucket = r.underlying.substr(0, r.underlying.find('_'));
                    s.name = r.underlying.substr(r.underlying.find('_') + 1);
                    s.factor = Factor::Basis;
                    s.amount = r.derivative;
                    out.push_back(s);
                    break;
                case MarketFactor::CommodityForward:
                    s.risk_class = RiskClass::Commodity;
                    s.bucket = classified(classes.commodity_buckets, r.name, "commodity");
                    for (const auto &[tenor, share] : assign_to_tenors(rules.commodity.tenors, r.time))
                    {
                        s.tenor = tenor;
                        s.amount = share * r.level * r.derivative;
                        out.push_back(s);
                    }
                    break;
            }
        }
        return out;
    }

    std::vector<CurvatureExposure> curvature(const RuleSet &rules, const std::string &reporting, Real value,
                                             const std::vector<FactorRisk> &risks, const FactorClasses &classes,
                                             const Revalue &revalue)
    {
        struct Exposed
        {
            CurvatureExposure exposure;
            MarketShock shock;
            Real delta;
        };
        std::vector<Exposed> found;
        const auto add = [&](MarketShock::Kind kind, const std::string &what, RiskClass c, const std::string &bucket,
                             const std::string &name, Real delta)
        {
            for (Exposed &e : found)
                if (e.shock.kind == kind && e.shock.name == what)
                {
                    e.delta += delta;
                    return;
                }
            found.push_back({{c, bucket, name}, {kind, what, 0.0}, delta});
        };
        for (const FactorRisk &r : risks)
        {
            if (r.factor == MarketFactor::ZeroRate)
                add(MarketShock::Kind::Rates, r.underlying, RiskClass::Girr, r.underlying, "", r.derivative);
            else if (r.factor == MarketFactor::CreditSpread)
            {
                const FactorClasses::Issuer &issuer = classified(classes.issuers, r.name, "issuer");
                add(MarketShock::Kind::Spreads, r.name, RiskClass::CsrNonSecuritisation, issuer.bucket, issuer.name,
                    r.derivative);
            }
            else if (r.factor == MarketFactor::EquitySpot)
                add(MarketShock::Kind::Equity, r.name, RiskClass::Equity,
                    classified(classes.equity_buckets, r.name, "equity"), r.name, r.level * r.derivative);
            else if (r.factor == MarketFactor::CommodityForward)
                add(MarketShock::Kind::Commodity, r.name, RiskClass::Commodity,
                    classified(classes.commodity_buckets, r.name, "commodity"), r.name, r.level * r.derivative);
            else if (r.factor == MarketFactor::FxSpot)
                add(MarketShock::Kind::Fx, r.name, RiskClass::Fx, r.name, "", r.level * r.derivative);
        }
        const auto foreign = std::count_if(found.begin(), found.end(), [](const Exposed &e)
                                           { return e.shock.kind == MarketShock::Kind::Fx; });
        std::vector<CurvatureExposure> out;
        for (Exposed &e : found)
        {
            const Real rw = curvature_risk_weight(rules, reporting, e.exposure.risk_class, e.exposure.bucket);
            MarketShock up = e.shock, down = e.shock;
            up.size = rw;
            down.size = -rw;
            const CurvatureLoss loss = curvature_loss({value, revalue(up), revalue(down), rw, e.delta});
            e.exposure.up = loss.up;
            e.exposure.down = loss.down;
            e.exposure.fx_without_reporting_currency = e.shock.kind == MarketShock::Kind::Fx && foreign > 1;
            out.push_back(e.exposure);
        }
        return out;
    }

} // namespace quantModeling::frtb
