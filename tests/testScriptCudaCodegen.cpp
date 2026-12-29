#include "library_exercise.hpp"
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

#include "quantModeling/core/date.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/scripting/cuda_codegen.hpp"

// Lot P1b of blueprint/wp/26-performance.md, generated from the IR since lot
// L1 of blueprint/wp/27-ir-ad.md: the generator of a script's CUDA source. That the source gives the interpreter's bits on the device is
// tests/gpu/testGpuScriptJit.cpp's job (the CI has no GPU); here, what the
// generator promises without one.

namespace quantModeling
{
    namespace
    {
        const ValuationContext kCtx{Date::from_iso("2026-06-01")};

        std::size_t count(const std::string &text, const std::string &what)
        {
            std::size_t n = 0;
            for (std::size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size()))
                ++n;
            return n;
        }

        std::string source_of(const std::string &script, bool fuzzy = false)
        {
            ScriptSettings ss;
            ss.fuzzy = fuzzy;
            const ScriptedProduct<Real> product(script, kCtx, ss);
            const scripting::CudaSource src = scripting::cuda_path_source(product.ir(), 0, static_cast<int>(product.n_underlyings()), scripting::PathKernel::Price);
            EXPECT_TRUE(src.why.empty()) << src.why;
            return src.source;
        }
    } // namespace

    // Every library script, crisp and fuzzy, generates; the same program
    // gives the same source (the cache key of the compiled code).
    TEST(ScriptCudaCodegen, EveryLibraryScriptGenerates)
    {
        int n = 0;
        for (const auto &entry : std::filesystem::directory_iterator(QM_PRODUCT_LIBRARY_DIR))
        {
            if (entry.path().extension() != ".qms")
                continue;
            std::ifstream in(entry.path());
            std::stringstream text;
            text << in.rdbuf();
            if (library_script_has_exercise(text.str()))
                continue;
            for (bool fuzzy : {false, true})
            {
                ScriptSettings ss;
                ss.fuzzy = fuzzy;
                const ScriptedProduct<Real> product(text.str(), kCtx, ss);
                const scripting::CudaSource a = scripting::cuda_path_source(product.ir(), 0, static_cast<int>(product.n_underlyings()), scripting::PathKernel::Price);
                ASSERT_TRUE(a.why.empty()) << entry.path().stem() << ": " << a.why;
                EXPECT_EQ(count(a.source, "    case "), product.ir().blocks.size()) << entry.path().stem();
                EXPECT_EQ(a.source, scripting::cuda_path_source(product.ir(), 0, static_cast<int>(product.n_underlyings()), scripting::PathKernel::Price).source);
            }
            ++n;
        }
        EXPECT_GT(n, 40);
    }

    // Constants are written to the bit: 0.1 is 0x1.999999999999ap-4, not
    // a decimal the device compiler would round again.
    TEST(ScriptCudaCodegen, ConstantsAreExact)
    {
        const std::string src = source_of("2027-06-01\n    pays 0.1 * spot()\n");
        EXPECT_NE(src.find("0x1.999999999999ap-4"), std::string::npos) << src;
    }

    // The arithmetic is written as plain operators, which the device
    // compiler may contract into FMAs (issue #361, lot 1): the compiled
    // kernels agree with the interpreter within the CPU/GPU tolerance, not
    // to the bit.
    TEST(ScriptCudaCodegen, ArithmeticIsPlainOperators)
    {
        const std::string src = source_of("2027-06-01\n    pays spot() * 2 + 1 - spot()\n");
        EXPECT_EQ(src.find("_rn("), std::string::npos) << src;
        EXPECT_NE(src.find(" * "), std::string::npos) << src;
        EXPECT_NE(src.find(" + "), std::string::npos) << src;
        EXPECT_NE(src.find(" - "), std::string::npos) << src;
    }

    // A daily schedule's dates share one body: 252 fixings, three cases --
    // the instruction cache holds the script, not a copy per date, and which
    // case a date runs is data (WP 27 lot L1b).
    TEST(ScriptCudaCodegen, ScheduleDatesShareTheirCode)
    {
        const std::string src = source_of("2026-06-02\n    acc = spot()\n    n = 1\n\n"
                                          "schedule(2026-06-03, 2027-05-31, 1D, TARGET, F)\n"
                                          "    acc = acc + spot()\n    n = n + 1\n\n"
                                          "2027-06-01\n    acc = acc + spot()\n    n = n + 1\n"
                                          "    pays max(acc / n - 100, 0)\n");
        // One case per distinct block: first date, schedule, last date.
        EXPECT_EQ(count(src, "    case "), 3u);
        EXPECT_EQ(count(src, "\n    {\n        double x0"), 3u) << "distinct bodies";
    }

    // A fuzzy if picks its mode from its degree and blends as the
    // interpreter, in plain operators (issue #361, lot 1).
    TEST(ScriptCudaCodegen, FuzzyIfsGenerate)
    {
        const std::string src = source_of("2027-06-01\n    if spot() > 100 then pays 1 else pays 0 endIf\n", true);
        EXPECT_NE(src.find("qm_up("), std::string::npos) << src;
        EXPECT_NE(src.find("<= 0.0 ? 1 : ("), std::string::npos) << src;
        EXPECT_EQ(src.find("_rn("), std::string::npos) << src;
    }

    // What cannot be generated is refused with a reason (the interpreter
    // runs): no IR, or a bridge survival under a stochastic variance. Under
    // Black-Scholes the survival is generated (WP 27 §14.12).
    TEST(ScriptCudaCodegen, WhatCannotBeGeneratedIsRefused)
    {
        EXPECT_FALSE(scripting::cuda_path_source(scripting::ir::Script{}, 0, 1, scripting::PathKernel::Price).why.empty());
        const ScriptedProduct<Real> product("2027-06-01\n    pays survivalAbove(80) * spot()\n", kCtx);
        const int n = static_cast<int>(product.n_underlyings());
        const scripting::CudaSource heston = scripting::cuda_path_source(
            product.ir(), static_cast<int>(DeviceModel::Kind::Heston), n, scripting::PathKernel::Price);
        EXPECT_TRUE(heston.source.empty());
        EXPECT_NE(heston.why.find("survival"), std::string::npos) << heston.why;
        const scripting::CudaSource bs = scripting::cuda_path_source(
            product.ir(), static_cast<int>(DeviceModel::Kind::BlackScholes), n, scripting::PathKernel::Price);
        EXPECT_FALSE(bs.source.empty()) << bs.why;
    }

    // Lot L1b of blueprint/wp/27-ir-ad.md: with its numbers as terms, a
    // product's kernel depends on its shape alone -- another strike, another
    // barrier, another number of dates give the same source, hence the same
    // compiled kernel.
    TEST(ScriptCudaCodegen, TermsAndDatesAreDataNotCode)
    {
        const auto up_and_out = [](double strike, double barrier, int months, bool terms)
        {
            std::string script = "2026-07-01\n    alive = 1\n";
            for (int m = 1; m <= months; ++m)
            {
                char date[32]; // room for any int the format could print (-Wformat-truncation)
                std::snprintf(date, sizeof date, "20%02d-%02d-01", 26 + (6 + m) / 12, 1 + (6 + m) % 12);
                script += std::string(date) + "\n    if spot() >= " + std::to_string(barrier) +
                          " then alive = 0 endIf\n";
            }
            script += "2030-01-02\n    pays alive * max(spot() - " + std::to_string(strike) + ", 0)\n";
            ScriptSettings ss;
            ss.terms_as_parameters = terms;
            const ScriptedProduct<Real> product(script, kCtx, ss);
            const scripting::CudaSource src = scripting::cuda_path_source(product.ir(), 0, static_cast<int>(product.n_underlyings()), scripting::PathKernel::Price);
            EXPECT_TRUE(src.why.empty()) << src.why;
            return src.source;
        };
        const std::string a = up_and_out(100.0, 130.0, 12, true);
        EXPECT_EQ(a, up_and_out(95.0, 140.0, 12, true)) << "other terms";
        EXPECT_EQ(a, up_and_out(100.0, 130.0, 30, true)) << "other dates";
        EXPECT_NE(a.find("f->tm["), std::string::npos) << a;
        // A script with its numbers as constants: the terms are in the code.
        EXPECT_NE(up_and_out(100.0, 130.0, 12, false), up_and_out(95.0, 140.0, 12, false));
        // ... but its dates are data already.
        EXPECT_EQ(up_and_out(100.0, 130.0, 12, false), up_and_out(100.0, 130.0, 30, false));
    }

    // #376: a library product's smoothing width is a fraction of its initial
    // level, so its value in units of the spot moves with the spot every day.
    // With the terms as data it is data too: the price and the adjoint
    // kernels of a fuzzy product are the same source whatever the width --
    // one compiled kernel per product shape, as the warm-up prepares it.
    TEST(ScriptCudaCodegen, SmoothingWidthIsDataWithTheTerms)
    {
        const std::string script = "2026-07-01\n    alive = 1\n"
                                   "2026-10-01\n    if spot() >= 130 then alive = 0 endIf\n"
                                   "2027-01-04\n    if spot() >= 130 then alive = 0 endIf\n"
                                   "    pays alive * max(spot() - 100, 0)\n";
        const auto source = [&](double eps, bool terms, scripting::PathKernel kernel)
        {
            ScriptSettings ss;
            ss.fuzzy = true;
            ss.default_eps = eps;
            ss.terms_as_parameters = terms;
            const ScriptedProduct<Real> product(script, kCtx, ss);
            const scripting::CudaSource src =
                scripting::cuda_path_source(product.ir(), 0, static_cast<int>(product.n_underlyings()), kernel);
            EXPECT_TRUE(src.why.empty()) << src.why;
            return src.source;
        };
        for (const auto kernel : {scripting::PathKernel::Price, scripting::PathKernel::Adjoint})
        {
            const std::string a = source(3.0, true, kernel);
            EXPECT_NE(a.find("qm_up("), std::string::npos) << a;
            EXPECT_EQ(a, source(21.54389999999999, true, kernel)) << "another width, the same kernel";
            // a user's script keeps its numbers, the width with them, as constants
            EXPECT_NE(source(3.0, false, kernel), source(21.54389999999999, false, kernel));
        }
    }

    TEST(ScriptCudaCodegen, SpecIsWrittenAsConstants)
    {
        scripting::CudaKernelSpec spec;
        spec.model_kind = 1;
        spec.n_assets = 3;
        spec.sobol = true;
        spec.antithetic = false;
        const std::string src = scripting::cuda_spec_source(spec);
        EXPECT_NE(src.find("qm_spec_kind() { return 1; }"), std::string::npos) << src;
        EXPECT_NE(src.find("qm_spec_n_assets() { return 3; }"), std::string::npos);
        EXPECT_NE(src.find("qm_spec_sobol() { return 1; }"), std::string::npos);
        EXPECT_NE(src.find("qm_spec_antithetic() { return 0; }"), std::string::npos);
    }

    // Issue #560: the forward curve's number of pillars, which changes with
    // each day's option chain, is the request's data. Every library script on
    // one underlying, under each model the GPU differentiates on a curve,
    // gives the same adjoint source whatever the curve's pillar count -- so
    // its kernel can be compiled before any market is known (at the image's
    // build) and serves every curve.
    TEST(ScriptCudaCodegen, AdjointSourceDoesNotDependOnThePillarCount)
    {
        using Kind = DeviceModel::Kind;
        int n = 0;
        for (const auto &entry : std::filesystem::directory_iterator(QM_PRODUCT_LIBRARY_DIR))
        {
            if (entry.path().extension() != ".qms")
                continue;
            std::ifstream in(entry.path());
            std::stringstream text;
            text << in.rdbuf();
            if (library_script_has_exercise(text.str()))
                continue;
            ScriptSettings ss;
            ss.terms_as_parameters = true;
            std::unique_ptr<ScriptedProduct<Real>> product;
            try
            {
                product = std::make_unique<ScriptedProduct<Real>>(text.str(), kCtx, ss);
            }
            catch (const std::exception &)
            {
                continue; // a rates script: no equity model
            }
            if (product->n_underlyings() != 1)
                continue;
            for (Kind kind : {Kind::BlackScholes, Kind::LocalVol, Kind::Heston, Kind::SLV, Kind::RoughBergomi})
            {
                const auto adjoint = [&](int pillars)
                {
                    return scripting::cuda_path_source(product->ir(), static_cast<int>(kind), 1,
                                                       scripting::PathKernel::Adjoint, false, false, false, true,
                                                       pillars);
                };
                const scripting::CudaSource few = adjoint(3);
                if (!few.why.empty())
                    continue; // a script the model's IR does not cover
                const scripting::CudaSource many = adjoint(61);
                ASSERT_TRUE(many.why.empty()) << entry.path().stem() << ": " << many.why;
                EXPECT_EQ(few.source, many.source) << entry.path().stem() << " under kind " << static_cast<int>(kind);
                EXPECT_EQ(few.grid_writes_step, many.grid_writes_step);
                EXPECT_EQ(few.grid_writes_event, many.grid_writes_event);
                EXPECT_EQ(few.source.find("qm_n_pillars"), std::string::npos);
                EXPECT_NE(few.source.find("f->pil_stride"), std::string::npos) << "the pillars' adjoints are written";
                ++n;
            }
        }
        EXPECT_GT(n, 100);
    }

} // namespace quantModeling
