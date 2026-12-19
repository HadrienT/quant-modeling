#ifndef QM_ENGINES_MC_SOBOL_BRIDGE_HPP
#define QM_ENGINES_MC_SOBOL_BRIDGE_HPP

#include <cstdint>
#include <vector>

#include "quantModeling/core/platform.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/sobol.hpp"

/**
 * @file sobol_bridge.hpp
 * @brief A Sobol point, through the Brownian bridge, as a model's gaussians --
 *        host and device (blueprint/wp/19-gpu.md §2.2, §2.4).
 *
 * What the generic engine does with SobolSequence and BridgedGaussians, point
 * by point and in place, on flat tables: point p of replicate b is
 * gray(p)'s XOR of the Joe-Kuo directions, XORed with replicate b's digital
 * shift (the shifts SobolSequence(dim, seed_b) draws), mapped by Phi^-1;
 * the bridge then consumes its coordinates by order of importance -- every
 * factor's W(T) first -- and hands back the model's increments in time
 * order. Same integers as the CPU, same arithmetic: the GPU's gaussians are
 * the CPU's up to the last ulps of the bridge's multiply-adds. Coordinates
 * past the Joe-Kuo table's 21 201 are SobolSequence's padding (issue #707),
 * Philox uniforms of (replicate key, point, coordinate): the bridge reads
 * them last, for the finest midpoints of the path.
 *
 * The bisection bridge needs the whole point before it writes the first
 * increment: `dim` doubles per path. On the device they live in per-thread
 * scratch in global memory (element j at base[j * stride], coalesced across
 * a warp) -- a local array would make the driver reserve it for every
 * thread the card can hold.
 */

namespace quantModeling::mc
{

    struct SobolBridgeView
    {
        const uint32_t *V = nullptr;     ///< min(dim, 21 201) x 32 direction integers, dimension-major
        const uint32_t *shift = nullptr; ///< replicates x dim digital shifts (Owen: the seeds)
        /// replicates padding keys (sobol_pad_key): the coordinates beyond
        /// the Joe-Kuo table's 21 201 (issue #707); read only then.
        const uint64_t *pad_key = nullptr;
        int dim = 0;
        bool owen = false;        ///< Owen's scrambling instead of the digital shift
        bool owen_nested = false; ///< with owen: a coin per node (owen_scramble_nested)
        /// The sequence's point a run's unit 0 is: a run prices points
        /// first_point .. first_point + n_units - 1 of every replicate
        /// (a multilevel level adding points, WP 26 §10.3).
        uint32_t first_point = 0;

        // Bridge (n == 0: the point is already in the model's time order).
        int n = 0, factors = 0, stride = 0;
        const int *bridge_index = nullptr, *left_index = nullptr, *right_index = nullptr;
        const double *left_weight = nullptr, *right_weight = nullptr, *std_dev = nullptr, *inv_sqrt_dt = nullptr;
        /// The principal-component construction instead of the bridge
        /// (row-major n x n, brownian_pca_matrix); null for the bridge.
        const double *pca = nullptr;

        // The same bridge run forward in time (SobolStream; built by
        // sobol_stream_tables). stream_levels == 0: not streamed.
        int stream_levels = 0;               ///< pending W values a factor keeps, at most
        const int *stream_begin = nullptr;   ///< n + 1: date s builds nodes stream_node[begin[s]..begin[s+1])
        const int *stream_node = nullptr;    ///< bridge variates, the date's own last
        const int *stream_pending = nullptr; ///< n: later dates already built before date s
    };

    /// Coordinate j of point p of replicate `rep`, as a gaussian.
    QM_HOST_DEVICE inline double sobol_coordinate(const SobolBridgeView &v, uint64_t rep, uint32_t p, int j)
    {
        // Owen's padding (issue #707): past the table, a Philox uniform
        // of (replicate, point, coordinate), as SobolSequence draws it.
        if (j >= sobol_detail::kMaxDimension)
            return inverse_normal_cdf(sobol_pad_uniform(v.pad_key[rep], p, static_cast<uint32_t>(j)));
        const uint32_t bits = sobol_randomise(sobol_point_bits_aligned(v.V + 32L * j, p),
                                              v.shift[rep * static_cast<uint64_t>(v.dim) + static_cast<uint64_t>(j)],
                                              v.owen, v.owen_nested);
        return inverse_normal_cdf(sobol_to_uniform(bits, 0u));
    }

    /**
     * @brief sobol_bridged_gaussians, one draw at a time in time order
     *        (issue #754): the same coordinates, weights and operations, so
     *        the same gaussians, in O(log n) memory a factor instead of O(n).
     *
     * The bisection is a binary tree over the dates. Read forward, date s
     * needs the nodes between it and the nearest later date already built:
     * each takes its left end from W(s - 1), just read, and its right end
     * from the last value pushed. What stays pending is the right ends of
     * the open intervals, one a level of the tree -- 15 values for 15 000
     * dates. state[k * stride]: per factor, W(s - 1) then the pending values.
     *
     * Each factor's draws must come in increasing date, every date once;
     * the factors are independent of each other.
     */
    struct SobolStream
    {
        const SobolBridgeView *view = nullptr; ///< null: not streamed
        uint64_t rep = 0;
        uint32_t point = 0;
        double *state = nullptr;
        long stride = 1;

