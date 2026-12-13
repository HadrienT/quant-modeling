#ifndef UTILS_RNG_HPP
#define UTILS_RNG_HPP

#include "quantModeling/core/platform.hpp"

#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

struct Pcg32
{
    using result_type = uint32_t;

    uint64_t state = 0;
    uint64_t inc = 0; // stream selector (odd)

    // Host and device: the GPU SABR paths draw the CPU route's stream (#600).
    QM_HOST_DEVICE Pcg32(uint64_t seed, uint64_t stream_id)
    {
        // stream_id defines an independant stream (inc must be odd)
        inc = (stream_id << 1u) | 1u;
        seed_rng(seed);
    }

    QM_HOST_DEVICE void seed_rng(uint64_t seed)
    {
        state = 0;
        (*this)();
        state += seed;
        (*this)();
    }

    QM_HOST_DEVICE uint32_t operator()()
    {
        uint64_t oldstate = state;
        state = oldstate * 6364136223846793005ULL + inc;
        uint32_t xorshifted =
            static_cast<uint32_t>(((oldstate >> 18u) ^ oldstate) >> 27u);
        uint32_t rot = static_cast<uint32_t>(oldstate >> 59u);
        return (xorshifted >> rot) | (xorshifted << ((-rot) & 31));
    }

    /**
     * @brief Jump `n` draws ahead (or behind, via wraparound) in O(log n),
     *        without generating them (blueprint/wp/17-aad.md §8.2).
     *
     * The state transition state' = state*mult + inc is an affine map;
     * applying it n times is itself affine, state' = acc_mult*state +
     * acc_plus, and acc_mult/acc_plus telescope under repeated squaring
     * exactly the way a fast power does -- this is the standard PCG-library
     * "advance" trick (O'Neill, 2014), not something specific to this repo.
     * All arithmetic is mod 2^64 via natural uint64_t overflow.
     */
    QM_HOST_DEVICE void skip(uint64_t n)
    {
        uint64_t cur_mult = 6364136223846793005ULL;
        uint64_t cur_plus = inc;
        uint64_t acc_mult = 1u, acc_plus = 0u;
        while (n > 0)
        {
            if (n & 1u)
            {
                acc_mult *= cur_mult;
                acc_plus = acc_plus * cur_mult + cur_plus;
            }
            cur_plus = (cur_mult + 1u) * cur_plus;
            cur_mult *= cur_mult;
            n >>= 1u;
        }
        state = acc_mult * state + acc_plus;
    }

    static constexpr uint32_t min() { return 0u; }
    static constexpr uint32_t max() { return 0xFFFFFFFFu; }
};

QM_HOST_DEVICE inline double uniform01(Pcg32 &rng)
{
    constexpr double inv = 1.0 / 4294967296.0; // 1 / (2^32)
    double u = (double(rng()) + 0.5) * inv;    // (0,1)
    return u;
}

/// Two independent gaussians from two uniforms of (0, 1), host and device.
QM_HOST_DEVICE inline void box_muller(double u1, double u2, double &z0, double &z1)
{
    using std::cos;
    using std::log;
    using std::sin;
    using std::sqrt;
    const double r = sqrt(-2.0 * log(u1));
    const double theta = 2.0 * M_PI * u2;
    z0 = r * cos(theta);
    z1 = r * sin(theta);
}

struct NormalBoxMuller
{
    bool hasSpare = false;
    double spare = 0.0;

    double operator()(Pcg32 &rng)
    {
        if (hasSpare)
        {
            hasSpare = false;
            return spare;
        }
        const double u1 = uniform01(rng); // u1 then u2: two statements, a fixed order
        const double u2 = uniform01(rng);
        double z0 = 0.0, z1 = 0.0;
        box_muller(u1, u2, z0, z1);
        spare = z1;
        hasSpare = true;
        return z0;
    }
};

struct RngFactory
{
    uint64_t master_seed;
    explicit RngFactory(uint64_t seed)
        : master_seed(seed) {}

    Pcg32 make(uint64_t stream_id) const { return Pcg32(master_seed, stream_id); }
};

/**
 * Wrapper for Gaussian generator that supports antithetic variance reduction.
 * When antithetic mode is enabled, successive calls return negated pairs:
 * call 1 -> z, call 2 -> -z, call 3 -> z', call 4 -> -z', etc.
 * This allows the caller to transparently get pairs without managing negation logic.
 */
struct AntitheticGaussianGenerator
{
    NormalBoxMuller inner;
    bool antithetic_enabled = false;
    int call_count = 0; // counts calls since stream_start=true for toggling negation

    /**
   * Get next Gaussian sample.
   * If antithetic_enabled: returns z on even calls, -z on odd calls
   * Otherwise: always returns z
   */
    double operator()(Pcg32 &rng)
    {
        double z = inner(rng);

        if (antithetic_enabled)
        {
            // Alternate: even calls return z, odd calls return -z
            if ((call_count & 1) == 1)
                z = -z;
            ++call_count;
        }

        return z;
    }

    void enable_antithetic() { antithetic_enabled = true; }
};

#endif // UTILS_RNG_HPP