#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

#include "quantModeling/gpu/compile_slot.hpp"

// The queue of the kernel compilations: one at a time, and the start-up
// rebuild never ahead of a request that waits.

namespace quantModeling::gpu
{
    namespace
    {
        using Caller = CompileSlot::Caller;

        void wait_for_requests(CompileSlot &slot, int n)
        {
            while (slot.requests_waiting() != n)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    } // namespace

    TEST(CompileSlot, OneHolderAtATime)
    {
        CompileSlot slot;
        std::atomic<int> inside{0}, most{0}, held{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t)
            threads.emplace_back(
                [&, t]
                {
                    for (int i = 0; i < 200; ++i)
                    {
                        const CompileSlot::Hold hold(slot, t % 2 ? Caller::Request : Caller::Background);
                        const int now = ++inside;
                        if (now > most)
                            most = now;
                        ++held;
                        --inside;
                    }
                });
        for (std::thread &t : threads)
            t.join();
        EXPECT_EQ(most, 1);
        EXPECT_EQ(held, 1600);
        EXPECT_EQ(slot.requests_waiting(), 0);
    }

    // The background asks first and the request second, while a third holds
    // the slot: the request gets it.
    TEST(CompileSlot, ARequestGoesBeforeABackgroundCallerThatWaited)
    {
        CompileSlot slot;
        std::mutex mu;
        std::vector<Caller> order;
        const auto take = [&](Caller caller)
        {
            const CompileSlot::Hold hold(slot, caller);
            const std::lock_guard<std::mutex> lock(mu);
            order.push_back(caller);
        };
        std::thread background, request;
        {
            const CompileSlot::Hold hold(slot, Caller::Background);
            background = std::thread(take, Caller::Background);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            request = std::thread(take, Caller::Request);
            wait_for_requests(slot, 1);
        }
        request.join();
        background.join();
        EXPECT_EQ(order, (std::vector<Caller>{Caller::Request, Caller::Background}));
    }

    // The outage of 2026-12-29: a caller that takes the slot back as soon as
    // it frees it. A request waits for the compilation under way, not for
    // the ones after it.
    TEST(CompileSlot, ARequestWaitsForOneBackgroundCompilationAtMost)
    {
        CompileSlot slot;
        std::atomic<bool> stop{false};
        std::atomic<int> started{0};
        std::thread rebuild(
            [&]
            {
                while (!stop)
                {
                    const CompileSlot::Hold hold(slot, Caller::Background);
                    ++started;
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            });
        while (started == 0)
            std::this_thread::yield();
        for (int i = 0; i < 20; ++i)
        {
            int at_request = 0;
            std::atomic<bool> served{false};
            std::thread request(
                [&]
                {
                    const CompileSlot::Hold hold(slot, Caller::Request);
                    at_request = started;
                    served = true;
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    // the background let the request finish
                    EXPECT_EQ(started, at_request);
                });
            while (slot.requests_waiting() == 0 && !served)
                std::this_thread::yield();
            const int when_waiting = started; // one that took the slot may not have counted itself yet
            request.join();
            EXPECT_LE(at_request, when_waiting + 1);
        }
        // A request that waits keeps the background out until it is served.
        std::thread first, second;
        int before = 0;
        {
            const CompileSlot::Hold hold(slot, Caller::Request);
            before = started;
            first = std::thread([&]
                                { const CompileSlot::Hold h(slot, Caller::Request); EXPECT_EQ(started, before); });
            second = std::thread([&]
                                 { const CompileSlot::Hold h(slot, Caller::Request); EXPECT_EQ(started, before); });
            wait_for_requests(slot, 2);
        }
        first.join();
        second.join();
        stop = true;
        rebuild.join();
    }
} // namespace quantModeling::gpu
