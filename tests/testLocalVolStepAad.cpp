#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/local_vol_step_aad.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/models/equity/multi_asset_local_vol_sim_model.hpp"

// Issue #615: the local-vol step recorded as one node by hand
// (mc::local_vol_step_fused) against the generic step recorded operation by
// operation, its oracle. The new spot's value is the same to the bit; the
// adjoints of the spot, the rate, the dividend and every grid value agree to
// the rounding of their accumulation. Then the whole model: a multi-asset
// local vol on one asset against the single-asset LocalVolSimModel, and the
// latter's fused steps (issue 634) against its generic ones, on the same
// draws.

namespace quantModeling
{
    namespace
    {
        using aad::Number;

        const std::vector<Real> kK{50, 70, 85, 100, 115, 130, 160, 200};
        const std::vector<Real> kT{0.1, 0.25, 0.5, 1.0, 2.0};

        /// A skewed surface; `low` drives some of its nodes under the 1e-6
        /// floor.
        std::vector<double> surface(bool low)
        {
            std::vector<double> g;
            for (Real k : kK)
                for (Real t : kT)
                    g.push_back(low && k <= 85 ? -0.05 + 0.001 * t : 0.2 + 0.25 * (100.0 - k) / 100.0 + 0.01 * t);
            return g;
        }

        struct Adjoints
        {
            double value = 0.0;
            double r = 0.0, q = 0.0;
            std::vector<double> grid;
        };

        /// Two chained steps from s0 (the second reads the first's spot, so
        /// the spot's own derivative is exercised): the second spot's value
        /// and its adjoints in the rate, the dividend and the grid.
        Adjoints run(bool fused, const std::vector<double> &values, double s0, double t, double dt, double z1,
                     double z2)
        {
            aad::Tape &tape = *Number::tape;
            tape.rewind();
            Number S(s0), r(0.03), q(0.01);
            std::vector<Number> v;
            for (double x : values)
                v.emplace_back(x);
            const mc::GridView<Number> g{kK.data(), static_cast<int>(kK.size()), kT.data(),
                                         static_cast<int>(kT.size()), v.data()};
            for (double z : {z1, z2})
            {
                if (fused)
                    mc::local_vol_step_fused(g, r, q, S, t, dt, z);
                else
                    mc::local_vol_step(g, r, q, S, t, dt, z);
                t += dt;
            }
            S.propagate_to_start();
            // The spot's own adjoint needs its starting leaf kept: spot_adjoint.
            Adjoints out{S.value(), 0.0, 0.0, {}};
            out.r = r.adjoint();
            out.q = q.adjoint();
            for (const Number &x : v)
                out.grid.push_back(x.adjoint());
            tape.clear();
            return out;
        }

        /// d S2 / d s0, by the same run with the starting spot kept as a leaf.
        double spot_adjoint(bool fused, const std::vector<double> &values, double s0, double t, double dt, double z1,
                            double z2)
        {
            aad::Tape &tape = *Number::tape;
            tape.rewind();
            const Number leaf(s0);
            Number S = leaf, r(0.03), q(0.01);
            std::vector<Number> v;
            for (double x : values)
                v.emplace_back(x);
            const mc::GridView<Number> g{kK.data(), static_cast<int>(kK.size()), kT.data(),
                                         static_cast<int>(kT.size()), v.data()};
            for (double z : {z1, z2})
            {
                if (fused)
                    mc::local_vol_step_fused(g, r, q, S, t, dt, z);
                else
                    mc::local_vol_step(g, r, q, S, t, dt, z);
                t += dt;
            }
            S.propagate_to_start();
            const double a = leaf.adjoint();
            tape.clear();
            return a;
        }

        void expect_close(double fused, double generic, double scale)
        {
            EXPECT_NEAR(fused, generic, 1e-13 * std::max(1.0, scale)) << "fused " << fused << ", generic " << generic;
        }
    } // namespace

    TEST(LocalVolStepAad, FusedNodeMatchesTheGenericTape)
    {
        // Spots inside the strikes, on a node, below and above them; times
        // before the first maturity, inside, past the last; up and down draws.
        const double spots[] = {37.0, 50.0, 64.3, 85.0, 99.9, 123.4, 160.0, 199.0, 260.0};
        const double times[] = {0.01, 0.3, 1.7, 2.5};
        int cases = 0;
        for (bool low : {false, true})
        {
            const std::vector<double> values = surface(low);
            for (double s0 : spots)
                for (double t : times)
                    for (double z : {-1.3, 0.4})
                    {
                        const double dt = 1.0 / 252.0;
                        const Adjoints f = run(true, values, s0, t, dt, z, -0.7 * z);
                        const Adjoints e = run(false, values, s0, t, dt, z, -0.7 * z);
                        EXPECT_EQ(f.value, e.value) << "s0 " << s0 << " t " << t; // to the bit
                        expect_close(f.r, e.r, std::abs(e.r));
                        expect_close(f.q, e.q, std::abs(e.q));
                        for (std::size_t i = 0; i < e.grid.size(); ++i)
                            expect_close(f.grid[i], e.grid[i], std::abs(e.value));
                        const double fs = spot_adjoint(true, values, s0, t, dt, z, -0.7 * z);
                        const double es = spot_adjoint(false, values, s0, t, dt, z, -0.7 * z);
                        expect_close(fs, es, std::abs(es));
                        ++cases;
                    }
        }
        EXPECT_EQ(cases, 144);
    }

