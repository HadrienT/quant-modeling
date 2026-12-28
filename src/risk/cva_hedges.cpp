#include "quantModeling/risk/cva_hedges.hpp"

#include "quantModeling/risk/xva.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{
    namespace
    {
        void add_market_risk(HedgedCvaCapital &out, const IneligibleHedges &hedges, const frtb::RuleSet &rules,
                             const std::string &reporting_currency)
        {
            if (!hedges.sensitivities.empty() || !hedges.curvature.empty())
                out.market_risk =
                    frtb::capital(rules, reporting_currency, hedges.sensitivities, hedges.curvature).requirement;
            if (!hedges.defaults.empty())
                out.default_risk = frtb::default_charge(rules, hedges.defaults).requirement;
        }

        sa_cva::Sensitivities without_hedges(sa_cva::Sensitivities s)
        {
            return with_hedges(std::move(s), {});
        }
    } // namespace

    sa_cva::Sensitivities with_hedges(sa_cva::Sensitivities s, const CvaHedgeRatios &h)
    {
        for (const Real ratio : {h.interest_rate_delta, h.interest_rate_vega, h.credit_spread, h.fx_delta, h.fx_vega,
                                 h.equity_delta, h.equity_vega})
            if (!std::isfinite(ratio))
                throw InvalidInput("CVA hedges: a hedge ratio must be finite");
        const auto scaled = [](const std::array<Real, 5> &x, Real ratio)
        {
            std::array<Real, 5> out{};
            for (std::size_t k = 0; k < 5; ++k)
                out[k] = ratio * x[k];
            return out;
        };
        s.interest_rate_delta_hedge = scaled(s.interest_rate_delta, h.interest_rate_delta);
        s.interest_rate_vega_hedge = h.interest_rate_vega * s.interest_rate_vega;
        for (sa_cva::InterestRateSensitivity &f : s.foreign_interest_rate)
        {
            f.delta_hedge = scaled(f.delta, h.interest_rate_delta);
            f.vega_hedge = h.interest_rate_vega * f.vega;
        }
        s.credit_hedges.clear();
        s.credit_index_hedges.clear();
        if (h.credit_spread != 0.0)
        {
            sa_cva::CreditSpreadHedge direct;
            direct.delta = scaled(s.credit_spread_delta, h.credit_spread);
            s.credit_hedges.push_back(direct);
        }
        for (sa_cva::FxSensitivity &f : s.fx)
        {
            f.delta_hedge = h.fx_delta * f.delta;
            f.vega_hedge = h.fx_vega * f.vega;
        }
        for (sa_cva::EquitySensitivity &e : s.equity)
        {
            e.delta_hedge = h.equity_delta * e.delta;
            e.vega_hedge = h.equity_vega * e.vega;
        }
        return s;
    }

    std::vector<frtb::Sensitivity> trading_book_sensitivities(const sa_cva::Sensitivities &s,
                                                              const std::string &reporting_currency,
                                                              const HedgeOptionTenors &options)
    {
        std::vector<frtb::Sensitivity> out;
        const auto add = [&out](frtb::Sensitivity entry)
        {
            if (entry.amount != 0.0)
                out.push_back(std::move(entry));
        };
        const auto add_rates = [&](const std::string &currency, const std::array<Real, 5> &delta, Real vega)
        {
            frtb::Sensitivity e;
            e.risk_class = frtb::RiskClass::Girr;
            e.bucket = currency;
            e.factor = frtb::Factor::Yield;
            e.name = currency;
            for (std::size_t k = 0; k < 5; ++k)
            {
                e.tenor = sa_cva::interest_rate_tenors[k];
                e.amount = delta[k];
                add(e);
            }
            e.measure = frtb::Measure::Vega;
            e.tenor = options.expiry;
            e.underlying_tenor = options.underlying;
            e.amount = vega;
            add(e);
        };
        add_rates(reporting_currency, s.interest_rate_delta_hedge, s.interest_rate_vega_hedge);
        for (const sa_cva::InterestRateSensitivity &f : s.foreign_interest_rate)
            add_rates(f.currency, f.delta_hedge, f.vega_hedge);
        for (const sa_cva::FxSensitivity &f : s.fx)
        {
            frtb::Sensitivity e;
            e.risk_class = frtb::RiskClass::Fx;
            e.bucket = f.currency;
            e.amount = f.delta_hedge;
            add(e);
            e.measure = frtb::Measure::Vega;
            e.bucket = f.currency + "_" + reporting_currency;
            e.tenor = options.expiry;
            e.amount = f.vega_hedge;
            add(e);
        }
        for (const sa_cva::EquitySensitivity &q : s.equity)
        {
            frtb::Sensitivity e;
            e.risk_class = frtb::RiskClass::Equity;
            e.bucket = std::to_string(q.bucket);
            e.name = "bucket " + e.bucket;
            e.factor = frtb::Factor::Spot;
            e.amount = q.delta_hedge;
            add(e);
            e.measure = frtb::Measure::Vega;
            e.factor = frtb::Factor::None;
            e.tenor = options.expiry;
            e.amount = q.vega_hedge;
            add(e);
        }
        return out;
    }

    HedgedCvaCapital basic_cva_capital(const std::vector<ba_cva::Counterparty> &counterparties,
                                       const std::vector<ba_cva::IndexHedge> &index_hedges,
                                       const IneligibleHedges &ineligible, const frtb::RuleSet &market_risk_rules,
                                       const std::string &reporting_currency)
    {
        HedgedCvaCapital out;
        out.cva_unhedged = ba_cva::capital_reduced(counterparties);
        const bool hedged = !index_hedges.empty() ||
                            std::any_of(counterparties.begin(), counterparties.end(), [](const auto &c)
                                        { return !c.hedges.empty(); });
        out.cva = hedged ? ba_cva::capital_full(counterparties, index_hedges) : out.cva_unhedged;
        add_market_risk(out, ineligible, market_risk_rules, reporting_currency);
        return out;
    }

    HedgedCvaCapital standardised_cva_capital(const sa_cva::Sensitivities &s, const IneligibleHedges &ineligible,
                                              const frtb::RuleSet &market_risk_rules,
                                              const std::string &reporting_currency, Real multiplier)
    {
        HedgedCvaCapital out;
        out.cva_unhedged = sa_cva::capital(without_hedges(s), multiplier).total();
        out.cva = sa_cva::capital(s, multiplier).total();
        add_market_risk(out, ineligible, market_risk_rules, reporting_currency);
        return out;
    }

    Real kva_with_cva_capital(const CapitalProfile &profile, const std::vector<CvaCapitalRatio> &ratios,
                              const CreditCurve &counterparty, const CreditCurve &own, Real cost_of_capital)
    {
        if (ratios.empty())
            throw InvalidInput("KVA: the ratio of the CVA capital to BA-CVA is needed at one date at least");
        for (std::size_t k = 0; k < ratios.size(); ++k)
            if (!(ratios[k].ratio >= 0.0) || !std::isfinite(ratios[k].ratio) || !std::isfinite(ratios[k].time) ||
                (k > 0 && !(ratios[k].time > ratios[k - 1].time)))
                throw InvalidInput("KVA: the ratios of the CVA capital must be finite and >= 0, their dates increasing");
        std::vector<Real> capital = profile.discounted_default_capital;
        std::size_t next = 0;
        for (std::size_t i = 0; i < capital.size(); ++i)
        {
            const Time t = profile.times[i];
            while (next < ratios.size() && ratios[next].time <= t)
                ++next;
            Real ratio = 0.0;
            if (next == 0)
                ratio = ratios.front().ratio;
            else if (next == ratios.size())
                ratio = ratios.back().ratio;
            else
            {
                const CvaCapitalRatio &a = ratios[next - 1], &b = ratios[next];
                ratio = a.ratio + (b.ratio - a.ratio) * (t - a.time) / (b.time - a.time);
            }
            capital[i] += ratio * profile.discounted_cva_capital[i];
        }
        return kva(profile.times, capital, counterparty, own, cost_of_capital);
    }

} // namespace quantModeling
