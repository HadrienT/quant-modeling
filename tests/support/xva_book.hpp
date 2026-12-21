#pragma once
/**
 * @file xva_book.hpp
 * @brief The book the xVA reduction is held to the report on (#281): swaps
 *        on both sides and swaptions bought and sold under two curves, with
 *        the SA-CCR description of each trade.
 */
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/market/discount_curve.hpp"
#include "quantModeling/risk/capital.hpp"
#include "quantModeling/risk/xva_report.hpp"

#include <cmath>
#include <vector>

namespace quantModeling::test_support::xva_book
{
    inline DiscountCurve curve(Real level, Real slope)
    {
        std::vector<Time> times;
        std::vector<Real> dfs;
        for (int k = 1; k <= 160; ++k)
        {
            const Time t = 0.25 * k;
            times.push_back(t);
            dfs.push_back(std::exp(-(level + slope * (1.0 - std::exp(-t / 5.0))) * t));
        }
        return DiscountCurve(times, dfs, CurveExtrapolation::FlatForward);
    }

    /// The projection curve above the discount curve.
    inline HullWhiteCurveModel model()
    {
        return HullWhiteCurveModel(0.03, 0.01, curve(0.035, 0.004), curve(0.038, 0.005));
    }

    inline InterestRateSwap swap(const HullWhiteCurveModel &m, Time start, Time tenor, bool payer,
                                 Real moneyness = 0.0)
    {
        const Real par =
            value_swap(make_swap(start, tenor, 0.0, 1, 2), MultiCurve{m.discount(), m.projection()}).par_rate;
        return make_swap(start, tenor, par + moneyness, 1, 2, 1e7, payer);
    }

    /// CRE52.32, Table 1, as bindings/python/bind_xva.cpp describes a trade.
    inline sa_ccr::Trade regulatory(const HullWhiteCurveModel &m, const InterestRateSwap &s, Time expiry,
                                    Real quantity)
    {
        sa_ccr::Trade t;
        t.subclass = sa_ccr::SubClass::InterestRate;
        t.hedging_set = "USD";
        t.notional = s.notional * std::abs(quantity);
        t.maturity = s.maturity();
        t.start = s.start();
        t.end = s.maturity();
        if (!(expiry > 0.0))
        {
            t.long_primary_risk_factor = s.payer == (quantity > 0.0);
            return t;
        }
        sa_ccr::OptionTerms o;
        o.type = s.payer ? sa_ccr::OptionType::Call : sa_ccr::OptionType::Put;
        o.side = quantity > 0.0 ? sa_ccr::OptionSide::Bought : sa_ccr::OptionSide::Sold;
        o.underlying_price = value_swap(s, MultiCurve{m.discount(), m.projection()}).par_rate;
        o.strike = s.fixed_rate;
        o.exercise = expiry;
        t.option = o;
        return t;
    }

    /// Adds the book to the engine; returns its SA-CCR description.
    inline std::vector<sa_ccr::Trade> fill(HullWhiteExposureEngine &engine, const HullWhiteCurveModel &m)
    {
        std::vector<sa_ccr::Trade> out;
        const auto add_swap = [&](const InterestRateSwap &s, Real quantity)
        {
            engine.add(s, quantity);
            out.push_back(regulatory(m, s, 0.0, quantity));
        };
        const auto add_swaption = [&](const InterestRateSwap &s, Time expiry, Real quantity)
        {
            engine.add(Swaption{s, expiry}, quantity);
            out.push_back(regulatory(m, s, expiry, quantity));
        };
        add_swap(swap(m, 0.0, 10.0, true), 1.0);
        add_swap(swap(m, 1.0, 6.0, false, 0.004), 2.0);
        add_swaption(swap(m, 2.0, 5.0, true, 0.002), 2.0, 1.0);
        add_swaption(swap(m, 3.0, 4.0, false, -0.001), 3.0, -1.5);
        return out;
    }

    inline CapitalInputs capital(std::vector<sa_ccr::Trade> trades, ExposureMethod method)
    {
        CapitalInputs in;
        in.method = method;
        in.trades = std::move(trades);
        in.pd = 0.02;
        in.lgd = 0.40;
        in.sector = ba_cva::Sector::Financial;
        in.quality = ba_cva::CreditQuality::InvestmentGrade;
        return in;
    }

    inline sa_ccr::MarginAgreement agreement(const Csa &csa)
    {
        return {csa.threshold_counterparty, csa.minimum_transfer_amount, csa.independent_amount,
                csa.margin_period_of_risk};
    }
} // namespace quantModeling::test_support::xva_book