    TEST(LocalVolStepAad, OneAssetMultiModelIsTheSingleAssetModel)
    {
        // The multi-asset model on one asset against the single-asset one
        // (both on the fused node since issue 634): on the same Philox draws,
        // the same price to the bit and the same risks to the rounding.
        const ValuationContext ctx{Date::from_iso("2026-06-01")};
        const std::string script = "2026-06-02\n    s0 = spot()\n\n"
                                   "2026-12-01\n    m = spot()\n\n"
                                   "2027-06-01\n    pays max(0.5 * (m + spot()) - s0, 0)\n";
        const ScriptedProduct<Number> product(script, ctx);
        const std::vector<double> flat = surface(false);
        std::vector<Number> g1, g2;
        for (double x : flat)
            g1.emplace_back(x), g2.emplace_back(x);
        using Surface = MultiAssetLocalVolSimModel<Number>::Surface;
        Eigen::MatrixXd one(1, 1);
        one << 1.0;
        MultiAssetLocalVolSimModel<Number> multi({Number(100.0)}, Number(0.03), {Number(0.01)},
                                                 {Surface{kK, kT, std::move(g1)}}, one, 1.0 / 52.0);
        LocalVolSimModel<Number> single(Number(100.0), Number(0.03), Number(0.01), kK, kT, std::move(g2), 1.0 / 52.0);
        const AADSimulResults a =
            simulate_aad(product, multi, 2048, 9, first_aad_payoff, RngKind::Philox, SamplerKind::PseudoRandom);
        const AADSimulResults b =
            simulate_aad(product, single, 2048, 9, first_aad_payoff, RngKind::Philox, SamplerKind::PseudoRandom);
        EXPECT_EQ(a.price, b.price);
        ASSERT_EQ(a.risks.size(), b.risks.size());
        // The labels differ ("spot[0]" / "spot", "lvol[0:a,b]" / "lvol[a,b]"),
        // and so does their order: matched by name.
        for (std::size_t j = 0; j < a.risks.size(); ++j)
        {
            std::string name = a.risk_labels[j];
            if (name == "spot[0]" || name == "div[0]")
                name = name.substr(0, name.size() - 3);
            else if (name.rfind("lvol[0:", 0) == 0)
                name = "lvol[" + name.substr(7);
            const auto at = std::find(b.risk_labels.begin(), b.risk_labels.end(), name);
            ASSERT_NE(at, b.risk_labels.end()) << a.risk_labels[j];
            const double expected = b.risks[static_cast<std::size_t>(at - b.risk_labels.begin())];
            EXPECT_NEAR(a.risks[j], expected, 1e-12 * std::max(1.0, std::abs(expected))) << name;
        }
    }

    TEST(LocalVolStepAad, SingleAssetFusedStepsAreTheGenericTape)
    {
        // Issue 634: LocalVolSimModel on the CPU tape steps with the fused
        // node where nothing reads the step's variance; set_generic_tape_step
        // records the generic step instead (the GPU's oracle). The same
        // price to the bit, the risks to the rounding, on a product without
        // monitoring (fused) and on one with a barrier's bridge survival
        // (generic in both runs: the same bits, the same risks).
        const ValuationContext ctx{Date::from_iso("2026-06-01")};
        const std::string asian = "2026-06-02\n    s0 = spot()\n\n"
                                  "2026-12-01\n    m = spot()\n\n"
                                  "2027-06-01\n    pays max(0.5 * (m + spot()) - s0, 0)\n";
        const std::string barrier = "2027-06-01\n    pays survivalBelow(130) * max(spot() - 100, 0)\n";
        for (const std::string &script : {asian, barrier})
        {
            const ScriptedProduct<Number> product(script, ctx);
            const std::vector<double> flat = surface(false);
            std::vector<Number> g1, g2;
            for (double x : flat)
                g1.emplace_back(x), g2.emplace_back(x);
            LocalVolSimModel<Number> fused(Number(100.0), Number(0.03), Number(0.01), kK, kT, std::move(g1),
                                           1.0 / 52.0);
            LocalVolSimModel<Number> generic(Number(100.0), Number(0.03), Number(0.01), kK, kT, std::move(g2),
                                             1.0 / 52.0);
            generic.set_generic_tape_step(true);
            const AADSimulResults a =
                simulate_aad(product, fused, 2048, 9, first_aad_payoff, RngKind::Philox, SamplerKind::PseudoRandom);
            const AADSimulResults b =
                simulate_aad(product, generic, 2048, 9, first_aad_payoff, RngKind::Philox, SamplerKind::PseudoRandom);
            EXPECT_EQ(a.price, b.price) << script;
            ASSERT_EQ(a.risks.size(), b.risks.size());
            double vega = 0.0;
            for (std::size_t j = 0; j < a.risks.size(); ++j)
            {
                EXPECT_EQ(a.risk_labels[j], b.risk_labels[j]);
                EXPECT_NEAR(a.risks[j], b.risks[j], 1e-12 * std::max(1.0, std::abs(b.risks[j]))) << a.risk_labels[j];
                vega += std::abs(b.risks[j]);
            }
            EXPECT_GT(vega, 0.0);
        }
    }

} // namespace quantModeling
