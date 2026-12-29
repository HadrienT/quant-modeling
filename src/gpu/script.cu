#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "quantModeling/engines/mc/script_adjoint.hpp"
#include "quantModeling/engines/mc/script_path_host.hpp"
#include "quantModeling/engines/mc/sobol_bridge.hpp"
#include "quantModeling/gpu/script.hpp"
#include "quantModeling/gpu/kernel_log.hpp"
#include "quantModeling/scripting/cuda_codegen.hpp"
#include "quantModeling/utils/dual.hpp"

#include "logical_blocks.cuh"
#include "script_jit.hpp"
#include "script_units.cuh"

namespace quantModeling::gpu
{

    namespace
    {
        using L = ScriptLimits;
        using LB = mc::LogicalBlocks;
        using detail::ScriptUnit;
        using detail::UnitDraws;

        /**
         * @brief Device copies of host arrays, freed together.
         *
         * put() packs the arrays into one device chunk (each 256-byte
         * aligned) and returns their device address at once; the bytes are
         * staged on the host and reach the card on flush(), one copy for
         * them all. A request's ~26 arrays used to cost 26 allocations and
         * 26 copies (issue #330). **flush() before any kernel reads them**:
         * device_view, draw_setup and path_unit -- the only callers of put()
         * -- flush before their own launches and before returning.
         */
        struct DeviceArrays
        {
            std::vector<void *> owned;
            DeviceArrays() = default;
            DeviceArrays(const DeviceArrays &) = delete;
            DeviceArrays &operator=(const DeviceArrays &) = delete;
            ~DeviceArrays()
            {
                for (void *p : owned)
                    detail::device_free(p);
            }
            template <class T>
            const T *put(const std::vector<T> &h)
            {
                if (h.empty())
                    return nullptr;
                const std::size_t bytes = h.size() * sizeof(T);
                std::size_t at = (used_ + kAlign - 1) / kAlign * kAlign;
                if (!chunk_ || at + bytes > capacity_)
                {
                    flush();
                    capacity_ = std::max(kChunkBytes, bytes);
                    chunk_ = detail::device_alloc<unsigned char>(capacity_);
                    owned.push_back(chunk_);
                    used_ = flushed_ = at = 0;
                }
                staged_.resize(at + bytes - flushed_); // the padding staged as zeros
                std::memcpy(staged_.data() + (at - flushed_), h.data(), bytes);
                used_ = at + bytes;
                return reinterpret_cast<const T *>(chunk_ + at);
            }
            /// Copies what put() staged since the last flush to the device.
            void flush()
            {
                if (used_ > flushed_)
                    detail::check(cudaMemcpy(chunk_ + flushed_, staged_.data(), used_ - flushed_,
                                             cudaMemcpyHostToDevice),
                                  "cudaMemcpy");
                flushed_ = used_;
                staged_.clear();
            }
            template <class T>
            T *alloc(std::size_t n)
            {
                T *d = detail::device_alloc<T>(n);
                owned.push_back(d);
                return d;
            }

          private:
            static constexpr std::size_t kAlign = 256;
            /// A chunk holds a request's small arrays; a larger array gets a
            /// chunk of its own size.
            static constexpr std::size_t kChunkBytes = std::size_t{1} << 20;
            unsigned char *chunk_ = nullptr;
            std::size_t capacity_ = 0, used_ = 0, flushed_ = 0;
            std::vector<unsigned char> staged_; ///< bytes [flushed_, used_) of the chunk
        };

        /**
         * The path-independent factors of each event, once instead of on every
         * path (lot P1i of blueprint/wp/26-performance.md): exp(r t) for the
         * numeraire and exp(-r (T - t)) for each df(), with script_path's
         * expressions and the same device exp -- the same bits. Measured on
         * one V100 (ncu, 2026-11-11): see the commit and WP 26 §5, P1i.
         */
        __global__ void event_tables_kernel(const Time *t, const int *event, int n_steps, double r,
                                            const int *disc_begin, const Time *disc_mats, double *numeraire,
                                            double *disc)
        {
            const int s = static_cast<int>(blockIdx.x * blockDim.x + threadIdx.x);
            if (s >= n_steps)
                return;
            const int e = event[s];
            if (e < 0)
                return;
            const Time ts = t[s];
            for (int i = disc_begin[e]; i < disc_begin[e + 1]; ++i)
                disc[i] = exp(-r * (disc_mats[i] - ts));
            numeraire[e] = exp(r * ts);
        }

        /// The same factors as dense rows, for the generated paths (WP 27 lot
        /// L2): row e = [exp(r t_e), exp(-r (T_i - t_e)) per df() slot, then
        /// exp((r - q) (T_j - t_e)) per fwd() slot from column fwd_col0, q
        /// spot(0)'s dividend yield -- what ir_path.cpp's path_data writes,
        /// with the device's exp --, and t_e in column vol_col when a script
        /// reads vol() on a grid (PathLayout::vol_col; -1: none).
        __global__ void event_rows_kernel(const Time *t, const int *event, int n_steps, double r,
                                          const int *disc_begin, const Time *disc_mats, int cols, double *rows,
                                          double carry, const int *fwd_begin, const Time *fwd_mats, int fwd_col0,
                                          int vol_col)
        {
            const int s = static_cast<int>(blockIdx.x * blockDim.x + threadIdx.x);
            if (s >= n_steps)
                return;
            const int e = event[s];
            if (e < 0)
                return;
            const Time ts = t[s];
            double *row = rows + static_cast<long>(e) * cols;
            for (int i = disc_begin[e]; i < disc_begin[e + 1]; ++i)
                row[1 + i - disc_begin[e]] = exp(-r * (disc_mats[i] - ts));
            if (fwd_begin)
                for (int i = fwd_begin[e]; i < fwd_begin[e + 1]; ++i)
                    row[fwd_col0 + i - fwd_begin[e]] = exp(carry * (fwd_mats[i] - ts));
            row[0] = exp(r * ts);
            if (vol_col >= 0)
                row[vol_col] = ts;
        }

        /// The events of a request's path: the script's, and the pieces' when
        /// its payoff is preintegrated (scripting/ir_preintegration.hpp).
        std::size_t events_of(const ScriptGpuRequest &req)
        {
            return req.ir && req.ir->preintegration ? req.ir->n_events() : req.program->n_events();
        }

        /// Check the request, select the device and copy the script and
        /// model: the view every kernel below runs.
        mc::ScriptPathView device_view(const ScriptGpuRequest &req, DeviceArrays &mem, int device)
        {
            if (!req.program || !req.model)
                throw InvalidInput("simulate_script: program and model are required");
            const scripting::Program &p = *req.program;
            const DeviceModel &dm = *req.model;
            const std::string why = script_gpu_unsupported(p, dm, req.discount_mats);
            if (!why.empty())
                throw InvalidInput("GPU: " + why);
            const std::size_t n_events = events_of(req);
            if (req.discount_mats.size() != n_events)
                throw InvalidInput("simulate_script: one discount list per event");
            detail::require_device(device);
            detail::check(cudaSetDevice(device), "cudaSetDevice");

            std::vector<int> disc_begin{0};
            std::vector<Time> disc_mats;
            for (const auto &mats : req.discount_mats)
            {
                disc_mats.insert(disc_mats.end(), mats.begin(), mats.end());
                disc_begin.push_back(static_cast<int>(disc_mats.size()));
            }

            mc::ScriptPathView v;
            v.prog = {mem.put(p.code), mem.put(p.ifs), mem.put(p.aff)};
            v.event_begin = mem.put(p.event_begin);
            v.n_vars = p.n_vars;
            v.baseline = mem.put(req.baseline);
            v.kind = dm.kind;
            v.n_assets = dm.n_assets;
            v.r = dm.r;
            v.q = dm.q;
            v.s0 = mem.put(dm.s0);
            v.chol = mem.put(dm.chol);
            v.divs = mem.put(dm.divs);
            v.vols = mem.put(dm.vols);
            v.heston = dm.heston;
            // Asset 0's grid (the one grid but under local vol on several
            // assets, #644, where the others follow it in K, T_grid and grid).
            v.grid = {mem.put(dm.K), dm.nK_of(0), mem.put(dm.T_grid), dm.nT_of(0), mem.put(dm.grid)};
            // the strike nodes' slope coefficients, computed once (issue #419),
            // each grid's from its own strikes
            {
                std::vector<double> slopes;
                std::size_t k0 = 0;
                for (int a = 0; a < dm.n_grids(); ++a)
                {
                    const std::vector<double> s_a =
                        mc::GridView<Real>{dm.K.data() + k0, dm.nK_of(a), nullptr, 0, nullptr}.node_slopes();
                    slopes.insert(slopes.end(), s_a.begin(), s_a.end());
                    k0 += static_cast<std::size_t>(dm.nK_of(a));
                }
                v.grid.slope = mem.put(slopes);
            }
            v.t = mem.put(dm.t);
            v.draws = mem.put(dm.draws);
            v.event = mem.put(dm.event);
            v.drift = mem.put(dm.drift);
            v.vol_sqrt_dt = mem.put(dm.vol_sqrt_dt);
            v.n_steps = static_cast<int>(dm.t.size());
            v.factors = dm.factors;
            v.stride = dm.stride;
            v.variance_scheme = dm.variance_scheme;
            v.disc_begin = mem.put(disc_begin);
            v.disc_mats = mem.put(disc_mats);
            v.controls = req.controls;

            // The per-event tables (prices; the duals differentiate r and
            // compute them on the path). On a forward curve (WP 32 F4) the
            // host's, with the CPU model's expressions, and each step's carry.
            if (dm.curve && v.n_steps > 0 && n_events > 0)
            {
                std::vector<Real> num, disc;
                mc::curve_event_tables(dm, disc_begin, disc_mats, n_events, num, disc);
                v.event_numeraire = mem.put(num);
                v.event_disc = disc.empty() ? nullptr : mem.put(disc);
                v.step_carry = mem.put(dm.step_carry);
            }
            else if (v.n_steps > 0 && n_events > 0)
            {
                double *num = mem.alloc<double>(n_events);
                double *disc = disc_mats.empty() ? nullptr : mem.alloc<double>(disc_mats.size());
                mem.flush(); // the kernel reads t, event and the discount lists
                const unsigned threads = 256;
                event_tables_kernel<<<static_cast<unsigned>((v.n_steps + threads - 1) / threads), threads>>>(
                    v.t, v.event, v.n_steps, v.r, v.disc_begin, v.disc_mats, num, disc);
                detail::check(cudaGetLastError(), "event tables launch");
                v.event_numeraire = num;
                v.event_disc = disc;
            }
            mem.flush();
            return v;
        }

