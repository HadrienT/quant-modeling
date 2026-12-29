#ifndef GPU_COMPILE_SLOT_HPP
#define GPU_COMPILE_SLOT_HPP

#include <condition_variable>
#include <mutex>

/**
 * @file compile_slot.hpp
 * @brief One kernel compilation at a time, a request's before the start-up
 *        rebuild's.
 *
 * On 2026-12-29 the rebuild of 1,596 stale kernels at the API's start held
 * the kernel cache's mutex through each compilation (about 6 s) and took it
 * back at once: every script priced on the GPU, its kernel ready or not,
 * waited behind several of them and timed out. The cache's mutex now covers
 * its maps alone, and compilations queue here.
 */
namespace quantModeling::gpu
{
    class CompileSlot
    {
      public:
        enum class Caller
        {
            Request,   ///< somebody waits for the kernel
            Background ///< the rebuild of the stale kernels: lets every request go first
        };

        /// Holds the slot for its life; the constructor waits for it.
        class Hold
        {
          public:
            Hold(CompileSlot &slot, Caller caller)
                : slot_(slot)
            {
                std::unique_lock<std::mutex> lock(slot_.mu_);
                if (caller == Caller::Request)
                {
                    ++slot_.requests_waiting_;
                    slot_.free_.wait(lock, [&]
                                     { return !slot_.busy_; });
                    --slot_.requests_waiting_;
                }
                else
                    slot_.free_.wait(lock, [&]
                                     { return !slot_.busy_ && slot_.requests_waiting_ == 0; });
                slot_.busy_ = true;
            }
            ~Hold()
            {
                {
                    const std::lock_guard<std::mutex> lock(slot_.mu_);
                    slot_.busy_ = false;
                }
                slot_.free_.notify_all();
            }
            Hold(const Hold &) = delete;
            Hold &operator=(const Hold &) = delete;

          private:
            CompileSlot &slot_;
        };

        /// Requests waiting for the slot. For tests.
        int requests_waiting()
        {
            const std::lock_guard<std::mutex> lock(mu_);
            return requests_waiting_;
        }

      private:
        std::mutex mu_;
        std::condition_variable free_;
        bool busy_ = false;
        int requests_waiting_ = 0;
    };
} // namespace quantModeling::gpu

#endif // GPU_COMPILE_SLOT_HPP
