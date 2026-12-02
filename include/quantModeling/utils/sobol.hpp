#ifndef UTILS_SOBOL_HPP
#define UTILS_SOBOL_HPP

#include <bit>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "quantModeling/core/types.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/rng.hpp"
#include "quantModeling/utils/sobol_directions.hpp"

namespace quantModeling
{

    /**
     * @brief Bits of point p of one Sobol dimension, computed directly:
     *        x_p = XOR of the direction integers V[b] over the set bits b of
     *        gray(p) = p ^ (p >> 1) (Gray-code ordering, as next_uniform()
     *        produces them: point 0 is 0, point 1 is V[0], ...).
     *
     * Integer arithmetic only: the CPU and the GPU get the same bits
     * (blueprint/wp/19-gpu.md §2.2, ADR-G2). `V` holds 32 integers.
     */
    QM_HOST_DEVICE inline uint32_t sobol_point_bits(const uint32_t *V, uint32_t p)
    {
        // Branchless: 32 fixed steps, each direction masked in or out, so
        // the threads of a warp never diverge (WP 26 §5, P1c). Same XORs,
        // same bits.
        const uint32_t g = p ^ (p >> 1);
        uint32_t x = 0;
        for (int b = 0; b < 32; ++b)
            x ^= V[b] & (0u - ((g >> b) & 1u));
        return x;
    }

    /**
     * @brief sobol_point_bits with V read as 8 vectors of 4 integers instead
     *        of 32 scalars, on the device; `V` must be 16-byte aligned (a
     *        device table's dimension starts at 128 bytes times d). The same
     *        XORs, so the same bits (issue #419): asian_bs's compiled price
     *        under Sobol 21.95 -> 20.12 ms, autocall_bs 3.24 -> 2.82 (one
     *        V100, 2026-12-02). Stopping the loop at gray(p)'s highest bit
     *        (17 directions, not 32, at 2^16 points) was slower, 23.6 ms:
     *        the loop no longer unrolls, and the directions are warp-uniform
     *        L1 hits anyway.
     */
    QM_HOST_DEVICE inline uint32_t sobol_point_bits_aligned(const uint32_t *V, uint32_t p)
    {
#ifdef __CUDA_ARCH__
        const uint32_t g = p ^ (p >> 1);
        const uint4 *V4 = reinterpret_cast<const uint4 *>(V);
        uint32_t x = 0;
#pragma unroll
        for (int q = 0; q < 8; ++q)
        {
            const uint4 d = V4[q];
            x ^= d.x & (0u - ((g >> (4 * q)) & 1u));
            x ^= d.y & (0u - ((g >> (4 * q + 1)) & 1u));
            x ^= d.z & (0u - ((g >> (4 * q + 2)) & 1u));
            x ^= d.w & (0u - ((g >> (4 * q + 3)) & 1u));
        }
        return x;
#else
        return sobol_point_bits(V, p);
#endif
    }

    /**
     * @brief Points per Sobol RQMC replicate for `paths` paths over
     *        `replicates` replicates: the power of two nearest to
     *        paths / replicates on a log scale (WP 26 §5, P1c).
     *
     * A digitally shifted Sobol net is balanced at 2^m points; a truncated
     * one (12 500 points, 200 000 paths over 16) was measured 1.2-2.9x less
     * efficient per path on smooth payoffs (call, Asian, autocall, worst-of;
     * a barrier is indifferent), 2026-11-11, issue #214. Nearest on a log
     * scale keeps the work within [1/sqrt 2, sqrt 2] of the request.
     */
    inline std::size_t sobol_points_per_replicate(std::size_t paths, std::size_t replicates)
    {
        const double nd = static_cast<double>(paths) / static_cast<double>(std::max<std::size_t>(1, replicates));
        if (nd <= 1.0)
            return 1;
        std::size_t lower = 1;
        while (static_cast<double>(lower * 2) <= nd)
            lower *= 2;
        // nd >= lower * sqrt(2), i.e. nd^2 >= 2 lower^2: the upper power is nearer.
        const double ld = static_cast<double>(lower);
        return nd * nd >= 2.0 * ld * ld ? lower * 2 : lower;
    }