        /// The logical blocks of `threads_per_block` threads the card runs at
        /// once at full occupancy: a launch's lower bound for a full wave.
        uint64_t wave_blocks(int device, std::size_t threads_per_block)
        {
            int sms = 0, threads = 0;
            detail::check(cudaDeviceGetAttribute(&sms, cudaDevAttrMultiProcessorCount, device), "cudaDeviceGetAttribute");
            detail::check(cudaDeviceGetAttribute(&threads, cudaDevAttrMaxThreadsPerMultiProcessor, device),
                          "cudaDeviceGetAttribute");
            return std::max<uint64_t>(1, static_cast<uint64_t>(sms) * static_cast<uint64_t>(threads) / threads_per_block);
        }

        /// What a request's draws need on the device; `blocks_per_launch`
        /// comes back capped by the Sobol scratch the memory allows.
        /// Scratch vectors of `dim` doubles a Sobol unit needs: its gaussians,
        /// and its raw point under the principal components only.
        std::size_t sobol_rows_per_thread(const mc::SobolTables &t)
        {
            return t.pca.empty() ? 1u : 2u;
        }

        /// A logical block's Sobol scratch: dim doubles a thread for its
        /// gaussians, and as many for the raw point under the principal
        /// components (UnitDraws::begin). 0 without Sobol.
        std::size_t sobol_bytes_per_block(const ScriptGpuRequest &req, std::size_t threads_per_block)
        {
            if (!req.sobol)
                return 0;
            return threads_per_block * sobol_rows_per_thread(*req.sobol) * static_cast<std::size_t>(req.sobol->dim) *
                   sizeof(double);
        }

        /// Logical blocks a launch of n_blocks takes on `device` when a block
        /// needs per_block bytes (> 0), `max_per_launch` (0: none) the
        /// request's own cap: from the memory, never a default.
        uint64_t launch_blocks(int device, uint64_t n_blocks, std::size_t per_block, std::size_t threads_per_block,
                               uint64_t max_per_launch)
        {
            // At most half of what is free (the cards are shared).
            const std::size_t budget = detail::launch_budget(device, std::max<uint64_t>(n_blocks, 1) * per_block);
            uint64_t per_launch = std::max<uint64_t>(1, budget / per_block);
            // And at most kScratchBytes: one thread per unit (P1g) made a
            // Sobol launch's scratch 4 096 rows a block (2 048 since 2026-11-16) -- 4.8 GB for the
            // daily Asian's 1.16 M paths, whose allocation after the last
            // call's free cost 89 ms of a 131 ms call (one V100,
            // 2026-11-11). 1 GiB is still 60 blocks of 4 096 threads at
            // 256 dimensions, more than the card holds at once; the
            // result does not depend on the launch size.
            constexpr std::size_t kScratchBytes = std::size_t{1} << 30;
            // Unless the whole request fits one launch within the budget
            // and 8 GiB: below one wave a launch takes as long whatever
            // its block count (each thread's units run in sequence), so
            // the cap's remainder doubled the time -- SLV's adjoint (a
            // gradient row of 12 908 parameters per thread, 34 MB a block)
            // ran 31 blocks, then 1 alone, 52 + 46 ms on one V100 for the
            // phoenix autocall (lot B of #331, 2026-11-19). 8 GiB, not 4:
            // the local-vol adjoint's trails take 4.7 GB for the phoenix on
            // the page's grid (65 536 paths), which ran five launches of
            // 56 blocks, 7.1 ms each, under 4 GiB and one of 256 blocks in
            // 18.8 ms above it (one V100, 2026-11-23, issue #350).
            constexpr std::size_t kOneLaunchBytes = std::size_t{8} << 30;
            const bool one_launch = n_blocks <= per_launch && n_blocks * per_block <= kOneLaunchBytes;
            // Nor does kScratchBytes take a launch below one wave of the
            // card (its threads at full occupancy): the local-vol adjoint
            // of the page's european call at 1 008 steps (241 MB a block,
            // 32 blocks just above the budget) ran eight launches of 4
            // blocks, 11.7 ms of adjoint and 11.1 ms of fold each, where
            // the budget held 29 (one V100, 2026-12-02, issue #419). Two
            // launches of 16 now: the page's call on AAPL went from 265.6
            // to 163.1 ms, the same response to the bit.
            if (!one_launch)
                per_launch = std::min<uint64_t>(
                    per_launch, std::max<uint64_t>({1, kScratchBytes / per_block, wave_blocks(device, threads_per_block)}));
            if (max_per_launch > 0)
                per_launch = std::min(per_launch, max_per_launch);
            per_launch = std::min<uint64_t>(per_launch, std::max<uint64_t>(n_blocks, 1));
            // The fewest launches that cap allows, of equal size: a short
            // last launch costs as long as a full one below a wave.
            const uint64_t n_launches = (std::max<uint64_t>(n_blocks, 1) + per_launch - 1) / per_launch;
            return (std::max<uint64_t>(n_blocks, 1) + n_launches - 1) / n_launches;
        }

        struct DrawSetup
        {
            UnitDraws draws;
            uint64_t replicates = 1;
            uint64_t blocks_per_launch = 0;
        };

        /// `parallel_units`: one thread per unit (lot P1g), so a logical
        /// block's Sobol scratch is 2 048 rows, not 256.
        /// `unit_width` (parallel units only, 0: kUnitsPerBlock): the threads
        /// a logical block takes (logical_block_units' width, issue #756).
        DrawSetup draw_setup(const ScriptGpuRequest &req, const mc::ScriptPathView &v, DeviceArrays &mem, int device,
                             std::size_t other_bytes_per_block = 0, bool parallel_units = false,
                             std::size_t unit_width = 0)
        {
            const std::size_t threads_per_block =
                parallel_units ? (unit_width > 0 ? unit_width : static_cast<std::size_t>(LB::kUnitsPerBlock))
                               : static_cast<std::size_t>(LB::kThreadsPerBlock);
            DrawSetup s;
            s.draws.base.seed = req.seed;
            s.draws.base.stride = v.stride;
            s.blocks_per_launch = req.max_blocks_per_launch;
            if (req.stratified || !req.is_theta.empty())
            {
                std::vector<Time> times;
                for (std::size_t k = 0; k < req.model->t.size(); ++k)
                    if (req.model->draws[k])
                        times.push_back(req.model->t[k]);
                s.draws.base.times = mem.put(times);
                s.draws.base.n_steps = static_cast<int>(times.size());
            }
            if (req.stratified)
            {
                s.draws.base.strata = req.n_units;
                s.replicates = static_cast<uint64_t>(std::max(1, req.replicates));
            }
            if (!req.is_theta.empty())
            {
                s.draws.base.theta = mem.put(req.is_theta);
                s.draws.base.n_theta = static_cast<int>(req.is_theta.size());
            }

            std::size_t per_block = other_bytes_per_block;
            if (req.sobol)
            {
                const mc::SobolTables &t = *req.sobol;
                mc::SobolBridgeView &sv = s.draws.sobol;
                sv = t.view(); // host pointers, replaced below
                sv.V = mem.put(t.V);
                sv.shift = mem.put(t.shift);
                sv.pad_key = mem.put(t.pad_key);
                sv.bridge_index = mem.put(t.bridge_index);
                sv.left_index = mem.put(t.left_index);
                sv.right_index = mem.put(t.right_index);
                sv.left_weight = mem.put(t.left_weight);
                sv.right_weight = mem.put(t.right_weight);
                sv.std_dev = mem.put(t.std_dev);
                sv.inv_sqrt_dt = mem.put(t.inv_sqrt_dt);
                sv.pca = t.pca.empty() ? nullptr : mem.put(t.pca);
                s.replicates = static_cast<uint64_t>(std::max(1, t.replicates));
                per_block += sobol_bytes_per_block(req, threads_per_block);
            }
            if (per_block > 0)
                s.blocks_per_launch = launch_blocks(device, LB::count(req.n_units) * s.replicates, per_block,
                                                    threads_per_block, s.blocks_per_launch);
            if (req.sobol)
            {
                s.draws.rows = static_cast<long>(s.blocks_per_launch * threads_per_block);
                s.draws.scratch = mem.alloc<double>(static_cast<std::size_t>(s.draws.rows) *
                                                    sobol_rows_per_thread(*req.sobol) *
                                                    static_cast<std::size_t>(req.sobol->dim));
            }
            mem.flush();
            return s;
        }

        // ── prices ──────────────────────────────────────────────────────────

        // ── forward-mode risks ──────────────────────────────────────────────

        template <int N>
        struct DualStats
        {
            WelfordAccumulator w[N + 1];

            __host__ __device__ void add(const Dual<N> &x)
            {
                w[0].add(x.v);
                for (int i = 0; i < N; ++i)
                    w[i + 1].add(x.d[i]);
            }
            __host__ __device__ void merge(const DualStats &o)
            {
                for (int i = 0; i <= N; ++i)
                    w[i].merge(o.w[i]);
            }
        };

