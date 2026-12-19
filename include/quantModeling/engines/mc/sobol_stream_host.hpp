#ifndef QM_ENGINES_MC_SOBOL_STREAM_HOST_HPP
#define QM_ENGINES_MC_SOBOL_STREAM_HOST_HPP

#include <algorithm>
#include <cstddef>
#include <map>
#include <utility>
#include <vector>

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/mc/sobol_bridge.hpp"

namespace quantModeling::mc
{

    /// The tables of a bridge run forward in time (SobolStream, issue #754).
    struct SobolStreamTables
    {
        std::vector<int> begin, node, pending;
        int levels = 0; ///< 0: the tables have no bridge to run forward
    };

    /**
     * @brief Orders the bridge's variates by the date that first needs them.
     *
     * A walk over the dates with the stack of those already built ahead: to
     * reach date s from the nearest one, k, the bridge splits (s - 1, k) at
     * variate i's date, then (s - 1, that date), until it lands on s. Works
     * on any nested construction: BrownianBridge's and the multilevel fine
     * grid's (coupled_sobol_tables). Throws when the variates do not nest.
     */
    inline SobolStreamTables sobol_stream_tables(const SobolTables &t)
    {
        SobolStreamTables out;
        if (!t.bridged() || !t.pca.empty())
            return out;
        // Variate i >= 1 splits (left, right): the dates left .. right are
        // still to build, W(left - 1) and W(right) known.
        std::map<std::pair<int, int>, int> splits;
        for (int i = 1; i < t.n; ++i)
            splits[{t.left_index[static_cast<std::size_t>(i)], t.right_index[static_cast<std::size_t>(i)]}] = i;
        std::vector<int> ahead; // dates built, the nearest last
        std::size_t levels = 0;
        for (int s = 0; s < t.n; ++s)
        {
            out.begin.push_back(static_cast<int>(out.node.size()));
            out.pending.push_back(static_cast<int>(ahead.size()));
            if (s == 0)
            {
                out.node.push_back(0);
                ahead.push_back(t.bridge_index[0]);
            }
            while (!ahead.empty() && ahead.back() != s)
            {
                const auto it = splits.find({s, ahead.back()});
                if (it == splits.end())
                    throw InvalidInput("sobol_stream_tables: the bridge's variates do not nest");
                out.node.push_back(it->second);
                ahead.push_back(t.bridge_index[static_cast<std::size_t>(it->second)]);
            }
            if (ahead.empty())
                throw InvalidInput("sobol_stream_tables: the bridge does not end on the last date");
            ahead.pop_back(); // date s itself, never stored when it was just built
            levels = std::max(levels, ahead.size() + 1);
        }
        out.begin.push_back(static_cast<int>(out.node.size()));
        out.levels = static_cast<int>(levels);
        return out;
    }

} // namespace quantModeling::mc

#endif // QM_ENGINES_MC_SOBOL_STREAM_HOST_HPP
