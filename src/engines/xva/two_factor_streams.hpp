#ifndef QM_SRC_ENGINES_XVA_TWO_FACTOR_STREAMS_HPP
#define QM_SRC_ENGINES_XVA_TWO_FACTOR_STREAMS_HPP

#include <cstddef>
#include <cstdint>

// The random streams of CrossCurrencyExposureEngine, shared by the simulation
// and its adjoint: both have to draw the same scenarios.

namespace quantModeling::xva_streams
{
    /// Xored with the seed. The domestic rate keeps the seed itself, the
    /// one-currency engine's.
    inline constexpr std::uint64_t kForeignStream = 0x9E3779B97F4A7C15ULL;
    inline constexpr std::uint64_t kFxStream = 0xC2B2AE3D27D4EB4FULL;

    /// The stream of asset k: the first one is `base`, the engine's with one
    /// asset; the others are spread by the finaliser of SplitMix64 (Steele,
    /// Lea & Flood 2014).
    inline constexpr std::uint64_t of_asset(std::uint64_t base, std::size_t k)
    {
        if (k == 0)
            return base;
        std::uint64_t x = base + 0x9E3779B97F4A7C15ULL * static_cast<std::uint64_t>(k);
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
        x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
        return x ^ (x >> 31);
    }
} // namespace quantModeling::xva_streams

#endif // QM_SRC_ENGINES_XVA_TWO_FACTOR_STREAMS_HPP
