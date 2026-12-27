#ifndef GPU_THREAD_LOCALE_HPP
#define GPU_THREAD_LOCALE_HPP

#include <locale.h>

/**
 * @file thread_locale.hpp
 * @brief Gives a thread its locale back after a call that changes it
 *        (issue #875).
 *
 * nvrtcCompileProgram (CUDA 12.4) returns with the calling thread in a "C"
 * locale of its own. The process's locale does not move, so setlocale() shows
 * nothing, but everything that asks the thread does: Python then opened text
 * files as ASCII when no encoding was given.
 */
namespace quantModeling::gpu
{
    /// The calling thread's locale (POSIX uselocale) when the guard is built,
    /// set again when it is destroyed. To be destroyed on the same thread.
    class ThreadLocaleGuard
    {
      public:
        ThreadLocaleGuard() noexcept
            : saved_(uselocale(static_cast<locale_t>(nullptr))) {}
        ~ThreadLocaleGuard() { uselocale(saved_); }
        ThreadLocaleGuard(const ThreadLocaleGuard &) = delete;
        ThreadLocaleGuard &operator=(const ThreadLocaleGuard &) = delete;

      private:
        locale_t saved_;
    };
} // namespace quantModeling::gpu

#endif // GPU_THREAD_LOCALE_HPP
