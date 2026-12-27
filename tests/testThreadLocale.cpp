#include <gtest/gtest.h>

#include <stdexcept>

#include "quantModeling/gpu/thread_locale.hpp"

// Issue #875: NVRTC leaves the calling thread set to the "C" locale. The
// CI has no NVRTC, so a function that does the same stands in for it here;
// tests/gpu/testGpuScriptJit.cpp checks the real compilation.

namespace quantModeling
{
    namespace
    {
        locale_t thread_locale()
        {
            return uselocale(static_cast<locale_t>(nullptr));
        }

        class ThreadLocaleTest : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                callee_ = newlocale(LC_ALL_MASK, "C", static_cast<locale_t>(nullptr));
                ASSERT_NE(callee_, static_cast<locale_t>(nullptr));
            }
            void TearDown() override
            {
                uselocale(LC_GLOBAL_LOCALE);
                freelocale(callee_);
            }

            /// Changes the thread's locale and returns without restoring it.
            void call_that_changes_the_locale() { uselocale(callee_); }

            locale_t callee_ = nullptr;
        };
    } // namespace

    TEST_F(ThreadLocaleTest, AThreadOnTheProcessLocaleGetsItBack)
    {
        ASSERT_EQ(thread_locale(), LC_GLOBAL_LOCALE);
        {
            const gpu::ThreadLocaleGuard guard;
            call_that_changes_the_locale();
            ASSERT_EQ(thread_locale(), callee_);
        }
        EXPECT_EQ(thread_locale(), LC_GLOBAL_LOCALE);
    }

    TEST_F(ThreadLocaleTest, AThreadWithItsOwnLocaleGetsItBack)
    {
        // Not "C": glibc returns one shared object for it, callee_ itself.
        const locale_t own = newlocale(LC_ALL_MASK, "C.UTF-8", static_cast<locale_t>(nullptr));
        ASSERT_NE(own, static_cast<locale_t>(nullptr));
        ASSERT_NE(own, callee_);
        uselocale(own);
        {
            const gpu::ThreadLocaleGuard guard;
            call_that_changes_the_locale();
        }
        EXPECT_EQ(thread_locale(), own);
        uselocale(LC_GLOBAL_LOCALE);
        freelocale(own);
    }

    TEST_F(ThreadLocaleTest, AnExceptionRestoresItToo)
    {
        try
        {
            const gpu::ThreadLocaleGuard guard;
            call_that_changes_the_locale();
            throw std::runtime_error("the compilation failed");
        }
        catch (const std::runtime_error &)
        {
        }
        EXPECT_EQ(thread_locale(), LC_GLOBAL_LOCALE);
    }
} // namespace quantModeling
