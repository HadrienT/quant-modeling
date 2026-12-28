// Numerical smoothing as a multilevel QMC level's estimator, on one GPU
// (issue #748, WP 26 "§ #748"): is it 3x faster than the conditioned writing
// at the page's target, 0.2 % of the price?
//
// A prototype written for the answer, not for production: one hand-written
// kernel for four payoffs under local vol (digital, up-and-out call, double
// knock-out call, double no-touch), daily dates. It is favourable to the
// smoothing on purpose, so that a "no" is a "no" for the script kernel too:
//  - the payoff is known, no script runs, and a node's path tests no barrier;
//  - pieces that pay 0 or a constant cost no path;
//  - the points can start under the 1,024 a replicate of the library.
// The baseline is the library's own run (simulate_script, compiled kernels,
// the coarse path conditioned), on the same card, the same levels, the same
// stopping rule (simulate_mlqmc_levels).
//
//   qm_gpu_numerical_smoothing_bench <market file> [repeats] [profile points]
//
// QM_BENCH_REL_EPS: another relative target than the page's 0.002;
// QM_BENCH_SEEDS: how many of the 8 seeds; QM_BENCH_ONLY: one product.
//
// The market file is benchmarks/slv_freeze_market.py's; strikes are scaled to
// a spot of 100. A flat carry, as in the other multilevel benches.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <cuda_runtime.h>

#include "../src/gpu/logical_blocks.cuh"

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/mlqmc.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/sobol_bridge.hpp"
#include "quantModeling/engines/mc/sobol_bridge_host.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

namespace qm = quantModeling;
namespace mc = quantModeling::mc;
using qm::gpu::detail::check;
using qm::gpu::detail::device_alloc;
using qm::gpu::detail::device_free;
using Clock = std::chrono::steady_clock;

namespace
{
    constexpr double kMaxY = 12.0;
    constexpr int kNodes = 8;

    struct Payoff
    {
        double strike = 0.0;         ///< 0: none (the no-touch)
        double up = 0.0, down = 0.0; ///< 0: none
        double cash = 0.0;           ///< > 0: pays cash (above the strike if any); 0: a call
    };

    /// One path grid on the device.
    struct Grid
    {
        const double *t, *dt, *sdt, *dir;
        const double *wa, *wb; ///< the coarse grid's shares of two fine draws; null: one draw a step
        const unsigned char *date;
        int n;
        bool milstein;
    };

    struct Args
    {
        mc::SobolBridgeView sobol;
        Grid fine, coarse;
        bool has_coarse;
        mc::GridView<double> vol;
        double s0, mu, df;
        Payoff p;
        double x[kNodes], w[kNodes], bary[kNodes];
        double tol;
        double *scratch;
        long rows;
        double *out;
        int *evals;
        int hard; ///< 1: the hard payoff, no smoothing (the oracle of the mean)
    };

    __device__ double cdf(double x) { return 0.5 * erfc(-x * 0.70710678118654752440); }

    struct Draws
    {
        const double *g;
        long rows;
        __device__ double operator()(const Grid &gr, int k) const
        {
            if (gr.wa == nullptr)
                return g[k * rows];
            return gr.wa[k] * g[2L * k * rows] + gr.wb[k] * g[(2L * k + 1) * rows];
        }
    };

    struct PathEnd
    {
        double ln_s;
        bool alive;
    };

    /// The path at z + shift d; barriers tested when `test`.
    __device__ __noinline__ PathEnd run_path(const Args &a, const Grid &g, const Draws &z, double shift, bool test)
    {
        double S = a.s0;
        bool alive = true;
        mc::GridHint hint;
        for (int k = 0; k < g.n; ++k)
        {
            const double zk = z(g, k) + shift * g.dir[k];
            const bool date = g.date[k];
            double inc;
            if (g.milstein && !date)
            {
                double slope;
                const double sig = mc::local_vol_with_slope<double>(a.vol, S, g.t[k], slope);
                inc = (a.mu - 0.5 * sig * sig) * g.dt[k] + sig * g.sdt[k] * zk +
                      0.5 * g.dt[k] * sig * S * slope * (zk * zk - 1.0);
            }
            else
            {
                const double sig = mc::local_vol_bilinear<double>(a.vol, S, g.t[k], &hint);
                inc = (a.mu - 0.5 * sig * sig) * g.dt[k] + sig * g.sdt[k] * zk;
            }
            S *= exp(inc);
            if (test && date)
                alive = alive && !(a.p.up > 0.0 && S >= a.p.up) && !(a.p.down > 0.0 && S <= a.p.down);
        }
        return {log(S), alive};
    }

