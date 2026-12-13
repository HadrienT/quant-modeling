#include "quantModeling/market/credit_bootstrap.hpp"

#include "quantModeling/engines/analytic/cds.hpp"

#include <algorithm>
#include <functional>
#include <string>

namespace quantModeling
{
    namespace
    {
        /// One bootstrap instrument: its pillar (the end of its protection)
        /// and the buyer's value on a trial curve less its target, increasing
        /// in the hazard of the curve's last segment.
        struct Pillar
        {
            Time maturity;
            std::function<Real(const CreditCurve &)> excess;
            std::string label;
        };

        /// Solve the pillars in maturity order, each by bisection with the
        /// earlier segments held fixed (O'Kane 2008, section 7.3).
        CreditCurve bootstrap_pillars(std::vector<Pillar> pillars, const char *who)
        {
            std::sort(pillars.begin(), pillars.end(),
                      [](const Pillar &a, const Pillar &b)
                      { return a.maturity < b.maturity; });
            std::vector<Time> times;
            std::vector<Real> hazards;
            auto excess = [&](const Pillar &p, Real trial)
            {
                std::vector<Time> t = times;
                std::vector<Real> h = hazards;
                t.push_back(p.maturity);
                h.push_back(trial);
                return p.excess(CreditCurve(std::move(t), std::move(h)));
            };
            for (const Pillar &p : pillars)
            {
                if (!(p.maturity > 0.0))
                    throw InvalidInput(std::string(who) + ": maturities must be > 0");
                if (!times.empty() && !(p.maturity > times.back()))
                    throw InvalidInput(std::string(who) + ": duplicate maturity t=" + std::to_string(p.maturity));
                // λ is an annual default intensity: 50 is a default within days.
                Real lo = 0.0, hi = 50.0;
                if (excess(p, lo) > 0.0)
                    throw InvalidInput(std::string(who) + ": the " + p.label + " quote at t=" +
                                       std::to_string(p.maturity) +
                                       " is below what the earlier quotes already imply with zero default risk "
                                       "on its segment (the spread curve falls too steeply: arbitrage)");
                if (excess(p, hi) < 0.0)
                    throw InvalidInput(std::string(who) + ": no hazard rate reaches the " + p.label +
                                       " quote at t=" + std::to_string(p.maturity));
                for (int iter = 0; iter < 100 && hi - lo > 1e-14; ++iter)
                {
                    const Real mid = 0.5 * (lo + hi);
                    if (excess(p, mid) < 0.0)
                        lo = mid;
                    else
                        hi = mid;
                }
                times.push_back(p.maturity);
                hazards.push_back(0.5 * (lo + hi));
            }
            return CreditCurve(std::move(times), std::move(hazards));
        }

        std::string bp_label(Real spread)
        {
            return std::to_string(spread * 1e4) + "bp";
        }
    } // namespace

    CreditCurve bootstrap_credit_curve(std::vector<CdsQuote> quotes, const DiscountCurve &discount,
                                       Real recovery, int frequency)
    {
        if (quotes.empty())
            throw InvalidInput("bootstrap_credit_curve: need at least one quote");
        if (!(recovery >= 0.0 && recovery < 1.0))
            throw InvalidInput("bootstrap_credit_curve: recovery must be in [0, 1)");
        std::vector<Pillar> pillars;
        for (const CdsQuote &q : quotes)
        {
            if (!(q.maturity > 0.0) || !(q.spread > 0.0))
                throw InvalidInput("bootstrap_credit_curve: maturities and spreads must be > 0");
            const CreditDefaultSwap cds = make_cds(q.maturity, q.spread, frequency);
            pillars.push_back({cds.maturity(),
                               [cds, &discount, recovery](const CreditCurve &curve)
                               {
                                   const CdsLegs legs = cds_legs(cds, discount, curve, recovery);
                                   return legs.protection - cds.spread * legs.risky_annuity;
                               },
                               bp_label(q.spread)});
        }
        return bootstrap_pillars(std::move(pillars), "bootstrap_credit_curve");
    }

