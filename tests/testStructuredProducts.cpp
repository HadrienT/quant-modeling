#include <gtest/gtest.h>

#include "quantModeling/core/results.hpp"
#include "quantModeling/core/types.hpp"

// ── Instruments ──────────────────────────────────────────────────────────────
#include "quantModeling/instruments/equity/autocall.hpp"
#include "quantModeling/instruments/equity/mountain.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/rates/caplet.hpp"
#include "quantModeling/instruments/rates/capfloor.hpp"

// ── Models ───────────────────────────────────────────────────────────────────
#include "quantModeling/models/equity/black_scholes.hpp"
#include "quantModeling/models/equity/multi_asset_bs_model.hpp"
#include "quantModeling/models/rates/vasicek.hpp"
#include "quantModeling/models/rates/hull_white.hpp"

// ── Engines ──────────────────────────────────────────────────────────────────
#include "quantModeling/engines/base.hpp"
#include "quantModeling/engines/analytic/short_rate.hpp"

// ── Pricer / Adapters / Registry ─────────────────────────────────────────────
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/adapters/rates_short_rate.hpp"
#include "quantModeling/pricers/registry.hpp"

#include <Eigen/Core>
#include <cmath>
#include <memory>
#include <vector>

using namespace quantModeling;

// ═════════════════════════════════════════════════════════════════════════════
//  Autocall — construction & validation
// ═════════════════════════════════════════════════════════════════════════════

TEST(AutocallNote, Construction)
{
    AutocallNote note({0.5, 1.0, 1.5, 2.0}, 1.0, 0.7, 0.6, 0.05, 1000.0);
    EXPECT_EQ(note.observation_dates.size(), 4u);
    EXPECT_DOUBLE_EQ(note.autocall_barrier, 1.0);
    EXPECT_DOUBLE_EQ(note.coupon_barrier, 0.7);
    EXPECT_DOUBLE_EQ(note.put_barrier, 0.6);
    EXPECT_DOUBLE_EQ(note.coupon_rate, 0.05);
    EXPECT_DOUBLE_EQ(note.notional, 1000.0);
    EXPECT_TRUE(note.memory_coupon);
    EXPECT_FALSE(note.ki_continuous);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Mountain (Himalaya) — construction & validation
// ═════════════════════════════════════════════════════════════════════════════

TEST(MountainOption, Construction)
{
    MountainOption opt({1.0, 2.0, 3.0}, 0.0, true, 100.0);
    EXPECT_EQ(opt.observation_dates.size(), 3u);
    EXPECT_DOUBLE_EQ(opt.strike, 0.0);
    EXPECT_TRUE(opt.is_call);
    EXPECT_DOUBLE_EQ(opt.notional, 100.0);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Caplet — construction
// ═════════════════════════════════════════════════════════════════════════════

TEST(Caplet, Construction)
{
    Caplet cap(0.5, 1.0, 0.05, true, 100.0);
    EXPECT_DOUBLE_EQ(cap.start, 0.5);
    EXPECT_DOUBLE_EQ(cap.end, 1.0);
    EXPECT_DOUBLE_EQ(cap.strike, 0.05);
    EXPECT_TRUE(cap.is_cap);
    EXPECT_DOUBLE_EQ(cap.notional, 100.0);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Caplet — analytic pricing under Vasicek
// ═════════════════════════════════════════════════════════════════════════════

TEST(CapletAnalytic, PositiveValue)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    Caplet cap(0.5, 1.0, 0.05, true, 100.0);
    auto res = price(cap, engine);
    EXPECT_GT(res.npv, 0.0);
}

TEST(CapletAnalytic, FloorletPositive)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    Caplet floorlet(0.5, 1.0, 0.05, false, 100.0);
    auto res = price(floorlet, engine);
    EXPECT_GT(res.npv, 0.0);
}

TEST(CapletAnalytic, CapFloorParity)
{
    // Caplet − Floorlet should match a single-period swap value
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};

    const Real K = 0.05;
    const Time T1 = 0.5;
    const Time T2 = 1.0;
    const Real N = 100.0;

    ShortRateAnalyticEngine eng_cap(ctx);
    Caplet cap(T1, T2, K, true, N);
    auto res_cap = price(cap, eng_cap);

    ShortRateAnalyticEngine eng_floor(ctx);
    Caplet floorlet(T1, T2, K, false, N);
    auto res_floor = price(floorlet, eng_floor);

    // Caplet − Floorlet = N × [P(0,T1) − P(0,T2) − Kδ × P(0,T2)]
    const Real delta = T2 - T1;
    Real swap_value = N * (model->zcb_price(T1) - model->zcb_price(T2) -
                           K * delta * model->zcb_price(T2));

    EXPECT_NEAR(res_cap.npv - res_floor.npv, swap_value, 1e-8);
}