    __device__ double curvature(const mc::GridView<double> &g, double S, double t)
    {
        int idx[4], j0, j1;
        double d2w[4];
        g.strike_hermite_curvature(S, idx, d2w);
        t = min(max(t, g.T_grid[0]), g.T_grid[g.nT - 1]);
        mc::bracket(g.T_grid, g.nT, t, j0, j1);
        const double dT = g.T_grid[j1] - g.T_grid[j0], wT = dT > 1e-12 ? (t - g.T_grid[j0]) / dT : 0.0;
        double out = 0.0;
        for (int k = 0; k < 4; ++k)
            out += d2w[k] * ((1.0 - wT) * g.at(idx[k], j0) + wT * g.at(idx[k], j1));
        return out;
    }

    /// The path and its tangent in y. `side`: 0 the strike, +1 / -1 a
    /// barrier (the worst date's value and slope). With `guess`, each root's
    /// first Newton step from this path (y = 0) in guess[0..2] instead.
    __device__ __noinline__ void run_tangent(const Args &a, const Grid &g, const Draws &z, double shift, int side,
                                             double &value, double &slope_out, double *guess)
    {
        double S = a.s0, dL = 0.0;
        const double lu = a.p.up > 0.0 ? log(a.p.up) : 0.0, ld = a.p.down > 0.0 ? log(a.p.down) : 0.0;
        value = -1e300;
        slope_out = 0.0;
        if (guess)
            guess[0] = 0.0, guess[1] = kMaxY, guess[2] = -kMaxY;
        double lnS = log(S);
        for (int k = 0; k < g.n; ++k)
        {
            const double zk = z(g, k) + shift * g.dir[k], dz = g.dir[k], dt = g.dt[k], sdt = g.sdt[k];
            const bool date = g.date[k];
            double slope;
            const double sig = mc::local_vol_with_slope<double>(a.vol, S, g.t[k], slope);
            const double dS = S * dL, dsig = slope * dS;
            double inc = (a.mu - 0.5 * sig * sig) * dt + sig * sdt * zk;
            double dinc = -sig * dsig * dt + sdt * (dsig * zk + sig * dz);
            if (g.milstein && !date)
            {
                const double h = 0.5 * dt, q = zk * zk - 1.0, b = sig * S * slope;
                const double db = (dsig * S + sig * dS) * slope + sig * S * curvature(a.vol, S, g.t[k]) * dS;
                inc += h * b * q;
                dinc += h * (db * q + 2.0 * b * zk * dz);
            }
            S *= exp(inc);
            lnS += inc;
            dL += dinc;
            if (!date)
                continue;
            if (guess)
            {
                if (a.p.up > 0.0)
                    guess[1] = min(guess[1], (lu - lnS) / dL);
                if (a.p.down > 0.0)
                    guess[2] = max(guess[2], (ld - lnS) / dL);
            }
            else if (side != 0)
            {
                const double v = side > 0 ? lnS - lu : ld - lnS;
                if (v > value)
                    value = v, slope_out = dL;
            }
        }
        if (guess && a.p.strike > 0.0)
            guess[0] = (log(a.p.strike) - lnS) / dL;
        if (side == 0)
            value = lnS - log(a.p.strike > 0.0 ? a.p.strike : 1.0), slope_out = dL;
        else if (side < 0)
            value = -value;
    }

