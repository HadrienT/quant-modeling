#include "quantModeling/instruments/credit/standard_cds.hpp"

#include <string>

namespace quantModeling
{
    namespace
    {
        bool is_quarter_twentieth(const Date &d)
        {
            const unsigned m = static_cast<unsigned>(d.month());
            return d.day() == 20 && m % 3 == 0;
        }

        /// The latest 20 Mar/Jun/Sep/Dec on or before d.
        Date previous_quarter_twentieth(const Date &d)
        {
            Date result(d.year(), d.month(), 20);
            if (result > d)
                result = result - Period(1, TimeUnit::Months);
            const unsigned skip = static_cast<unsigned>(result.month()) % 3;
            if (skip != 0)
                result = result - Period(static_cast<int>(skip), TimeUnit::Months);
            return result;
        }

        std::string iso(const Date &d)
        {
            return std::to_string(d.year()) + "-" + std::to_string(static_cast<unsigned>(d.month())) + "-" +
                   std::to_string(d.day());
        }
    } // namespace

    Date standard_cds_maturity(const Date &trade, const Period &tenor, CdsRollRule rule)
    {
        if (tenor.n < 0)
            throw InvalidInput("standard_cds_maturity: tenor must be >= 0");
        Date anchor = previous_quarter_twentieth(trade);
        if (rule == CdsRollRule::SemiAnnual2015)
        {
            const Month m = anchor.month();
            if (m == Month::June || m == Month::December)
                anchor = anchor - Period(3, TimeUnit::Months);
        }
        return anchor + tenor + Period(3, TimeUnit::Months);
    }

    std::vector<CdsPeriod> standard_cds_schedule(const Date &trade, const Date &maturity,
                                                 const Calendar &calendar)
    {
        if (!is_quarter_twentieth(maturity))
            throw InvalidInput("standard_cds_schedule: the maturity " + iso(maturity) +
                               " is not a 20 Mar/Jun/Sep/Dec");
        // Unadjusted quarter dates from the one before the latest on or
        // before the trade date: the latter may itself pay after T+1 when its
        // adjustment rolls past T+1 (T = Sat 20 Jun 2009 pays Mon 22 Jun).
        std::vector<Date> unadjusted{previous_quarter_twentieth(trade) - Period(3, TimeUnit::Months)};
        while (unadjusted.back() < maturity)
            unadjusted.push_back(unadjusted.back() + Period(3, TimeUnit::Months));

        // The first payment date is the first one after T+1 (item 5).
        std::size_t first = 1;
        while (first < unadjusted.size() && calendar.adjust(unadjusted[first]) <= trade + 1)
            ++first;
        if (first >= unadjusted.size())
            throw InvalidInput("standard_cds_schedule: no coupon is paid after T+1 for a maturity " +
                               iso(maturity) + " traded on " + iso(trade));

        std::vector<CdsPeriod> periods;
        for (std::size_t i = first; i < unadjusted.size(); ++i)
        {
            const bool last = i + 1 == unadjusted.size();
            CdsPeriod p;
            p.accrual_start = calendar.adjust(unadjusted[i - 1]);
            p.payment = calendar.adjust(unadjusted[i]);
            p.accrual_end = last ? maturity + 1 : p.payment;
            periods.push_back(p);
        }
        return periods;
    }

    Real DatedCds::accrued_fraction() const
    {
        if (periods.empty())
            throw InvalidInput("DatedCds: empty schedule");
        if (step_in <= periods.front().accrual_start)
            return 0.0;
        return accrual_basis->year_fraction(periods.front().accrual_start, step_in);
    }

    Date add_business_days(const Date &d, int n, const Calendar &calendar)
    {
        if (n < 0)
            throw InvalidInput("add_business_days: n must be >= 0");
        Date out = d;
        for (int k = 0; k < n;)
        {
            out += 1;
            if (calendar.is_business_day(out))
                ++k;
        }
        return out;
    }

    DatedCds make_standard_cds(const Date &trade, const Date &maturity, Real coupon,
                               const Calendar &calendar, Real notional, bool protection_buyer)
    {
        DatedCds cds;
        cds.periods = standard_cds_schedule(trade, maturity, calendar);
        cds.coupon = coupon;
        cds.notional = notional;
        cds.protection_buyer = protection_buyer;
        cds.trade_date = trade;
        cds.step_in = trade + 1;
        cds.cash_settlement = add_business_days(trade, 3, calendar);
        cds.accrual_basis = &Actual360::instance();
        cds.observe_start_of_day = true;
        return cds;
    }

    DatedCds make_standard_cds(const Date &trade, const Period &tenor, Real coupon,
                               const Calendar &calendar, CdsRollRule rule, Real notional,
                               bool protection_buyer)
    {
        return make_standard_cds(trade, standard_cds_maturity(trade, tenor, rule), coupon, calendar,
                                 notional, protection_buyer);
    }

    CreditDefaultSwap to_time_axis(const DatedCds &cds, const DayCounter &curve_basis)
    {
        if (cds.periods.empty())
            throw InvalidInput("to_time_axis: empty CDS schedule");
        if (cds.accrual_basis == nullptr)
            throw InvalidInput("to_time_axis: no accrual day count");
        const int shift = cds.observe_start_of_day ? 1 : 0;
        const Date risk_start = cds.step_in - shift;
        if (risk_start < cds.trade_date)
            throw InvalidInput("to_time_axis: the step-in date " + iso(cds.step_in) +
                               " is before the end of the trade date " + iso(cds.trade_date));
        if (cds.periods.front().accrual_start > cds.step_in)
            throw InvalidInput("to_time_axis: the first period starts after the step-in date");
        auto t = [&](const Date &d)
        { return curve_basis.year_fraction(cds.trade_date, d); };

        CreditDefaultSwap out;
        out.spread = cds.coupon;
        out.notional = cds.notional;
        out.protection_buyer = cds.protection_buyer;
        out.accrual_start = t(cds.periods.front().accrual_start - shift);
        out.protection_start = t(risk_start);
        Date previous_end = cds.periods.front().accrual_start;
        for (const CdsPeriod &p : cds.periods)
        {
            if (p.accrual_start != previous_end)
                throw InvalidInput("to_time_axis: the period starting " + iso(p.accrual_start) +
                                   " does not start where the previous one ends");
            if (!(p.accrual_end > p.accrual_start))
                throw InvalidInput("to_time_axis: empty period starting " + iso(p.accrual_start));
            if (p.accrual_end <= cds.step_in)
                throw InvalidInput("to_time_axis: the period ending " + iso(p.accrual_end) +
                                   " is over by the step-in date");
            out.period_ends.push_back(t(p.accrual_end - shift));
            out.payment_times.push_back(t(p.payment));
            out.accruals.push_back(cds.accrual_basis->year_fraction(p.accrual_start, p.accrual_end));
            previous_end = p.accrual_end;
        }
        return out;
    }

} // namespace quantModeling