        QM_HOST_DEVICE double draw(int d, int f) const
        {
            const SobolBridgeView &v = *view;
            if (f >= v.factors) // a step's other draws (jumps): no bridge
                return sobol_coordinate(v, rep, point,
                                        v.n * v.factors + d * (v.stride - v.factors) + f - v.factors);
            double *const row = state + static_cast<long>(f) * (v.stream_levels + 1) * stride;
            const double prev = d > 0 ? row[0] : 0.0;
            int pending = v.stream_pending[d];
            double w = pending > 0 ? row[pending * stride] : 0.0;
            const int end = v.stream_begin[d + 1];
            for (int e = v.stream_begin[d]; e < end; ++e)
            {
                const int i = v.stream_node[e];
                const double z = sobol_coordinate(v, rep, point, i * v.factors + f);
                w = i == 0 ? v.std_dev[0] * z : v.left_weight[i] * prev + v.right_weight[i] * w + v.std_dev[i] * z;
                if (e + 1 < end) // a later date: the right end of what follows
                    row[++pending * stride] = w;
            }
            row[0] = w;
            return (w - prev) * v.inv_sqrt_dt[d];
        }
    };

    /**
     * @brief Point p of replicate `rep` as the model's gaussians, time order,
     *        into out[j * os]; pt[j * ps] is scratch for the raw point.
     */
    QM_HOST_DEVICE inline void sobol_bridged_gaussians(const SobolBridgeView &v, uint64_t rep, uint32_t p,
                                                       double *pt, long ps, double *out, long os)
    {
        auto coord = [&](int j)
        { return sobol_coordinate(v, rep, p, j); };
        if (v.n == 0)
        {
            for (int j = 0; j < v.dim; ++j)
                out[j * os] = coord(j);
            return;
        }
        // The principal components read each coordinate n times: they take
        // the whole point first. The bridge reads coordinate i * factors + f
        // once, in order: it generates it where it is read, with no pass of
        // `dim` doubles through the scratch (issue #419). Compiled prices,
        // Sobol, qm_script_jit_bench, one V100, 2026-12-02: asian_bs 26.70
        // -> 21.95 ms, barrier_bs 10.37 -> 8.18, the same bits; with the
        // vector loads of sobol_point_bits_aligned, 20.12 and 7.44.
        if (v.pca != nullptr)
            for (int j = 0; j < v.dim; ++j)
                pt[j * ps] = coord(j);

        // BridgedGaussians::map, in place: W(t_s) of factor f is written into
        // the slot of its increment, then turned into increments backwards.
        const int extra = v.stride - v.factors;
        for (int f = 0; f < v.factors; ++f)
        {
            auto w = [&](int s) -> double &
            { return out[(static_cast<long>(s) * v.stride + f) * os]; };
            auto z = [&](int i)
            {
                return v.pca != nullptr ? pt[(static_cast<long>(i) * v.factors + f) * ps]
                                        : coord(i * v.factors + f);
            };
            if (v.pca != nullptr)
                for (int s = 0; s < v.n; ++s)
                {
                    double acc = 0.0;
                    for (int i = 0; i < v.n; ++i)
                        acc += v.pca[static_cast<long>(s) * v.n + i] * z(i);
                    w(s) = acc;
                }
            else
            {
                w(v.n - 1) = v.std_dev[0] * z(0);
                for (int i = 1; i < v.n; ++i)
                {
                    const int j = v.left_index[i];
                    const int k = v.right_index[i];
                    const double wj = (j != 0) ? w(j - 1) : 0.0;
                    w(v.bridge_index[i]) = v.left_weight[i] * wj + v.right_weight[i] * w(k) + v.std_dev[i] * z(i);
                }
            }
            for (int s = v.n - 1; s >= 0; --s)
            {
                const double prev = s > 0 ? w(s - 1) : 0.0;
                w(s) = (w(s) - prev) * v.inv_sqrt_dt[s];
            }
        }
        for (int s = 0; s < v.n; ++s)
            for (int e = 0; e < extra; ++e)
            {
                const int j = v.n * v.factors + s * extra + e;
                out[(static_cast<long>(s) * v.stride + v.factors + e) * os] =
                    v.pca != nullptr ? pt[static_cast<long>(j) * ps] : coord(j);
            }
    }

    /// The tables of a Sobol RQMC run, in host memory (built by
    /// sobol_tables(), engines/mc/sobol_bridge_host.hpp).
    struct SobolTables
    {
        std::vector<uint32_t> V, shift;
        std::vector<uint64_t> pad_key; ///< one per replicate (see SobolBridgeView)
        std::vector<int> bridge_index, left_index, right_index;
        std::vector<double> left_weight, right_weight, std_dev, inv_sqrt_dt;
        std::vector<double> pca; ///< the principal components; empty for the bridge
        int dim = 0, n = 0, factors = 0, stride = 0;
        int replicates = 0;
        bool owen = false;
        bool owen_nested = false;
        uint32_t first_point = 0; ///< see SobolBridgeView

        bool bridged() const { return n > 0; }

        /// A view over this host memory.
        SobolBridgeView view() const
        {
            SobolBridgeView v;
            v.V = V.data();
            v.shift = shift.data();
            v.pad_key = pad_key.data();
            v.dim = dim;
            v.owen = owen;
            v.owen_nested = owen_nested;
            v.pca = pca.empty() ? nullptr : pca.data();
            v.first_point = first_point;
            v.n = n;
            v.factors = factors;
            v.stride = stride;
            if (n > 0)
            {
                v.bridge_index = bridge_index.data();
                v.left_index = left_index.data();
                v.right_index = right_index.data();
                v.left_weight = left_weight.data();
                v.right_weight = right_weight.data();
                v.std_dev = std_dev.data();
                v.inv_sqrt_dt = inv_sqrt_dt.data();
            }
            return v;
        }
    };

} // namespace quantModeling::mc

#endif // QM_ENGINES_MC_SOBOL_BRIDGE_HPP