    /// PathSmoother::root, with the tolerance as an argument.
    __device__ double find_root(const Args &a, const Grid &g, const Draws &z, double y0, int side, double y, int &evals)
    {
        double lo = -kMaxY, hi = kMaxY;
        bool lo_tried = false, hi_tried = false;
        y = isfinite(y) ? min(max(y, lo), hi) : 0.0;
        for (int it = 0; it < 60; ++it)
        {
            double v, slope;
            run_tangent(a, g, z, y - y0, side, v, slope, nullptr);
            ++evals;
            if (v == 0.0)
                return y;
            if (v < 0.0)
            {
                if (y >= kMaxY)
                    return kMaxY;
                lo = y, lo_tried = true;
            }
            else
            {
                if (y <= -kMaxY)
                    return -kMaxY;
                hi = y, hi_tried = true;
            }
            const double newton = slope > 0.0 ? y - v / slope : (v < 0.0 ? kMaxY : -kMaxY);
            if (newton > lo && newton < hi)
            {
                if (fabs(newton - y) < a.tol)
                    return newton;
                y = newton;
            }
            else if (newton >= hi && !hi_tried)
                y = hi;
            else if (newton <= lo && !lo_tried)
                y = lo;
            else
                y = 0.5 * (lo + hi);
            if (hi - lo < 1e-12)
                return 0.5 * (lo + hi);
        }
        return y;
    }

    __device__ double pay(const Args &a, double lnS)
    {
        if (a.p.cash > 0.0)
            return a.p.strike > 0.0 && !(exp(lnS) > a.p.strike) ? 0.0 : a.p.cash;
        return max(exp(lnS) - a.p.strike, 0.0);
    }

    __device__ double sample(const Args &a, const Grid &g, const Draws &z, int &evals)
    {
        double y0 = 0.0;
        if (!a.hard)
            for (int k = 0; k < g.n; ++k)
                y0 += z(g, k) * g.dir[k];
        const PathEnd own = run_path(a, g, z, 0.0, true); // the path itself: the correction's hard payoff
        ++evals;
        const double hard = own.alive ? pay(a, own.ln_s) : 0.0;
        if (a.hard)
            return hard;

        double guess[3], v, s;
        run_tangent(a, g, z, -y0, 0, v, s, guess);
        ++evals;
        double hi = kMaxY, lo = -kMaxY;
        if (a.p.up > 0.0)
            hi = find_root(a, g, z, y0, 1, guess[1], evals);
        if (a.p.down > 0.0 && hi > -kMaxY)
            lo = find_root(a, g, z, y0, -1, guess[2], evals);
        if (!(lo < hi))
            return hard;
        // where the payoff is not 0: above the strike's root
        if (a.p.strike > 0.0)
            lo = max(lo, find_root(a, g, z, y0, 0, guess[0], evals));
        if (!(lo < hi))
            return hard;
        const bool upper = lo >= 0.0;
        const double ua = upper ? cdf(-hi) : cdf(lo), ub = upper ? cdf(-lo) : cdf(hi);
        const double half = 0.5 * (ub - ua), middle = 0.5 * (ua + ub);
        const bool inside = y0 >= lo && y0 < hi;
        if (a.p.cash > 0.0)
            return 2.0 * half * a.p.cash + (hard - (inside ? a.p.cash : 0.0));
        if (!(half > 0.0))
            return hard;
        const double at = inside ? ((upper ? cdf(-y0) : cdf(y0)) - middle) / half : 0.0;
        double sum = 0.0, num = 0.0, den = 0.0;
        for (int j = 0; j < kNodes; ++j)
        {
            const double u = middle + half * a.x[j];
            const double y = upper ? -qm::inverse_normal_cdf(u) : qm::inverse_normal_cdf(u);
            const double f = exp(run_path(a, g, z, y - y0, false).ln_s) - a.p.strike;
            sum += a.w[j] * f;
            const double c = a.bary[j] / (at - a.x[j]);
            num += c * f;
            den += c;
        }
        evals += kNodes;
        return half * sum + (hard - (inside ? num / den : 0.0));
    }