        /// Where the fold's rows keep each risk: the scalar parameters
        /// first, as listed, then the grid time-major -- node (i, j) at
        /// grid0 + j nK + i, where the risks list it at grid0 + i nT + j.
        struct GridOrder
        {
            int grid0 = 0, nK = 1, nT = 1; ///< nK = nT = 1: no grid

            __device__ int slot(int p) const
            {
                if (p < grid0)
                    return p;
                const int g = p - grid0;
                return grid0 + (g % nT) * nK + g / nT;
            }
            __device__ int param(int q) const
            {
                if (q < grid0)
                    return q;
                const int g = q - grid0;
                return grid0 + (g % nK) * nT + g / nK;
            }
        };

        /**
         * The adjoint's sparse trails (issue #342), first pass: the 32 trails
         * of each CUDA warp `c` of the launch -- units 32 c to 32 c + 31 of
         * the launch, one thread per unit -- summed into the warp's dense
         * row, warp_rows[c * n_params + p].
         *
         * One warp per row, no atomics: lane `lane` reads the trail of
         * thread 32 c + lane, pair e of the 32 trails at once (coalesced:
         * pair e of thread t is at e * rows + t). Lanes on the same
         * parameter are summed in lane order and the lowest of them adds the
         * sum to the row: a node's sum is taken in the order e, then lane,
         * fixed by the units
         * whatever the launch size or the number of devices. `overflow` is
         * set when a trail is longer than its arrays, which the IR's bound
         * makes impossible (a bug, not a user error).
         *
         * The row holds the grid time-major (GridOrder): at a given step the
         * warp's 32 paths reach nodes of the same time column, which are then
         * neighbours in the row. Strike-major, as the risks are listed, they
         * were nT doubles apart and the 2 048 rows of the phoenix autocall
         * under SLV missed L2 half the time (fold 27 ms; 65 536 paths on the
         * page's 100 x 129 grid, one V100, 2026-11-20); time-major, 7.7 ms.
         *
         * The lanes' sums take 32 uniform shuffles, every lane adding those
         * that share its parameter: __match_any_sync's groups, each summed
         * by a loop of its own, diverged -- the groups ran one after the
         * other, and paths collide often (7.7 -> 5.0 ms under SLV, 17.1 ->
         * 7.0 ms a launch under local vol). The groups now come from one
         * __match_any_sync before the loop, which keeps only the value's
         * shuffle, added when the group's mask has bit j: the same lanes in
         * the same order j, so the same bits (issue #419). 100 000 Philox
         * paths, one V100, 2026-12-02: 15.05 -> 13.09 ms a launch (european
         * call, page's local vol grid), 6.24 -> 5.35 (phoenix, page's SLV),
         * 13.60 -> 10.95 (european call, 30 x 12 local vol); 27 % fewer
         * instructions. In a launch under one wave the match's latency
         * costs more than the shuffles it saves (10.4 -> 11.1 ms, 4 logical
         * blocks), which draw_setup no longer makes: the page's european
         * call on AAPL, 163.1 -> 151.9 ms. Looping only over the lanes that share their
         * parameter (a ballot) was slower, 20.8 ms: nearly every lane shares
         * one, and a loop over a mask no longer unrolls.
         *
         * Segments (issue #756): a warp per kFoldSegmentPairs pairs of its
         * 32 trails, into a partial row of its own, which fold_batches adds
         * in segment order. One warp walked a whole trail, and on the fine
         * levels of a multilevel run a trail holds steps x 8 local-vol
         * nodes, ~129 000 pairs at 252 x 64 steps: a launch of one logical
         * block ran 64 warps, on 8 of the V100's 80 SMs, for 205 ms. With
         * segments of 4 096 pairs, SPY's corridor variance swap (page
         * request, levels 0..6, two V100s, 2026-12-18) folds in 2.8 s of
         * GPU a run instead of 13.6 (15 ms a launch on average instead of
         * 73), and its wall time goes from 32.96 to 22.26 s. A node's sum
         * is associated by segment: the risks move by at most 8e-13
         * relative (5 604 of 20 250 numbers), the price not at all; a trail
         * of one segment keeps its bits.
         */
        __global__ void fold_trails(const std::int32_t *index, const double *value, const std::int32_t *count,
                                    long rows, int cap, int n_params, GridOrder order, long n_warps, int seg_len,
                                    int n_segs, double *warp_rows, int *overflow)
        {
            constexpr unsigned kAll = 0xffffffffu;
            const long g = (static_cast<long>(blockIdx.x) * blockDim.x + threadIdx.x) / LB::kWarpSize;
            const int lane = static_cast<int>(threadIdx.x % LB::kWarpSize);
            if (g >= n_warps * n_segs) // whole warps: blockDim is a multiple of 32
                return;
            // warp c's segment s: its pairs [s * seg_len, (s + 1) * seg_len),
            // into partial row s of warp c (fold_batches adds them in order s)
            const long c = g % n_warps, seg = g / n_warps;
            double *row = warp_rows + (seg * n_warps + c) * n_params;
            for (int p = lane; p < n_params; p += LB::kWarpSize)
                row[p] = 0.0;
            __syncwarp();
            const long t = c * LB::kWarpSize + lane;
            int n = count[t];
            if (n > cap)
            {
                if (seg == 0)
                    atomicExch(overflow, 1);
                n = cap;
            }
            const int e0 = static_cast<int>(seg) * seg_len;
            n = min(n, e0 + seg_len); // this segment's end
            // pair e + 1 is loaded while pair e is added
            std::int32_t p = e0 < n ? index[static_cast<long>(e0) * rows + t] : -1;
            double v = e0 < n ? value[static_cast<long>(e0) * rows + t] : 0.0;
            for (int e = e0; __any_sync(kAll, e < n); ++e)
            {
                const bool next = e + 1 < n;
                const std::int32_t p1 = next ? index[static_cast<long>(e + 1) * rows + t] : -1;
                const double v1 = next ? value[static_cast<long>(e + 1) * rows + t] : 0.0;
                // the lanes on my parameter, as a bit mask: the loop keeps
                // only the value's shuffle, the index's and its compare are gone
                const unsigned same = __match_any_sync(kAll, p);
                double sum = 0.0;
                for (int j = 0; j < LB::kWarpSize; ++j)
                {
                    const double vj = __shfl_sync(kAll, v, j);
                    if ((same >> j) & 1u)
                        sum += vj;
                }
                if (p >= 0 && lane == __ffs(static_cast<int>(same)) - 1)
                    row[order.slot(p)] += sum;
                p = p1;
                v = v1;
            }
        }

        /**
         * Second pass: the rows of the batches the risks' errors are taken
         * over -- warp w of logical block b, units w * 32 + lane + 256 k,
         * k = 0..7, i.e. CUDA warps 8 k + w of the block -- in the order k:
         * out[(8 b + w) * n_params + p]. With the first pass, a node's sum
         * is taken in the order k, e, lane. The dense rows summed each
         * thread's 8 paths first: another order, within the CPU/GPU
         * tolerance (2026-11-16). Read in the rows' order, written in the
         * risks'.
         */
        __global__ void fold_batches(const double *warp_rows, int n_params, GridOrder order, long n_batches,
                                     int unit_warps, long n_warps, int n_segs, double *out)
        {
            const long i = static_cast<long>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (i >= n_batches * n_params)
                return;
            const long batch = i / n_params, q = i % n_params;
            const long block = batch / LB::kWarpsPerBlock, w = batch % LB::kWarpsPerBlock;
            // a logical block's CUDA warps: unit_warps of them (64, or fewer
            // when it takes fewer threads than units, issue #756); the
            // missing ones held no unit, so their rows were zeros, and
            // 0.0 + x = x: the same sums
            const double *first = warp_rows + (block * unit_warps + w) * n_params + q;
            const int k_end = unit_warps / LB::kWarpsPerBlock;
            const long seg_stride = n_warps * static_cast<long>(n_params);
            double sum = 0.0;
            for (int k = 0; k < k_end; ++k)
            {
                // the warp's row: its segments' partial rows in order (one
                // segment: the row itself, the bits of the unsegmented fold)
                const double *r = first + static_cast<long>(k) * LB::kWarpsPerBlock * n_params;
                double row = r[0];
                for (int sg = 1; sg < n_segs; ++sg)
                    row += r[sg * seg_stride];
                sum += row;
            }
            out[batch * n_params + order.param(q)] = sum;
        }

        /**
         * Third pass, the batches folded into their slices' sums on the card
         * (issue #361): one thread a parameter, walking the launch's batches
         * in order -- the host's loop, operation for operation, written
         * without contraction, so the sums keep their bits. `slice[b]` is
         * batch b's slice (local to the card's range), `n[b]` its units (0:
         * empty, skipped), `first[b]` whether it opens its slice (its mean
         * is then the slice's shift). RQMC: s1 alone, the plain sum.
         *
         * Before, every launch copied its rows to the host and folded them
         * there on one thread: at 1M paths on the page's SLV grid (12,908
         * risks) about 220 ms of a 550 ms call, between the launches, and a
         * 64 MB staging buffer that cut the call into small launches (WP 26
         * §25, §27).
         */
        __global__ void fold_slices(const double *rows, int n_params, long n_batches, const std::int32_t *slice,
                                    const double *n, const unsigned char *first, bool rqmc, double *shift, double *s1,
                                    double *s1n, double *s2)
        {
            const long p = static_cast<long>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (p >= n_params)
                return;
            for (long b = 0; b < n_batches; ++b)
            {
                const double nb = n[b];
                if (nb == 0.0)
                    continue;
                const double sum = rows[b * n_params + p];
                const long at = static_cast<long>(slice[b]) * n_params + p;
                if (rqmc)
                {
                    s1[at] = __dadd_rn(s1[at], sum);
                    continue;
                }
                const double mean = __ddiv_rn(sum, nb);
                if (first[b])
                    shift[at] = mean;
                const double y = __dsub_rn(mean, shift[at]);
                const double nn = __dmul_rn(nb, nb);
                s1[at] = __dadd_rn(s1[at], __dmul_rn(nb, y));
                s1n[at] = __dadd_rn(s1n[at], __dmul_rn(nn, y));
                s2[at] = __dadd_rn(s2[at], __dmul_rn(__dmul_rn(nn, y), y));
            }
        }