    Real flat_hazard_from_spread(Time maturity, Real spread, const DiscountCurve &discount,
                                 Real recovery, int frequency)
    {
        return bootstrap_credit_curve({{maturity, spread}}, discount, recovery, frequency).hazards().front();
    }

    CreditCurve bootstrap_dated_credit_curve(std::vector<DatedCdsQuote> quotes, const DiscountCurve &discount,
                                             Real recovery, const DayCounter &curve_basis)
    {
        if (quotes.empty())
            throw InvalidInput("bootstrap_dated_credit_curve: need at least one quote");
        if (!(recovery >= 0.0 && recovery < 1.0))
            throw InvalidInput("bootstrap_dated_credit_curve: recovery must be in [0, 1)");
        const Date origin = quotes.front().contract.trade_date;
        std::vector<Pillar> pillars;
        for (DatedCdsQuote &q : quotes)
        {
            if (q.contract.trade_date != origin)
                throw InvalidInput("bootstrap_dated_credit_curve: every quoted contract must trade on the curve's origin");
            if (!(q.contract.coupon > 0.0))
                throw InvalidInput("bootstrap_dated_credit_curve: coupons must be > 0");
            q.contract.notional = 1.0;
            q.contract.protection_buyer = true;
            const Real maturity = to_time_axis(q.contract, curve_basis).maturity();
            const std::string label = q.points_upfront == 0.0
                                          ? bp_label(q.contract.coupon)
                                          : std::to_string(q.points_upfront * 1e2) + " points upfront at " +
                                                bp_label(q.contract.coupon);
            pillars.push_back({maturity,
                               [contract = q.contract, target = q.points_upfront, &discount, recovery,
                                &curve_basis](const CreditCurve &curve)
                               {
                                   return value_dated_cds(contract, discount, curve, recovery, curve_basis)
                                              .points_upfront -
                                          target;
                               },
                               label});
        }
        return bootstrap_pillars(std::move(pillars), "bootstrap_dated_credit_curve");
    }

    CreditCurve bootstrap_standard_cds_curve(const Date &trade, const std::vector<CdsTenorQuote> &quotes,
                                             const DiscountCurve &discount, Real recovery,
                                             const Calendar &calendar, CdsRollRule rule,
                                             const DayCounter &curve_basis)
    {
        std::vector<DatedCdsQuote> dated;
        for (const CdsTenorQuote &q : quotes)
            dated.push_back({make_standard_cds(trade, q.tenor, q.spread, calendar, rule), 0.0});
        return bootstrap_dated_credit_curve(std::move(dated), discount, recovery, curve_basis);
    }

    Real flat_hazard_from_quote(const DatedCds &contract, Real quoted_spread, Real points_upfront,
                                const DiscountCurve &discount, Real recovery, const DayCounter &curve_basis)
    {
        DatedCds quoted = contract;
        quoted.coupon = quoted_spread;
        return bootstrap_dated_credit_curve({{quoted, points_upfront}}, discount, recovery, curve_basis)
            .hazards()
            .front();
    }

    Real points_upfront_from_quoted_spread(const DatedCds &contract, Real quoted_spread,
                                           const DiscountCurve &discount, Real recovery,
                                           const DayCounter &curve_basis)
    {
        const Real lambda = flat_hazard_from_quote(contract, quoted_spread, 0.0, discount, recovery, curve_basis);
        const CreditCurve flat(lambda);
        return value_dated_cds(contract, discount, flat, recovery, curve_basis).points_upfront;
    }

    Real quoted_spread_from_points_upfront(const DatedCds &contract, Real points_upfront,
                                           const DiscountCurve &discount, Real recovery,
                                           const DayCounter &curve_basis)
    {
        const Real lambda =
            flat_hazard_from_quote(contract, contract.coupon, points_upfront, discount, recovery, curve_basis);
        const CreditCurve flat(lambda);
        return value_dated_cds(contract, discount, flat, recovery, curve_basis).par_spread;
    }

} // namespace quantModeling
