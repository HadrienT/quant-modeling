#include <gtest/gtest.h>

#include "../support/cpu_gpu_tolerance.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <locale.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/kernel_log.hpp"
#include "quantModeling/gpu/script.hpp"
#include "quantModeling/instruments/scripted_product.hpp"

#include "library_scripts.hpp"

// Lot P1b of blueprint/wp/26-performance.md: a script's events compiled to
// CUDA at run time (NVRTC, linked into the kernel by nvJitLink) give the
// interpreter's result bit for bit -- every library script, crisp and fuzzy,
// on every GPU model, Philox and Sobol.

namespace quantModeling
{
    namespace
    {
        using namespace gpu_test;

        /// QM_SCRIPT_JIT for the scope: "0" runs the interpreter.
        struct JitSwitch
        {
            explicit JitSwitch(bool on) { setenv("QM_SCRIPT_JIT", on ? "1" : "0", 1); }
            ~JitSwitch() { unsetenv("QM_SCRIPT_JIT"); }
            JitSwitch(const JitSwitch &) = delete;
            JitSwitch &operator=(const JitSwitch &) = delete;
        };

        PricingSettings settings(SamplerKind sampler)
        {
            PricingSettings s;
            s.mc_paths = 8192;
            s.mc_seed = 17;
            s.mc_antithetic = true;
            s.mc_rng = RngKind::Philox;
            s.mc_sampler = sampler;
            s.mc_device = ComputeDevice::Gpu;
            return s;
        }

        bool same_bits(double a, double b)
        {
            return std::memcmp(&a, &b, sizeof a) == 0;
        }

        void expect_compiled_equals_interpreted(Dyn dyn, bool fuzzy, bool single_asset_only, SamplerKind sampler,
                                                bool terms = false)
        {
            int compared = 0;
            for (const auto &s : library_for_the_interpreter())
            {
                ScriptSettings ss;
                ss.fuzzy = fuzzy;
                ss.terms_as_parameters = terms; // the compiled kernel alone reads them: the oracle does not move
                const ScriptedProduct<Real> product(s.source, kCtx, ss);
                if (single_asset_only && product.n_underlyings() > 1)
                    continue;
                auto m1 = model(dyn, product.n_underlyings());
                auto m2 = model(dyn, product.n_underlyings());
                SimulationMCResult interpreted, compiled;
                {
                    const JitSwitch off(false);
                    interpreted = simulate_script(product, *m1, settings(sampler));
                }
                {
                    const JitSwitch on(true);
                    compiled = simulate_script(product, *m2, settings(sampler));
                }
                const std::string what = s.name + (fuzzy ? " (fuzzy)" : "");
                ASSERT_EQ(compiled.device, "gpu") << what << ": " << compiled.diagnostics;
                EXPECT_NE(compiled.diagnostics.find("compiled script"), std::string::npos)
                    << what << ": " << compiled.diagnostics;
                EXPECT_NE(interpreted.diagnostics.find("interpreted bytecode"), std::string::npos)
                    << what << ": " << interpreted.diagnostics;
                // Within the CPU/GPU tolerance since FMA contraction came
                // back (2026-11-16); the bits before.
                EXPECT_NEAR(compiled.npv(), interpreted.npv(), test_support::price_tolerance(interpreted.npv()))
                    << what << ": compiled " << compiled.npv() << ", interpreted " << interpreted.npv() << " (diff "
                    << compiled.npv() - interpreted.npv() << ")";
                EXPECT_NEAR(compiled.std_error(), interpreted.std_error(),
                            test_support::kCpuGpuRiskRel * interpreted.std_error())
                    << what;
                ++compared;
            }
            EXPECT_GT(compared, 0);
        }
    } // namespace