    __global__ void __launch_bounds__(256) level_kernel(Args a, uint64_t first, uint64_t count, uint64_t n)
    {
        const uint64_t i = static_cast<uint64_t>(blockIdx.x) * blockDim.x + threadIdx.x;
        if (i >= count)
            return;
        const uint64_t unit = first + i, rep = unit / n;
        double *out = a.scratch + i;
        mc::sobol_bridged_gaussians(a.sobol, rep, a.sobol.first_point + static_cast<uint32_t>(unit % n), nullptr, 0,
                                    out, a.rows);
        const Draws z{out, a.rows};
        int evals = 0, coarse_evals = 0;
        double x = sample(a, a.fine, z, evals);
        if (a.has_coarse)
            x -= sample(a, a.coarse, z, coarse_evals);
        a.out[i] = a.df * x;
        a.evals[i] = 2 * evals + coarse_evals; // in coarse paths, half a fine one each
    }

    struct Prototype
    {
        Payoff p;
        double df, mu, s0;
        double tol = 1e-4;
        int hard = 0;
        long long points_done = 0; ///< fine-path evaluations and launches, for the profile
        double evals = 0.0, samples = 0.0;
    };

    /// A smoothed level: its tables on the card once, a launch per add().
    class SmoothedLevel final : public qm::IQmcLevel
    {
      public:
        SmoothedLevel(const qm::ScriptedProduct<qm::Real> &product, const qm::ISimulationModel<qm::Real> &base,
                      int level, const qm::MlqmcSettings &s, Prototype &proto)
            : proto_(proto), R_(s.replicates)
        {
            check(cudaSetDevice(0), "cudaSetDevice");
            const auto fine = qm::mlmc_detail::at_refinement(base, 1 << level, product);
            qm::DeviceModel dm, dc;
            fine->describe_device(dm);
            std::vector<uint64_t> keys;
            for (int r = 0; r < R_; ++r)
                keys.push_back((s.seed << 32) ^ (static_cast<uint64_t>(level) << 16) ^ static_cast<uint64_t>(r));
            mc::SobolTables t;
            nf_ = static_cast<int>(dm.t.size());
            std::memset(&a_, 0, sizeof(a_));
            if (level == 0)
                t = mc::sobol_tables(fine->sim_dim(), keys, fine->brownian_layout(), true, false);
            else
            {
                const auto coarse = qm::mlmc_detail::at_refinement(base, 1 << (level - 1), product);
                coarse->describe_device(dc);
                t = mc::coupled_sobol_tables(fine->brownian_layout(), coarse->brownian_layout(), keys, false).fine;
                a_.coarse = grid(dc, &dm);
                a_.has_coarse = true;
                nc_ = static_cast<int>(dc.t.size());
            }
            a_.fine = grid(dm, nullptr);
            a_.sobol = t.view();
            a_.sobol.V = put(t.V), a_.sobol.shift = put(t.shift), a_.sobol.pad_key = put(t.pad_key);
            a_.sobol.bridge_index = put(t.bridge_index), a_.sobol.left_index = put(t.left_index);
            a_.sobol.right_index = put(t.right_index), a_.sobol.left_weight = put(t.left_weight);
            a_.sobol.right_weight = put(t.right_weight), a_.sobol.std_dev = put(t.std_dev);
            a_.sobol.inv_sqrt_dt = put(t.inv_sqrt_dt);
            const mc::GridView<double> h{dm.K.data(), static_cast<int>(dm.K.size()), dm.T_grid.data(),
                                         static_cast<int>(dm.T_grid.size()), dm.grid.data()};
            a_.vol = {put(dm.K), h.nK, put(dm.T_grid), h.nT, put(dm.grid), put(h.node_slopes())};
            a_.s0 = proto.s0, a_.mu = proto.mu, a_.df = proto.df, a_.p = proto.p, a_.tol = proto.tol;
            a_.hard = proto.hard;
            qm::gauss_legendre_rule(kNodes, a_.x, a_.w);
            for (int i = 0; i < kNodes; ++i)
            {
                a_.bary[i] = 1.0;
                for (int j = 0; j < kNodes; ++j)
                    if (i != j)
                        a_.bary[i] /= a_.x[i] - a_.x[j];
            }
            sums_.assign(static_cast<std::size_t>(R_), 0.0);
        }
        ~SmoothedLevel() override
        {
            for (void *p : mem_)
                device_free(p);
        }

