#ifndef QM_MODELS_LAZY_LABELS_HPP
#define QM_MODELS_LAZY_LABELS_HPP

#include <mutex>
#include <string>
#include <vector>

namespace quantModeling
{
    /**
     * A model's parameter labels, built on first request (issue 659). A
     * gridded model (local vol, SLV, multi-asset local vol) has one parameter
     * per grid node, and building "lvol[i,j]" for each of them in every
     * constructor and every per-thread clone cost milliseconds per pricing,
     * repeated for each bumped pricing, while only the adjoint risks read
     * them. The labels come from a builder that lists them in
     * set_param_pointers()' order; a copy starts empty and rebuilds on
     * demand. Thread-safe: the first readers wait for one build.
     */
    class LazyLabels
    {
      public:
        LazyLabels() = default;
        LazyLabels(const LazyLabels &) {}
        LazyLabels &operator=(const LazyLabels &)
        {
            invalidate();
            return *this;
        }

        /// The parameters changed (a forward curve's pillar shifts were added).
        void invalidate()
        {
            std::lock_guard<std::mutex> lock(mutex_);
            valid_ = false;
            labels_.clear();
        }

        template <class Build>
        const std::vector<std::string> &get(Build &&build) const
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!valid_)
            {
                labels_ = build();
                valid_ = true;
            }
            return labels_;
        }

      private:
        mutable std::mutex mutex_;
        mutable bool valid_ = false;
        mutable std::vector<std::string> labels_;
    };
} // namespace quantModeling

#endif // QM_MODELS_LAZY_LABELS_HPP
