#include <gtest/gtest.h>

#include "quantModeling/core/results.hpp"
#include "quantModeling/core/types.hpp"

// ── Instruments ──────────────────────────────────────────────────────────────
#include "quantModeling/instruments/equity/rainbow.hpp"
#include "quantModeling/instruments/equity/future.hpp"

// ── Models ───────────────────────────────────────────────────────────────────
#include "quantModeling/models/equity/multi_asset_bs_model.hpp"

// ── Engines ──────────────────────────────────────────────────────────────────

// ── Pricer / Adapters / Registry ─────────────────────────────────────────────
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/pricers/registry.hpp"

#include <Eigen/Core>
#include <cmath>
#include <memory>
#include <vector>

using namespace quantModeling;

// The worst-of and best-of Monte Carlos are the product library's
// worst-of-call and best-of-call templates since WP 36 lot 6, tested against
// Stulz (1982) in testMultiAssetLiterature.cpp; their hand-written route and
// its tests are gone (the puts have no template).

// ═════════════════════════════════════════════════════════════════════════════
//  1. Construction
// ═════════════════════════════════════════════════════════════════════════════

TEST(WorstOfOption, Construction)
{
    WorstOfOption opt(1.0, 1.0, true, 100.0);
    EXPECT_DOUBLE_EQ(opt.maturity, 1.0);
    EXPECT_DOUBLE_EQ(opt.strike, 1.0);
    EXPECT_TRUE(opt.is_call);
    EXPECT_DOUBLE_EQ(opt.notional, 100.0);
}

TEST(BestOfOption, Construction)
{
    BestOfOption opt(2.0, 0.95, false, 50.0);
    EXPECT_DOUBLE_EQ(opt.maturity, 2.0);
    EXPECT_DOUBLE_EQ(opt.strike, 0.95);
    EXPECT_FALSE(opt.is_call);
    EXPECT_DOUBLE_EQ(opt.notional, 50.0);
}
