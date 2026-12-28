#ifndef ENGINE_MC_FAR_FIELD_SUMS_HPP
#define ENGINE_MC_FAR_FIELD_SUMS_HPP

#include "quantModeling/core/types.hpp"

#include <algorithm>
#include <cstddef>

namespace quantModeling::mc
{

    /**
     * far[i] = sum_{k=2..i} b[k] dW1[i-k+1] for i = 1..n: the hybrid scheme's
     * discrete convolution (McCrickerd & Pakkanen eq. 1.3), O(n^2) a path and
     * pure double arithmetic (H fixed). b, dW1 and far hold n + 1 entries,
     * entry 0 unused. Each sum runs over k in increasing order from 0.0, but
     * kLanes consecutive i are carried together: at a given k their terms
     * read contiguous dW1 entries and the chains are independent, which the
     * compiler vectorises without reassociating any sum. The bits are those
     * of the plain double loop as long as multiply-adds are not fused, which
     * the build's flags see to on x86-64 (CMakeLists.txt).
     *
     * Measured 2026-11-16 in RoughBergomiSimModel (server, one thread, a
     * one-year path on the daily grid, with the compensator table):
     * generate_path 45.1 -> 19.9 us a path.
     */
    inline void far_field_sums(const Real *b, const Real *dW1, std::size_t n, Real *far)
    {
        constexpr std::size_t kLanes = 8;
        if (n == 0)
            return;
        far[1] = 0.0;
        for (std::size_t i0 = 2; i0 <= n; i0 += kLanes)
        {
            const std::size_t lanes = std::min(kLanes, n - i0 + 1);
            Real acc[kLanes] = {};
            // Every lane has the terms k = 2..i0.
            for (std::size_t k = 2; k <= i0; ++k)
            {
                const Real bk = b[k];
                const Real *w = dW1 + (i0 - k + 1);
                for (std::size_t l = 0; l < kLanes; ++l)
                    acc[l] += bk * w[l < lanes ? l : 0];
            }
            // Lane l carries on with k = i0 + 1..i0 + l, in order.
            for (std::size_t l = 1; l < lanes; ++l)
                for (std::size_t k = i0 + 1; k <= i0 + l; ++k)
                    acc[l] += b[k] * dW1[i0 + l - k + 1];
            for (std::size_t l = 0; l < lanes; ++l)
                far[i0 + l] = acc[l];
        }
    }

} // namespace quantModeling::mc

#endif