        /// Units the warp `w` of logical block `block` handled.
        long long warp_units(uint64_t block, int w, uint64_t n_units)
        {
            long long n = 0;
            const uint64_t base = block * LB::kUnitsPerBlock;
            for (int lane = 0; lane < LB::kWarpSize; ++lane)
                for (int k = 0; k < LB::kUnitsPerThread; ++k)
                    if (base + static_cast<uint64_t>(w * LB::kWarpSize + lane) +
                            static_cast<uint64_t>(k) * LB::kThreadsPerBlock <
                        n_units)
                        ++n;
            return n;
        }

        /// The devices a request runs on (lot G4): req.devices, or req.device.
        std::vector<int> devices_of(const ScriptGpuRequest &req)
        {
            return req.devices.empty() ? std::vector<int>{req.device} : req.devices;
        }

        /// Independent replicates of n_units units the request runs.
        uint64_t replicates_of(const ScriptGpuRequest &req)
        {
            if (req.sobol)
                return static_cast<uint64_t>(std::max(1, req.sobol->replicates));
            if (req.stratified)
                return static_cast<uint64_t>(std::max(1, req.replicates));
            return 1;
        }

        /// The request's logical blocks on its devices, each with its own
        /// copy of the script and model; per replicate, the blocks folded in
        /// block order -- whatever the number of devices.
        template <class Stats, class MakeUnit>
        std::vector<Stats> run_script_blocks(const ScriptGpuRequest &req, const MakeUnit &make_unit)
        {
            const uint64_t reps = replicates_of(req);
            const uint64_t bps = LB::count(req.n_units);
            auto job = [&](int device, uint64_t first, uint64_t last)
            {
                DeviceArrays mem;
                const mc::ScriptPathView v = device_view(req, mem, device);
                const detail::StackLimitRestore release_stack;
                const DrawSetup s = draw_setup(req, v, mem, device, 0, req.parallel_units);
                const auto unit = make_unit(v, s);
                if (!req.parallel_units)
                    return detail::run_block_range<Stats>(device, first, last, bps, req.n_units, unit,
                                                          s.blocks_per_launch);
                return detail::run_block_range_parallel<Stats>(device, first, last, bps, req.n_units, unit,
                                                               s.blocks_per_launch);
            };
            return detail::merge_segments(detail::run_on_devices<Stats>(devices_of(req), bps * reps, job), reps, bps);
        }

        using scripting::PathKernel;

        /// The request's data on the device, as the generated paths read it
        /// (scripting::ir::PathData), and the unit their kernels take.
        detail::PathUnit path_unit(const ScriptGpuRequest &req, DeviceArrays &mem, const mc::ScriptPathView &v,
                                   const UnitDraws &draws, bool risk)
        {
            namespace ir = scripting::ir;
            // The conditioned coarse path's step row has one more column (the
            // fine sub-step's share, PathLayout::half): the same layout as
            // the kernel's (cuda_path_source), or the rows are misread.
            const ir::PathLayout l = ir::path_layout(
                req.model->kind, req.model->n_assets, *req.ir, risk, false, !req.model->half_share.empty(),
                req.model->milstein_before_dates, req.model->curve.has_value(), risk ? req.model->curve_pillars : 0);
            const ir::PathData data = ir::path_data(l, *req.model, *req.ir, req.discount_mats, req.baseline);
            detail::PathUnit u;
            u.draws = draws;
            u.antithetic = req.antithetic;
            u.per_replicate = req.n_units;
            u.theta = mem.put(data.theta);
            u.step_rows = mem.put(data.step_rows);
            u.baseline = mem.put(data.baseline);
            u.terms = mem.put(data.terms);
            u.term_begin = mem.put(data.term_begin);
            u.kind = mem.put(req.ir->event_block);
            u.step_draws = v.draws;
            u.step_event = v.event;
            u.n_steps = v.n_steps;
            u.first_differentiated_step = data.first_differentiated_step;
            u.grid_K = v.grid.K;
            u.grid_T = v.grid.T_grid;
            u.grid_nK = v.grid.nK;
            u.grid_nT = v.grid.nT;
            u.grid_slope = v.grid.slope;
            u.grid0 = l.th_grid;
            u.grid_table = data.grid_table.empty() ? nullptr : mem.put(data.grid_table);
            u.controls = req.controls;
            // On a forward curve (WP 32 F4) the host's rows: the curve's
            // factors, as the CPU model computes them. Under rough Bergomi
            // too (#949): its rows hold the forward variance vol() reads,
            // which event_rows_kernel does not know, and no interpreter
            // runs the model whose bits the device's exp would match.
            // Under Heston-Hull-White, the bonds' exponents (#751). A
            // preintegrated payoff's: the levels, and the events of a piece.
            if (risk || req.ir->preintegration || data.event_rows.empty() || v.n_steps == 0 || req.model->curve ||
                req.model->kind == DeviceModel::Kind::HestonHullWhite ||
                req.model->kind == DeviceModel::Kind::RoughBergomi)
                u.event_rows = mem.put(data.event_rows); // times and maturities: the blocks take their exp
            else
            {
                // The price's factors, tabulated with the device's exp: the
                // interpreter's bits (WP 26 P1i).
                double *rows = mem.alloc<double>(data.event_rows.size());
                // fwd(): its maturities per event, from the IR
                const int *fwd_begin = nullptr;
                const Time *fwd_mats = nullptr;
                if (req.ir->has_forward)
                {
                    std::vector<int> begin{0};
                    std::vector<Time> mats;
                    for (const auto &m : req.ir->event_fwd_mats)
                    {
                        mats.insert(mats.end(), m.begin(), m.end());
                        begin.push_back(static_cast<int>(mats.size()));
                    }
                    fwd_begin = mem.put(begin);
                    fwd_mats = mem.put(mats);
                }
                const DeviceModel &dm = *req.model;
                const double carry = dm.r - (dm.n_assets > 1 ? dm.divs[0] : dm.q);
                mem.flush(); // the kernel reads the view's tables and fwd()'s maturities
                const unsigned threads = 256;
                event_rows_kernel<<<static_cast<unsigned>((v.n_steps + threads - 1) / threads), threads>>>(
                    v.t, v.event, v.n_steps, v.r, v.disc_begin, v.disc_mats, l.event_cols, rows, carry, fwd_begin,
                    fwd_mats, l.fwd_col0, l.vol_col);
                detail::check(cudaGetLastError(), "event rows launch");
                u.event_rows = rows;
            }
            mem.flush();
            return u;
        }

        /// A request's compiled kernel on each of its devices.
        struct CompiledKernels
        {
            std::vector<void *> fns; ///< empty: not compiled, `note` says why
            std::string note;
            /// The adjoint's bounds on a path's trail (CudaSource::grid_writes_*).
            int grid_writes_init = 0, grid_writes_step = 0, grid_writes_event = 0;
            bool ok() const { return !fns.empty(); }
            void *on(const ScriptGpuRequest &req, int device) const
            {
                const std::vector<int> devices = devices_of(req);
                return fns[static_cast<std::size_t>(std::find(devices.begin(), devices.end(), device) -
                                                    devices.begin())];
            }
        };

        /// The kernel `name` of `req`'s generated path, compiled (or found in
        /// the caches) for `kernel`; without it, why the interpreter runs.
        KernelKind kind_of(PathKernel kernel)
        {
            switch (kernel)
            {
                case PathKernel::Tangent:
                    return KernelKind::Tangent;
                case PathKernel::Adjoint:
                    return KernelKind::Adjoint;
                case PathKernel::Vibrato:
                    return KernelKind::Vibrato;
                default:
                    return KernelKind::Price;
            }
        }

        /// What compile() did, for the calling thread's kernel log (#626).
        void record_built(PathKernel kernel, const jit::Compiled &built, bool cached)
        {
            KernelLogEntry e;
            e.kind = kind_of(kernel);
            e.outcome = cached            ? KernelOutcome::InMemory
                        : built.from_disk ? KernelOutcome::ReadFromCache
                                          : KernelOutcome::Compiled;
            e.ms = cached ? 0.0 : built.compile_ms;
            record_kernel(e);
        }

