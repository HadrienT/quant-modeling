#ifndef QM_UTILS_STOP_POLL_HPP
#define QM_UTILS_STOP_POLL_HPP

#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <utility>

namespace quantModeling
{

    /// A simulation its caller stopped (#981). Like CalibrationStopped, not a
    /// PricingError nor a std::runtime_error on purpose: it is no refusal of
    /// the inputs, and no fallback may catch it as one.
    struct SimulationStopped final : std::exception
    {
        const char *what() const noexcept override { return "the simulation was stopped by its caller"; }
    };

    /**
     * @brief A caller's stop test, cheap enough to be read on every path by
     *        every thread of a simulation (#981).
     *
     * The test itself may be dear (the API's takes Python's GIL), so one
     * thread at a time calls it, at most once per kPeriod; the others read two
     * atomics, and the clock once in kStride calls. Once the test has said
     * stop, every later check() throws: the tasks still queued end at once.
     * It draws nothing and changes no value of a run that is not stopped.
     */
    class StopPoll
    {
      public:
        using Clock = std::chrono::steady_clock;
        static constexpr Clock::duration kPeriod = std::chrono::milliseconds(50);
        static constexpr unsigned kStride = 16; ///< a power of two

        explicit StopPoll(std::function<bool()> test)
            : test_(std::move(test)) {}

        /// Throws SimulationStopped once the caller has given up.
        void check()
        {
            if (stopped_.load(std::memory_order_relaxed))
                throw SimulationStopped();
            thread_local unsigned calls = 0;
            if ((calls++ & (kStride - 1)) != 0)
                return;
            const Clock::rep now = Clock::now().time_since_epoch().count();
            Clock::rep next = next_.load(std::memory_order_relaxed);
            if (now < next || !next_.compare_exchange_strong(next, now + kPeriod.count(), std::memory_order_relaxed))
                return;
            if (test_())
            {
                stopped_.store(true, std::memory_order_relaxed);
                throw SimulationStopped();
            }
        }

      private:
        std::function<bool()> test_;
        /// On a cache line of its own: every thread reads it on every path.
        alignas(64) std::atomic<bool> stopped_{false};
        std::atomic<Clock::rep> next_{0};
    };

} // namespace quantModeling

#endif // QM_UTILS_STOP_POLL_HPP