TEST(CapletAnalytic, MatchesCapFloor)
{
    // A single-period CapFloor should match a standalone Caplet
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};

    ShortRateAnalyticEngine eng_caplet(ctx);
    Caplet caplet(0.5, 1.0, 0.05, true, 100.0);
    auto res_caplet = price(caplet, eng_caplet);

    ShortRateAnalyticEngine eng_capfloor(ctx);
    CapFloor cf({0.5, 1.0}, 0.05, true, 100.0);
    auto res_capfloor = price(cf, eng_capfloor);

    EXPECT_NEAR(res_caplet.npv, res_capfloor.npv, 1e-10);
}

TEST(CapletAnalytic, InvalidInputs)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    // start <= 0
    Caplet bad1(0.0, 1.0, 0.05);
    EXPECT_THROW(bad1.accept(engine), InvalidInput);

    // end <= start
    Caplet bad2(1.0, 0.5, 0.05);
    EXPECT_THROW(bad2.accept(engine), InvalidInput);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Caplet — adapter / registry
// ═════════════════════════════════════════════════════════════════════════════

TEST(CapletAdapter, AnalyticVasicek)
{
    ShortRateCapletInput in;
    in.model_type = "vasicek";
    in.a = 0.3;
    in.b = 0.06;
    in.sigma = 0.015;
    in.r0 = 0.05;
    in.start = 0.5;
    in.end = 1.0;
    in.strike = 0.05;
    in.is_cap = true;
    in.notional = 100.0;

    auto res = price_caplet_short_rate_analytic(in);
    EXPECT_GT(res.npv, 0.0);
}

TEST(CapletRegistry, AnalyticRegistered)
{
    const auto &reg = default_registry();

    ShortRateCapletInput in;
    in.model_type = "vasicek";
    in.a = 0.3;
    in.b = 0.06;
    in.sigma = 0.015;
    in.r0 = 0.05;
    in.start = 0.5;
    in.end = 1.0;
    in.strike = 0.05;
    in.is_cap = true;
    in.notional = 100.0;

    PricingRequest req{InstrumentKind::Caplet, ModelKind::Vasicek,
                       EngineKind::Analytic, in};
    auto res = reg.price(req);
    EXPECT_GT(res.npv, 0.0);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Instrument acceptance (visitor pattern)
// ═════════════════════════════════════════════════════════════════════════════

TEST(StructuredInstruments, CapletAccept)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    Caplet cap(0.5, 1.0, 0.05);
    cap.accept(engine);
    EXPECT_GT(engine.results().npv, 0.0);
}

TEST(StructuredInstruments, EquityEngineRejectsAutocall)
{
    auto model = std::make_shared<VasicekModel>(0.3, 0.06, 0.015, 0.05);
    PricingContext ctx{MarketView{}, PricingSettings{}, model};
    ShortRateAnalyticEngine engine(ctx);

    AutocallNote note({1.0}, 1.0, 0.7, 0.6, 0.05);
    EXPECT_THROW(note.accept(engine), UnsupportedInstrument);
}