        CompiledKernels compiled_kernels(const ScriptGpuRequest &req, PathKernel kernel, const char *name)
        {
            CompiledKernels out;
            const auto refuse = [&](const std::string &why)
            {
                // A compile-only process (issue #560) runs nothing, not even
                // the interpreter.
                if (compile_only_arch() != 0)
                    throw KernelsCompiledOnly("compile only: no kernel to compile, the interpreter would run (" + why +
                                              ")");
                record_kernel({kind_of(kernel), KernelOutcome::Interpreted, 0.0, why});
                // A compile request (#626) launches nothing either: the CPU
                // takes the run (KernelCompiledForRequest is a GpuUnavailable).
                if (kernel_compile_only())
                    throw KernelCompiledForRequest("compile only: no GPU kernel, the interpreter would run (" + why +
                                                   ")");
                // A coarse path conditioned on the fine one reads the fine
                // level's draws two a step (WP 26 §26.2): only the compiled
                // driver knows how.
                if (!req.model->half_share.empty())
                    throw InvalidInput("GPU: multilevel's conditioned coarse path needs the kernels compiled from the "
                                       "IR, and they are not available here (" +
                                       why + ")");
                // The interpreted kernels (and the hand-written adjoint and
                // duals) read no last-step expectation: only the kernels
                // compiled from the IR compute them (WP 27 §14.9).
                if (req.program && req.program->has_monitor)
                    throw InvalidInput("GPU: lastStep*() and survivalAbove() / survivalBelow() need the kernels "
                                       "compiled from the IR, and they are not available here (" +
                                       why + ")");
                if (req.program && req.program->has_exercise)
                    throw InvalidInput("GPU: exercise() / call() need the kernels compiled from the IR, and they "
                                       "are not available here (" +
                                       why + ")");
                if (req.program && req.program->has_forward)
                    throw InvalidInput("GPU: fwd() needs the kernels compiled from the IR, and they are not "
                                       "available here (" +
                                       why + ")");
                if (req.program && req.program->has_vol)
                    throw InvalidInput("GPU: vol() needs the kernels compiled from the IR, and they are not "
                                       "available here (" +
                                       why + ")");
                // Local vol on several assets is stepped by the IR alone (#644).
                if (req.model->kind == DeviceModel::Kind::LocalVol && req.model->n_assets > 1)
                    throw InvalidInput("GPU: local vol on several underlyings needs the kernels compiled from the "
                                       "IR, and they are not available here (" +
                                       why + ")");
                // So is Heston-Hull-White (#751).
                if (req.model->kind == DeviceModel::Kind::HestonHullWhite)
                    throw InvalidInput("GPU: Heston-Hull-White needs the kernels compiled from the IR, and they are "
                                       "not available here (" +
                                       why + ")");
                // The interpreter would run the path's own payoff.
                if (req.ir && req.ir->preintegration)
                    throw InvalidInput("GPU: the analytic preintegration needs the kernels compiled from the IR, and "
                                       "they are not available here (" +
                                       why + ")");
                if (req.model->kind == DeviceModel::Kind::RoughBergomi) // so is rough Bergomi (#949)
                    throw InvalidInput("GPU: rough Bergomi needs the kernels compiled from the IR, and they are not "
                                       "available here (" +
                                       why + ")");
                out.note = "interpreted bytecode (" + why + ")";
                return out;
            };
            if (!req.compile)
                return refuse("compilation off");
            if (!jit::enabled())
                return refuse("QM_SCRIPT_JIT=0");
            if (kernel == PathKernel::Price && !req.parallel_units)
                return refuse("serial units");
            if (!req.ir || req.ir->empty())
                return refuse("the request carries no IR");
            const scripting::CudaSource src = scripting::cuda_path_source(
                *req.ir, static_cast<int>(req.model->kind), req.model->n_assets, kernel,
                req.model->variance_scheme == mc::VarianceScheme::QE, !req.model->half_share.empty(),
                req.model->milstein_before_dates, req.model->curve.has_value(), req.model->curve_pillars);
            if (src.source.empty())
                return refuse(src.why);
            scripting::CudaKernelSpec spec;
            spec.model_kind = static_cast<int>(req.model->kind);
            spec.n_assets = req.model->n_assets;
            spec.sobol = req.sobol != nullptr;
            spec.stratified = req.stratified;
            spec.importance = !req.is_theta.empty();
            spec.antithetic = kernel == PathKernel::Price && req.antithetic;
            spec.controls = kernel == PathKernel::Price ? req.controls.n : 0;
            const std::vector<int> devices = devices_of(req);
            std::string why;
            bool cached = false;
            // Vibrato's blocks link with the tangent's kernel (its driver is there).
            const int fatbin = kernel == PathKernel::Vibrato ? static_cast<int>(PathKernel::Tangent)
                                                             : static_cast<int>(kernel);
            const auto built = jit::compile(src.source + scripting::cuda_spec_source(spec), fatbin, devices.front(),
                                            why, &cached);
            if (!built)
                return refuse(why);
            record_built(kernel, *built, cached);
            // A compile-only process (#560), or a compile request (#626).
            const bool request_only = compile_only_arch() == 0 && kernel_compile_only();
            if (compile_only_arch() != 0 || request_only)
            {
                // Issue #560: the kernel is in the cache, nothing is launched.
                // A multilevel run under local vol (GpuQmcLevel) prices its
                // coarse levels on the kernel conditioned on the fine path,
                // which only a level past the first reaches: built here too,
                // as the run that stops at this one would have needed it.
                const bool coarse = req.model->kind == DeviceModel::Kind::LocalVol && req.program &&
                                    req.program->has_monitor && req.sobol != nullptr &&
                                    req.model->half_share.empty() &&
                                    (kernel == PathKernel::Price || kernel == PathKernel::Adjoint);
                std::string note = cached ? "already compiled" : built->from_disk ? "in the kernel cache"
                                                                                  : "compiled";
                if (coarse)
                {
                    const scripting::CudaSource half = scripting::cuda_path_source(
                        *req.ir, static_cast<int>(req.model->kind), req.model->n_assets, kernel,
                        req.model->variance_scheme == mc::VarianceScheme::QE, true, req.model->milstein_before_dates,
                        req.model->curve.has_value(), req.model->curve_pillars);
                    std::string half_why;
                    bool half_cached = false;
                    if (!half.source.empty())
                    {
                        const auto half_built = jit::compile(half.source + scripting::cuda_spec_source(spec), fatbin,
                                                             devices.front(), half_why, &half_cached);
                        if (!half_built)
                        {
                            const std::string failed = "compile only: the coarse level's kernel failed: " + half_why;
                            if (request_only)
                                throw KernelCompiledForRequest(failed);
                            throw KernelsCompiledOnly(failed);
                        }
                        record_built(kernel, *half_built, half_cached);
                    }
                    note += ", with the coarse level's";
                }
                if (request_only)
                    throw KernelCompiledForRequest("compile only: " + note);
                throw KernelsCompiledOnly("compile only: " + note);
            }
            for (int device : devices)
            {
                void *fn = jit::kernel(built, device, name, why);
                if (!fn)
                {
                    out.fns.clear();
                    return refuse(why);
                }
                out.fns.push_back(fn);
            }
            char ms[96];
            if (built->from_disk)
                std::snprintf(ms, sizeof ms, "read from the kernel cache in %.1f ms", built->compile_ms);
            else
                std::snprintf(ms, sizeof ms, "compiled in %.0f ms: NVRTC %.0f, link %.0f", built->compile_ms,
                              built->nvrtc_ms, built->link_ms);
            out.note = std::string("compiled script (NVRTC, ") + (cached ? "cached" : ms) + ")";
            out.grid_writes_init = src.grid_writes_init;
            out.grid_writes_step = src.grid_writes_step;
            out.grid_writes_event = src.grid_writes_event;
            return out;
        }

        /// The request's logical blocks on its compiled kernel, one thread
        /// per unit: the blocks, devices and reduction of run_script_blocks.
        /// `extra` is appended to the kernel's arguments.
        template <class Stats, class Out>
        std::vector<Stats> run_compiled_units(const ScriptGpuRequest &req, const CompiledKernels &k, bool risk,
                                              int out_stride = 0)
        {
            const std::vector<int> devices = devices_of(req);
            const uint64_t reps = replicates_of(req);
            const uint64_t bps = LB::count(req.n_units);
            auto job = [&](int device, uint64_t first, uint64_t last)
            {
                DeviceArrays mem;
                const mc::ScriptPathView v = device_view(req, mem, device);
                const detail::StackLimitRestore release_stack;
                const DrawSetup s = draw_setup(req, v, mem, device, 0, true);
                detail::PathUnit unit = path_unit(req, mem, v, s.draws, risk);
                void *fn = k.on(req, device);
                uint64_t n_units = req.n_units, per_segment = bps;
                int stride = out_stride;
                const detail::LaunchUnits<Out> launch = [&](uint64_t b, uint64_t count, Out *d_samples)
                {
                    void *args[] = {&b, &per_segment, &n_units, &count, &unit, &d_samples, &stride};
                    jit::launch(fn, detail::unit_grid(count), LB::kThreadsPerBlock, args);
                };
                return detail::run_block_range_units<Stats, Out>(device, first, last, bps, req.n_units,
                                                                 s.blocks_per_launch, launch);
            };
            return detail::merge_segments(detail::run_on_devices<Stats>(devices, bps * reps, job), reps, bps);
        }

        /// One slice of the adjoint's run, folded as its batches arrive
        /// (issue #348): the gradient sums of a batch are added to their
        /// slice's accumulators and dropped, so the host holds O(slices x
        /// risks), not O(paths x risks) -- 3.7 GB at 5M paths under SLV on
        /// the page's grid, which killed production (#347).
        ///
        /// The slices are fixed by the path count alone (kFoldSlices, never
        /// across a replicate), the cards share whole slices, and the slices
        /// merge in their order: the risks do not depend on the number of
        /// cards, bit for bit (ADR-G5).
        struct FoldSlice
        {
            std::vector<WelfordAccumulator> price; ///< per logical block, in order
            /// Pseudo-random: batch means shifted by the slice's first batch
            /// mean (against cancellation), sum n y, sum n^2 y, sum n^2 y^2.
            /// RQMC: s1 alone, the slice's share of its replicate's sum.
            std::vector<double> shift, s1, s1n, s2;
            double total_units = 0.0, sum_n2 = 0.0;
            long long batches = 0;
        };

