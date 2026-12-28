// The figures of blueprint/wp/23-xva.md §14.34 (#154 B6): what hedging a CVA
// does to the capital under each approach, the leverage ratio against the
// risk-based capital, and the KVA with SA-CVA in place of BA-CVA.
//
//   build/qm_xva_capital_figures [paths=20000] [adjoint_paths=4096] [threads=4]
//
// An invented market (that of tests/testXvaMarketRisks.cpp) and one netting
// set: a 10-year payer swap of 10 million at par, without collateral and under
// a daily margin with no threshold. The counterparty is a financial of
// investment grade, PD 0.5 %, LGD 45 %.
//
// ageing: the netting set at a later date along the forward curve, where an
// adjoint run gives SA-CVA: the ratios kva_with_cva_capital() takes.

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/xva_market_risks.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/market/credit_bootstrap.hpp"
#include "quantModeling/market/hull_white_calibration.hpp"
#include "quantModeling/market/multi_curve_bootstrap.hpp"
#include "quantModeling/risk/cva_hedges.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <vector>

using namespace quantModeling;

namespace
{
    constexpr Real kNotional = 1e7;
    constexpr Time kMaturity = 10.0;
    constexpr Time kMpor = 10.0 / 250.0;
    constexpr Real kRecovery = 0.4;
    constexpr Real kCostOfCapital = 0.10;

    /// Everything a run needs, at one date.
    struct State
    {
        DiscountCurve curve{0.0};
        std::vector<std::pair<Time, Real>> swap_rates;
        std::vector<SwaptionVolQuote> vols;
        HullWhiteCalibration calibration;
        CreditCurve counterparty{0.0}, own{0.008};
    };

    State calibrated(std::vector<std::pair<Time, Real>> swap_rates, std::vector<SwaptionVolQuote> vols,
                     const std::vector<Real> &spreads)
    {
        State s;
        std::vector<ParRateQuote> par;
        for (const auto &[tenor, rate] : swap_rates)
            par.push_back(make_ois_quote(tenor, rate));
        s.curve = bootstrap_curve({}, par);
        std::vector<CdsQuote> cds;
        for (std::size_t k = 0; k < spreads.size(); ++k)
            cds.push_back({sa_cva::credit_spread_tenors[k], spreads[k]});
        s.counterparty = bootstrap_credit_curve(cds, s.curve, kRecovery);
        s.calibration = calibrate_hull_white(s.curve, s.curve, vols, 1, 1);
        s.swap_rates = std::move(swap_rates);
        s.vols = std::move(vols);
        return s;
    }

    HullWhiteCurveModel model_of(const State &s)
    {
        return HullWhiteCurveModel(s.calibration.mean_reversion, s.calibration.sigma, s.curve);
    }

    /// The market `t` years on when nothing but time passes: the forward
    /// curve, today's model and today's credit spreads.
    State forward(const State &today, const std::vector<Real> &spreads, Time t)
    {
        const HullWhiteCurveModel model = model_of(today);
        std::vector<Time> times;
        std::vector<Real> factors;
        for (int y = 1; y <= 15; ++y)
        {
            times.push_back(y);
            factors.push_back(today.curve.discount(t + y) / today.curve.discount(t));
        }
        std::vector<std::pair<Time, Real>> rates;
        Real annuity = 0.0;
        for (int y = 1; y <= 15; ++y)
        {
            annuity += factors[y - 1];
            rates.emplace_back(y, (1.0 - factors[y - 1]) / annuity);
        }
        std::vector<ParRateQuote> par;
        for (const auto &[tenor, rate] : rates)
            par.push_back(make_ois_quote(tenor, rate));
        const HullWhiteCurveModel later(model.mean_reversion(), model.sigma(), bootstrap_curve({}, par));
        std::vector<SwaptionVolQuote> vols = today.vols;
        for (SwaptionVolQuote &v : vols)
            v.normal_vol = hull_white_atm_normal_vol(later, v.expiry, v.tenor, 1, 1);
        return calibrated(rates, vols, spreads);
    }

    std::optional<Csa> csa(bool margined)
    {
        if (!margined)
            return std::nullopt;
        Csa c;
        c.margin_period_of_risk = kMpor;
        return c;
    }

    /// The par rate of today's swap.
    Real fixed_rate(const State &today)
    {
        return value_swap(make_swap(0.0, kMaturity, 0.0, 1, 1), MultiCurve{today.curve, today.curve}).par_rate;
    }