    /// The uniform in (0,1) of a shifted coordinate -- same half-ulp offset
    /// as SobolSequence::next_uniform().
    QM_HOST_DEVICE inline double sobol_to_uniform(uint32_t bits, uint32_t shift)
    {
        constexpr double inv = 1.0 / 4294967296.0; // 2^-32
        return (static_cast<double>(bits ^ shift) + 0.5) * inv;
    }

    /// The 32 bits of x in reverse order.
    QM_HOST_DEVICE inline uint32_t reverse_bits32(uint32_t x)
    {
        x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);
        x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);
        x = ((x >> 4) & 0x0F0F0F0Fu) | ((x & 0x0F0F0F0Fu) << 4);
        x = ((x >> 8) & 0x00FF00FFu) | ((x & 0x00FF00FFu) << 8);
        return (x >> 16) | (x << 16);
    }

    /**
     * @brief Owen's nested uniform scrambling of one coordinate, by hashing
     *        (Burley, "Practical Hash-based Owen Scrambling", JCGT 9(4),
     *        2020, with Laine & Karras's permutation).
     *
     * On the bit-reversed integer, adding the seed and XORing with products
     * by even constants only carry a bit's influence towards more significant
     * positions: output bit k (from the top) depends only on the seed and on
     * the input's top k bits -- a random permutation of each elementary
     * interval's halves, nested, which is Owen's scrambling (a hash in place
     * of independent coin flips). Stateless: host and device, the same bits.
     */
    QM_HOST_DEVICE inline uint32_t owen_scramble(uint32_t x, uint32_t seed)
    {
        x = reverse_bits32(x);
        x += seed;
        x ^= x * 0x6c50b47cu;
        x ^= x * 0xb82f1e52u;
        x ^= x * 0xc7afe638u;
        x ^= x * 0x8d22f6e6u;
        return reverse_bits32(x);
    }

    /// A 32-bit integer hash with full avalanche (Wellons's "lowbias32"):
    /// every output bit depends on every input bit.
    QM_HOST_DEVICE inline uint32_t lowbias32(uint32_t x)
    {
        x ^= x >> 16;
        x *= 0x7feb352du;
        x ^= x >> 15;
        x *= 0x846ca68bu;
        x ^= x >> 16;
        return x;
    }

    /**
     * @brief Owen's nested uniform scrambling with a coin flip of its own at
     *        every node of the tree (Owen 1995; WP 26 #226).
     *
     * Bit k of the coordinate (from the top) is flipped by a random bit of
     * the node the top k bits lead to: node (1 << k) | prefix, its bit the
     * top bit of a full-avalanche hash of the node and the seed. Each flip is
     * then an independent coin, where owen_scramble's carries make the flips
     * of a level functions of one another -- the approximation of Burley's
     * hash (blueprint/wp/19-gpu.md §12). Thirty-two hashes a coordinate
     * against one; stateless, host and device, the same bits.
     */
    QM_HOST_DEVICE inline uint32_t owen_scramble_nested(uint32_t x, uint32_t seed)
    {
        const uint32_t s = lowbias32(seed ^ 0x5bd1e995u);
        uint32_t out = 0u;
        for (int k = 0; k < 32; ++k)
        {
            const uint32_t prefix = k == 0 ? 0u : x >> (32 - k);
            const uint32_t node = (1u << k) | prefix;
            const uint32_t flip = lowbias32(node + s) >> 31;
            out |= (((x >> (31 - k)) & 1u) ^ flip) << (31 - k);
        }
        return out;
    }

    /// A coordinate's randomised bits: the digital shift (XOR), or Owen's
    /// scrambling seeded by the same per-dimension word -- hashed
    /// (owen_scramble) or with a coin per node (`nested`,
    /// owen_scramble_nested).
    QM_HOST_DEVICE inline uint32_t sobol_randomise(uint32_t bits, uint32_t word, bool owen, bool nested = false)
    {
        if (!owen)
            return bits ^ word;
        return nested ? owen_scramble_nested(bits, word) : owen_scramble(bits, word);
    }

    /**
     * @brief Scrambled Sobol low-discrepancy sequence (up to 21 201 dimensions).
     *
     * - Direction numbers: Joe-Kuo "new-joe-kuo-6" (good 2-D projections).
     * - Gray-code generation: one XOR per dimension per point.
     * - Randomization: digital shift (per-dimension XOR mask drawn from a
     *   PCG32 stream). Running B independent shifts gives unbiased RQMC
     *   error bars: each shifted-sequence mean is one i.i.d. sample.
     *
     * One point = one Monte-Carlo path; the point's coordinates drive the
     * path's factors (e.g. one per time step, ordered by a Brownian bridge).
     */
    class SobolSequence
    {
      public:
        /**
         * @param dimension  coordinates per point (1..kMaxDimension)
         * @param scramble_seed seed of the digital-shift masks. Two sequences
         *        with different seeds are independent RQMC replicates.
         * @param owen randomise by Owen's scrambling (owen_scramble), seeded by
         *        the same per-dimension words, instead of the digital shift.
         * @param owen_nested with `owen`: a coin per node of the tree
         *        (owen_scramble_nested) rather than the hash.
         */
        explicit SobolSequence(int dimension, uint64_t scramble_seed = 0, bool owen = false,
                               bool owen_nested = false)
            : owen_(owen), owen_nested_(owen_nested), dim_(dimension), v_(static_cast<size_t>(dimension) * kBits), x_(static_cast<size_t>(dimension), 0u), shift_(static_cast<size_t>(dimension), 0u)
        {
            if (dimension < 1 || dimension > sobol_detail::kMaxDimension)
                throw InvalidInput("SobolSequence: dimension out of range [1, " +
                                   std::to_string(sobol_detail::kMaxDimension) + "]");

            for (int d = 0; d < dim_; ++d)
                init_directions(d, &v_[static_cast<size_t>(d) * kBits]);

            shift_ = shifts_for(dim_, scramble_seed);
        }

        /// The digital-shift masks of SobolSequence(dimension, scramble_seed)
        /// alone: what a table of many replicates needs of each, without
        /// building its direction integers again (they do not depend on the
        /// seed).
        static std::vector<uint32_t> shifts_for(int dimension, uint64_t scramble_seed)
        {
            std::vector<uint32_t> shift(static_cast<size_t>(dimension));
            Pcg32 rng(scramble_seed, /*stream_id=*/0x50b01u);
            for (uint32_t &s : shift)
                s = rng();
            return shift;
        }

        int dimension() const { return dim_; }

        /// Direction integers, 32 per dimension (dimension-major), and the
        /// digital-shift masks: what a GPU kernel needs to compute any
        /// point with sobol_point_bits() / sobol_to_uniform().
        std::span<const uint32_t> directions() const { return v_; }
        std::span<const uint32_t> shifts() const { return shift_; }

        /**
         * @brief Write the next point's coordinates (in (0,1)) into out.
         *
         * The digital shift is always applied; the raw first point (0,...,0)
         * therefore maps to the shift itself. Coordinates are offset by half
         * an ulp of the 32-bit grid so they never hit exactly 0 or 1 (safe
         * for the inverse normal CDF).
         */
        void next_uniform(std::span<double> out)
        {
            constexpr double inv = 1.0 / 4294967296.0; // 2^-32
            if (index_ > 0)
            {
                const int c = std::countr_zero(index_);
                for (int d = 0; d < dim_; ++d)
                    x_[static_cast<size_t>(d)] ^= v_[static_cast<size_t>(d) * kBits + static_cast<size_t>(c)];
            }
            ++index_;
            for (int d = 0; d < dim_; ++d)
            {
                const uint32_t u = sobol_randomise(x_[static_cast<size_t>(d)], shift_[static_cast<size_t>(d)], owen_, owen_nested_);
                out[static_cast<size_t>(d)] = (static_cast<double>(u) + 0.5) * inv;
            }
        }

        /**
         * @brief Jump directly to point `n` (0-based) in O(dim x 32), without
         *        generating the points in between (blueprint/wp/17-aad.md
         *        §8.2): the n-th coordinate along Gray-code digital nets is
         *        the XOR of the direction numbers at the set bits of
         *        gray(n) = n ^ (n >> 1), computed directly rather than by
         *        walking there one XOR at a time.
         *
         * After skip_to(n), the *next* next_uniform()/next_gaussian() call
         * returns point n -- i.e. skip_to(n) reproduces the state a fresh
         * sequence is in after exactly n calls (point n is the (n+1)-th
         * point produced, points being 0-based). Matches next_uniform()'s
         * own convention of applying that call's XOR update *before*
         * reading out x_, which is why this uses gray(n-1), not gray(n): the
         * pending update on the next call is what turns gray(n-1)'s
         * accumulated state into gray(n)'s.
         */
        void skip_to(std::uint32_t n)
        {
            for (int d = 0; d < dim_; ++d)
            {
                uint32_t x = 0;
                if (n > 0)
                {
                    uint32_t g = (n - 1) ^ ((n - 1) >> 1); // gray(n-1)
                    while (g != 0)
                    {
                        const int bit = std::countr_zero(g);
                        x ^= v_[static_cast<size_t>(d) * kBits + static_cast<size_t>(bit)];
                        g &= g - 1; // clear the lowest set bit
                    }
                }
                x_[static_cast<size_t>(d)] = x;
            }
            index_ = n;
        }

        /// Next point mapped through the inverse normal CDF (i.i.d. N(0,1)
        /// marginals per coordinate).
        void next_gaussian(std::span<double> out)
        {
            next_uniform(out);
            for (int d = 0; d < dim_; ++d)
                out[static_cast<size_t>(d)] = inverse_normal_cdf(out[static_cast<size_t>(d)]);
        }

      private:
        static constexpr int kBits = 32;

        /// Expand the direction integers V_1..V_32 of dimension index d (0-based).
        static void init_directions(int d, uint32_t *QM_RESTRICT V)
        {
            if (d == 0)
            {
                // First dimension: van der Corput in base 2.
                for (int k = 0; k < kBits; ++k)
                    V[k] = 1u << (31 - k);
                return;
            }
            using namespace sobol_detail;
            const int s = kS[d - 1];
            const uint32_t a = kA[d - 1];
            const uint32_t *m = &kM[kMOffset[d - 1]];

            for (int k = 0; k < s && k < kBits; ++k)
                V[k] = m[k] << (31 - k);
            for (int k = s; k < kBits; ++k)
            {
                V[k] = V[k - s] ^ (V[k - s] >> s);
                for (int j = 1; j < s; ++j)
                    if ((a >> (s - 1 - j)) & 1u)
                        V[k] ^= V[k - j];
            }
        }

        bool owen_ = false;
        bool owen_nested_ = false;
        int dim_;
        std::vector<uint32_t> v_;     // direction integers, v_[d * 32 + k]
        std::vector<uint32_t> x_;     // current Gray-code state per dimension
        std::vector<uint32_t> shift_; // digital-shift masks
        uint32_t index_ = 0;          // points generated so far
    };

    /**
     * @brief GaussianSource adapter over a Sobol sequence.
     *
     * Feeds MC kernels one coordinate at a time: a path consuming `dim`
     * gaussians reads the `dim` coordinates of one Sobol point in order.
     * The caller must size `dimension` to the exact number of draws per
     * path; kernels templated on GaussianSource then work unchanged.
     */
    class SobolGaussianSource
    {
      public:
        SobolGaussianSource(int dimension, uint64_t scramble_seed)
            : seq_(dimension, scramble_seed),
              buf_(static_cast<size_t>(dimension)),
              pos_(dimension) // force a refill on first call
        {
        }

        double next()
        {
            if (pos_ == seq_.dimension())
            {
                seq_.next_gaussian(buf_);
                pos_ = 0;
            }
            return buf_[static_cast<size_t>(pos_++)];
        }

      private:
        SobolSequence seq_;
        std::vector<double> buf_;
        int pos_;
    };

} // namespace quantModeling

#endif // UTILS_SOBOL_HPP