        /// Slices of the fold: at most this many per run, at least one per
        /// replicate. 64 x 4 x 12,908 risks: 26 MB, whatever the path count.
        constexpr uint64_t kFoldSlices = 64;
        /// ... of at least this many logical blocks (65k paths): the page's
        /// 50,000 paths fold into one slice, as fast as the single buffer
        /// was (16 slices cost it 2-3 ms, zeroing their sums).
        constexpr uint64_t kFoldMinSliceBlocks = 16;
        /// Pairs of a trail one warp of fold_trails folds (issue #756). A
        /// constant, so that the sums do not depend on the launch: a trail
        /// of at most this many pairs folds as before, to the bit. Measured
        /// on SPY's corridor variance swap (page request, local vol, levels
        /// 0..6, two V100s, 2026-12-18), warm wall: 1 segment 32.96 s; 256
        /// pairs 25.79; 1 024: 23.76; 2 048: 22.71; 4 096: 22.26; 8 192:
        /// 22.41; 16 384: 23.40; 32 768: 26.51. Shorter segments zero and
        /// re-read more partial rows of every risk; longer ones leave the
        /// card idle again.
        constexpr int kFoldSegmentPairs = 4096;
    } // namespace

    void forget_compiled_scripts()
    {
        jit::forget_compiled();
    }

    ScriptKernelsRebuilt rebuild_script_kernels(int device, int max_age_days)
    {
        if (compile_only_arch() == 0) // a compile-only process has its architecture (#560)
            detail::require_device(device);
        const jit::Rebuilt r = jit::rebuild_stale(device, max_age_days);
        return {r.current, r.rebuilt, r.failed, r.dropped};
    }

    ScriptKernelsPruned prune_script_kernels(int max_age_days)
    {
        const jit::Pruned p = jit::prune_stale(max_age_days);
        return {p.current, p.recent, p.removed, p.removed_bytes, p.kept_bytes};
    }

    std::string script_kernel_cache_dir()
    {
        return jit::disk_cache_dir();
    }

    ScriptGpuStats simulate_script(const ScriptGpuRequest &req)
    {
        ScriptGpuStats out;
        if (!req.program || !req.model)
            throw InvalidInput("simulate_script: program and model are required");
        const bool controlled = req.controls.n > 0;
        const CompiledKernels k =
            compiled_kernels(req, PathKernel::Price,
                             controlled ? "qm_script_controlled"
                             : req.model->kind == DeviceModel::Kind::SLV ||
                                     req.model->kind == DeviceModel::Kind::Heston ||
                                     req.model->kind == DeviceModel::Kind::HestonHullWhite ||
                                     (req.model->kind == DeviceModel::Kind::BlackScholes && req.sobol != nullptr)
                                 ? "qm_script_plain_r64"
                                 : "qm_script_plain");
        out.events_note = k.note;
        out.compiled = k.ok();
        using Sample = MultiControlAccumulator::Sample;
        const auto interpreted = [&](const mc::ScriptPathView &v, const DrawSetup &s)
        {
            return ScriptUnit<true>{v, s.draws, req.antithetic, req.n_units,
                                    mc::InterpretedEvents{v.prog, v.event_begin}};
        };
        if (controlled && req.stratified)
            out.stratified_controlled =
                k.ok() ? run_compiled_units<StratifiedControlAccumulator, Sample>(req, k, false)
                       : run_script_blocks<StratifiedControlAccumulator>(req, interpreted);
        else if (controlled)
            out.controlled = k.ok() ? run_compiled_units<MultiControlAccumulator, Sample>(req, k, false)
                                    : run_script_blocks<MultiControlAccumulator>(req, interpreted);
        else if (k.ok())
            out.plain = run_compiled_units<WelfordAccumulator, double>(req, k, false);
        else
            out.plain = run_script_blocks<WelfordAccumulator>(
                req, [&](const mc::ScriptPathView &v, const DrawSetup &s)
                { return ScriptUnit<false>{v, s.draws, req.antithetic, req.n_units, mc::InterpretedEvents{v.prog, v.event_begin}}; });
        return out;
    }

    namespace
    {
        /// The compiled tangent kernel's samples as Dual<N>, reduced like the
        /// interpreter's duals.
        template <int N>
        std::vector<std::vector<WelfordAccumulator>> run_compiled_tangent(const ScriptGpuRequest &req,
                                                                          const CompiledKernels &k, int dirs)
        {
            const auto st = run_compiled_units<DualStats<N>, Dual<N>>(req, k, true, N + 1);
            std::vector<std::vector<WelfordAccumulator>> out;
            for (const DualStats<N> &r : st)
                out.emplace_back(r.w, r.w + 1 + dirs);
            return out;
        }
    } // namespace

    std::vector<std::vector<WelfordAccumulator>> simulate_script_duals(const ScriptGpuRequest &req, std::string *note)
    {
        if (!req.model)
            throw InvalidInput("simulate_script: program and model are required");
        const int dirs = mc::dual_directions(req.model->kind, req.model->n_assets);
        if (dirs <= 0)
            throw InvalidInput("GPU: forward-mode risks cover Black-Scholes and Heston");
        if (req.model->curve_pillars > 0)
            throw InvalidInput("GPU: the risks per pillar of the forward curve are the per-path adjoint's");
        // The tangent built from the IR (WP 27 lot L3): any number of
        // directions. The dual numbers on the interpreter, its oracle until
        // the tangent beat them, are gone (maintainer's decision 2026-11-16):
        // without compilation the risks take the CPU tape.
        ScriptGpuRequest unmirrored = req;
        unmirrored.antithetic = false;
        const CompiledKernels k = compiled_kernels(unmirrored, PathKernel::Tangent, "qm_script_tangent");
        if (!k.ok())
            throw InvalidInput("GPU: forward-mode risks run in the kernels compiled from the IR (" + k.note + ")");
        if (note)
            *note = "tangent kernel, " + k.note;
        return dirs <= 8 ? run_compiled_tangent<8>(unmirrored, k, dirs) : run_compiled_tangent<32>(unmirrored, k, dirs);
    }

    std::vector<std::vector<WelfordAccumulator>> simulate_script_vibrato(const ScriptGpuRequest &req, int dirs,
                                                                         std::string *note)
    {
        if (!req.model)
            throw InvalidInput("simulate_script: program and model are required");
        ScriptGpuRequest unmirrored = req;
        unmirrored.antithetic = false;
        const CompiledKernels k = compiled_kernels(unmirrored, PathKernel::Vibrato, "qm_script_tangent");
        if (!k.ok())
            throw InvalidInput("GPU: Vibrato runs in the kernels compiled from the IR (" + k.note + ")");
        if (note)
            *note = "Vibrato kernel, " + k.note;
        if (dirs > 8)
            throw InvalidInput("GPU: Vibrato covers one underlying (at most 8 risks)");
        return run_compiled_tangent<8>(unmirrored, k, dirs);
    }