    class GpuScriptJitTest : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            if (gpu::device_count() == 0)
                GTEST_SKIP() << "no CUDA device";
        }
    };

    TEST_F(GpuScriptJitTest, BlackScholesHardWithinTolerance)
    {
        expect_compiled_equals_interpreted(Dyn::BlackScholes, false, false, SamplerKind::PseudoRandom);
    }
    TEST_F(GpuScriptJitTest, BlackScholesFuzzyWithinTolerance)
    {
        expect_compiled_equals_interpreted(Dyn::BlackScholes, true, false, SamplerKind::PseudoRandom);
    }
    TEST_F(GpuScriptJitTest, BlackScholesSobolWithinTolerance)
    {
        expect_compiled_equals_interpreted(Dyn::BlackScholes, false, false, SamplerKind::Sobol);
    }
    TEST_F(GpuScriptJitTest, LocalVolWithinTolerance)
    {
        expect_compiled_equals_interpreted(Dyn::LocalVol, false, true, SamplerKind::PseudoRandom);
    }
    TEST_F(GpuScriptJitTest, LocalVolFuzzySobolWithinTolerance)
    {
        expect_compiled_equals_interpreted(Dyn::LocalVol, true, true, SamplerKind::Sobol);
    }
    TEST_F(GpuScriptJitTest, HestonWithinTolerance)
    {
        expect_compiled_equals_interpreted(Dyn::Heston, false, true, SamplerKind::PseudoRandom);
    }
    TEST_F(GpuScriptJitTest, SlvFuzzyWithinTolerance)
    {
        expect_compiled_equals_interpreted(Dyn::SLV, true, true, SamplerKind::PseudoRandom);
    }

    // WP 27 lot L1b: the script's numbers read as terms, from data -- the
    // same bits as the interpreter, which holds them as constants.
    TEST_F(GpuScriptJitTest, TermsAsParametersBlackScholesWithinTolerance)
    {
        expect_compiled_equals_interpreted(Dyn::BlackScholes, false, false, SamplerKind::PseudoRandom, true);
    }
    TEST_F(GpuScriptJitTest, TermsAsParametersLocalVolFuzzySobolWithinTolerance)
    {
        expect_compiled_equals_interpreted(Dyn::LocalVol, true, true, SamplerKind::Sobol, true);
    }

    // A library product's terms are data (pricing_service.price_script's
    // `library`): a term sheet with other numbers runs the kernel already
    // built for the product, where a script with its numbers as constants
    // compiles again. What lets the warm-up build the catalogue's kernels
    // once for every term sheet (kernel_warmup.py).
    TEST_F(GpuScriptJitTest, AProductsTermSheetsShareOneKernel)
    {
        setenv("QM_KERNEL_CACHE", "0", 1); // memory only: the first price compiles
        // A shape no other test compiles.
        const auto script = [](const char *strike, const char *cap)
        {
            return std::string("2027-06-01\n    pays min(max(spot() - ") + strike + ", 0), " + cap +
                   ") * 0.37 + 0.011\n";
        };
        const auto price = [&](const std::string &source, bool terms)
        {
            ScriptSettings ss;
            ss.terms_as_parameters = terms;
            const ScriptedProduct<Real> product(source, kCtx, ss);
            auto m = model(Dyn::BlackScholes, 1);
            return simulate_script(product, *m, settings(SamplerKind::PseudoRandom));
        };
        const SimulationMCResult first = price(script("101.5", "40"), true);
        EXPECT_NE(first.diagnostics.find("compiled in"), std::string::npos) << first.diagnostics;
        const SimulationMCResult other = price(script("95.25", "25"), true);
        EXPECT_NE(other.diagnostics.find("NVRTC, cached"), std::string::npos) << other.diagnostics;
        EXPECT_FALSE(same_bits(other.npv(), first.npv())); // the terms did reach the kernel
        // As constants, the other numbers are another kernel.
        const SimulationMCResult constants = price(script("95.25", "25"), false);
        EXPECT_NE(constants.diagnostics.find("compiled in"), std::string::npos) << constants.diagnostics;
        EXPECT_NEAR(constants.npv(), other.npv(), test_support::price_tolerance(other.npv()));
        unsetenv("QM_KERNEL_CACHE");
    }

    // WP 27 lot L1b: a compiled kernel is stored on disk and read back by a
    // process that does not hold it -- the same bits, without compiling.
    TEST_F(GpuScriptJitTest, KernelsAreReadBackFromTheDiskCache)
    {
        const std::filesystem::path dir =
            std::filesystem::temp_directory_path() / ("qm-kernel-cache-" + std::to_string(::getpid()));
        std::filesystem::remove_all(dir);
        setenv("QM_KERNEL_CACHE_DIR", dir.c_str(), 1);
        ASSERT_EQ(gpu::script_kernel_cache_dir(), dir.string());

        // A script no other test compiles (its constant is its own).
        const std::string script = "2027-06-01\n    pays max(spot() - 101.2345, 0)\n";
        const ScriptedProduct<Real> product(script, kCtx);
        const auto price = [&]()
        {
            auto m = model(Dyn::BlackScholes, 1);
            return simulate_script(product, *m, settings(SamplerKind::PseudoRandom));
        };
        const SimulationMCResult first = price();
        EXPECT_NE(first.diagnostics.find("compiled in"), std::string::npos) << first.diagnostics;
        std::size_t files = 0;
        for (const auto &entry : std::filesystem::directory_iterator(dir))
            files += entry.path().extension() == ".qmk";
        EXPECT_EQ(files, 1u);

        EXPECT_NE(price().diagnostics.find("NVRTC, cached"), std::string::npos); // in memory

        gpu::forget_compiled_scripts(); // as a restart
        const SimulationMCResult again = price();
        EXPECT_NE(again.diagnostics.find("read from the kernel cache"), std::string::npos) << again.diagnostics;
        EXPECT_TRUE(same_bits(again.npv(), first.npv()));
        EXPECT_TRUE(same_bits(again.std_error(), first.std_error()));

        // A file that is not the kernel's is ignored: the script compiles.
        gpu::forget_compiled_scripts();
        for (const auto &entry : std::filesystem::directory_iterator(dir))
            std::filesystem::resize_file(entry.path(), 100);
        const SimulationMCResult rebuilt = price();
        EXPECT_NE(rebuilt.diagnostics.find("compiled in"), std::string::npos) << rebuilt.diagnostics;
        EXPECT_TRUE(same_bits(rebuilt.npv(), first.npv()));

        // A kernel linked with another build of the library (its header
        // names another embedded kernel) is stale: compiled again from the
        // source stored with it, and its file removed.
        gpu::forget_compiled_scripts();
        std::filesystem::path current;
        for (const auto &entry : std::filesystem::directory_iterator(dir))
            current = entry.path();
        const std::filesystem::path stale = dir / "0000000000000000-sm70.qmk";
        std::filesystem::rename(current, stale);
        {
            std::fstream f(stale, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(8); // the embedded kernel's hash
            const char other[8] = {1, 2, 3, 4, 5, 6, 7, 8};
            f.write(other, sizeof other);
        }
        const gpu::ScriptKernelsRebuilt r = gpu::rebuild_script_kernels(0);
        EXPECT_EQ(r.rebuilt, 1);
        EXPECT_EQ(r.failed, 0);
        EXPECT_FALSE(std::filesystem::exists(stale));
        EXPECT_TRUE(std::filesystem::exists(current));
        EXPECT_EQ(gpu::rebuild_script_kernels(0).current, 1);
        gpu::forget_compiled_scripts();
        const SimulationMCResult warm = price();
        EXPECT_NE(warm.diagnostics.find("read from the kernel cache"), std::string::npos) << warm.diagnostics;
        EXPECT_TRUE(same_bits(warm.npv(), first.npv()));

        // Off: nothing is read or written.
        setenv("QM_KERNEL_CACHE", "0", 1);
        EXPECT_TRUE(gpu::script_kernel_cache_dir().empty());
        unsetenv("QM_KERNEL_CACHE");
        unsetenv("QM_KERNEL_CACHE_DIR");
        std::filesystem::remove_all(dir);
    }

    // Issue #620: the development cache keeps this build's kernels and those
    // of older builds read within the age limit; an older build's kernel
    // unused for longer, and a temporary an interrupted write left, go. A
    // read refreshes its file's date.
    TEST_F(GpuScriptJitTest, PruningKeepsTheCurrentAndRecentlyUsedKernels)
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("qm-kernel-prune-" + std::to_string(::getpid()));
        fs::remove_all(dir);
        setenv("QM_KERNEL_CACHE_DIR", dir.c_str(), 1);
        const std::string script = "2027-06-01\n    pays max(spot() - 103.4567, 0)\n";
        const ScriptedProduct<Real> product(script, kCtx);
        const auto price = [&]()
        {
            auto m = model(Dyn::BlackScholes, 1);
            return simulate_script(product, *m, settings(SamplerKind::PseudoRandom));
        };
        gpu::forget_compiled_scripts();
        EXPECT_NE(price().diagnostics.find("compiled in"), std::string::npos);
        fs::path current;
        for (const auto &entry : fs::directory_iterator(dir))
            current = entry.path();
        ASSERT_FALSE(current.empty());

        const auto older_build = [&](const char *name)
        {
            const fs::path p = dir / name;
            fs::copy_file(current, p);
            std::fstream f(p, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(8); // the embedded kernel's hash
            const char other[8] = {1, 2, 3, 4, 5, 6, 7, 8};
            f.write(other, sizeof other);
            return p;
        };
        const auto days_ago = [](const fs::path &p, int days)
        { fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::hours(24 * days)); };
        const fs::path unused = older_build("0000000000000001-sm70.qmk");
        const fs::path in_use = older_build("0000000000000002-sm70.qmk");
        const fs::path abandoned = dir / "0000000000000003-sm70.qmk.tmp123";
        const fs::path foreign = dir / "notes.txt";
        std::ofstream(abandoned) << "half";
        std::ofstream(foreign) << "not the cache's";
        days_ago(unused, 10);
        days_ago(in_use, 2);
        days_ago(abandoned, 10);
        days_ago(foreign, 10);
        days_ago(current, 30); // this build's: kept whatever its age

        const gpu::ScriptKernelsPruned r = gpu::prune_script_kernels(7);
        EXPECT_EQ(r.current, 1);
        EXPECT_EQ(r.recent, 1);
        EXPECT_EQ(r.removed, 2);
        EXPECT_GT(r.removed_bytes, 0u);
        EXPECT_TRUE(fs::exists(current));
        EXPECT_TRUE(fs::exists(in_use));
        EXPECT_FALSE(fs::exists(unused));
        EXPECT_FALSE(fs::exists(abandoned));
        EXPECT_TRUE(fs::exists(foreign));

        // A read refreshes the date.
        gpu::forget_compiled_scripts();
        EXPECT_NE(price().diagnostics.find("read from the kernel cache"), std::string::npos);
        EXPECT_LT(fs::file_time_type::clock::now() - fs::last_write_time(current), std::chrono::hours(1));

        unsetenv("QM_KERNEL_CACHE_DIR");
        gpu::forget_compiled_scripts();
        fs::remove_all(dir);
    }

    // Issue #786: at a new build, a script nobody used within the limit is
    // removed, not compiled again, and one that is rebuilt keeps its date of
    // last use -- else every deployment makes the whole cache young again.
    TEST_F(GpuScriptJitTest, RebuildingDropsTheUnusedKernelsAndKeepsTheAgeOfTheOthers)
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("qm-kernel-rebuild-" + std::to_string(::getpid()));
        fs::remove_all(dir);
        setenv("QM_KERNEL_CACHE_DIR", dir.c_str(), 1);
        const std::string script = "2027-06-01\n    pays max(spot() - 103.7654, 0)\n";
        const ScriptedProduct<Real> product(script, kCtx);
        gpu::forget_compiled_scripts();
        auto m = model(Dyn::BlackScholes, 1);
        simulate_script(product, *m, settings(SamplerKind::PseudoRandom));
        fs::path current;
        for (const auto &entry : fs::directory_iterator(dir))
            current = entry.path();
        ASSERT_FALSE(current.empty());

        const fs::path stale = dir / "0000000000000001-sm70.qmk";
        const auto now = fs::file_time_type::clock::now();
        const auto age_the_cache = [&](int days)
        {
            fs::rename(current, stale);
            std::fstream f(stale, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(8); // the embedded kernel's hash
            const char other[8] = {1, 2, 3, 4, 5, 6, 7, 8};
            f.write(other, sizeof other);
            f.close();
            fs::last_write_time(stale, now - std::chrono::hours(24 * days));
            gpu::forget_compiled_scripts(); // as a restart
        };

        age_the_cache(10);
        gpu::ScriptKernelsRebuilt r = gpu::rebuild_script_kernels(0, 14);
        EXPECT_EQ(r.rebuilt, 1);
        EXPECT_EQ(r.dropped, 0);
        EXPECT_FALSE(fs::exists(stale));
        ASSERT_TRUE(fs::exists(current));
        const auto age = now - fs::last_write_time(current);
        EXPECT_GT(age, std::chrono::hours(24 * 10 - 1));
        EXPECT_LT(age, std::chrono::hours(24 * 10 + 1));

        age_the_cache(15);
        r = gpu::rebuild_script_kernels(0, 14);
        EXPECT_EQ(r.rebuilt, 0);
        EXPECT_EQ(r.dropped, 1);
        EXPECT_TRUE(fs::is_empty(dir));

        unsetenv("QM_KERNEL_CACHE_DIR");
        gpu::forget_compiled_scripts();
        fs::remove_all(dir);
    }

    // The outage of 2026-12-29: while stale kernels compile again in the
    // background, a script whose kernel is ready prices at once.
    TEST_F(GpuScriptJitTest, AReadyKernelDoesNotWaitForTheRebuild)
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("qm-kernel-busy-" + std::to_string(::getpid()));
        fs::remove_all(dir);
        setenv("QM_KERNEL_CACHE_DIR", dir.c_str(), 1);
        gpu::forget_compiled_scripts();
        const auto price = [&](const std::string &strike)
        {
            const ScriptedProduct<Real> product("2027-06-01\n    pays max(spot() - " + strike + ", 0)\n", kCtx);
            auto m = model(Dyn::BlackScholes, 1);
            return simulate_script(product, *m, settings(SamplerKind::PseudoRandom));
        };
        constexpr int kStale = 3;
        for (const char *strike : {"104.1111", "104.2222", "104.3333"})
            price(strike);
        std::vector<fs::path> built;
        for (const auto &entry : fs::directory_iterator(dir))
            built.push_back(entry.path());
        ASSERT_EQ(built.size(), static_cast<std::size_t>(kStale));
        for (std::size_t i = 0; i < built.size(); ++i)
        {
            const fs::path stale = dir / ("000000000000000" + std::to_string(i) + "-sm70.qmk");
            fs::rename(built[i], stale);
            std::fstream f(stale, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(8); // the embedded kernel's hash
            const char other[8] = {1, 2, 3, 4, 5, 6, 7, 8};
            f.write(other, sizeof other);
        }
        gpu::forget_compiled_scripts();
        const std::string ready = "104.9999";
        const SimulationMCResult alone = price(ready);

        gpu::ScriptKernelsRebuilt r;
        std::atomic<bool> done{false};
        std::jthread rebuild( // joins if a price throws
            [&]
            {
                r = gpu::rebuild_script_kernels(0);
                done = true;
            });
        // A run takes the cache's mutex twice at least: held through the
        // compilations, it let through one run or two a kernel.
        int priced = 0;
        while (!done)
        {
            EXPECT_TRUE(same_bits(price(ready).npv(), alone.npv()));
            priced += !done;
        }
        rebuild.join();
        EXPECT_EQ(r.rebuilt, kStale);
        EXPECT_EQ(r.failed, 0);
        EXPECT_GE(priced, 5 * kStale);

        // Nor for the compilation another request asked for.
        done = false;
        std::jthread other(
            [&]
            {
                price("105.1111");
                done = true;
            });
        priced = 0;
        while (!done)
        {
            EXPECT_TRUE(same_bits(price(ready).npv(), alone.npv()));
            priced += !done;
        }
        other.join();
        EXPECT_GE(priced, 5);

        unsetenv("QM_KERNEL_CACHE_DIR");
        gpu::forget_compiled_scripts();
        fs::remove_all(dir);
    }

    // Issue #875: NVRTC leaves the thread it runs on set to the "C" locale;
    // compiling a script gives back the process's locale, or the thread's own
    // when it had one.
    TEST_F(GpuScriptJitTest, CompilingAScriptLeavesTheThreadsLocaleAlone)
    {
        setenv("QM_KERNEL_CACHE", "0", 1); // memory only: each price below compiles
        gpu::forget_compiled_scripts();
        const auto compile = [](const std::string &strike)
        {
            const ScriptedProduct<Real> product("2027-06-01\n    pays max(spot() - " + strike + ", 0) * 1.0371\n",
                                                kCtx);
            auto m = model(Dyn::BlackScholes, 1);
            const SimulationMCResult r = simulate_script(product, *m, settings(SamplerKind::PseudoRandom));
            EXPECT_NE(r.diagnostics.find("compiled in"), std::string::npos) << r.diagnostics;
        };
        const auto current = []
        { return uselocale(static_cast<locale_t>(nullptr)); };

        const locale_t before = current();
        compile("101.7");
        EXPECT_EQ(current(), before);

        // Not "C": glibc returns one shared object for it, the one NVRTC sets.
        const locale_t own = newlocale(LC_ALL_MASK, "C.UTF-8", static_cast<locale_t>(nullptr));
        ASSERT_NE(own, static_cast<locale_t>(nullptr));
        uselocale(own);
        compile("101.9");
        EXPECT_EQ(current(), own);
        uselocale(before);
        freelocale(own);

        unsetenv("QM_KERNEL_CACHE");
        gpu::forget_compiled_scripts();
    }

    // Issue #626: a kernel log says what each run did with its kernel -- one
    // compiled, then found loaded -- and records nothing without a scope.
    TEST_F(GpuScriptJitTest, TheKernelLogSaysWhatEachRunCompiled)
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("qm-kernel-log-" + std::to_string(::getpid()));
        fs::remove_all(dir);
        setenv("QM_KERNEL_CACHE_DIR", dir.c_str(), 1);
        const ScriptedProduct<Real> product("2027-06-01\n    pays max(spot() - 104.5678, 0)\n", kCtx);
        const auto price = [&]()
        {
            auto m = model(Dyn::BlackScholes, 1);
            return simulate_script(product, *m, settings(SamplerKind::PseudoRandom));
        };
        gpu::forget_compiled_scripts();
        gpu::begin_kernel_log();
        price();
        price();
        const std::vector<gpu::KernelLogEntry> log = gpu::end_kernel_log();
        ASSERT_EQ(log.size(), 2u);
        EXPECT_EQ(log[0].kind, gpu::KernelKind::Price);
        EXPECT_EQ(log[0].outcome, gpu::KernelOutcome::Compiled);
        EXPECT_GT(log[0].ms, 0.0);
        EXPECT_EQ(log[1].outcome, gpu::KernelOutcome::InMemory);
        EXPECT_EQ(log[1].ms, 0.0);

        price(); // no scope: nothing recorded, nothing changes
        EXPECT_TRUE(gpu::end_kernel_log().empty());
        unsetenv("QM_KERNEL_CACHE_DIR");
        gpu::forget_compiled_scripts();
        fs::remove_all(dir);
    }

    // Issue #626: under a compile-only scope a GPU run compiles its kernel and
    // launches nothing; Auto prices it on the CPU, and the next run outside
    // the scope finds the kernel compiled.
    TEST_F(GpuScriptJitTest, ACompileOnlyScopeCompilesAndLaunchesNothing)
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("qm-kernel-request-" + std::to_string(::getpid()));
        fs::remove_all(dir);
        setenv("QM_KERNEL_CACHE_DIR", dir.c_str(), 1);
        const ScriptedProduct<Real> product("2027-06-01\n    pays max(spot() - 105.6789, 0)\n", kCtx);
        const auto price = [&](ComputeDevice device)
        {
            auto m = model(Dyn::BlackScholes, 1);
            PricingSettings s = settings(SamplerKind::PseudoRandom);
            s.mc_device = device;
            return simulate_script(product, *m, s);
        };
        gpu::forget_compiled_scripts();
        gpu::begin_kernel_log(true);
        const SimulationMCResult stand_in = price(ComputeDevice::Auto);
        EXPECT_THROW(price(ComputeDevice::Gpu), gpu::KernelCompiledForRequest); // Gpu refuses the CPU
        const std::vector<gpu::KernelLogEntry> log = gpu::end_kernel_log();
        EXPECT_EQ(stand_in.device, "cpu") << stand_in.diagnostics;
        ASSERT_EQ(log.size(), 2u);
        EXPECT_EQ(log[0].outcome, gpu::KernelOutcome::Compiled);
        EXPECT_EQ(log[1].outcome, gpu::KernelOutcome::InMemory);

        gpu::begin_kernel_log();
        const SimulationMCResult real = price(ComputeDevice::Gpu);
        const std::vector<gpu::KernelLogEntry> after = gpu::end_kernel_log();
        EXPECT_EQ(real.device, "gpu");
        ASSERT_EQ(after.size(), 1u);
        EXPECT_EQ(after[0].outcome, gpu::KernelOutcome::InMemory);
        EXPECT_NEAR(real.npv(), stand_in.npv(), 6.0 * std::hypot(real.std_error(), stand_in.std_error()));

        // A script without a kernel (compilation off) is said, and not run.
        {
            const JitSwitch off(false);
            gpu::begin_kernel_log(true);
            EXPECT_EQ(price(ComputeDevice::Auto).device, "cpu");
            const std::vector<gpu::KernelLogEntry> interpreted = gpu::end_kernel_log();
            ASSERT_EQ(interpreted.size(), 1u);
            EXPECT_EQ(interpreted[0].outcome, gpu::KernelOutcome::Interpreted);
            EXPECT_NE(interpreted[0].why.find("QM_SCRIPT_JIT=0"), std::string::npos) << interpreted[0].why;
        }
        unsetenv("QM_KERNEL_CACHE_DIR");
        gpu::forget_compiled_scripts();
        fs::remove_all(dir);
    }

    // Issue #560: the kernels the production image was built with
    // (QM_KERNEL_BAKED_DIR, read-only) serve a process whose own cache lacks
    // them: read there instead of compiled, copied into the cache, the same
    // bits as the run that compiled them.
    TEST_F(GpuScriptJitTest, KernelsAreReadFromTheImagesDirectory)
    {
        const std::filesystem::path root =
            std::filesystem::temp_directory_path() / ("qm-kernel-baked-" + std::to_string(::getpid()));
        const std::filesystem::path baked = root / "baked", cache = root / "cache";
        std::filesystem::remove_all(root);
        const std::string script = "2027-06-01\n    pays max(spot() - 102.3456, 0)\n";
        const ScriptedProduct<Real> product(script, kCtx);
        const auto price = [&]()
        {
            auto m = model(Dyn::BlackScholes, 1);
            return simulate_script(product, *m, settings(SamplerKind::PseudoRandom));
        };
        setenv("QM_KERNEL_CACHE_DIR", baked.c_str(), 1);
        gpu::forget_compiled_scripts();
        const SimulationMCResult first = price(); // the image's build
        EXPECT_NE(first.diagnostics.find("compiled in"), std::string::npos) << first.diagnostics;

        setenv("QM_KERNEL_CACHE_DIR", cache.c_str(), 1);
        setenv("QM_KERNEL_BAKED_DIR", baked.c_str(), 1);
        gpu::forget_compiled_scripts(); // a process started from the image
        const SimulationMCResult served = price();
        EXPECT_NE(served.diagnostics.find("read from the kernel cache"), std::string::npos) << served.diagnostics;
        EXPECT_TRUE(same_bits(served.npv(), first.npv()));
        std::size_t copied = 0;
        for (const auto &entry : std::filesystem::directory_iterator(cache))
            copied += entry.path().extension() == ".qmk";
        EXPECT_EQ(copied, 1u) << "copied into the cache";

        // the cache off: the image's directory is not read either
        setenv("QM_KERNEL_CACHE", "0", 1);
        gpu::forget_compiled_scripts();
        EXPECT_NE(price().diagnostics.find("compiled in"), std::string::npos);
        unsetenv("QM_KERNEL_CACHE");
        unsetenv("QM_KERNEL_BAKED_DIR");
        unsetenv("QM_KERNEL_CACHE_DIR");
        gpu::forget_compiled_scripts();
        std::filesystem::remove_all(root);
    }

    // Spot control variates run on the compiled kernel too (WP 27, lot L2;
    // #239's "compiled control variates"): the regression samples, hence
    // the controlled estimate and its error, are the interpreter's bits.
    TEST_F(GpuScriptJitTest, SpotControlsWithinTolerance)
    {
        int compared = 0;
        for (const SamplerKind sampler : {SamplerKind::PseudoRandom, SamplerKind::Stratified})
            for (const auto &s : library_for_the_interpreter())
            {
                const ScriptedProduct<Real> product(s.source, kCtx);
                auto m1 = model(Dyn::BlackScholes, product.n_underlyings());
                auto m2 = model(Dyn::BlackScholes, product.n_underlyings());
                PricingSettings ps = settings(sampler);
                ps.mc_spot_control = true;
                SimulationMCResult interpreted, compiled;
                {
                    const JitSwitch off(false);
                    interpreted = simulate_script(product, *m1, ps);
                }
                {
                    const JitSwitch on(true);
                    compiled = simulate_script(product, *m2, ps);
                }
                if (compiled.diagnostics.find("spot control") == std::string::npos)
                    continue; // no control was kept for this script
                EXPECT_NE(compiled.diagnostics.find("compiled script"), std::string::npos)
                    << s.name << ": " << compiled.diagnostics;
                EXPECT_NE(interpreted.diagnostics.find("interpreted bytecode"), std::string::npos)
                    << s.name << ": " << interpreted.diagnostics;
                EXPECT_NEAR(compiled.npv(), interpreted.npv(), test_support::price_tolerance(interpreted.npv()))
                    << s.name << ": compiled " << compiled.npv() << ", interpreted " << interpreted.npv();
                EXPECT_NEAR(compiled.std_error(), interpreted.std_error(),
                            test_support::kCpuGpuRiskRel * interpreted.std_error())
                    << s.name;
                ++compared;
            }
        EXPECT_GT(compared, 20);
    }

} // namespace quantModeling