    CapitalInputs capital_inputs(Time maturity, bool margined)
    {
        CapitalInputs in;
        sa_ccr::Trade t;
        t.subclass = sa_ccr::SubClass::InterestRate;
        t.hedging_set = "USD";
        t.notional = kNotional;
        t.long_primary_risk_factor = true;
        t.maturity = maturity;
        t.end = maturity;
        in.trades = {t};
        in.pd = 0.005;
        in.lgd = 0.45;
        in.sector = ba_cva::Sector::Financial;
        in.quality = ba_cva::CreditQuality::InvestmentGrade;
        if (margined)
        {
            in.margin.emplace();
            in.margin->margin_period_of_risk = kMpor;
        }
        return in;
    }

    /// The engine keeps a reference to `model`.
    HullWhiteExposureEngine engine_of(const HullWhiteCurveModel &model, Real rate, Time maturity)
    {
        HullWhiteExposureEngine engine(model);
        engine.add(make_swap(0.0, maturity, rate, 1, 1, kNotional, true));
        return engine;
    }

    sa_cva::Sensitivities sensitivities(const State &s, Real rate, Time maturity, bool margined, std::size_t paths,
                                        ThreadPool *pool)
    {
        XvaRiskInputs in;
        in.counterparty = s.counterparty;
        in.own = s.own;
        in.csa = csa(margined);
        ExposureSimulationSettings settings;
        settings.paths = paths;
        settings.seed = 20261228;
        if (margined)
            settings.grid.margin_period_of_risk = kMpor;
        const HullWhiteCurveModel model = model_of(s);
        const XvaRisks risks = engine_of(model, rate, maturity).xva_risks(settings, in, pool);
        XvaMarketQuotes quotes;
        quotes.swap_rates = s.swap_rates;
        quotes.swaption_vols = s.vols;
        quotes.counterparty_spread_tenors.assign(sa_cva::credit_spread_tenors.begin(),
                                                 sa_cva::credit_spread_tenors.end());
        quotes.recovery = kRecovery;
        return sa_cva_sensitivities(xva_market_risks(risks, model, s.counterparty, s.own, quotes),
                                    ba_cva::Sector::Financial, ba_cva::CreditQuality::InvestmentGrade);
    }

    void print(const char *name, const HedgedCvaCapital &c)
    {
        std::printf("    %-28s CVA %9.0f  market risk %8.0f  total %9.0f  (%+.0f %%)\n", name, c.cva, c.market_risk,
                    c.total(), 100.0 * (c.total() / c.cva_unhedged - 1.0));
    }
} // namespace