    ScriptAdjointGpuResult simulate_script_adjoint(const ScriptGpuRequest &req)
    {
        if (!req.model || !req.program)
            throw InvalidInput("simulate_script: program and model are required");
        if (req.stratified || !req.is_theta.empty())
            throw InvalidInput("GPU: the per-path adjoint runs pseudo-random or Sobol paths");

        // The adjoint built from the IR (WP 27 lot L4), for every model whose
        // step is in the IR. The local-vol adjoint written by hand, its oracle
        // until it was beaten (§14.6), is gone (maintainer's decision
        // 2026-11-16): without compilation the risks take the CPU tape.
        ScriptGpuRequest unmirrored = req;
        unmirrored.antithetic = false;
        CompiledKernels compiled = compiled_kernels(unmirrored, PathKernel::Adjoint, "qm_script_adjoint");
        // Above 128 registers a thread the adjoint holds one block a
        // multiprocessor: its entry capped at two, the same code (issue #361).
        // The library's knock-out products need it under SLV since the
        // conditioned knock-outs (#369, #370), and are 3 to 7 % faster for
        // it, the same bits (issue #448); a hand-written script may too. QM_SCRIPT_ADJOINT_CAPPED=1 takes it always (its test), 0
        // never (to measure what the cap buys, issue #448).
        bool capped = false;
        const char *force_capped = std::getenv("QM_SCRIPT_ADJOINT_CAPPED");
        const bool force = force_capped && std::strcmp(force_capped, "1") == 0;
        const bool never = force_capped && std::strcmp(force_capped, "0") == 0;
        if (compiled.ok() && !never && (force || jit::registers(compiled.fns.front()) > 128))
        {
            CompiledKernels r128 = compiled_kernels(unmirrored, PathKernel::Adjoint, "qm_script_adjoint_r128");
            if (r128.ok())
            {
                compiled = std::move(r128);
                capped = true;
            }
        }
        if (!compiled.ok())
            throw InvalidInput("GPU: the per-path adjoint runs in the kernels compiled from the IR (" + compiled.note +
                               ")");
        const scripting::ir::PathLayout layout =
            scripting::ir::path_layout(req.model->kind, req.model->n_assets, *req.ir, true, false,
                                       !req.model->half_share.empty(), req.model->milstein_before_dates,
                                       req.model->curve.has_value(), req.model->curve_pillars);
        // The risks: the model's scalar parameters, then its grid's points.
        const int n_params =
            layout.n_risks + (layout.th_grid >= 0 ? static_cast<int>(req.model->grid.size()) : 0);
        const auto np = static_cast<std::size_t>(n_params);
        const uint64_t reps = replicates_of(req);
        const uint64_t bps = LB::count(req.n_units);
        const bool rqmc = reps > 1;
        // The fold's slices: per_rep in each replicate, slice c covering the
        // blocks [slice_begin(c), slice_begin(c + 1)).
        const uint64_t per_rep =
            std::clamp<uint64_t>(kFoldSlices / reps, 1, std::max<uint64_t>(bps / kFoldMinSliceBlocks, 1));
        const uint64_t n_slices = reps * per_rep;
        const auto slice_begin = [&](uint64_t c)
        { return (c / per_rep) * bps + bps * (c % per_rep) / per_rep; };

        // Per thread: the compiled adjoint's checkpoints (the model's
        // state per drawing step, the script's variables and the payoff
        // per date).
        long trail_len = 0, drawing = 0, dates = static_cast<long>(events_of(req));
        for (int d : req.model->draws)
            drawing += d ? 1 : 0;
        // per date, what qm_drive saves: every slot past the model's (the
        // variables, the payoff, and the last step's forward and variance
        // when the script reads them)
        long saved = dates * (layout.n_state() - layout.n_model);
        if (layout.on_line)
        {
            // In passes (a preintegrated payoff under SLV, #747) the steps no
            // parameter moves save nothing, and a date the slots it writes.
            namespace ir = scripting::ir;
            const auto writes = ir::event_writes(ir::path_program(*req.ir, req.model->kind, req.model->n_assets, true));
            const int first = ir::path_data(layout, *req.model, *req.ir, req.discount_mats, req.baseline)
                                  .first_differentiated_step;
            drawing = dates = saved = 0;
            for (std::size_t s = static_cast<std::size_t>(first); s < req.model->t.size(); ++s)
            {
                drawing += req.model->draws[s] ? 1 : 0;
                if (const int e = req.model->event[s]; e >= 0)
                {
                    ++dates;
                    const int block = req.ir->event_block[static_cast<std::size_t>(e)];
                    saved += static_cast<long>(writes[static_cast<std::size_t>(block)].size());
                }
            }
        }
        // per drawing step: the model's state and the survivals' running products
        trail_len = drawing * (layout.n_model + layout.n_surv) + saved;
        trail_len = std::max<long>(trail_len, 1);
        // and its gradient trail's pairs, at most: every statement of a
        // block runs at most once a run (the IR has no loops), so the
        // bound holds by construction (issue #342)
        long cap = 0;
        cap = drawing * compiled.grid_writes_step + dates * compiled.grid_writes_event +
              compiled.grid_writes_init + layout.n_risks;
        if (cap > INT32_MAX / 2)
            throw InvalidInput("GPU: the per-path adjoint's gradient trail would be too long");
        cap = std::max<long>(cap, 1);

        // Launch size from the memory a unit needs (its checkpoints, its
        // trail, a Sobol point), never a default; each batch's dense row
        // on top. Phoenix autocall under SLV on the page's 100 x 129
        // leverage grid (65 536 paths, 504 steps): ~21 KB a path in a
        // single launch, where the dense row took 100 KB a thread at 8
        // paths a thread.
        const std::size_t per_unit = static_cast<std::size_t>(trail_len) * sizeof(double) +
                                     static_cast<std::size_t>(cap) * (sizeof(std::int32_t) + sizeof(double)) +
                                     sizeof(std::int32_t) + static_cast<std::size_t>(layout.n_pillars) * sizeof(double);
        // The threads a logical block takes (issue #756): all its 2 048
        // units, or, when a replicate's units fill part of its one block
        // (the fine levels of a multilevel run: 1 024 points a
        // replicate), those units rounded up to whole CUDA blocks -- the
        // rest held no path, yet their trails took half the memory that
        // bounds a launch. The units, their draws and the sums' order do
        // not change: the same bits. SPY's corridor variance swap (page
        // request, levels 0..6, two V100s, 2026-12-18): 32.35 -> 18.74 s
        // warm, the page's default 2.34 -> 1.99 s, 30 375 numbers each
        // the same bits.
        const std::size_t width =
            bps == 1 && req.n_units < static_cast<uint64_t>(LB::kUnitsPerBlock)
                ? std::max<std::size_t>(LB::kThreadsPerBlock,
                                        (static_cast<std::size_t>(req.n_units) + LB::kThreadsPerBlock - 1) /
                                            LB::kThreadsPerBlock * LB::kThreadsPerBlock)
                : static_cast<std::size_t>(LB::kUnitsPerBlock);
        const std::size_t unit_warps = width / LB::kWarpSize; // 64 a full logical block
        // The fold's segments of a trail (issue #756): a warp per
        // kFoldSegmentPairs pairs of its 32 trails, each into a partial
        // row of its own.
        const int seg_len = kFoldSegmentPairs;
        const int n_segs = static_cast<int>((cap + seg_len - 1) / seg_len);
        const std::size_t per_block =
            width * per_unit +
            (unit_warps * static_cast<std::size_t>(n_segs) + LB::kWarpsPerBlock) * np * sizeof(double);

        // The cards: kMinBlocksPerDevice's rule, and every card as soon as
        // one card alone would need more than one launch. That rule weighs
        // a card's start-up against blocks of a cheap kernel; the adjoint's
        // trail, steps x grid nodes a path, holds a launch at a few blocks
        // on the fine levels of a multilevel run, which then queue on one
        // card: the corridor variance swap of SPY (page request, levels
        // 0..6) ran 66 launches of at most 2 blocks, 24.8 of its 32.0 s of
        // GPU, on card 0 while card 1 was idle 99 % of the time (issue #756,
        // 2026-12-18). Both cards now: 32.35 -> 17.49 s warm (card 1 busy
        // 92 %), and SPY's default request 2.34 -> 1.82 s, two V100s, the
        // price and its 5 095 risks the same bits. The cards share whole
        // slices, so the risks are the same bits on any number of them
        // (ADR-G5).
        const std::vector<int> devices = devices_of(req);
        std::size_t n_cards = devices_used(devices.size(), bps * reps);
        if (n_cards < devices.size() &&
            launch_blocks(devices.front(), bps * reps,
                          per_block + sobol_bytes_per_block(req, width), width, req.max_blocks_per_launch) < bps * reps)
            n_cards = devices.size();
        n_cards = std::min<std::size_t>(n_cards, static_cast<std::size_t>(n_slices));

        // Each device: its slices, folded as their batches arrive.
        auto job = [&](int device, uint64_t c0, uint64_t c1)
        {
            DeviceArrays mem;
            const mc::ScriptPathView v = device_view(req, mem, device);
            const detail::StackLimitRestore release_stack;
            const DrawSetup s = draw_setup(req, v, mem, device, per_block, true, width);
            const uint64_t span = slice_begin(c1) - slice_begin(c0);
            // (No host staging cap any more: the rows are folded on the card,
            // fold_slices, and their memory is in per_block.)
            const uint64_t per_launch = std::min<uint64_t>(s.blocks_per_launch, std::max<uint64_t>(span, 1));
            const long rows = static_cast<long>(per_launch) * static_cast<long>(width);
            const long max_batches = static_cast<long>(per_launch) * LB::kWarpsPerBlock;
            const auto urows = static_cast<std::size_t>(rows);
            double *d_trail = mem.alloc<double>(urows * static_cast<std::size_t>(trail_len));
            auto *d_index = mem.alloc<std::int32_t>(urows * static_cast<std::size_t>(cap));
            double *d_value = mem.alloc<double>(urows * static_cast<std::size_t>(cap));
            auto *d_count = mem.alloc<std::int32_t>(urows);
            double *d_warp_rows =
                mem.alloc<double>(static_cast<std::size_t>(per_launch) * unit_warps * static_cast<std::size_t>(n_segs) * np);
            double *d_rows = mem.alloc<double>(static_cast<std::size_t>(max_batches) * np);
            int *d_overflow = mem.alloc<int>(1);
            detail::check(cudaMemset(d_overflow, 0, sizeof(int)), "cudaMemset");
            detail::PathUnit path = path_unit(unmirrored, mem, v, s.draws, true);
            path.checkpoints = d_trail;
            path.trail_index = d_index;
            path.trail_value = d_value;
            path.trail_count = d_count;
            path.trail_cap = static_cast<std::int32_t>(cap);
            path.rows = rows;
            // The forward curve's pillars' adjoints, one row each: the kernel
            // reads their count, so it does not depend on the curve (#560).
            if (rows > INT32_MAX)
                throw InvalidInput("GPU: the per-path adjoint's launch is too large");
            path.n_pillars = layout.n_pillars;
            if (layout.n_pillars > 0)
                path.pillar_adjoints = mem.alloc<double>(urows * static_cast<std::size_t>(layout.n_pillars));
            // Time-major rows for one grid; several assets' grids (#644) keep
            // the risks' order (the identity: the same sums, in a row's other
            // place).
            GridOrder order;
            if (layout.th_grid >= 0 && !req.model->grid.empty() &&
                static_cast<long>(path.grid0) + static_cast<long>(path.grid_nK) * path.grid_nT == n_params)
            {
                order.grid0 = path.grid0;
                order.nK = path.grid_nK;
                order.nT = path.grid_nT;
            }

            // The slices [c0, c1) of this card, their blocks [first, last).
            const uint64_t first = slice_begin(c0), last = slice_begin(c1);
            std::vector<FoldSlice> slices(static_cast<std::size_t>(c1 - c0));
            for (FoldSlice &f : slices)
            {
                f.s1.assign(np, 0.0);
                if (!rqmc)
                {
                    f.shift.assign(np, 0.0);
                    f.s1n.assign(np, 0.0);
                    f.s2.assign(np, 0.0);
                }
            }
            // the slice a block belongs to: blocks arrive in increasing order
            uint64_t slice = c0;
            // The slices' sums on the card (fold_slices), copied back once at
            // the end; the host keeps what does not depend on the parameter:
            // each batch's slice, units and whether it opens its slice.
            const std::size_t n_local = slices.size();
            double *d_shift = mem.alloc<double>(n_local * np), *d_s1 = mem.alloc<double>(n_local * np);
            double *d_s1n = mem.alloc<double>(n_local * np), *d_s2 = mem.alloc<double>(n_local * np);
            for (double *d : {d_shift, d_s1, d_s1n, d_s2})
                detail::check(cudaMemset(d, 0, n_local * np * sizeof(double)), "cudaMemset");
            auto *d_slice = mem.alloc<std::int32_t>(static_cast<std::size_t>(max_batches));
            double *d_n = mem.alloc<double>(static_cast<std::size_t>(max_batches));
            auto *d_first = mem.alloc<unsigned char>(static_cast<std::size_t>(max_batches));
            std::vector<std::int32_t> h_slice(static_cast<std::size_t>(max_batches));
            std::vector<double> h_n(static_cast<std::size_t>(max_batches));
            std::vector<unsigned char> h_first(static_cast<std::size_t>(max_batches));
            auto after = [&](uint64_t b0, uint64_t count)
            {
                const long n_batches = static_cast<long>(count) * LB::kWarpsPerBlock;
                const long n_warps = static_cast<long>(count) * static_cast<long>(unit_warps);
                fold_trails<<<static_cast<unsigned>((n_warps * n_segs * LB::kWarpSize + 255) / 256), 256>>>(
                    d_index, d_value, d_count, rows, static_cast<int>(cap), n_params, order, n_warps, seg_len, n_segs,
                    d_warp_rows, d_overflow);
                detail::check(cudaGetLastError(), "fold_trails launch");
                const long cells = n_batches * n_params;
                fold_batches<<<static_cast<unsigned>((cells + 255) / 256), 256>>>(
                    d_warp_rows, n_params, order, n_batches, static_cast<int>(unit_warps), n_warps, n_segs, d_rows);
                detail::check(cudaGetLastError(), "fold_batches launch");
                // batch 8 c + w is warp w of block c: the rows are already
                // batch-major per block, in block order -- the order the
                // host's fold walked them
                for (uint64_t c = 0; c < count; ++c)
                {
                    const uint64_t g = b0 + c;
                    while (g >= slice_begin(slice + 1))
                        ++slice;
                    FoldSlice &f = slices[static_cast<std::size_t>(slice - c0)];
                    for (int w = 0; w < LB::kWarpsPerBlock; ++w)
                    {
                        const std::size_t b = c * static_cast<std::size_t>(LB::kWarpsPerBlock) + static_cast<std::size_t>(w);
                        const long long nb = warp_units(g % bps, w, req.n_units);
                        h_slice[b] = static_cast<std::int32_t>(slice - c0);
                        h_n[b] = static_cast<double>(nb);
                        h_first[b] = 0;
                        if (nb == 0 || rqmc)
                            continue;
                        const double n = static_cast<double>(nb);
                        h_first[b] = f.batches == 0 ? 1 : 0;
                        f.total_units += n;
                        f.sum_n2 += n * n;
                        ++f.batches;
                    }
                }
                const auto nbatch = static_cast<std::size_t>(n_batches);
                detail::check(cudaMemcpyAsync(d_slice, h_slice.data(), nbatch * sizeof(std::int32_t),
                                              cudaMemcpyHostToDevice),
                              "cudaMemcpy");
                detail::check(cudaMemcpyAsync(d_n, h_n.data(), nbatch * sizeof(double), cudaMemcpyHostToDevice),
                              "cudaMemcpy");
                detail::check(cudaMemcpyAsync(d_first, h_first.data(), nbatch, cudaMemcpyHostToDevice), "cudaMemcpy");
                fold_slices<<<static_cast<unsigned>((np + 255) / 256), 256>>>(d_rows, n_params, n_batches, d_slice, d_n,
                                                                              d_first, rqmc, d_shift, d_s1, d_s1n, d_s2);
                detail::check(cudaGetLastError(), "fold_slices launch");
            };
            void *fn = compiled.on(req, device);
            uint64_t n_units = req.n_units, per_segment = bps, unit_width = width;
            const detail::LaunchUnits<double> launch = [&](uint64_t b, uint64_t count, double *d_samples)
            {
                // a unit past n_units writes no trail: its length must read 0
                detail::check(cudaMemsetAsync(d_count, 0, urows * sizeof(std::int32_t)), "cudaMemset");
                void *args[] = {&b, &per_segment, &n_units, &count, &path, &d_samples, &unit_width};
                jit::launch(fn, static_cast<unsigned>(count * width / LB::kThreadsPerBlock), LB::kThreadsPerBlock,
                            args);
            };
            const std::vector<WelfordAccumulator> price = detail::run_block_range_units<WelfordAccumulator, double>(
                device, first, last, bps, req.n_units, per_launch, launch, after, width);
            int overflow = 0;
            detail::check(cudaMemcpy(&overflow, d_overflow, sizeof(int), cudaMemcpyDeviceToHost), "cudaMemcpy");
            {
                // the slices' sums, once
                std::vector<double> h(n_local * np);
                const auto back = [&](double *d, auto member)
                {
                    detail::check(cudaMemcpy(h.data(), d, h.size() * sizeof(double), cudaMemcpyDeviceToHost),
                                  "cudaMemcpy");
                    for (std::size_t i = 0; i < n_local; ++i)
                    {
                        std::vector<double> &dst = slices[i].*member;
                        if (!dst.empty())
                            std::copy(h.begin() + static_cast<std::ptrdiff_t>(i * np),
                                      h.begin() + static_cast<std::ptrdiff_t>((i + 1) * np), dst.begin());
                    }
                };
                back(d_s1, &FoldSlice::s1);
                if (!rqmc)
                {
                    back(d_shift, &FoldSlice::shift);
                    back(d_s1n, &FoldSlice::s1n);
                    back(d_s2, &FoldSlice::s2);
                }
            }
            if (overflow)
                throw InvalidInput("GPU: a path's gradient trail passed the bound the script's IR gives (a bug: "
                                   "please report it)");
            for (uint64_t c = c0; c < c1; ++c)
                slices[static_cast<std::size_t>(c - c0)].price.assign(
                    price.begin() + static_cast<std::ptrdiff_t>(slice_begin(c) - first),
                    price.begin() + static_cast<std::ptrdiff_t>(slice_begin(c + 1) - first));
            return slices;
        };
        // n_cards of the devices (above), sharing whole slices
        const std::vector<FoldSlice> slices = detail::run_on_n_devices<FoldSlice>(devices, n_cards, n_slices, job);

        // The slices merge in their order -- the same sums whatever the
        // number of devices. Pseudo-random: batches of one warp (512 paths),
        // the risks' mean the total over the paths, their error the spread
        // of the batch means (ratio estimator: tail batches may be shorter),
        // each slice's sums re-centred on the first slice's shift (exact:
        // y' = y + d gives sum n y' = sum n y + d sum n, and so on).
        // RQMC: one sum per replicate, the error the replicates' spread.
        std::vector<double> shift(np, 0.0), s1(shift), s2(shift), s1n(shift);
        std::vector<double> rep_sum(static_cast<std::size_t>(reps) * np, 0.0);
        double total_units = 0.0, sum_n2 = 0.0;
        long long batches = 0;
        for (uint64_t c = 0; c < slices.size(); ++c)
        {
            const FoldSlice &f = slices[static_cast<std::size_t>(c)];
            if (rqmc)
            {
                double *r = &rep_sum[static_cast<std::size_t>(c / per_rep) * np];
                for (std::size_t p = 0; p < np; ++p)
                    r[p] += f.s1[p];
                continue;
            }
            if (f.batches == 0)
                continue;
            if (batches == 0)
                shift = f.shift;
            for (std::size_t p = 0; p < np; ++p)
            {
                const double d = f.shift[p] - shift[p];
                s1[p] += f.s1[p] + d * f.total_units;
                s2[p] += f.s2[p] + 2.0 * d * f.s1n[p] + d * d * f.sum_n2;
                s1n[p] += f.s1n[p] + d * f.sum_n2;
            }
            total_units += f.total_units;
            sum_n2 += f.sum_n2;
            batches += f.batches;
        }

        ScriptAdjointGpuResult res;
        res.gpus = static_cast<int>(n_cards);
        res.note = std::string(capped ? "adjoint kernel (capped at 128 registers), " : "adjoint kernel, ") +
                   compiled.note;
        res.risks.assign(np, 0.0);
        res.risk_std_errors.assign(np, 0.0);
        std::vector<WelfordAccumulator> block_price;
        for (const FoldSlice &f : slices)
            block_price.insert(block_price.end(), f.price.begin(), f.price.end());
        const std::vector<WelfordAccumulator> price = detail::merge_segments(block_price, reps, bps);
        if (rqmc)
        {
            for (const WelfordAccumulator &p : price)
            {
                res.price.add(p.mean); // replicate means: its std_error() is RQMC's
                res.replicate_prices.push_back(p.mean);
            }
            res.replicate_risks.resize(static_cast<std::size_t>(reps) * np);
            for (std::size_t i = 0; i < res.replicate_risks.size(); ++i)
                res.replicate_risks[i] = rep_sum[i] / static_cast<double>(req.n_units);
            for (std::size_t p = 0; p < np; ++p)
            {
                WelfordAccumulator acc;
                for (uint64_t b = 0; b < reps; ++b)
                    acc.add(rep_sum[static_cast<std::size_t>(b) * np + p] / static_cast<double>(req.n_units));
                res.risks[p] = acc.mean;
                res.risk_std_errors[p] = acc.std_error();
            }
            res.batches = static_cast<long long>(reps);
            return res;
        }
        res.price = price.front();
        res.batches = batches;
        for (std::size_t p = 0; p < np; ++p)
        {
            const double mu = total_units > 0.0 ? s1[p] / total_units : 0.0;
            res.risks[p] = shift[p] + mu;
            if (batches > 1)
            {
                const double b = static_cast<double>(batches);
                const double ss = s2[p] - 2.0 * mu * s1n[p] + mu * mu * sum_n2; // sum n^2 (ybar - mu)^2
                res.risk_std_errors[p] = std::sqrt(std::max(0.0, ss) * b / (b - 1.0)) / total_units;
            }
        }
        return res;
    }

} // namespace quantModeling::gpu