        void add(long long n) override
        {
            const uint64_t total = static_cast<uint64_t>(n) * static_cast<uint64_t>(R_);
            const uint64_t rows = std::min<uint64_t>(total, std::max<uint64_t>(256, (uint64_t{3} << 30) / (8 * nf_)));
            std::vector<double> host(rows);
            std::vector<int> he(rows);
            a_.rows = static_cast<long>(rows);
            a_.scratch = device_alloc<double>(rows * nf_);
            a_.out = device_alloc<double>(rows);
            a_.evals = device_alloc<int>(rows);
            a_.sobol.first_point = static_cast<uint32_t>(points_);
            double evals = 0.0;
            for (uint64_t first = 0; first < total; first += rows)
            {
                const uint64_t count = std::min(rows, total - first);
                level_kernel<<<static_cast<unsigned>((count + 255) / 256), 256>>>(a_, first, count,
                                                                                 static_cast<uint64_t>(n));
                check(cudaGetLastError(), "level_kernel");
                check(cudaMemcpy(host.data(), a_.out, count * 8, cudaMemcpyDeviceToHost), "copy");
                check(cudaMemcpy(he.data(), a_.evals, count * 4, cudaMemcpyDeviceToHost), "copy");
                for (uint64_t i = 0; i < count; ++i)
                    sums_[(first + i) / static_cast<uint64_t>(n)] += host[i], evals += he[i];
            }
            device_free(a_.scratch), device_free(a_.out), device_free(a_.evals);
            points_ += n;
            evals_ += evals;
            proto_.evals += evals * 0.5;
            proto_.samples += static_cast<double>(total);
        }
        long long points() const override { return points_; }
        double cost() const override
        {
            return 0.5 * nf_ * evals_ / (static_cast<double>(points_) * R_); // model steps a point
        }
        double mean() const override { return qm::mlqmc_detail::replicate_mean(means()); }
        double estimator_variance() const override { return qm::mlqmc_detail::replicate_variance(means()); }

      private:
        std::vector<double> means() const
        {
            std::vector<double> m = sums_;
            for (double &x : m)
                x /= static_cast<double>(points_);
            return m;
        }
        template <class T>
        const T *put(const std::vector<T> &v)
        {
            if (v.empty())
                return nullptr;
            T *p = device_alloc<T>(v.size());
            mem_.push_back(p);
            check(cudaMemcpy(p, v.data(), v.size() * sizeof(T), cudaMemcpyHostToDevice), "copy");
            return p;
        }
        Grid grid(const qm::DeviceModel &dm, const qm::DeviceModel *fine)
        {
            Grid g{};
            g.n = static_cast<int>(dm.t.size());
            std::vector<double> dt, sdt, dir, wa, wb;
            std::vector<unsigned char> date;
            double prev = 0.0;
            for (int k = 0; k < g.n; ++k)
            {
                const double h = dm.t[k] - prev;
                dt.push_back(h), sdt.push_back(std::sqrt(h)), dir.push_back(std::sqrt(h / dm.t.back()));
                date.push_back(dm.event[k] >= 0);
                if (fine)
                {
                    const double w = (fine->t[2 * k] - prev) / h;
                    wa.push_back(std::sqrt(w)), wb.push_back(std::sqrt(1.0 - w));
                }
                prev = dm.t[k];
            }
            g.t = put(dm.t), g.dt = put(dt), g.sdt = put(sdt), g.dir = put(dir), g.date = put(date);
            g.wa = put(wa), g.wb = put(wb);
            g.milstein = dm.milstein_before_dates;
            return g;
        }

        Prototype &proto_;
        Args a_;
        int R_, nf_ = 0, nc_ = 0;
        std::vector<void *> mem_;
        std::vector<double> sums_;
        long long points_ = 0;
        double evals_ = 0.0;
    };

