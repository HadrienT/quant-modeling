// The markets the SLV benchmarks run on (slv_repricing.cpp,
// knock_in_european_part.cpp): a flat 25 % surface, or a market frozen by
// benchmarks/slv_freeze_market.py -- its curve, its Dupire grid, its
// production Heston fit and its SVI slices with the band their quotes covered.

#ifndef QM_BENCHMARKS_SLV_MARKET_HPP
#define QM_BENCHMARKS_SLV_MARKET_HPP

#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/market/svi.hpp"
#include "quantModeling/models/equity/heston.hpp"

#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace qm_bench
{
    using namespace quantModeling;

    struct Slice
    {
        Real ttm;
        SVIParams p;
        Real k_lo, k_hi;
    };

    struct Market
    {
        std::string name;
        Real spot = 0, rate = 0, dividend = 0;
        HestonParams heston;
        std::optional<ForwardCurve> curve;
        std::vector<Real> K_grid, T_grid, sigma_loc;
        std::vector<Slice> slices; ///< empty: the flat surface below
        Real flat_vol = 0;

        Real forward(Time t) const { return curve->forward(t); }
        Real discount(Time t) const { return curve->discount(t); }
        Real implied_vol(Real k, const Slice *s) const
        {
            return s ? svi_implied_vol(k, s->ttm, s->p) : flat_vol;
        }
    };

    inline Market flat_market(Real dK)
    {
        Market m;
        m.name = "flat 25 %, Feller 0.17";
        m.spot = 100.0;
        m.rate = 0.03;
        m.dividend = 0.01;
        m.flat_vol = 0.25;
        m.heston = HestonParams{0.06, 2.0, 0.06, 1.2, -0.5};
        m.curve = ForwardCurve::flat(m.spot, m.rate, m.dividend);
        for (Real K = 40.0; K <= 200.0 + 1e-9; K += dK)
            m.K_grid.push_back(K);
        for (int j = 1; j <= 20; ++j)
            m.T_grid.push_back(0.05 * static_cast<Real>(j));
        m.sigma_loc.assign(m.K_grid.size() * m.T_grid.size(), m.flat_vol);
        return m;
    }

    inline std::vector<Real> numbers(std::istringstream &in)
    {
        std::vector<Real> out;
        Real x;
        while (in >> x)
            out.push_back(x);
        return out;
    }

    inline Market read_fixture(const std::string &path)
    {
        std::ifstream f(path);
        if (!f)
            throw std::runtime_error("cannot open " + path);
        Market m;
        std::vector<Real> ct, cf, cd;
        std::string line, ticker, snapshot;
        while (std::getline(f, line))
        {
            if (line.empty() || line[0] == '#')
                continue;
            std::istringstream in(line);
            std::string key;
            in >> key;
            if (key == "ticker")
                in >> ticker;
            else if (key == "snapshot")
                in >> snapshot;
            else if (key == "spot")
                in >> m.spot;
            else if (key == "rate")
                in >> m.rate;
            else if (key == "dividend")
                in >> m.dividend;
            else if (key == "heston")
            {
                const auto h = numbers(in);
                m.heston = HestonParams{h.at(0), h.at(1), h.at(2), h.at(3), h.at(4)};
            }
            else if (key == "curve_times")
                ct = numbers(in);
            else if (key == "curve_forwards")
                cf = numbers(in);
            else if (key == "curve_dfs")
                cd = numbers(in);
            else if (key == "K_grid")
                m.K_grid = numbers(in);
            else if (key == "T_grid")
                m.T_grid = numbers(in);
            else if (key == "sigma_loc")
                m.sigma_loc = numbers(in);
            else if (key == "slice")
            {
                const auto s = numbers(in);
                m.slices.push_back(Slice{s.at(0), SVIParams{s.at(1), s.at(2), s.at(3), s.at(4), s.at(5)}, s.at(6),
                                         s.at(7)});
            }
        }
        m.name = ticker + " " + snapshot;
        m.curve = ct.empty() ? ForwardCurve::flat(m.spot, m.rate, m.dividend)
                             : ForwardCurve::from_pillars(m.spot, ct, cf, cd);
        if (m.sigma_loc.size() != m.K_grid.size() * m.T_grid.size() || m.slices.empty())
            throw std::runtime_error(path + ": incomplete fixture");
        return m;
    }

} // namespace qm_bench

#endif