int main(int argc, char **argv)
{
    const std::size_t paths = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 20000;
    const std::size_t adjoint_paths = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 4096;
    ThreadPool pool;
    pool.start(argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 4);

    const std::vector<Real> spreads{0.0080, 0.0090, 0.0105, 0.0115, 0.0130};
    const State today =
        calibrated({{1.0, 0.0455}, {2.0, 0.0473}, {3.0, 0.0477}, {5.0, 0.0478}, {7.0, 0.0481}, {10.0, 0.0486}, {15.0, 0.0500}},
                   {{0.5, 10.0, 0.0100}, {1.0, 2.0, 0.0117}, {1.0, 5.0, 0.0111}, {1.0, 10.0, 0.0103}, {2.0, 5.0, 0.0114}, {2.0, 10.0, 0.0107}},
                   spreads);
    const HullWhiteCurveModel today_model = model_of(today);
    const Real rate = fixed_rate(today);
    std::printf("par rate %.4f %%, a %.4f, sigma %.2f bp\n", 100.0 * rate, today.calibration.mean_reversion,
                1e4 * today.calibration.sigma);

    for (const bool margined : {false, true})
    {
        std::printf("\n== %s\n", margined ? "daily margin, no threshold, 10-day margin period" : "no collateral");
        ExposureSimulationSettings settings;
        settings.paths = paths;
        settings.seed = 20261228;
        settings.keep_cashflows = true;
        settings.grid.margin_period_of_risk = kMpor;
        const ExposurePaths cube = engine_of(today_model, rate, kMaturity).simulate(settings, &pool);
        XvaInputs in;
        in.counterparty = today.counterparty;
        in.own = today.own;
        in.csa = csa(margined);
        in.capital = capital_inputs(kMaturity, margined);
        in.cost_of_capital = kCostOfCapital;
        in.leverage.emplace();
        const XvaReport report = xva_report(cube, in, &pool);
        const CapitalProfile &capital = *report.capital;
        std::printf("  CVA %.0f, EAD %.0f; capital today: default %.0f, BA-CVA %.0f\n", report.cva.value,
                    capital.ead_today, capital.default_capital_today, capital.cva_capital_today);

        // Hedges, by approach.
        const sa_cva::Sensitivities s = sensitivities(today, rate, kMaturity, margined, adjoint_paths, &pool);
        const sa_cva::Capital k = sa_cva::capital(s);
        std::printf("  SA-CVA %.0f = rates %.0f + rate vol %.0f + spread %.0f\n", k.total(), k.interest_rate_delta,
                    k.interest_rate_vega, k.credit_spread_delta);
        const frtb::RuleSet &rules = frtb::basel_mar21();
        // The same rate hedge in both; protection on the counterparty sized on
        // what each approach reads, its sensitivities or its stand-alone CVA.
        ba_cva::Counterparty plain;
        plain.sector = in.capital->sector;
        plain.quality = in.capital->quality;
        plain.netting_sets = {{capital.ead_today, kMaturity, false}};
        ba_cva::Counterparty protected_name = plain;
        protected_name.hedges = {{capital.ead_today / ba_cva::alpha, kMaturity, plain.sector, plain.quality,
                                  ba_cva::HedgeRelation::Direct}};
        IneligibleHedges rate_hedge;
        rate_hedge.sensitivities =
            trading_book_sensitivities(with_hedges(s, {1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0}), "USD");
        std::printf("  BA-CVA\n");
        print("no hedge", basic_cva_capital({plain}, {}, {}, rules, "USD"));
        print("rates", basic_cva_capital({plain}, {}, rate_hedge, rules, "USD"));
        print("credit", basic_cva_capital({protected_name}, {}, {}, rules, "USD"));
        const HedgedCvaCapital basic = basic_cva_capital({protected_name}, {}, rate_hedge, rules, "USD");
        print("rates and credit", basic);
        std::printf("  SA-CVA\n");
        const auto standard = [&](Real rates, Real credit)
        {
            return standardised_cva_capital(with_hedges(s, {rates, 0.0, credit, 0.0, 0.0, 0.0, 0.0}), {}, rules, "USD");
        };
        print("no hedge", standard(0.0, 0.0));
        print("rates", standard(1.0, 0.0));
        print("credit", standard(0.0, 1.0));
        print("rates and credit", standard(1.0, 1.0));

        // The cost over the life of the netting set, today's ratio held.
        const auto held = [&](Real cva_capital)
        {
            return kva_with_cva_capital(capital, {{0.0, cva_capital / capital.cva_capital_today}}, in.counterparty,
                                        in.own, kCostOfCapital);
        };
        std::printf("  KVA %.0f +- %.0f (default alone %.0f, BA-CVA hedged %.0f)\n", report.kva, report.kva_error,
                    held(0.0), held(basic.total()));

        const LeverageProfile &l = *report.leverage;
        const Real risk_based = leverage::tier1_share_of_total_capital *
                                (capital.default_capital_today + capital.cva_capital_today);
        std::printf("  leverage: exposure %.0f, Tier 1 %.0f against %.0f risk-based (default alone %.0f); cost %.0f "
                    "+- %.0f against %.0f (default alone %.0f)\n",
                    l.exposure_today, l.tier1_today, risk_based,
                    leverage::tier1_share_of_total_capital * capital.default_capital_today, l.cost.value, l.cost.error,
                    leverage::tier1_share_of_total_capital * report.kva,
                    leverage::tier1_share_of_total_capital * held(0.0));

        std::printf("  ageing: years, SA-CVA, BA-CVA, their ratio; the ratio with both hedges\n");
        std::vector<CvaCapitalRatio> unhedged, hedged;
        for (const Time t : {0.0, 1.0, 2.0, 3.0, 5.0, 7.0, 9.0})
        {
            const State later = t == 0.0 ? today : forward(today, spreads, t);
            const Time left = kMaturity - t;
            const sa_cva::Sensitivities at = sensitivities(later, rate, left, margined, adjoint_paths, &pool);
            const Real value =
                value_swap(make_swap(0.0, left, rate, 1, 1, kNotional, true), MultiCurve{later.curve, later.curve}).npv;
            CapitalProfile aged;
            sa_ccr_capital_today(aged, capital_inputs(left, margined), margined ? 0.0 : value, 0.0);
            const Real standard_now = sa_cva::capital(at).total();
            const Real hedged_now = sa_cva::capital(with_hedges(at, {1.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0})).total();
            unhedged.push_back({t, standard_now / aged.cva_capital_today});
            hedged.push_back({t, hedged_now / aged.cva_capital_today});
            std::printf("    %4.0f %9.0f %9.0f  %.2f  %.2f\n", t, standard_now, aged.cva_capital_today,
                        unhedged.back().ratio, hedged.back().ratio);
        }
        const auto aged_ratio = [&](const std::vector<CvaCapitalRatio> &r)
        { return kva_with_cva_capital(capital, r, in.counterparty, in.own, kCostOfCapital); };
        std::printf("  KVA with SA-CVA %.0f (today's ratio held: %.0f), hedged %.0f (%.0f)\n", aged_ratio(unhedged),
                    aged_ratio({unhedged.front()}), aged_ratio(hedged), aged_ratio({hedged.front()}));
    }
    return 0;
}