    qm::scripting::ScriptModelSpec market(const char *path)
    {
        std::ifstream in(path);
        std::map<std::string, std::vector<double>> v;
        std::string line;
        while (std::getline(in, line))
        {
            std::istringstream is(line);
            std::string key;
            is >> key;
            if (key.empty() || key[0] == '#' || key == "slice" || v.count(key))
                continue;
            double x;
            while (is >> x)
                v[key].push_back(x);
        }
        qm::scripting::ScriptModelSpec s;
        s.model = "local_vol";
        s.spot = 100.0;
        s.rate = v["rate"].at(0), s.dividend = v["dividend"].at(0);
        s.K_grid = v["K_grid"], s.T_grid = v["T_grid"], s.sigma_loc_flat = v["sigma_loc"];
        for (double &k : s.K_grid)
            k *= 100.0 / v["spot"].at(0);
        s.max_dt = 1.0 / 252.0;
        s.milstein_before_dates = true;
        return s;
    }

    double seconds(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
} // namespace

int main(int argc, char **argv)
{
    if (argc < 2 || qm::gpu::device_count() == 0)
    {
        std::fprintf(stderr, "usage: %s <market file> [repeats] [profile points] (needs a GPU)\n", argv[0]);
        return 1;
    }
    const int repeats = argc > 2 ? std::atoi(argv[2]) : 5;
    const long long profile = argc > 3 ? std::atoll(argv[3]) : 0;
    const qm::scripting::ScriptModelSpec spec = market(argv[1]);
    const qm::ValuationContext ctx{qm::Date::from_iso("2025-12-31")};
    struct Case
    {
        const char *name;
        std::string script;
        double T;
        Payoff p;
    };
    const auto barrier = [](const std::string &checks, const std::string &last, const std::string &from_last,
                            const std::string &pays)
    { return "schedule(2026-01-02, " + last + ", 1D, US, F)\n" + checks + "\n" + from_last + "\n" + checks + "    pays " + pays + "\n"; };
    const std::vector<Case> cases = {
        {"digital 100, 1y", "2026-12-31\n    pays 100 * lastStepDigital(100)\n", 1.0, {100.0, 0, 0, 100.0}},
        {"up-and-out call 100/120, 1y",
         barrier("    knockOutAbove(120)\n", "2026-12-30", "2026-12-31", "max(spot() - 100, 0)"), 1.0, {100.0, 120.0, 0, 0}},
        {"double knock-out call 100, 80/120, 1y",
         barrier("    knockOutBelow(80)\n    knockOutAbove(120)\n", "2026-12-30", "2026-12-31", "max(spot() - 100, 0)"),
         1.0, {100.0, 120.0, 80.0, 0}},
        {"double no-touch 85/115, 6m",
         barrier("    knockOutBelow(85)\n    knockOutAbove(115)\n", "2026-06-29", "2026-06-30", "100"), 181.0 / 365.0,
         {0, 115.0, 85.0, 100.0}},
    };
    const char *only = std::getenv("QM_BENCH_ONLY");
    for (const Case &c : cases)
    {
        if (only && std::string(c.name).find(only) == std::string::npos)
            continue;
        const qm::ScriptedProduct<qm::Real> product(c.script, ctx);
        auto model = qm::scripting::make_script_model<qm::Real>(spec);
        std::printf("\n== %s\n", c.name);

        qm::PricingSettings ps;
        ps.mc_device = qm::ComputeDevice::Gpu;
        ps.mc_gpus = 1;
        ps.mc_sampler = qm::SamplerKind::Sobol;
        const char *target = std::getenv("QM_BENCH_REL_EPS"); // the page's: 0.002
        ps.mc_mlmc_rel_eps = target ? std::atof(target) : 0.002;
        ps.mc_mlmc_eps = 0.5 * ps.mc_mlmc_rel_eps; // a floor on the target, never the binding one here
        const auto median = [&](auto &&f)
        {
            f(); // compiles, warms up
            std::vector<double> s;
            for (int i = 0; i < repeats; ++i)
            {
                const auto t0 = Clock::now();
                f();
                s.push_back(seconds(t0));
            }
            std::sort(s.begin(), s.end());
            return s[s.size() / 2];
        };
        qm::SimulationMCResult base;
        const auto run_base = [&](int seed)
        {
            auto m = model->clone();
            ps.mc_seed = seed;
            base = qm::simulate_script(product, *m, ps);
        };
        double base_s = 0.0;
        std::vector<int> seeds{1, 2, 3, 4, 5, 6, 7, 8};
        if (const char *few = std::getenv("QM_BENCH_SEEDS"))
            seeds.resize(std::clamp(std::atoi(few), 1, 8));
        const auto over_seeds = [&](const char *label, auto &&run, auto &&value, auto &&se, auto &&note)
        {
            double sec = 0.0, m = 0.0, m2 = 0.0, e2 = 0.0;
            std::string first;
            for (const int seed : seeds)
            {
                sec += median([&]
                              { run(seed); });
                m += value(), m2 += value() * value(), e2 += se() * se();
                if (seed == 1)
                    first = note();
            }
            const double n = static_cast<double>(seeds.size());
            m /= n;
            std::printf("  %-34s %8.2f ms   value %.5f +- %.5f  (stated error %.5f)\n      seed 1: %s\n", label,
                        1e3 * sec / n, m, std::sqrt(std::max(0.0, m2 / n - m * m) / (n - 1.0)), std::sqrt(e2 / n),
                        first.c_str());
            return sec / n;
        };
        base_s = over_seeds("library, conditioned", run_base, [&]
                            { return base.values[0]; }, [&]
                            { return base.std_errors[0]; }, [&]
                            { return base.diagnostics.substr(0, base.diagnostics.find("; target")); });

        Prototype proto{c.p, 0.0, 0.0, 100.0};
        proto.mu = spec.rate - spec.dividend;
        {
            const auto m = qm::mlmc_detail::at_refinement(*model, 1, product);
            qm::DeviceModel dm;
            m->describe_device(dm);
            proto.df = std::exp(-spec.rate * dm.t.back());
        }
        qm::MlmcResult r;
        for (const long long start : {16LL, 64LL, 256LL, 1024LL})
        {
            const auto run = [&](int seed)
            {
                qm::MlqmcSettings q;
                q.eps = ps.mc_mlmc_eps, q.rel_eps = ps.mc_mlmc_rel_eps, q.seed = static_cast<uint64_t>(seed);
                q.initial_points = start;
                proto.evals = proto.samples = 0.0;
                r = qm::simulate_mlqmc_levels(
                    [&](int level) -> std::unique_ptr<qm::IQmcLevel>
                    { return std::make_unique<SmoothedLevel>(product, *model, level, q, proto); }, q);
            };
            char label[64];
            std::snprintf(label, sizeof label, "smoothed, from %lld points", start);
            const double s = over_seeds(label, run, [&]
                                        { return r.value; }, [&]
                                        { return r.std_error; }, [&]
                                        { return r.diagnostics + "; paths a sample " + std::to_string(proto.evals / proto.samples); });
            std::printf("      time ratio, library over smoothed: %.2f\n", base_s / s);
            if (!(std::abs(r.value - base.values[0]) < 8.0 * std::hypot(r.std_error, base.std_errors[0])))
            {
                std::printf("the two estimators disagree: the times mean nothing\n");
                return 1;
            }
        }

        if (profile > 0)
        {
            // one level at a fixed number of points, both estimators: V_l and seconds
            qm::MlqmcSettings q;
            q.seed = 11;
            const auto lib = qm::mlqmc_fixed_levels(product, *model, 3, profile, q, true);
            for (int l = 0; l <= 3; ++l)
            {
                SmoothedLevel warm(product, *model, l, q, proto);
                warm.add(256);
                proto.evals = proto.samples = 0.0;
                SmoothedLevel lv(product, *model, l, q, proto);
                const auto t0 = Clock::now();
                lv.add(profile);
                const double s = seconds(t0);
                const double n = static_cast<double>(profile);
                const double z = (lv.mean() - lib[l].mean) / std::sqrt(lv.estimator_variance() + lib[l].estimator_variance);
                std::printf("  level %d, %lld points: V conditioned %.3e smoothed %.3e (/%.1f)   z %.2f   smoothed %.2f ms, "
                            "%.1f paths a fine sample\n",
                            l, profile, lib[l].estimator_variance * n, lv.estimator_variance() * n,
                            lib[l].estimator_variance / lv.estimator_variance(), z, 1e3 * s, proto.evals / proto.samples);
            }
        }
    }
    return 0;
}
