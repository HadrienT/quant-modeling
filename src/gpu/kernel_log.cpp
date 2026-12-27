#include "quantModeling/gpu/kernel_log.hpp"

#include <mutex>
#include <utility>

namespace quantModeling::gpu
{
    struct KernelScope
    {
        std::mutex mu;
        std::vector<KernelLogEntry> entries;
        bool compile_only = false;
    };

    namespace
    {
        /// The calling thread's open scopes, innermost last.
        thread_local std::vector<std::shared_ptr<KernelScope>> scopes;
    } // namespace

    void begin_kernel_log(bool compile_only)
    {
        auto scope = std::make_shared<KernelScope>();
        scope->compile_only = compile_only || (!scopes.empty() && scopes.back()->compile_only);
        scopes.push_back(std::move(scope));
    }

    std::vector<KernelLogEntry> end_kernel_log()
    {
        if (scopes.empty())
            return {};
        std::shared_ptr<KernelScope> scope = std::move(scopes.back());
        scopes.pop_back();
        std::vector<KernelLogEntry> out;
        {
            const std::lock_guard<std::mutex> lock(scope->mu);
            out = scope->entries;
        }
        if (!scopes.empty())
        {
            KernelScope &parent = *scopes.back();
            const std::lock_guard<std::mutex> lock(parent.mu);
            parent.entries.insert(parent.entries.end(), out.begin(), out.end());
        }
        return out;
    }

    std::shared_ptr<KernelScope> current_kernel_scope() noexcept
    {
        return scopes.empty() ? nullptr : scopes.back();
    }

    void record_kernel(const KernelLogEntry &entry)
    {
        if (scopes.empty())
            return;
        KernelScope &scope = *scopes.back();
        const std::lock_guard<std::mutex> lock(scope.mu);
        scope.entries.push_back(entry);
    }

    bool kernel_compile_only() noexcept
    {
        return !scopes.empty() && scopes.back()->compile_only;
    }

    KernelScopeAdopt::KernelScopeAdopt(std::shared_ptr<KernelScope> scope)
    {
        if (scope)
        {
            scopes.push_back(std::move(scope));
            adopted_ = true;
        }
    }

    KernelScopeAdopt::~KernelScopeAdopt()
    {
        if (adopted_)
            scopes.pop_back();
    }

} // namespace quantModeling::gpu
