#include "quantModeling/core/strided.hpp"
#include "quantModeling/gpu/exposure.hpp"
#include "quantModeling/risk/initial_margin_fit.hpp"
#include "quantModeling/scripting/exercise.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"
#include "quantModeling/utils/philox.hpp"

#include "logical_blocks.cuh"

#include <math_constants.h>
#include <thrust/execution_policy.h>
#include <thrust/sort.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>

// The exposure engine on the device (blueprint/wp/23-xva.md §14.11, lot X7).
// One thread per path: it simulates the Hull-White state on the grid, then
// values every trade of the program at every date with the functions of
// engines/xva/exposure_program.hpp -- the ones the host runs.
//
// The per-path rows a kernel keeps on the device (state, netted value and
// flow, collateral, discounted exposure) are stored date-major: date i of the
// path in row slot `local` sits at `i * rows + local`, `rows` being the
// launch's capacity. A warp's 32 consecutive paths then read and write one
// contiguous line per date (Strided, core/strided.hpp). Path-major rows made
// half of the kernel's memory sectors wasted and its warps stall on L1TEX for
// half their cycles (Nsight Compute, V100, 2026-11-10).

namespace quantModeling::gpu
{

    namespace
    {
        using L = mc::LogicalBlocks;

        /// A launch never takes more than this many logical blocks, whatever
        /// the memory: its threads all hold the device until it returns.
        constexpr uint64_t kMaxBlocksPerLaunch = 256;

        /// Device memory, given back on scope exit. Lives and dies on the
        /// host thread that selected its device.
        template <class T>
        class DeviceArray
        {
          public:
            DeviceArray() = default;
            explicit DeviceArray(std::size_t count) { allocate(count); }
            explicit DeviceArray(const std::vector<T> &host)
            {
                if (host.empty())
                    return;
                allocate(host.size());
                detail::check(cudaMemcpy(ptr_, host.data(), host.size() * sizeof(T), cudaMemcpyHostToDevice),
                              "cudaMemcpy");
            }
            ~DeviceArray()
            {
                if (ptr_ != nullptr)
                    cudaFree(ptr_);
            }
            DeviceArray(const DeviceArray &) = delete;
            DeviceArray &operator=(const DeviceArray &) = delete;

            T *get() const { return ptr_; }

          private:
            void allocate(std::size_t count)
            {
                if (count > 0)
                    detail::check(cudaMalloc(&ptr_, count * sizeof(T)), "cudaMalloc");
            }

            T *ptr_ = nullptr;
        };

        /// Pinned host memory mapped into every device's address space
        /// (portable): two cards without peer access exchange through it
        /// by DMA, queued on their streams (#753).
        template <class T>
        class MappedHostArray
        {
          public:
            explicit MappedHostArray(std::size_t count)
            {
                if (count > 0)
                    detail::check(cudaHostAlloc(reinterpret_cast<void **>(&ptr_), count * sizeof(T),
                                                cudaHostAllocMapped | cudaHostAllocPortable),
                                  "cudaHostAlloc");
            }
            ~MappedHostArray()
            {
                if (ptr_ != nullptr)
                    cudaFreeHost(ptr_);
            }
            MappedHostArray(const MappedHostArray &) = delete;
            MappedHostArray &operator=(const MappedHostArray &) = delete;

            /// The host address, which unified addressing lets kernels read.
            T *get() const { return ptr_; }

          private:
            T *ptr_ = nullptr;
        };

        /// The program's arrays on the device.
        struct DeviceProgram
        {
            explicit DeviceProgram(const xva::ExposureProgram &p)
                : trades(p.trades), dates(p.date_records), exps(p.exps), coupons(p.coupons),
                  accrued(p.accrued), paid(p.paid), option_dates(p.option_dates),
                  option_bonds(p.option_bonds), intervals(p.intervals), annuities(p.annuities),
                  annuity_exps(p.annuity_exps), entered(p.entered), exercises(p.exercises),
                  continuations(p.continuations), b_edge(p.buckets.edge), b_center(p.buckets.center),
                  b_scale(p.buckets.scale), b_beta(p.buckets.beta), b_degree(p.buckets.degree),
                  b_term_first(p.buckets.term_first), b_terms(p.buckets.terms), b_power(p.buckets.power),
                  n_trades(static_cast<int>(p.trades.size())), n_dates(static_cast<int>(p.dates))
            {
            }

            xva::ProgramView view() const
            {
                return {trades.get(),
                        dates.get(),
                        exps.get(),
                        coupons.get(),
                        accrued.get(),
                        paid.get(),
                        option_dates.get(),
                        option_bonds.get(),
                        intervals.get(),
                        n_trades,
                        n_dates,
                        annuities.get(),
                        annuity_exps.get(),
                        entered.get(),
                        exercises.get(),
                        continuations.get(),
                        {b_edge.get(), b_center.get(), b_scale.get(), b_degree.get(), b_term_first.get(),
                         b_terms.get(), b_power.get(), b_beta.get()}};
            }

            DeviceArray<xva::ProgramTrade> trades;
            DeviceArray<xva::ProgramDate> dates;
            DeviceArray<xva::ProgramExp> exps;
            DeviceArray<xva::ProgramCoupon> coupons;
            DeviceArray<xva::ProgramAccrued> accrued;
            DeviceArray<int> paid;
            DeviceArray<xva::ProgramOptionDate> option_dates;
            DeviceArray<xva::ProgramOptionBond> option_bonds;
            DeviceArray<xva::ProgramInterval> intervals;
            DeviceArray<xva::ProgramAnnuity> annuities;
            DeviceArray<xva::ProgramExp> annuity_exps;
            DeviceArray<xva::ProgramTrade> entered;
            DeviceArray<xva::ProgramExercise> exercises;
            DeviceArray<xva::ProgramContinuation> continuations;
            DeviceArray<Real> b_edge, b_center, b_scale, b_beta;
            DeviceArray<int> b_degree, b_term_first, b_terms, b_power;
            int n_trades, n_dates;
        };

        struct DynamicsView
        {
            const Real *decay, *drift, *sd, *weight_scale, *weight_G;
        };

        struct DeviceDynamics
        {
            explicit DeviceDynamics(const xva::StateDynamics &d)
                : decay(d.decay), drift(d.drift), sd(d.sd), weight_scale(d.weight_scale), weight_G(d.weight_G)
            {
            }

            DynamicsView view() const
            {
                return {decay.get(), drift.get(), sd.get(), weight_scale.get(), weight_G.get()};
            }

            DeviceArray<Real> decay, drift, sd, weight_scale, weight_G;
        };

        /// The state of path `path` at every date: the recursion of the CPU
        /// engine, on the same draws.
        __device__ inline void simulate_state(const DynamicsView &d, int n, uint64_t seed, uint64_t path,
                                              const Strided<Real> &x)
        {
            PhiloxGaussianSource gaussian(seed, path);
            Real s = 0.0;
            for (int i = 0; i < n; ++i)
            {
                s = d.decay[i] * s + d.drift[i] + d.sd[i] * gaussian.next();
                x[i] = s;
            }
        }

        /// The state is date-major scratch (`rows` slots a date). The output
        /// matrices are (trade, path of the launch, date), the host cube's
        /// order: each trade's block of `count` rows goes to the host in one
        /// copy.
        __global__ void cube_kernel(xva::ProgramView p, DynamicsView d, uint64_t seed, uint64_t first_path,
                                    uint32_t count, size_t rows, Real *state, Real *weight, Real *values,
                                    Real *cashflows)
        {
            const uint32_t local = blockIdx.x * blockDim.x + threadIdx.x;
            if (local >= count)
                return;
            const int n = p.n_dates;
            const Strided<Real> x{state + local, rows};
            simulate_state(d, n, seed, first_path + local, x);
            Real *w = weight + static_cast<size_t>(local) * n;
            for (int i = 0; i < n; ++i)
                w[i] = d.weight_scale[i] * exp(d.weight_G[i] * x[i]);
            for (int k = 0; k < p.n_trades; ++k)
            {
                const xva::ProgramTrade &trade = p.trades[k];
                const int exercised = xva::program_exercised(p, trade, x);
                const size_t row = (static_cast<size_t>(k) * count + local) * n;
                for (int i = 0; i < n; ++i)
                    values[row + i] = trade.quantity * xva::program_value(p, trade, i, x, exercised);
                if (cashflows != nullptr)
                    for (int i = 0; i < n; ++i)
                        cashflows[row + i] = trade.quantity * xva::program_cashflow(p, trade, i, x, exercised);
            }
        }

        /// SIMM of the trades taken together, received then posted `offset`
        /// doubles further (#281 step 4, lot G5; #824), from the
        /// states the cube's launch has just left on the device: a kernel of
        /// its own, so that a cube without it compiles and runs as before.
        __global__ void simm_kernel(xva::ProgramView p, xva::SimmMaturitiesView maturity, simm::MarginTable table,
                                    uint32_t count, size_t rows, Real *state, int *exercised, Real *margin,
                                    size_t offset)
        {
            const uint32_t local = blockIdx.x * blockDim.x + threadIdx.x;
            if (local >= count)
                return;
            const Strided<Real> x{state + local, rows};
            const Strided<int> once{exercised + local, rows};
            for (int k = 0; k < p.n_trades; ++k)
                once[k] = xva::program_exercised(p, p.trades[k], x);
            Real *out = margin + static_cast<size_t>(local) * p.n_dates;
            for (int i = 0; i < p.n_dates; ++i)
            {
                const xva::SimmTotals both =
                    xva::program_simm(p, maturity, table, i, x, [&](int k) { return once[k]; });
                out[i] = both.received;
                out[offset + i] = both.posted;
            }
        }

        struct NettingView
        {
            CollateralPlanView plan;
            const int *trades;
            int n_trades;
            bool collateralised;
            bool flows;
            const Real *im_received, *im_posted, *positive_weights, *negative_weights;
            /// Lot G1: the trades' values (and flows) kept per date, the 2K
            /// subsets' balances today, and which outputs are wanted.
            bool contributions;
            bool euler;
            const Real *subset_held_today;
            Real *trade_values; // K date-major blocks of n dates x rows, or null
            Real *trade_flows;  // the same for the flows, or null
            /// #281 step 3: the running costs' weights (each null for
            /// zeros), and whether their four sums are written.
            const Real *funding_positive_weights, *funding_negative_weights, *collateral_weights;
            bool running;
            /// #281 step 4: the dynamic initial margin, its per-date output
            /// (D IM, date-major like `discounted`) and the MVA's weights.
            bool dynamic_margin;
            InitialMarginView margin;
            Real *discounted_margin;
            const Real *margin_weights;
            /// The margin fitted on these paths (MarginFitRequest): the
            /// table holds m dates per subset, the netting set first, and
            /// `subset_margin_today` the margin each one holds today; and,
            /// null under SIMM, the coefficients of the path's influence on
            /// the fit (DynamicInitialMargin::influence_at()), which
            /// `linear_margin` gets added to D IM.
            const Real *subset_margin_today;
            const Real *noise_mean, *noise_variance, *noise_average, *noise_expected, *noise_on_today;
            Real noise_today_average;
            int noise_today_date;
            Real value_today;
            Real *linear_margin; ///< m dates, the MVA's sum, then D IM posted, m dates
            /// SIMM of each path and grid date, path-major, received then
            /// posted `simm_offset` further; null for the regression.
            const Real *simm;
            size_t simm_offset;
            /// #281 (end of G8): wrong-way risk. Per subset s (0 the netting
            /// set, 1 + s' subset s' of the contributions) and grid date i,
            /// the step's scale exp(c_i) Δt_i and top_i at [s * n + i]; or,
            /// with b = 0, the market survival of each grid date.
            bool wrong_way;
            Real wrong_way_b;
            const Real *wrong_way_scale, *wrong_way_top, *wrong_way_market;
            const Real *wrong_way_positive_weights, *wrong_way_negative_weights;
            /// #781: the Euler shares of the positive wrong-way sum, and per
            /// path, for the backward pass of the calibration's noise, each
            /// noisy sum's terms over the reporting dates (null without the
            /// noise) and its value (null with neither). Sum k: 0 and 1 the
            /// netting set's two, 2 + s subset s's positive one, 2 + 2K + j
            /// trade j's share; [(k m + r) share + slot] and [k share + slot].
            bool wrong_way_euler;
            Real *wrong_way_terms, *wrong_way_x;
            /// Scratch: the netting set's survival at each reporting date,
            /// for the Euler shares.
            Real *wrong_way_survival;
            /// #281 step 6: the SA-CCR capital, its per-date output (D EAD,
            /// date-major like `discounted`), the weights of its sum (null
            /// for zeros), which goes to `capital_sum`, and the options read
            /// on the path: trade, exercise date, and scratch for P there.
            bool capital;
            CapitalPathView capital_view;
            Real *discounted_ead;
            const Real *capital_weights;
            int capital_sum;
            /// #281 step 7: the second weighted positive sum (null for
            /// zeros), written to `unilateral_sum`.
            const Real *unilateral_weights;
            int unilateral_sum;
            const int *capital_option_trade, *capital_exercise_date;
            int capital_options;
            Real *capital_at_exercise;
        };

        /**
         * One grid step of a path's survival under λ = exp(a + b V), as
         * wrong_way_survival() takes it: q_i = q_{i-1} exp(-exp(c_i) Δt_i
         * exp(b V_i - top_i)), `e` = b V_i, `scale` = exp(c_i) Δt_i. The
         * products and the difference are kept apart (no FMA) so that the
         * calibration and the netting set's launch step the same way.
         */
        __device__ inline Real wrong_way_step(Real q, Real e, Real scale, Real top)
        {
            const Real tilt = exp(__dsub_rn(e, top));
            return __dmul_rn(q, exp(-__dmul_rn(scale, tilt)));
        }

        /// The survival of a path at grid date `to`, stepped on from `from`
        /// (q is the survival at from - 1), subset `s`'s value in `value`.
        __device__ inline Real wrong_way_survival_at(const NettingView &ns, int n, int s, const Strided<Real> &value,
                                                     int from, int to, Real q)
        {
            for (int i = from; i <= to; ++i)
                q = ns.wrong_way_market != nullptr
                        ? ns.wrong_way_market[i]
                        : wrong_way_step(q, __dmul_rn(ns.wrong_way_b, value[i]), ns.wrong_way_scale[s * n + i],
                                         ns.wrong_way_top[s * n + i]);
            return q;
        }

        /// The margin's view for subset s of NettingView::subset_margin_today.
        __device__ inline InitialMarginView subset_margin(const NettingView &ns, int s)
        {
            InitialMarginView v = ns.margin;
            const int at = s * ns.plan.reporting_dates;
            v.lagged += at;
            v.mean_first += at;
            v.mean_buckets += at;
            v.variance_first += at;
            v.variance_buckets += at;
            v.average_variance += at;
            v.today = ns.subset_margin_today[s];
            return v;
        }

        /// The clean move of the netting set over the margin period ending
        /// at date i: the change of its value and the flows in between.
        __device__ inline Real clean_move(const Strided<Real> &value, const Strided<Real> &flow, int lagged, int i,
                                          Real value_today)
        {
            Real m = value[i] - (lagged < 0 ? value_today : value[lagged]);
            for (int f = lagged < 0 ? 0 : lagged + 1; f <= i; ++f)
                m += flow[f];
            return m;
        }

        /// The path's influence on E[D IM] at reporting date r, unscaled:
        /// DynamicInitialMargin::influence_at() over its scaling. `today` is
        /// the path's influence on the logarithm of today's margin.
        __device__ inline Real margin_influence(const NettingView &ns, int r, Real v, Real move, Real today)
        {
            Real c = ns.noise_on_today[r] * ns.noise_expected[r] * today;
            if (ns.margin.lagged[r] < 0)
                return c;
            const Real e = move - bucketed_value(ns.margin, ns.margin.mean_first[r], ns.margin.mean_buckets[r], v);
            const Real variance =
                bucketed_value(ns.margin, ns.margin.variance_first[r], ns.margin.variance_buckets[r], v);
            const Real average = ns.margin.average_variance[r];
            if (average > 0.0)
                c += ns.noise_average[r] * (e * e - average);
            int b = ns.margin.mean_first[r];
            const int last = b + ns.margin.mean_buckets[r] - 1;
            while (b < last && !(v < ns.margin.edge[b]))
                ++b;
            const Real z = (v - ns.margin.center[b]) / ns.margin.scale[b];
            Real x = 1.0;
            for (int k = 0; k < ns.margin.terms[b]; ++k)
            {
                const int at = ns.margin.term_first[b] + k;
                c += x * (ns.noise_mean[at] * e + ns.noise_variance[at] * (e * e - variance));
                x *= z;
            }
            return c;
        }

        /// The states of a launch, for simm_kernel.
        __global__ void state_kernel(DynamicsView d, int n, uint64_t seed, uint64_t first_path, uint32_t count,
                                     size_t rows, Real *state)
        {
            const uint32_t local = blockIdx.x * blockDim.x + threadIdx.x;
            if (local < count)
                simulate_state(d, n, seed, first_path + local, Strided<Real>{state + local, rows});
        }

        /// The mean of max(v, 0) over period r, `last` the value at the date
        /// before (period_mean(), risk/xva.hpp: the first period has its end
        /// alone).
        __device__ inline Real positive_over_period(int r, Real last, Real v)
        {
            return r == 0 ? fmax(v, 0.0) : 0.5 * (fmax(last, 0.0) + fmax(v, 0.0));
        }

        /// Scratch: four date-major blocks of n dates x `rows` slots (state,
        /// netted value, netted flow, collateral balance), then, with lot G1,
        /// one of m reporting dates (the discount weight). Out: the
        /// discounted collateralised value, date-major over the reporting
        /// dates, and the path's sums, sum-major (`rows` slots a sum).
        /// dist_value / dist_weight (or null): each path's undiscounted
        /// value and discount weight, date-major with `dist_rows` slots a
        /// reporting date, path `dist_first + local` of the device's share.
        __global__ void netting_kernel(xva::ProgramView p, DynamicsView d, NettingView ns, uint64_t seed,
                                       uint64_t first_path, uint32_t count, size_t rows, Real *scratch,
                                       Real *discounted, Real *weighted, Real *dist_value, Real *dist_weight,
                                       size_t dist_rows, size_t dist_first)
        {
            const uint32_t local = blockIdx.x * blockDim.x + threadIdx.x;
            if (local >= count)
                return;
            const int n = p.n_dates;
            const size_t block = static_cast<size_t>(n) * rows;
            const Strided<Real> x{scratch + local, rows}, value{x.base + block, rows}, flow{value.base + block, rows},
                held{flow.base + block, rows}, weight{held.base + block, rows};
            const bool per_trade = ns.trade_values != nullptr;
            const auto trade_row = [&](Real *base, int j) { return Strided<Real>{base + j * block + local, rows}; };
            simulate_state(d, n, seed, first_path + local, x);
            for (int i = 0; i < n; ++i)
            {
                value[i] = 0.0;
                flow[i] = 0.0;
            }
            // Close-out netting: the values add up before the positive part;
            // payment netting: the flows of a date settle for their sum.
            // __dadd_rn keeps the product apart from the sum (no FMA), so the
            // value kept for a trade is the one the netting set added.
            for (int j = 0; j < ns.n_trades; ++j)
            {
                const xva::ProgramTrade &trade = p.trades[ns.trades[j]];
                const int exercised = xva::program_exercised(p, trade, x);
                for (int i = 0; i < n; ++i)
                {
                    const Real v = trade.quantity * xva::program_value(p, trade, i, x, exercised);
                    value[i] = __dadd_rn(value[i], v);
                    if (per_trade)
                        trade_row(ns.trade_values, j)[i] = v;
                }
                if (ns.flows)
                    for (int i = 0; i < n; ++i)
                    {
                        const Real f = trade.quantity * xva::program_cashflow(p, trade, i, x, exercised);
                        flow[i] = __dadd_rn(flow[i], f);
                        if (ns.trade_flows != nullptr)
                            trade_row(ns.trade_flows, j)[i] = f;
                    }
            }
            if (ns.collateralised)
                collateral_balances(ns.plan, value, held, ns.plan.held_today);

            const int m = ns.plan.reporting_dates;
            const Strided<Real> out{discounted + local, rows}, sums{weighted + local, rows};
            Real positive = 0.0, negative = 0.0, unilateral = 0.0;
            // The running costs: funding on U (after variation margin,
            // before initial margin), collateral on C.
            Real borrowed = 0.0, lent = 0.0, collateral = 0.0, margin_cost = 0.0, linear_cost = 0.0;
            // Not noise_mean: a horizon within the margin period has no bucket,
            // but its margin today is estimated all the same.
            const bool influenced = ns.linear_margin != nullptr && ns.noise_on_today != nullptr;
            const Strided<Real> linear_out{ns.linear_margin + local, rows};
            Real influence_today = 0.0;
            if (influenced && ns.noise_today_date >= 0 && ns.noise_today_average > 0.0)
            {
                const Real move = clean_move(value, flow, -1, ns.noise_today_date, ns.value_today);
                influence_today = 0.5 * (move * move - ns.noise_today_average) / ns.noise_today_average;
            }
            // Wrong-way risk: the path's survival, stepped date by date.
            // Its exposures are means over the period (period_mean(),
            // risk/xva.hpp): `last` is the value at the date before.
            Real ww_positive = 0.0, ww_negative = 0.0, ww_before = 1.0, last = 0.0;
            int ww_next = 0;
            const Strided<Real> margin_out{ns.discounted_margin + local, rows};
            // SA-CCR: P of each option on its exercise date, read at every
            // later date.
            Real capital = 0.0;
            const Strided<Real> ead_out{ns.discounted_ead + local, rows},
                at_exercise{ns.capital_at_exercise + local, rows};
            if (ns.capital)
                for (int o = 0; o < ns.capital_options; ++o)
                    if (ns.capital_exercise_date[o] >= 0)
                        at_exercise[o] = xva::program_underlying_price(p, p.trades[ns.capital_option_trade[o]],
                                                                       ns.capital_exercise_date[o], x);
            for (int r = 0; r < m; ++r)
            {
                const int i = ns.plan.reporting[r];
                const Real variation = ns.collateralised
                                           ? collateralised_value(ns.plan, r, value, flow, held, ns.plan.held_today)
                                           : value[i];
                Real exposure = variation;
                const Real w = d.weight_scale[i] * exp(d.weight_G[i] * x[i]);
                Real margin_held = 0.0;
                if (ns.dynamic_margin)
                {
                    // Received and posted, from the value when the last
                    // call was honoured.
                    const int lagged = ns.margin.lagged[r];
                    InitialMarginAmounts im;
                    if (ns.simm == nullptr)
                        im = initial_margins_at(ns.margin, r, lagged < 0 ? 0.0 : value[lagged]);
                    else if (lagged < 0)
                        im = {ns.margin.today, ns.margin.today_posted};
                    else
                    {
                        const Real *simm = ns.simm + static_cast<size_t>(local) * n + lagged;
                        im = {simm[0], simm[ns.simm_offset]};
                    }
                    exposure = net_of_initial_margin(exposure, im.received, im.posted);
                    margin_held = im.received;
                    margin_out[r] = w * im.received;
                    if (ns.margin_weights != nullptr)
                        margin_cost += ns.margin_weights[r] * (w * im.posted);
                    if (ns.linear_margin != nullptr)
                    {
                        const Real influence =
                            influenced ? margin_influence(ns, r, lagged < 0 ? 0.0 : value[lagged],
                                                          clean_move(value, flow, lagged, i, ns.value_today),
                                                          influence_today)
                                       : 0.0;
                        linear_out[r] = w * im.received + ns.margin.scaling * influence;
                        linear_out[m + 1 + r] = w * im.posted;
                        if (ns.margin_weights != nullptr)
                            linear_cost +=
                                ns.margin_weights[r] * (w * im.posted + ns.margin.scaling_posted * influence);
                    }
                }
                else if (ns.im_received != nullptr || ns.im_posted != nullptr)
                    exposure = net_of_initial_margin(exposure, ns.im_received != nullptr ? ns.im_received[r] : 0.0,
                                                     ns.im_posted != nullptr ? ns.im_posted[r] : 0.0);
                if (ns.capital)
                {
                    const Real ead =
                        w * capital_path_ead(ns.capital_view, r, variation, margin_held,
                                             [&](const CapitalPathOption &o)
                                             {
                                                 return o.mode == CapitalPathOption::Exercised
                                                            ? at_exercise[o.option]
                                                            : xva::program_underlying_price(
                                                                  p, p.trades[ns.capital_option_trade[o.option]], i, x);
                                             });
                    ead_out[r] = ead;
                    if (ns.capital_weights != nullptr)
                        capital += ns.capital_weights[r] * ead;
                }
                if (ns.running)
                {
                    const Real u = w * variation;
                    if (ns.funding_positive_weights != nullptr && u > 0.0)
                        borrowed += ns.funding_positive_weights[r] * u;
                    if (ns.funding_negative_weights != nullptr && u < 0.0)
                        lent += ns.funding_negative_weights[r] * u;
                    if (ns.collateral_weights != nullptr && ns.collateralised)
                        collateral += ns.collateral_weights[r] * (w * collateral_held(ns.plan, r, held, ns.plan.held_today));
                }
                if (per_trade)
                    weight[r] = w;
                const Real v = w * exposure;
                out[r] = v;
                if (dist_value != nullptr)
                {
                    const size_t at = static_cast<size_t>(r) * dist_rows + dist_first + local;
                    dist_value[at] = exposure;
                    dist_weight[at] = w;
                }
                if (ns.positive_weights != nullptr && v > 0.0)
                    positive += ns.positive_weights[r] * v;
                if (ns.unilateral_weights != nullptr && v > 0.0)
                    unilateral += ns.unilateral_weights[r] * v;
                if (ns.negative_weights != nullptr && v < 0.0)
                    negative += ns.negative_weights[r] * v;
                if (ns.wrong_way)
                {
                    const Real now = wrong_way_survival_at(ns, n, 0, value, ww_next, i, ww_before);
                    ww_next = i + 1;
                    const Real above = positive_over_period(r, last, v), below = -positive_over_period(r, -last, -v);
                    last = v;
                    if (ns.wrong_way_positive_weights != nullptr)
                        ww_positive += ns.wrong_way_positive_weights[r] * above * (ww_before - now);
                    if (ns.wrong_way_negative_weights != nullptr)
                        ww_negative += ns.wrong_way_negative_weights[r] * below * ww_before;
                    if (ns.wrong_way_terms != nullptr)
                    {
                        // The terms the backward pass differentiates, as
                        // wrong_way_noise() on the host takes them.
                        const Real alpha = ns.wrong_way_positive_weights != nullptr ? ns.wrong_way_positive_weights[r] : 0.0;
                        const Real beta = ns.wrong_way_negative_weights != nullptr ? ns.wrong_way_negative_weights[r] : 0.0;
                        ns.wrong_way_terms[static_cast<size_t>(r) * dist_rows + dist_first + local] =
                            __dmul_rn(alpha, above);
                        ns.wrong_way_terms[static_cast<size_t>(m + r) * dist_rows + dist_first + local] =
                            __dmul_rn(beta, below);
                    }
                    if (ns.wrong_way_euler)
                        ns.wrong_way_survival[static_cast<size_t>(r) * rows + local] = now;
                    ww_before = now;
                }
            }
            sums[0] = positive;
            sums[1] = negative;
            if (ns.capital)
                sums[ns.capital_sum] = capital;
            if (ns.unilateral_weights != nullptr)
                sums[ns.unilateral_sum] = unilateral;
            // The wrong-way sums go after every other one: the netting
            // set's pair, then each subset's.
            const int ww_at = 2 + (ns.contributions ? 4 * ns.n_trades : 0) + (ns.euler ? ns.n_trades : 0) +
                              (ns.running ? 4 : 0) + (ns.dynamic_margin ? 1 : 0);
            if (ns.wrong_way)
            {
                sums[ww_at] = ww_positive;
                sums[ww_at + 1] = ww_negative;
                if (ns.wrong_way_x != nullptr)
                {
                    ns.wrong_way_x[dist_first + local] = ww_positive;
                    ns.wrong_way_x[dist_rows + dist_first + local] = ww_negative;
                }
            }
            if (ns.running)
            {
                // After the subsets' and the Euler shares' sums.
                const int at = 2 + (ns.contributions ? 4 * ns.n_trades : 0) + (ns.euler ? ns.n_trades : 0);
                sums[at] = borrowed;
                sums[at + 1] = lent;
                sums[at + 2] = borrowed + lent;
                sums[at + 3] = collateral;
            }
            if (ns.dynamic_margin)
            {
                sums[2 + (ns.contributions ? 4 * ns.n_trades : 0) + (ns.euler ? ns.n_trades : 0) + (ns.running ? 4 : 0)] =
                    margin_cost;
                // After every reporting date's.
                if (ns.linear_margin != nullptr)
                    linear_out[m] = linear_cost;
            }

            if (ns.euler)
            {
                // Each trade's share of the positive sum, on the dates where
                // the netting set's value is positive (no collateral here),
                // while `value` still holds the netting set.
                const int at = 2 + (ns.contributions ? 4 * ns.n_trades : 0);
                for (int j = 0; j < ns.n_trades; ++j)
                {
                    const Strided<Real> v = trade_row(ns.trade_values, j);
                    Real share = 0.0;
                    if (ns.positive_weights != nullptr)
                        for (int r = 0; r < m; ++r)
                        {
                            const int i = ns.plan.reporting[r];
                            if (value[i] > 0.0)
                                share += ns.positive_weights[r] * (weight[r] * v[i]);
                        }
                    sums[at + j] = share;
                }
            }

            if (ns.wrong_way_euler)
            {
                // #781: each trade's share of the positive wrong-way sum, on
                // the dates where the netting set's value is positive, its
                // survival held: the shares add up to that sum.
                const int K = ns.n_trades;
                for (int j = 0; j < K; ++j)
                {
                    const Strided<Real> v = trade_row(ns.trade_values, j);
                    const size_t k = static_cast<size_t>(2 + 2 * K + j);
                    Real share = 0.0, before = 1.0, last_held = 0.0;
                    for (int r = 0; r < m; ++r)
                    {
                        const int i = ns.plan.reporting[r];
                        const Real now = ns.wrong_way_survival[static_cast<size_t>(r) * rows + local];
                        const Real share_held = value[i] > 0.0 ? __dmul_rn(weight[r], v[i]) : 0.0;
                        const Real mean = r == 0 ? share_held : 0.5 * (last_held + share_held);
                        last_held = share_held;
                        const Real on_default =
                            ns.wrong_way_positive_weights != nullptr ? __dmul_rn(ns.wrong_way_positive_weights[r], mean) : 0.0;
                        share += on_default * (before - now);
                        if (ns.wrong_way_terms != nullptr)
                            ns.wrong_way_terms[(k * m + r) * dist_rows + dist_first + local] = on_default;
                        before = now;
                    }
                    ns.wrong_way_x[k * dist_rows + dist_first + local] = share;
                }
            }

            if (ns.contributions)
            {
                // Subset 2j is trade j alone, 2j + 1 the others, netted in
                // the order of the netting set from the values kept above;
                // only the balance after today's call differs between them.
                // Lot G1, 2026-11-17, 10 trades under a CSA, 198 dates,
                // 50 000 paths: 0.093 s on one V100 (0.052 s on two) against
                // 4.23 s for the cube and xva_report() on 16 host threads.
                const int K = ns.n_trades;
                for (int s = 0; s < 2 * K; ++s)
                {
                    const int j = s / 2;
                    const bool alone = s % 2 == 0;
                    for (int i = 0; i < n; ++i)
                    {
                        value[i] = 0.0;
                        flow[i] = 0.0;
                    }
                    for (int k = 0; k < K; ++k)
                    {
                        if ((k == j) != alone)
                            continue;
                        const Strided<Real> v = trade_row(ns.trade_values, k);
                        for (int i = 0; i < n; ++i)
                            value[i] = __dadd_rn(value[i], v[i]);
                        if (ns.trade_flows != nullptr)
                        {
                            const Strided<Real> f = trade_row(ns.trade_flows, k);
                            for (int i = 0; i < n; ++i)
                                flow[i] = __dadd_rn(flow[i], f[i]);
                        }
                    }
                    const Real held_today = ns.collateralised ? ns.subset_held_today[s] : 0.0;
                    if (ns.collateralised)
                        collateral_balances(ns.plan, value, held, held_today);
                    // Its own margin: received, the side its CVA reads.
                    const InitialMarginView own_margin =
                        ns.subset_margin_today != nullptr ? subset_margin(ns, 1 + s) : ns.margin;
                    Real pos = 0.0, neg = 0.0, ww_pos = 0.0, ww_neg = 0.0, before = 1.0, last_v = 0.0;
                    int next = 0;
                    for (int r = 0; r < m; ++r)
                    {
                        const int i = ns.plan.reporting[r];
                        Real exposure = ns.collateralised
                                            ? collateralised_value(ns.plan, r, value, flow, held, held_today)
                                            : value[i];
                        if (ns.subset_margin_today != nullptr)
                        {
                            const int lagged = own_margin.lagged[r];
                            const Real im =
                                initial_margins_at(own_margin, r, lagged < 0 ? 0.0 : value[lagged]).received;
                            exposure = net_of_initial_margin(exposure, im, im);
                        }
                        const Real v = weight[r] * exposure;
                        if (ns.positive_weights != nullptr && v > 0.0)
                            pos += ns.positive_weights[r] * v;
                        if (ns.negative_weights != nullptr && v < 0.0)
                            neg += ns.negative_weights[r] * v;
                        if (ns.wrong_way)
                        {
                            // The subset's own hazard, on its own value.
                            const Real now = wrong_way_survival_at(ns, n, 1 + s, value, next, i, before);
                            next = i + 1;
                            const Real above = positive_over_period(r, last_v, v),
                                       below = -positive_over_period(r, -last_v, -v);
                            last_v = v;
                            if (ns.wrong_way_positive_weights != nullptr)
                                ww_pos += ns.wrong_way_positive_weights[r] * above * (before - now);
                            if (ns.wrong_way_negative_weights != nullptr)
                                ww_neg += ns.wrong_way_negative_weights[r] * below * before;
                            if (ns.wrong_way_terms != nullptr)
                                ns.wrong_way_terms[(static_cast<size_t>(2 + s) * m + r) * dist_rows + dist_first + local] =
                                    __dmul_rn(ns.wrong_way_positive_weights != nullptr ? ns.wrong_way_positive_weights[r]
                                                                                       : 0.0,
                                              above);
                            before = now;
                        }
                    }
                    if (ns.wrong_way_x != nullptr)
                        ns.wrong_way_x[static_cast<size_t>(2 + s) * dist_rows + dist_first + local] = ww_pos;
                    // Trade j alone; or the incremental sums, path by path.
                    sums[2 + 2 * s] = alone ? pos : positive - pos;
                    sums[2 + 2 * s + 1] = alone ? neg : negative - neg;
                    if (ns.wrong_way)
                    {
                        sums[ww_at + 2 + 2 * s] = alone ? ww_pos : ww_positive - ww_pos;
                        sums[ww_at + 2 + 2 * s + 1] = alone ? ww_neg : ww_negative - ww_neg;
                    }
                }
            }
        }

        /// What the reduction adds for path u of a launch: its value at
        /// reporting date `segment`; past the last date, the path's sums --
        /// two by two (the netting set's, then each subset's), then one by
        /// one (Euler), then the funding sums three at a time and the
        /// collateral's alone.
        struct ReduceUnit
        {
            const Real *discounted; // date-major, `rows` slots a reporting date
            const Real *weighted;   // sum-major, `rows` slots a sum
            uint64_t m;
            uint64_t rows;
            uint64_t pairs;  // 1 + the subsets
            uint64_t shares; // the Euler shares
            bool running;    // the funding and collateral sums
            const Real *margin; // D IM, date-major like `discounted`, or null
            /// Or null: the same with the path's influence on the fit, the
            /// MVA's sum with it, then D IM posted.
            const Real *linear;
            uint64_t ww_pairs;  // the wrong-way sums' pairs
            const Real *ead;    // D EAD, date-major like `discounted`, or null
            const Real *unilateral; // the second positive sum per path, or null

            __device__ ExposureSample operator()(uint64_t segment, uint64_t u) const
            {
                if (segment < m)
                {
                    const Real v = discounted[segment * rows + u];
                    return {v > 0.0 ? v : 0.0, v < 0.0 ? v : 0.0, v};
                }
                uint64_t q = segment - m;
                if (q < pairs)
                    return {weighted[2 * q * rows + u], weighted[(2 * q + 1) * rows + u],
                            q == 0 && unilateral != nullptr ? unilateral[u] : 0.0};
                q -= pairs;
                if (q < shares)
                    return {weighted[(2 * pairs + q) * rows + u], 0.0, 0.0};
                q -= shares;
                uint64_t at = 2 * pairs + shares;
                if (running)
                {
                    if (q == 0)
                        return {weighted[at * rows + u], weighted[(at + 1) * rows + u], weighted[(at + 2) * rows + u]};
                    if (q == 1)
                        return {weighted[(at + 3) * rows + u], 0.0, 0.0};
                    q -= 2;
                    at += 4;
                }
                if (margin != nullptr)
                {
                    // The margin: D IM per reporting date, then the MVA's sum.
                    if (q < m)
                        return {margin[q * rows + u], linear != nullptr ? linear[q * rows + u] : 0.0,
                                linear != nullptr ? linear[(m + 1 + q) * rows + u] : 0.0};
                    if (q == m)
                        return {weighted[at * rows + u], linear != nullptr ? linear[m * rows + u] : 0.0, 0.0};
                    q -= m + 1;
                    at += 1;
                }
                // The SA-CCR EAD per reporting date, last.
                if (q >= ww_pairs)
                    return {ead[(q - ww_pairs) * rows + u], 0.0, 0.0};
                // The wrong-way pairs: the netting set's, then each subset's.
                return {weighted[(at + 2 * q) * rows + u], weighted[(at + 2 * q + 1) * rows + u], 0.0};
            }
        };

        /// Consecutive paths of one batch inside one logical block.
        struct BatchPiece
        {
            uint64_t first;
            uint32_t count;
            uint32_t batch;
        };

        /// The batches cut at the logical blocks' boundaries, in path order:
        /// a piece always runs in one launch, whatever the launches.
        std::vector<BatchPiece> batch_pieces(uint64_t paths, uint64_t batches)
        {
            std::vector<BatchPiece> pieces;
            if (batches == 0)
                return pieces;
            const uint64_t size = paths / batches;
            uint64_t at = 0;
            for (uint64_t b = 0; b < batches; ++b)
            {
                const uint64_t end = b + 1 < batches ? (b + 1) * size : paths;
                while (at < end)
                {
                    const uint64_t stop = std::min(end, (at / L::kUnitsPerBlock + 1) * L::kUnitsPerBlock);
                    pieces.push_back({at, static_cast<uint32_t>(stop - at), static_cast<uint32_t>(b)});
                    at = stop;
                }
            }
            return pieces;
        }

        /// CUDA block (q, piece): Σ over the piece's paths of max(discounted
        /// value, 0) at reporting date q < m, or of the paths' `extra` sum at
        /// q = m. A fixed tree inside a piece: the same bits in any launch.
        __global__ void __launch_bounds__(L::kThreadsPerBlock)
            batch_sum_kernel(const Real *discounted, size_t rows, uint32_t m, const Real *extra,
                             const BatchPiece *pieces, uint32_t n_pieces, uint64_t first_path, Real *out)
        {
            const uint32_t q = blockIdx.x / n_pieces;
            const BatchPiece piece = pieces[blockIdx.x % n_pieces];
            const Real *values = (q < m ? discounted + static_cast<size_t>(q) * rows : extra) + (piece.first - first_path);
            Real sum = 0.0;
            for (uint32_t u = threadIdx.x; u < piece.count; u += L::kThreadsPerBlock)
                sum += q < m ? fmax(values[u], 0.0) : values[u];
            __shared__ Real tree[L::kThreadsPerBlock];
            tree[threadIdx.x] = sum;
            __syncthreads();
            for (unsigned half = L::kThreadsPerBlock / 2; half > 0; half /= 2)
            {
                if (threadIdx.x < half)
                    tree[threadIdx.x] += tree[threadIdx.x + half];
                __syncthreads();
            }
            if (threadIdx.x == 0)
                out[blockIdx.x] = tree[0];
        }

        void require(const ExposureGpuRequest &req)
        {
            if (req.program == nullptr || req.dynamics == nullptr)
                throw InvalidInput("exposure on GPU: no program or no dynamics");
            const std::size_t n = req.program->dates;
            const xva::StateDynamics &d = *req.dynamics;
            if (n == 0 || req.program->trades.empty() || req.paths == 0)
                throw InvalidInput("exposure on GPU: the simulation is empty");
            if (d.decay.size() != n || d.drift.size() != n || d.sd.size() != n || d.weight_scale.size() != n ||
                d.weight_G.size() != n)
                throw InvalidInput("exposure on GPU: the dynamics are not on the program's grid");
        }

        /// How many logical blocks one launch takes on `device`, from what is
        /// free there now: at most half (the assistant's LLM shares the card).
        uint64_t blocks_per_launch(int device, std::size_t bytes_per_path, uint64_t wanted, uint64_t cap)
        {
            const std::size_t per_block = bytes_per_path * L::kUnitsPerBlock;
            const std::size_t budget = free_memory(device) / 2;
            uint64_t blocks = budget / per_block;
            if (blocks == 0)
                throw GpuUnavailable("exposure on GPU: " + std::to_string(L::kUnitsPerBlock) + " paths need " + std::to_string(per_block >> 20) +
                                     " MiB on the device and half of what is free is " +
                                     std::to_string(budget >> 20) + " MiB; fewer trades or dates, or the CPU");
            blocks = std::min(blocks, kMaxBlocksPerLaunch);
            if (cap > 0)
                blocks = std::min(blocks, cap);
            return std::min(blocks, wanted);
        }

        /// Device k runs the k-th contiguous range of logical blocks on its
        /// own host thread: job(device, first, last). Unlike
        /// detail::run_on_devices a card joins from its first block on -- a
        /// path here is thousands of exponentials, not one.
        template <class Job>
        int share_blocks(const std::vector<int> &devices, uint64_t n_blocks, const Job &share)
        {
            // Thrust allocates its own scratch and reports a full card its own
            // way: the caller answers off the cube, as for our allocations.
            const auto job = [&share](int device, uint64_t first, uint64_t last)
            {
                try
                {
                    share(device, first, last);
                }
                catch (const std::bad_alloc &e)
                {
                    throw GpuUnavailable(std::string("exposure on GPU: out of memory: ") + e.what());
                }
            };
            const std::vector<int> devs = devices.empty() ? std::vector<int>{0} : devices;
            const std::size_t used = static_cast<std::size_t>(std::min<uint64_t>(devs.size(), n_blocks));
            if (used <= 1)
            {
                job(devs.front(), uint64_t{0}, n_blocks);
                return 1;
            }
            std::vector<std::exception_ptr> errors(used);
            std::vector<std::thread> threads;
            for (std::size_t k = 0; k < used; ++k)
            {
                const uint64_t first = n_blocks * k / used, last = n_blocks * (k + 1) / used;
                threads.emplace_back(
                    [&, k, first, last]()
                    {
                        try
                        {
                            job(devs[k], first, last);
                        }
                        catch (...)
                        {
                            errors[k] = std::current_exception();
                        }
                    });
            }
            for (std::thread &t : threads)
                t.join();
            for (const std::exception_ptr &e : errors)
                if (e)
                    std::rethrow_exception(e);
            return static_cast<int>(used);
        }

        unsigned grid_of(uint64_t count)
        {
            return static_cast<unsigned>((count + L::kThreadsPerBlock - 1) / L::kThreadsPerBlock);
        }

        // ── The regression margin fitted on the run's own paths (#281) ─────
        //
        // DynamicInitialMargin::fit() on the device, for the netting set
        // (subset 0) and each of the 2K subsets (1 + s) at once. A
        // regression on buckets of equal size reads all the paths of a date,
        // so the cards share the dates, not the paths: each draws every path
        // and fits its own dates, and the result does not depend on how
        // many they are. The sums over the paths are taken here, by fixed
        // trees; the systems they lead to, 3 x 3 by default, are solved on
        // the host (risk/initial_margin_fit.hpp).

        constexpr unsigned kFitThreads = 128;

        /// Per trade and date r of the chunk, on every path: the value at
        /// the lagged date and the move over the margin period, flows
        /// included; and the discount weight of the date. Matrices of
        /// [trade][date][path], N paths a row.
        __global__ void margin_value_kernel(xva::ProgramView p, DynamicsView d, const int *trades, int n_trades,
                                            const Real *today, const int *date, const int *lagged, int dates,
                                            uint64_t seed, uint64_t first_path, uint32_t count, size_t rows,
                                            size_t N, Real *state, Real *lag_value, Real *move, Real *weight)
        {
            const uint32_t local = blockIdx.x * blockDim.x + threadIdx.x;
            if (local >= count)
                return;
            const Strided<Real> x{state + local, rows};
            const size_t path = static_cast<size_t>(first_path) + local;
            simulate_state(d, p.n_dates, seed, first_path + local, x);
            for (int r = 0; r < dates; ++r)
                weight[r * N + path] = d.weight_scale[date[r]] * exp(d.weight_G[date[r]] * x[date[r]]);
            for (int j = 0; j < n_trades; ++j)
            {
                const xva::ProgramTrade &trade = p.trades[trades[j]];
                const int exercised = xva::program_exercised(p, trade, x);
                for (int r = 0; r < dates; ++r)
                {
                    const int i = date[r], l = lagged[r];
                    const Real then =
                        l < 0 ? today[j] : trade.quantity * xva::program_value(p, trade, l, x, exercised);
                    Real m = trade.quantity * xva::program_value(p, trade, i, x, exercised) - then;
                    for (int f = l < 0 ? 0 : l + 1; f <= i; ++f)
                        m += trade.quantity * xva::program_cashflow(p, trade, f, x, exercised);
                    const size_t at = (static_cast<size_t>(j) * dates + r) * N + path;
                    lag_value[at] = then;
                    move[at] = m;
                }
            }
        }

        /// The subset's value at the lagged date and its move, path by path:
        /// every trade (only < 0 and without < 0), trade `only` alone, or all
        /// but `without`.
        __global__ void margin_subset_kernel(const Real *lag_value, const Real *move, int n_trades, int only,
                                             int without, size_t cells, Real *v, Real *m, uint32_t *index)
        {
            const size_t c = static_cast<size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (c >= cells)
                return;
            Real value = 0.0, moved = 0.0;
            for (int j = 0; j < n_trades; ++j)
                if ((only < 0 || j == only) && j != without)
                {
                    value += lag_value[j * cells + c];
                    moved += move[j * cells + c];
                }
            v[c] = value;
            m[c] = moved;
            index[c] = static_cast<uint32_t>(c);
        }

        __global__ void margin_date_key_kernel(const uint32_t *index, size_t cells, uint32_t N, uint16_t *key)
        {
            const size_t c = static_cast<size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (c < cells)
                key[c] = static_cast<uint16_t>(index[c] / N);
        }

        __global__ void margin_gather_kernel(const uint32_t *index, size_t cells, const Real *v, const Real *m,
                                             Real *sorted_v, Real *sorted_m)
        {
            const size_t c = static_cast<size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (c >= cells)
                return;
            sorted_v[c] = v[index[c]];
            sorted_m[c] = m[index[c]];
        }

        /// The threads' values added by a fixed tree; every thread gets the sum.
        __device__ inline Real tree_sum(Real *tree, Real x)
        {
            tree[threadIdx.x] = x;
            __syncthreads();
            for (unsigned half = kFitThreads / 2; half > 0; half /= 2)
            {
                if (threadIdx.x < half)
                    tree[threadIdx.x] += tree[threadIdx.x + half];
                __syncthreads();
            }
            const Real sum = tree[0];
            __syncthreads();
            return sum;
        }

        /// Σ over the N paths of a row, or of its squares.
        __global__ void __launch_bounds__(kFitThreads) margin_row_sum_kernel(const Real *rows, size_t N, bool squares,
                                                                             Real *out)
        {
            __shared__ Real tree[kFitThreads];
            const Real *row = rows + blockIdx.x * N;
            Real sum = 0.0;
            for (size_t p = threadIdx.x; p < N; p += kFitThreads)
                sum += squares ? row[p] * row[p] : row[p];
            sum = tree_sum(tree, sum);
            if (threadIdx.x == 0)
                out[blockIdx.x] = sum;
        }

        /// What the regression of the move needs of one bucket of a date.
        struct MoveSums
        {
            Real center, scale;
            Real lowest, highest; ///< the bucket's first and last value
            Real power[kMarginFitPowers];
            Real move[kMarginFitTerms];
        };
        /// The residuals' squares e² of the bucket: Σ z^k e², and Σ e².
        struct SquareSums
        {
            Real square[kMarginFitTerms];
            Real total;
        };
        /// The delta method's sums, over the values the bucket's polynomial
        /// is evaluated at (DynamicInitialMargin::fit()).
        struct NoiseSums
        {
            Real power[kMarginFitPowers], residual[kMarginFitPowers];
            Real g_mean[kMarginFitTerms], g_variance[kMarginFitTerms];
            Real g_average, expected;
        };

        /// The first of the N sorted values that is not below `edge`.
        __device__ inline size_t first_not_below(const Real *v, size_t N, Real edge)
        {
            size_t lo = 0, hi = N;
            while (lo < hi)
            {
                const size_t mid = (lo + hi) / 2;
                if (v[mid] < edge)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            return lo;
        }

        /// One bucket of one date of the chunk, a CUDA block each: the rows
        /// [first, last) of the date, sorted by value (BucketPlan).
        struct MarginBucket
        {
            int date, degree;
            int date_first, buckets; ///< the date's buckets: the first one, and how many
            size_t first, last;
        };

        /// Per date, how many of its N sorted values are worth nothing or less
        /// (kWorthless): below `lowest`, then below `above`.
        __global__ void margin_worthless_kernel(const Real *v, size_t N, int dates, const Real *lowest,
                                                const Real *above, size_t *first, size_t *last)
        {
            const int r = blockIdx.x * blockDim.x + threadIdx.x;
            if (r >= dates)
                return;
            first[r] = first_not_below(v + r * N, N, lowest[r]);
            last[r] = first_not_below(v + r * N, N, above[r]);
        }

        __global__ void __launch_bounds__(kFitThreads)
            margin_move_kernel(const Real *v, const Real *m, size_t N, const MarginBucket *cells, MoveSums *out)
        {
            __shared__ Real tree[kFitThreads];
            const MarginBucket cell = cells[blockIdx.x];
            const size_t row = cell.date * N, first = cell.first, last = cell.last;
            const Real count = static_cast<Real>(last - first);
            Real sum = 0.0;
            for (size_t p = first + threadIdx.x; p < last; p += kFitThreads)
                sum += v[row + p];
            const Real center = tree_sum(tree, sum) / count;
            sum = 0.0;
            for (size_t p = first + threadIdx.x; p < last; p += kFitThreads)
                sum += (v[row + p] - center) * (v[row + p] - center);
            const Real sd = sqrt(tree_sum(tree, sum) / count);
            const Real scale = sd > 1e-12 * (1.0 + fabs(center)) ? sd : 1.0;
            const int D = cell.degree;
            Real power[kMarginFitPowers] = {}, move[kMarginFitTerms] = {};
            for (size_t p = first + threadIdx.x; p < last; p += kFitThreads)
            {
                const Real z = (v[row + p] - center) / scale;
                Real x = 1.0;
                for (int k = 0; k <= 2 * D; ++k)
                {
                    power[k] += x;
                    if (k <= D)
                        move[k] += x * m[row + p];
                    x *= z;
                }
            }
            for (int k = 0; k <= 2 * D; ++k)
                power[k] = tree_sum(tree, power[k]);
            for (int k = 0; k <= D; ++k)
                move[k] = tree_sum(tree, move[k]);
            if (threadIdx.x == 0)
            {
                MoveSums &o = out[blockIdx.x];
                o.center = center;
                o.scale = scale;
                o.lowest = v[row + first];
                o.highest = v[row + last - 1];
                for (int k = 0; k < kMarginFitPowers; ++k)
                    o.power[k] = power[k];
                for (int k = 0; k < kMarginFitTerms; ++k)
                    o.move[k] = move[k];
            }
        }

        /// The same buckets: the squares of the residuals of `mean`, whose
        /// regressions are one after the other.
        __global__ void __launch_bounds__(kFitThreads)
            margin_square_kernel(const Real *v, const Real *m, size_t N, const MarginBucket *cells, BucketView mean,
                                 SquareSums *out)
        {
            __shared__ Real tree[kFitThreads];
            const int at = blockIdx.x;
            const MarginBucket cell = cells[at];
            const size_t row = cell.date * N, first = cell.first, last = cell.last;
            const int D = mean.degree[at];
            Real square[kMarginFitTerms] = {}, total = 0.0;
            for (size_t p = first + threadIdx.x; p < last; p += kFitThreads)
            {
                const Real value = v[row + p];
                const Real e = m[row + p] - bucketed_value(mean, cell.date_first, cell.buckets, value);
                const Real z = (value - mean.center[at]) / mean.scale[at];
                Real x = 1.0;
                for (int k = 0; k <= D; ++k)
                {
                    square[k] += x * (e * e);
                    x *= z;
                }
                total += e * e;
            }
            for (int k = 0; k <= D; ++k)
                square[k] = tree_sum(tree, square[k]);
            total = tree_sum(tree, total);
            if (threadIdx.x == 0)
            {
                for (int k = 0; k < kMarginFitTerms; ++k)
                    out[blockIdx.x].square[k] = square[k];
                out[blockIdx.x].total = total;
            }
        }

        __global__ void __launch_bounds__(kFitThreads)
            margin_noise_kernel(const Real *v, const Real *m, const uint32_t *index, const Real *weight, size_t N,
                                const MarginBucket *cells, BucketView mean, BucketView variance, const Real *average,
                                Real quantile, NoiseSums *out)
        {
            __shared__ Real tree[kFitThreads];
            const int at = blockIdx.x;
            const MarginBucket cell = cells[at];
            const int date = cell.date;
            const size_t row = date * N;
            const size_t first = at == cell.date_first ? 0 : first_not_below(v + row, N, mean.edge[at - 1]);
            const size_t last =
                at + 1 == cell.date_first + cell.buckets ? N : first_not_below(v + row, N, mean.edge[at]);
            const int D = mean.degree[at];
            NoiseSums s = {};
            for (size_t p = first + threadIdx.x; p < last; p += kFitThreads)
            {
                const Real value = v[row + p], w = weight[index[row + p]];
                const Real drift = bucketed_value(mean, cell.date_first, cell.buckets, value);
                const Real var = bucketed_value(variance, cell.date_first, cell.buckets, value);
                const bool fitted = var > 0.0;
                const Real sd = sqrt(fitted ? var : average[date]);
                s.expected += w * (fabs(drift) + quantile * sd);
                if (!fitted && average[date] > 0.0)
                    s.g_average += w * quantile / (2.0 * sd);
                const Real e = m[row + p] - drift;
                const Real sign = drift > 0.0 ? 1.0 : (drift < 0.0 ? -1.0 : 0.0);
                const Real on_variance = fitted ? w * quantile / (2.0 * sd) : 0.0;
                const Real z = (value - mean.center[at]) / mean.scale[at];
                Real x = 1.0;
                for (int k = 0; k <= 2 * D; ++k)
                {
                    s.power[k] += x;
                    s.residual[k] += e * x;
                    if (k <= D)
                    {
                        s.g_mean[k] += w * sign * x;
                        s.g_variance[k] += on_variance * x;
                    }
                    x *= z;
                }
            }
            for (int k = 0; k <= 2 * D; ++k)
            {
                s.power[k] = tree_sum(tree, s.power[k]);
                s.residual[k] = tree_sum(tree, s.residual[k]);
            }
            for (int k = 0; k <= D; ++k)
            {
                s.g_mean[k] = tree_sum(tree, s.g_mean[k]);
                s.g_variance[k] = tree_sum(tree, s.g_variance[k]);
            }
            s.g_average = tree_sum(tree, s.g_average);
            s.expected = tree_sum(tree, s.expected);
            if (threadIdx.x == 0)
                out[blockIdx.x] = s;
        }

        unsigned fit_blocks(std::size_t cells)
        {
            return static_cast<unsigned>((cells + 255) / 256);
        }

        /// The regressions of one subset at one date, on the host.
        struct DateFit
        {
            std::vector<Real> edge, center, scale;
            std::vector<std::vector<Real>> mean, variance; ///< coefficients, by power of z
            Real average = 0.0;
            /// The netting set's: the coefficients of a path's influence, by
            /// bucket and power, that of its average, and N times E[D IM].
            std::vector<std::vector<Real>> noise_mean, noise_variance;
            Real noise_average = 0.0, expected = 0.0;
        };

        /// The margins of the subsets, unscaled.
        struct FittedMargins
        {
            std::vector<DateFit> dates;      ///< [subset * m + r]; empty where the lagged date is today
            std::vector<Real> today_squares; ///< per subset, Σ of the squared moves over the longest period from today
            std::vector<Real> discount;      ///< per date whose lagged date is today, Σ D
        };

        void append_polynomials(BucketTable &t, const DateFit &fit, const std::vector<std::vector<Real>> &beta)
        {
            for (std::size_t b = 0; b < beta.size(); ++b)
            {
                t.edge.push_back(b < fit.edge.size() ? fit.edge[b] : std::numeric_limits<Real>::infinity());
                t.center.push_back(fit.center[b]);
                t.scale.push_back(fit.scale[b]);
                t.degree.push_back(static_cast<int>(beta[b].size()) - 1);
                t.term_first.push_back(static_cast<int>(t.beta.size()));
                t.terms.push_back(static_cast<int>(beta[b].size()));
                for (std::size_t k = 0; k < beta[b].size(); ++k)
                {
                    t.power.push_back(static_cast<int>(k));
                    t.beta.push_back(beta[b][k]);
                }
            }
        }

        /// A BucketTable on the device.
        struct DeviceBuckets
        {
            explicit DeviceBuckets(const BucketTable &t)
                : edge(t.edge), center(t.center), scale(t.scale), beta(t.beta), degree(t.degree),
                  term_first(t.term_first), terms(t.terms), power(t.power)
            {
            }
            BucketView view() const
            {
                return {edge.get(), center.get(), scale.get(), degree.get(),
                        term_first.get(), terms.get(), power.get(), beta.get()};
            }
            DeviceArray<Real> edge, center, scale, beta;
            DeviceArray<int> degree, term_first, terms, power;
        };

        template <class T>
        std::vector<T> to_host(const T *device, std::size_t count)
        {
            std::vector<T> out(count);
            detail::check(cudaMemcpy(out.data(), device, count * sizeof(T), cudaMemcpyDeviceToHost), "cudaMemcpy");
            return out;
        }

        /// A bucket whose basis is nearly rank-deficient: its rows, and the
        /// pivoted QR the CPU fits every bucket with.
        struct BucketOnHost
        {
            std::size_t cell;
            std::vector<Real> value, move;
            std::optional<scripting::ExerciseRegressionDesign> design;
        };

        /// Dates [first, last) of the plan, for every subset.
        void fit_margin_dates(int device, const ExposureGpuRequest &req, const NettingSetGpuRequest &netting,
                              const std::vector<int> &date, const std::vector<int> &lagged, int longest_from_today,
                              std::size_t first, std::size_t last, FittedMargins &out)
        {
            detail::require_device(device);
            detail::check(cudaSetDevice(device), "cudaSetDevice");
            const MarginFitRequest &fit = *netting.margin_fit;
            const std::size_t N = static_cast<std::size_t>(req.paths), n = req.program->dates, m = date.size(),
                              K = netting.trades.size(),
                              // One more where the worthless values are apart.
                              B = bucket_plan(N, 1, fit.regression).buckets() + 1,
                              subsets = 1 + (netting.contributions ? 2 * K : 0);
            const DeviceProgram program(*req.program);
            const DeviceDynamics dynamics(*req.dynamics);
            const DeviceArray<int> trades(netting.trades);
            const DeviceArray<Real> today(fit.trade_values_today);

            // Launches of the simulation: scratch for the state alone.
            const std::size_t rows = std::min<std::size_t>(N, std::size_t{1} << 17);
            const DeviceArray<Real> state(rows * n);
            // Per path and date: the trades' values and moves, the weight,
            // the subset's pair before and after the sort, the index, and
            // the sort's own copies of the keys and of the index (twice).
            const std::size_t per_date = N * (sizeof(Real) * (2 * K + 1 + 4 + 2) + 3 * sizeof(uint32_t));
            const std::size_t budget = free_memory(device) / 2;
            const std::size_t fits = std::min(budget / per_date, (std::size_t{1} << 31) / N);
            if (fits == 0)
                throw GpuUnavailable("exposure on GPU: fitting the initial margin on " + std::to_string(N) +
                                     " paths of " + std::to_string(K) + " trades needs " +
                                     std::to_string(per_date >> 20) + " MiB a date on the device and half of what "
                                                                      "is free is " +
                                     std::to_string(budget >> 20) + " MiB: fewer paths, or the CPU");
            const std::size_t chunk = std::min(fits, last - first);
            const std::size_t capacity = chunk * N;
            const DeviceArray<Real> lag_value(K * capacity), move(K * capacity), weight(capacity), v(capacity),
                mv(capacity), sorted_v(capacity), sorted_mv(capacity);
            const DeviceArray<uint32_t> index(capacity);
            const DeviceArray<uint16_t> key(capacity);
            const DeviceArray<MoveSums> move_sums(chunk * B);
            const DeviceArray<SquareSums> square_sums(chunk * B);
            const DeviceArray<NoiseSums> noise_sums(chunk * B);
            const DeviceArray<Real> row_sums(chunk);
            const DeviceArray<std::size_t> worthless_first(chunk), worthless_last(chunk);

            for (std::size_t r0 = first; r0 < last; r0 += chunk)
            {
                const std::size_t q = std::min(chunk, last - r0), cells = q * N;
                const DeviceArray<int> chunk_date(std::vector<int>(date.begin() + r0, date.begin() + r0 + q)),
                    chunk_lagged(std::vector<int>(lagged.begin() + r0, lagged.begin() + r0 + q));
                for (std::size_t at = 0; at < N; at += rows)
                {
                    const std::size_t count = std::min(rows, N - at);
                    margin_value_kernel<<<grid_of(count), L::kThreadsPerBlock>>>(
                        program.view(), dynamics.view(), trades.get(), static_cast<int>(K), today.get(),
                        chunk_date.get(), chunk_lagged.get(), static_cast<int>(q), req.seed, at,
                        static_cast<uint32_t>(count), rows, N, state.get(), lag_value.get(), move.get(), weight.get());
                    detail::check(cudaGetLastError(), "kernel launch");
                }
                margin_row_sum_kernel<<<static_cast<unsigned>(q), kFitThreads>>>(weight.get(), N, false, row_sums.get());
                detail::check(cudaGetLastError(), "kernel launch");
                const std::vector<Real> discount = to_host(row_sums.get(), q);
                std::copy(discount.begin(), discount.end(), out.discount.begin() + static_cast<std::ptrdiff_t>(r0));

                bool regressed = false;
                for (std::size_t r = r0; r < r0 + q; ++r)
                    regressed = regressed || lagged[r] >= 0;
                for (std::size_t s = 0; s < subsets; ++s)
                {
                    const int only = s > 0 && s % 2 == 1 ? static_cast<int>((s - 1) / 2) : -1;
                    const int without = s > 0 && s % 2 == 0 ? static_cast<int>((s - 1) / 2) : -1;
                    margin_subset_kernel<<<fit_blocks(cells), 256>>>(lag_value.get(), move.get(), static_cast<int>(K),
                                                                     only, without, cells, v.get(), mv.get(),
                                                                     index.get());
                    detail::check(cudaGetLastError(), "kernel launch");
                    if (longest_from_today >= static_cast<int>(r0) && longest_from_today < static_cast<int>(r0 + q))
                    {
                        margin_row_sum_kernel<<<1, kFitThreads>>>(
                            mv.get() + (static_cast<std::size_t>(longest_from_today) - r0) * N, N, true,
                            row_sums.get());
                        detail::check(cudaGetLastError(), "kernel launch");
                        out.today_squares[s] = to_host(row_sums.get(), 1)[0];
                    }
                    if (!regressed)
                        continue;
                    // By date, then by value, ties in the order of the paths:
                    // stable by value first, then stable by date.
                    detail::check(cudaMemcpy(sorted_v.get(), v.get(), cells * sizeof(Real), cudaMemcpyDeviceToDevice),
                                  "cudaMemcpy");
                    thrust::stable_sort_by_key(thrust::device, sorted_v.get(), sorted_v.get() + cells, index.get());
                    margin_date_key_kernel<<<fit_blocks(cells), 256>>>(index.get(), cells, static_cast<uint32_t>(N),
                                                                       key.get());
                    detail::check(cudaGetLastError(), "kernel launch");
                    thrust::stable_sort_by_key(thrust::device, key.get(), key.get() + cells, index.get());
                    margin_gather_kernel<<<fit_blocks(cells), 256>>>(index.get(), cells, v.get(), mv.get(),
                                                                     sorted_v.get(), sorted_mv.get());
                    detail::check(cudaGetLastError(), "kernel launch");

                    // Each date's buckets, as BucketedRegressionDesign cuts
                    // them: values worth nothing are not ranked (#899).
                    margin_row_sum_kernel<<<static_cast<unsigned>(q), kFitThreads>>>(sorted_v.get(), N, true,
                                                                                     row_sums.get());
                    detail::check(cudaGetLastError(), "kernel launch");
                    std::vector<Real> lowest, above, nothing; ///< the last: DynamicInitialMargin::fit()'s
                    for (const Real sum : to_host(row_sums.get(), q))
                    {
                        const Real floor = kWorthless * std::sqrt(sum / static_cast<Real>(N));
                        lowest.push_back(-floor);
                        nothing.push_back(floor * floor);
                        above.push_back(std::nextafter(floor, std::numeric_limits<Real>::infinity()));
                    }
                    const DeviceArray<Real> from(lowest), to(above);
                    margin_worthless_kernel<<<fit_blocks(q), 256>>>(sorted_v.get(), N, static_cast<int>(q), from.get(),
                                                                    to.get(), worthless_first.get(),
                                                                    worthless_last.get());
                    detail::check(cudaGetLastError(), "kernel launch");
                    const std::vector<std::size_t> nothing_first = to_host(worthless_first.get(), q),
                                                   nothing_last = to_host(worthless_last.get(), q);
                    std::vector<MarginBucket> cells_of;
                    std::vector<std::size_t> date_first; ///< [r], its first bucket; q + 1 of them
                    for (std::size_t r = 0; r < q; ++r)
                    {
                        const BucketPlan plan = bucket_plan(N, 1, fit.regression, {nothing_first[r], nothing_last[r]});
                        date_first.push_back(cells_of.size());
                        for (std::size_t b = 0; b < plan.buckets(); ++b)
                            cells_of.push_back({static_cast<int>(r), plan.degree[b],
                                                static_cast<int>(date_first[r]), static_cast<int>(plan.buckets()),
                                                plan.cut[b], plan.cut[b + 1]});
                    }
                    date_first.push_back(cells_of.size());
                    const DeviceArray<MarginBucket> buckets_of(cells_of);

                    // The drift.
                    const unsigned blocks = static_cast<unsigned>(cells_of.size());
                    margin_move_kernel<<<blocks, kFitThreads>>>(sorted_v.get(), sorted_mv.get(), N, buckets_of.get(),
                                                                move_sums.get());
                    detail::check(cudaGetLastError(), "kernel launch");
                    const std::vector<MoveSums> moves = to_host(move_sums.get(), blocks);
                    std::vector<BucketOnHost> on_host;
                    std::vector<DateFit> fits_of(q);
                    BucketTable mean_table;
                    for (std::size_t r = 0; r < q; ++r)
                    {
                        DateFit &f = fits_of[r];
                        for (std::size_t cell = date_first[r]; cell < date_first[r + 1]; ++cell)
                        {
                            const MoveSums &x = moves[cell];
                            f.center.push_back(x.center);
                            f.scale.push_back(x.scale);
                            if (cell + 1 < date_first[r + 1])
                                f.edge.push_back(0.5 * (x.highest + moves[cell + 1].lowest));
                            const int D = cells_of[cell].degree;
                            f.mean.emplace_back(static_cast<std::size_t>(D) + 1);
                            f.variance.emplace_back(static_cast<std::size_t>(D) + 1);
                            if (lagged[r0 + r] < 0 || solve_polynomial(x.power, x.move, D, f.mean.back().data()))
                                continue;
                            const std::size_t row = r * N + cells_of[cell].first,
                                              count = cells_of[cell].last - cells_of[cell].first;
                            BucketOnHost h{cell, to_host(sorted_v.get() + row, count),
                                           to_host(sorted_mv.get() + row, count), std::nullopt};
                            h.design.emplace(h.value.data(), count, std::size_t{1}, D);
                            const scripting::ExerciseRegression solved = h.design->solve(h.move.data());
                            f.center.back() = solved.mean[0];
                            f.scale.back() = solved.scale[0];
                            f.mean.back() = solved.beta;
                            on_host.push_back(std::move(h));
                        }
                        append_polynomials(mean_table, f, f.mean);
                    }
                    const DeviceBuckets mean(mean_table);

                    // The variance around it.
                    margin_square_kernel<<<blocks, kFitThreads>>>(sorted_v.get(), sorted_mv.get(), N,
                                                                  buckets_of.get(), mean.view(), square_sums.get());
                    detail::check(cudaGetLastError(), "kernel launch");
                    const std::vector<SquareSums> squares = to_host(square_sums.get(), blocks);
                    BucketTable variance_table;
                    std::vector<Real> averages;
                    std::size_t next = 0;
                    for (std::size_t r = 0; r < q; ++r)
                    {
                        DateFit &f = fits_of[r];
                        Real total = 0.0;
                        const int date_buckets = static_cast<int>(date_first[r + 1] - date_first[r]);
                        for (std::size_t cell = date_first[r]; cell < date_first[r + 1]; ++cell)
                        {
                            const std::size_t b = cell - date_first[r];
                            total += squares[cell].total;
                            if (next < on_host.size() && on_host[next].cell == cell)
                            {
                                BucketOnHost &h = on_host[next++];
                                for (std::size_t p = 0; p < h.move.size(); ++p)
                                {
                                    const Real e = h.move[p] - bucketed_value(bucket_view(mean_table),
                                                                              static_cast<int>(date_first[r]),
                                                                              date_buckets, h.value[p]);
                                    h.move[p] = e * e;
                                }
                                f.variance[b] = h.design->solve(h.move.data()).beta;
                            }
                            else if (lagged[r0 + r] >= 0)
                                solve_polynomial(moves[cell].power, squares[cell].square, cells_of[cell].degree,
                                                 f.variance[b].data());
                        }
                        f.average = total / static_cast<Real>(N);
                        // No variance where the moves are all drift (#899).
                        for (std::size_t cell = date_first[r]; cell < date_first[r + 1]; ++cell)
                            if (nothing[r] < f.average &&
                                squares[cell].total <
                                    nothing[r] * static_cast<Real>(cells_of[cell].last - cells_of[cell].first))
                            {
                                std::vector<Real> &beta = f.variance[cell - date_first[r]];
                                std::fill(beta.begin(), beta.end(), 0.0);
                                beta[0] = nothing[r];
                            }
                        averages.push_back(f.average);
                        append_polynomials(variance_table, f, f.variance);
                    }

                    if (s == 0 && !fit.simm)
                    {
                        // The influence of each path on the fit (#154 P1).
                        const DeviceBuckets variance(variance_table);
                        const DeviceArray<Real> average(averages);
                        margin_noise_kernel<<<blocks, kFitThreads>>>(
                            sorted_v.get(), sorted_mv.get(), index.get(), weight.get(), N, buckets_of.get(),
                            mean.view(), variance.view(), average.get(), fit.quantile, noise_sums.get());
                        detail::check(cudaGetLastError(), "kernel launch");
                        const std::vector<NoiseSums> noise = to_host(noise_sums.get(), blocks);
                        for (std::size_t r = 0; r < q; ++r)
                        {
                            DateFit &f = fits_of[r];
                            for (std::size_t cell = date_first[r]; cell < date_first[r + 1]; ++cell)
                            {
                                const NoiseSums &x = noise[cell];
                                const int terms = cells_of[cell].degree + 1;
                                Real S[kMarginFitTerms * kMarginFitTerms], E[kMarginFitTerms * kMarginFitTerms];
                                for (int i = 0; i < terms; ++i)
                                    for (int j = 0; j < terms; ++j)
                                    {
                                        S[i * terms + j] = x.power[i + j];
                                        E[i * terms + j] = x.residual[i + j];
                                    }
                                f.noise_mean.emplace_back(static_cast<std::size_t>(terms));
                                f.noise_variance.emplace_back(static_cast<std::size_t>(terms));
                                margin_noise_coefficients(terms, S, E, x.g_mean, x.g_variance,
                                                          f.noise_mean.back().data(), f.noise_variance.back().data());
                                f.noise_average += x.g_average;
                                f.expected += x.expected;
                            }
                            f.noise_average /= static_cast<Real>(N);
                        }
                    }
                    for (std::size_t r = 0; r < q; ++r)
                        if (lagged[r0 + r] >= 0)
                            out.dates[s * m + r0 + r] = std::move(fits_of[r]);
                }
            }
        }

        /// The margins of the netting set and of its subsets, ready for
        /// netting_kernel: m dates a subset in one table.
        struct MarginTables
        {
            InitialMarginTable table; ///< its scalars are the netting set's
            std::vector<Real> today;  ///< the margin received today, per subset
            /// The influence: coefficients beside the table's `beta`, and per
            /// date of the netting set (empty under SIMM).
            std::vector<Real> noise_mean, noise_variance, noise_average, expected, on_today;
            Real today_average = 0.0; ///< mean square of the move the margin of today is read from
            int today_date = -1;      ///< the grid date it ends at
        };

        /// The first m dates of the subsets' table: the netting set's.
        InitialMarginTable netting_set_table(InitialMarginTable t, std::size_t m)
        {
            std::size_t buckets = 0, terms = 0;
            for (std::size_t r = 0; r < m; ++r)
                buckets = std::max<std::size_t>(buckets, t.variance_first[r] + t.variance_buckets[r]);
            for (std::size_t b = 0; b < buckets; ++b)
                terms = std::max<std::size_t>(terms, t.term_first[b] + t.terms[b]);
            for (std::vector<int> *x : {&t.date, &t.lagged, &t.mean_first, &t.mean_buckets, &t.variance_first,
                                        &t.variance_buckets})
                x->resize(m);
            t.average_variance.resize(m);
            for (std::vector<int> *x : {&t.degree, &t.term_first, &t.terms})
                x->resize(buckets);
            for (std::vector<Real> *x : {&t.edge, &t.center, &t.scale})
                x->resize(buckets);
            t.power.resize(terms);
            t.beta.resize(terms);
            return t;
        }

        MarginTables fit_margins(const ExposureGpuRequest &req, const NettingSetGpuRequest &netting)
        {
            const MarginFitRequest &fit = *netting.margin_fit;
            const std::vector<int> &date = netting.plan.reporting;
            std::vector<int> lagged;
            int longest_from_today = -1;
            for (std::size_t r = 0; r < date.size(); ++r)
            {
                lagged.push_back(netting.plan.lagged[static_cast<std::size_t>(date[r])]);
                if (lagged.back() < 0)
                    longest_from_today = static_cast<int>(r);
            }
            const std::size_t m = date.size(), K = netting.trades.size(),
                              subsets = 1 + (netting.contributions ? 2 * K : 0);
            FittedMargins fits;
            fits.dates.resize(subsets * m);
            fits.today_squares.assign(subsets, 0.0);
            fits.discount.assign(m, 0.0);
            share_blocks(req.devices, m,
                         [&](int device, uint64_t first, uint64_t last)
                         { fit_margin_dates(device, req, netting, date, lagged, longest_from_today,
                                            static_cast<std::size_t>(first), static_cast<std::size_t>(last), fits); });

            MarginTables out;
            InitialMarginTable &t = out.table;
            t.quantile = fit.quantile;
            const Real N = static_cast<Real>(req.paths);
            const auto raw_today = [&](std::size_t s)
            {
                if (longest_from_today < 0)
                    return 0.0;
                const Time length = fit.times[static_cast<std::size_t>(date[static_cast<std::size_t>(longest_from_today)])];
                return fit.quantile * std::sqrt(fits.today_squares[s] / N * fit.margin_period_of_risk / length);
            };
            const Real today = raw_today(0);
            const bool anchored = fit.im_today.has_value();
            if (anchored)
            {
                if (!(today > 0.0))
                    throw InvalidInput("initial margin: the model's margin today is zero, it cannot be "
                                       "scaled to the given amount");
                t.scaling = *fit.im_today / today;
                t.scaling_posted = fit.im_today_posted ? *fit.im_today_posted / today : t.scaling;
            }
            t.today = t.scaling * today;
            t.today_posted = t.scaling_posted * today;
            for (std::size_t s = 0; s < subsets; ++s)
            {
                out.today.push_back(t.scaling * raw_today(s));
                for (std::size_t r = 0; r < m; ++r)
                {
                    const DateFit &f = fits.dates[s * m + r];
                    t.date.push_back(date[r]);
                    t.lagged.push_back(lagged[r]);
                    t.average_variance.push_back(f.average);
                    t.mean_first.push_back(static_cast<int>(t.edge.size()));
                    t.mean_buckets.push_back(static_cast<int>(f.mean.size()));
                    append_polynomials(t, f, f.mean);
                    if (s == 0)
                        for (std::size_t b = 0; b < f.noise_mean.size(); ++b)
                        {
                            out.noise_mean.insert(out.noise_mean.end(), f.noise_mean[b].begin(), f.noise_mean[b].end());
                            out.noise_variance.insert(out.noise_variance.end(), f.noise_variance[b].begin(),
                                                      f.noise_variance[b].end());
                        }
                    t.variance_first.push_back(static_cast<int>(t.edge.size()));
                    t.variance_buckets.push_back(static_cast<int>(f.variance.size()));
                    append_polynomials(t, f, f.variance);
                    if (s == 0)
                    {
                        // Beside the variance's coefficients: not read.
                        out.noise_mean.resize(t.beta.size(), 0.0);
                        out.noise_variance.resize(t.beta.size(), 0.0);
                    }
                }
            }
            if (!fit.simm)
            {
                for (std::size_t r = 0; r < m; ++r)
                {
                    const DateFit &f = fits.dates[r];
                    // As DynamicInitialMargin::influence_at().
                    const bool from_today = lagged[r] < 0;
                    out.noise_average.push_back(f.noise_average);
                    out.expected.push_back(from_today ? today * fits.discount[r] / N : f.expected / N);
                    out.on_today.push_back(from_today ? (anchored ? 0.0 : 1.0) : (anchored ? -1.0 : 0.0));
                }
                out.today_average = fits.today_squares[0] / N;
                out.today_date = longest_from_today < 0 ? -1 : date[static_cast<std::size_t>(longest_from_today)];
            }
            return out;
        }

        // ── Wrong-way risk: a(t) solved on the device (#281, end of G8) ────

        /// Per path: the value of the netting set (and, with the subsets,
        /// of each of the 2K) at every grid date, times b -- the exponent
        /// of the hazard. Summed as netting_kernel sums them, so that the
        /// launch that reduces steps each path's survival on the values the
        /// calibration saw. Out: e[(s * n + i) * share + offset + local], and
        /// the path's discount weight at [i * share + offset + local].
        __global__ void wrong_way_value_kernel(xva::ProgramView p, DynamicsView d, const int *trades, int n_trades,
                                               bool subsets, Real b, uint64_t seed, uint64_t first_path,
                                               uint32_t count, size_t rows, Real *scratch, Real *e, Real *discount,
                                               size_t share, size_t offset)
        {
            const uint32_t local = blockIdx.x * blockDim.x + threadIdx.x;
            if (local >= count)
                return;
            const int n = p.n_dates;
            const size_t block = static_cast<size_t>(n) * rows;
            const Strided<Real> x{scratch + local, rows}, value{x.base + block, rows};
            const auto trade_row = [&](int j) { return Strided<Real>{value.base + (1 + j) * block, rows}; };
            simulate_state(d, n, seed, first_path + local, x);
            for (int i = 0; i < n; ++i)
                value[i] = 0.0;
            for (int j = 0; j < n_trades; ++j)
            {
                const xva::ProgramTrade &trade = p.trades[trades[j]];
                const int exercised = xva::program_exercised(p, trade, x);
                for (int i = 0; i < n; ++i)
                {
                    const Real v = trade.quantity * xva::program_value(p, trade, i, x, exercised);
                    value[i] = __dadd_rn(value[i], v);
                    if (subsets)
                        trade_row(j)[i] = v;
                }
            }
            const size_t at = offset + local;
            for (int i = 0; i < n; ++i)
            {
                e[static_cast<size_t>(i) * share + at] = __dmul_rn(b, value[i]);
                discount[static_cast<size_t>(i) * share + at] = d.weight_scale[i] * exp(d.weight_G[i] * x[i]);
            }
            if (!subsets)
                return;
            for (int s = 0; s < 2 * n_trades; ++s)
            {
                const int j = s / 2;
                const bool alone = s % 2 == 0;
                for (int i = 0; i < n; ++i)
                {
                    Real sum = 0.0;
                    for (int k = 0; k < n_trades; ++k)
                        if ((k == j) == alone)
                            sum = __dadd_rn(sum, trade_row(k)[i]);
                    e[(static_cast<size_t>(1 + s) * n + i) * share + at] = __dmul_rn(b, sum);
                }
            }
        }

        /// The largest exponent of each row (subset, date) over each logical
        /// block of the device's share: CUDA block g is row g / blocks,
        /// logical block g % blocks. A maximum is exact in any order.
        __global__ void __launch_bounds__(L::kThreadsPerBlock)
            wrong_way_top_kernel(const Real *e, size_t share, uint64_t blocks, Real *out)
        {
            const uint64_t row = blockIdx.x / blocks, lb = blockIdx.x % blocks;
            const Real *values = e + row * share;
            Real best = -CUDART_INF;
            for (int k = 0; k < L::kUnitsPerThread; ++k)
            {
                const uint64_t u = lb * L::kUnitsPerBlock + threadIdx.x + static_cast<uint64_t>(k) * L::kThreadsPerBlock;
                if (u < share)
                    best = fmax(best, values[u]);
            }
            __shared__ Real tree[L::kThreadsPerBlock];
            tree[threadIdx.x] = best;
            __syncthreads();
            for (unsigned half = L::kThreadsPerBlock / 2; half > 0; half /= 2)
            {
                if (threadIdx.x < half)
                    tree[threadIdx.x] = fmax(tree[threadIdx.x], tree[threadIdx.x + half]);
                __syncthreads();
            }
            if (threadIdx.x == 0)
                out[blockIdx.x] = tree[0];
        }

        /// One pass of the calibration at grid date `date`, per subset s and
        /// logical block, q the survival at the date before times the path's
        /// discount weight at this one: Σ q exp(-k1 t), then Σ q k1 t exp(-k1 t)
        /// (Newton) or Σ q t (the first pass), then Σ q exp(-k2 t) (the first
        /// pass), t = exp(e - top). The first pass of a date first steps every path's
        /// survival over the date before it, with that date's solved scale.
        /// The partials follow a fixed tree: the same bits whatever the
        /// device a logical block runs on.
        struct WrongWayPass
        {
            const Real *e, *discount;
            Real *q;
            size_t share;
            int n;
            int date;
            bool advance, newton;
            // Per subset: [0, S) the scale and [S, 2S) the top of the date
            // before (advance), [2S, 3S) this date's top, [3S, 4S) k1,
            // [4S, 5S) k2.
            const Real *params;
            int subsets;
            uint64_t blocks;
            Real *out;
        };

        __global__ void __launch_bounds__(L::kThreadsPerBlock) wrong_way_pass_kernel(WrongWayPass w)
        {
            const int S = w.subsets;
            // Every subset solved: an iteration queued past convergence
            // leaves the partials as they are (#753).
            if (w.params[5 * S] != 0.0)
                return;
            const uint64_t s = blockIdx.x / w.blocks, lb = blockIdx.x % w.blocks;
            const Real *e = w.e + s * static_cast<uint64_t>(w.n) * w.share;
            Real *q = w.q + s * w.share;
            const Real top = w.params[2 * S + s], k1 = w.params[3 * S + s], k2 = w.params[4 * S + s];
            Real a0 = 0.0, a1 = 0.0, a2 = 0.0;
            for (int k = 0; k < L::kUnitsPerThread; ++k)
            {
                const uint64_t u = lb * L::kUnitsPerBlock + threadIdx.x + static_cast<uint64_t>(k) * L::kThreadsPerBlock;
                if (u >= w.share)
                    continue;
                Real survival = q[u];
                if (w.advance)
                {
                    survival = wrong_way_step(survival, e[static_cast<uint64_t>(w.date - 1) * w.share + u],
                                              w.params[s], w.params[S + s]);
                    q[u] = survival;
                }
                const Real alive = __dmul_rn(w.discount[static_cast<uint64_t>(w.date) * w.share + u], survival);
                const Real t = exp(__dsub_rn(e[static_cast<uint64_t>(w.date) * w.share + u], top));
                const Real x = exp(-__dmul_rn(k1, t));
                a0 += alive * x;
                if (w.newton)
                    a1 += alive * (k1 * t) * x;
                else
                {
                    a1 += alive * t;
                    a2 += alive * exp(-__dmul_rn(k2, t));
                }
            }
            __shared__ Real tree[3][L::kThreadsPerBlock];
            tree[0][threadIdx.x] = a0;
            tree[1][threadIdx.x] = a1;
            tree[2][threadIdx.x] = a2;
            __syncthreads();
            for (unsigned half = L::kThreadsPerBlock / 2; half > 0; half /= 2)
            {
                if (threadIdx.x < half)
                    for (int c = 0; c < 3; ++c)
                        tree[c][threadIdx.x] += tree[c][threadIdx.x + half];
                __syncthreads();
            }
            if (threadIdx.x == 0)
                for (int c = 0; c < 3; ++c)
                    w.out[blockIdx.x * 3 + c] = tree[c][0];
        }

        /// The calibration's devices: card 0 folds every card's partials.
        constexpr int kMaxWrongWayDevices = 8;

        /// A fold and step of the root search of every subset, on card 0
        /// (#753): the cards' partials, the date's inputs, and where the
        /// search keeps its state (read by the host once a round).
        struct WrongWayFold
        {
            const Real *parts[kMaxWrongWayDevices]; ///< each card's partials, card 0's own and the copies
            uint64_t blocks[kMaxWrongWayDevices];
            int n_parts;
            int subsets;
            Real target; ///< the market survival over the period, S(t_i) / S(t_{i-1})
            Real dt;
            bool newton;
            Real *params; ///< card 0's: [3S, 4S) k1 = exp(c) dt, [5S] every subset done
            Real *mirror; ///< the same in mapped host memory, for the other cards (null on one card)
            Real *state;  ///< [0, S) c, [S, 2S) lo, [2S, 3S) hi, [3S, 4S) done, [4S, 5S) error, [5S] all done,
                          ///< then per subset Σ D_i q_{i-1}, what the paths alive are worth
        };

        /// Bracket of the CPU's bisection, wrong_way_survival(): [-80, 80].
        constexpr Real kWrongWayLow = -80.0, kWrongWayHigh = 80.0;

        /// Newton passes queued between two reads of the search's state:
        /// Newton takes 3 to 5 a date (#281), so a date is one round.
        constexpr int kWrongWayRound = 8;

        /// The partials of a pass folded in block order, card by card (the
        /// same bits as the host's fold of #281 and on one card or two), then
        /// the host's step of the root search, one subset per thread: after
        /// the first pass of a date the bracket check and the start, after a
        /// Newton pass the step, kept in the bracket. Writes the next pass's
        /// k1 and whether every subset is done.
        __global__ void wrong_way_fold_kernel(WrongWayFold f)
        {
            const int S = f.subsets;
            if (f.newton && f.params[5 * S] != 0.0)
                return;
            Real *c = f.state, *lo = f.state + S, *hi = f.state + 2 * S, *done = f.state + 3 * S,
                 *error = f.state + 4 * S, *alive = f.state + 5 * S + 1;
            for (int s = threadIdx.x; s < S; s += blockDim.x)
            {
                Real sums[3] = {0.0, 0.0, 0.0};
                for (int k = 0; k < f.n_parts; ++k)
                    for (uint64_t b = 0; b < f.blocks[k]; ++b)
                        for (int m = 0; m < 3; ++m)
                            sums[m] = __dadd_rn(sums[m], f.parts[k][(static_cast<uint64_t>(s) * f.blocks[k] + b) * 3 + m]);
                if (!f.newton)
                {
                    // At the bracket's low end exp(-k t) is 1 to the bit: the
                    // sum is the worth of the paths alive.
                    alive[s] = sums[0];
                    const Real at_high = __ddiv_rn(sums[2], sums[0]);
                    error[s] = f.target > 1.0 || at_high > f.target ? 1.0 : 0.0;
                    lo[s] = kWrongWayLow;
                    hi[s] = kWrongWayHigh;
                    done[s] = 0.0;
                    // The start: every path at the mean tilt, Σ q exp(-k t̄)
                    // = ρ Σ q. By Jensen's inequality it is below the root.
                    const Real mean_tilt = __ddiv_rn(sums[1], sums[0]);
                    const Real guess = log(__ddiv_rn(-log(f.target), __dmul_rn(mean_tilt, f.dt)));
                    c[s] = isfinite(guess) && guess > kWrongWayLow && guess < kWrongWayHigh ? guess : 0.0;
                }
                else if (done[s] == 0.0)
                {
                    const Real g = __dsub_rn(__ddiv_rn(sums[0], alive[s]), f.target),
                               slope = __ddiv_rn(sums[1], alive[s]);
                    // The CPU's bisection: priced(c) > target moves lo.
                    (g > 0.0 ? lo[s] : hi[s]) = c[s];
                    if (g == 0.0 || fabs(g) <= __dmul_rn(2.0 * DBL_EPSILON, f.target))
                        done[s] = 1.0; // the root, to the rounding of the sum
                    else
                    {
                        Real next = __dadd_rn(c[s], __ddiv_rn(g, slope));
                        if (!(slope > 0.0) || !(next > lo[s] && next < hi[s]))
                            next = __dmul_rn(0.5, __dadd_rn(lo[s], hi[s]));
                        if (fabs(__dsub_rn(next, c[s])) <= __dmul_rn(1e-13, fmax(1.0, fabs(c[s]))) ||
                            __dsub_rn(hi[s], lo[s]) <= 1e-13)
                            done[s] = 1.0;
                        c[s] = next;
                    }
                }
                f.params[3 * S + s] = __dmul_rn(exp(c[s]), f.dt);
                if (f.mirror != nullptr)
                    f.mirror[3 * S + s] = f.params[3 * S + s];
            }
            __syncthreads();
            if (threadIdx.x == 0)
            {
                bool all = true;
                for (int s = 0; s < S; ++s)
                    all = all && done[s] != 0.0;
                f.params[5 * S] = all ? 1.0 : 0.0;
                f.state[5 * S] = f.params[5 * S];
                if (f.mirror != nullptr)
                    f.mirror[5 * S] = f.params[5 * S];
            }
        }

        /// The first pass's parameters of date i on card 0: the scale and
        /// top of the date before (to step the survivals), this date's top,
        /// k1 and k2 at the bracket's ends; and the flag cleared.
        __global__ void wrong_way_prepare_kernel(Real *params, Real *mirror, const Real *scale, const Real *top,
                                                 int S, int n, int i, Real k_low, Real k_high)
        {
            for (int s = threadIdx.x; s < S; s += blockDim.x)
            {
                const size_t row = static_cast<size_t>(s) * n;
                params[s] = i > 0 ? scale[row + i - 1] : 0.0;
                params[S + s] = i > 0 ? top[row + i - 1] : 0.0;
                params[2 * S + s] = top[row + i];
                params[3 * S + s] = k_low;
                params[4 * S + s] = k_high;
            }
            if (threadIdx.x == 0)
                params[5 * S] = 0.0;
            if (mirror != nullptr)
            {
                __syncthreads();
                for (int j = threadIdx.x; j <= 5 * S; j += blockDim.x)
                    mirror[j] = params[j];
            }
        }

        /// The date's solved scale exp(c) dt into the table the netting
        /// set's launch steps the survivals on.
        __global__ void wrong_way_store_kernel(const Real *params, Real *scale, int S, int n, int i)
        {
            for (int s = threadIdx.x; s < S; s += blockDim.x)
                scale[static_cast<size_t>(s) * n + i] = params[3 * S + s];
        }

        /// What the netting set's launch needs of the calibration: per subset
        /// and grid date, the scale exp(c_i) Δt_i and top_i, [s * n + i];
        /// a_i = c_i - top_i of the netting set.
        struct WrongWayTables
        {
            std::vector<Real> scale, top, a;
        };

        /// Selects a device on construction: the first member of a struct
        /// whose device arrays must be allocated there.
        struct OnDevice
        {
            explicit OnDevice(int device) { detail::check(cudaSetDevice(device), "cudaSetDevice"); }
        };

        /// One device's share of the paths during the calibration: the
        /// exponents of every subset at every date, the discount weights, the
        /// survivals, and the passes' parameters and partials.
        struct WrongWayShare
        {
            WrongWayShare(int dev, uint64_t first_block, uint64_t last_block, std::size_t paths, std::size_t S,
                          std::size_t n)
                : device(dev), first(first_block), last(last_block), share(paths), on(dev), e(S * n * paths),
                  discount(n * paths), q(S * paths), params(5 * S + 1), out(std::max(S * n, 3 * S) * (last_block - first_block))
            {
                detail::check(cudaEventCreateWithFlags(&done, cudaEventDisableTiming), "cudaEventCreate");
            }
            ~WrongWayShare()
            {
                cudaSetDevice(device); // the arrays are freed after, on their device
                cudaEventDestroy(done);
            }
            WrongWayShare(const WrongWayShare &) = delete;
            WrongWayShare &operator=(const WrongWayShare &) = delete;

            int device;
            uint64_t first, last;
            std::size_t share;
            OnDevice on;
            DeviceArray<Real> e, discount, q, params, out;
            cudaEvent_t done = nullptr; ///< recorded after this card's last queued step
        };

        /// S(t_i) / S(t_{i-1}) of every grid date, as period_survival().
        std::vector<Real> period_survivals(const std::vector<Real> &survival)
        {
            std::vector<Real> out;
            Real before = 1.0;
            for (const Real s : survival)
            {
                out.push_back(before > 0.0 ? s / before : 1.0);
                before = s;
            }
            return out;
        }

        /**
         * a(t) of wrong_way_survival() for the netting set and each subset,
         * solved on the devices on all the paths (#281, end of lot G8).
         *
         * The exponents b V of every path, subset and grid date stay on the
         * devices; date by date, card 0 folds the logical blocks' partial
         * sums in block order, card by card (the same bits on one card or
         * two: the other cards' partials are copied to it), and solves
         *
         *   Σ_p D_i q_{i-1} exp(-exp(c) Δt exp(b V - top)) = S(t_i) / S(t_{i-1}) Σ_p D_i q_{i-1}
         *
         * for c by Newton's method kept inside the bracket [-80, 80] of the
         * CPU's bisection, falling back on bisection when a step leaves it:
         * the CPU needs about 50 passes over the paths per date, Newton 3 to
         * 5. The bracket's ends refuse what the CPU refuses, with its words.
         *
         * The search's steps run on card 0 too (#753): a date's passes, the
         * copies between the cards and the folds are queued without a host
         * synchronisation, in rounds of kWrongWayRound Newton passes that do
         * nothing once every subset is solved, and the host reads the
         * search's state once a date (once a round). With one host round
         * trip per pass, ~1,200 for 198 dates, a card busy with other
         * processes made each tiny pass wait for a time slice: 0.23 s quiet,
         * 2.4-3.2 s shared.
         */
        WrongWayTables solve_wrong_way(const ExposureGpuRequest &req, const NettingSetGpuRequest &netting,
                                       std::size_t S, std::vector<std::unique_ptr<WrongWayShare>> *keep = nullptr)
        {
            const std::size_t n = req.program->dates, K = netting.trades.size();
            const uint64_t N = req.paths, n_blocks = L::count(N);
            const std::vector<int> devs = req.devices.empty() ? std::vector<int>{0} : req.devices;
            const std::size_t used = static_cast<std::size_t>(std::min<uint64_t>(devs.size(), n_blocks));
            std::vector<std::unique_ptr<WrongWayShare>> shares;
            for (std::size_t k = 0; k < used; ++k)
            {
                const uint64_t first = n_blocks * k / used, last = n_blocks * (k + 1) / used;
                const std::size_t paths =
                    static_cast<std::size_t>(std::min(N, last * L::kUnitsPerBlock) - first * L::kUnitsPerBlock);
                detail::require_device(devs[k]);
                const std::size_t need = (S * n + n + S) * paths * sizeof(Real);
                if (need > free_memory(devs[k]) / 2)
                    throw GpuUnavailable("exposure on GPU: wrong-way risk keeps the value of " +
                                         std::to_string(paths) + " paths at " + std::to_string(n) + " dates (" +
                                         std::to_string(S) + " netting sets) on the device, " +
                                         std::to_string(need >> 20) +
                                         " MiB, more than half of what is free: fewer paths, or the CPU");
                shares.push_back(std::make_unique<WrongWayShare>(devs[k], first, last, paths, S, n));
            }

            // The exponents, each device on its own thread.
            const bool subsets = S > 1;
            const auto job = [&](int device, uint64_t first, uint64_t last)
            {
                detail::check(cudaSetDevice(device), "cudaSetDevice");
                WrongWayShare *mine = nullptr;
                for (const auto &sh : shares)
                    if (sh->first == first)
                        mine = sh.get();
                const DeviceProgram program(*req.program);
                const DeviceDynamics dynamics(*req.dynamics);
                const DeviceArray<int> trades(netting.trades);
                const std::size_t cells = 2 * n + (subsets ? K * n : 0);
                const uint64_t per_launch =
                    blocks_per_launch(device, cells * sizeof(Real), last - first, req.max_blocks_per_launch);
                const std::size_t rows = static_cast<std::size_t>(per_launch) * L::kUnitsPerBlock;
                const DeviceArray<Real> scratch(rows * cells);
                for (uint64_t b = first; b < last; b += per_launch)
                {
                    const uint64_t launch_blocks = std::min(per_launch, last - b);
                    const uint64_t first_path = b * L::kUnitsPerBlock;
                    const uint64_t count = std::min(N, (b + launch_blocks) * L::kUnitsPerBlock) - first_path;
                    wrong_way_value_kernel<<<grid_of(count), L::kThreadsPerBlock>>>(
                        program.view(), dynamics.view(), trades.get(), static_cast<int>(K), subsets,
                        netting.wrong_way_b, req.seed, first_path, static_cast<uint32_t>(count), rows,
                        scratch.get(), mine->e.get(), mine->discount.get(), mine->share,
                        static_cast<std::size_t>(first_path - first * L::kUnitsPerBlock));
                    detail::check(cudaGetLastError(), "kernel launch");
                }
                detail::check(cudaDeviceSynchronize(), "cudaDeviceSynchronize");
            };
            share_blocks(devs, n_blocks, job);

            // The largest exponent of every (subset, date): exp(b V - top)
            // cannot overflow, as on the CPU.
            std::vector<Real> top(S * n, -std::numeric_limits<Real>::infinity());
            for (const auto &sh : shares)
            {
                detail::check(cudaSetDevice(sh->device), "cudaSetDevice");
                const uint64_t blocks = sh->last - sh->first;
                wrong_way_top_kernel<<<static_cast<unsigned>(S * n * blocks), L::kThreadsPerBlock>>>(
                    sh->e.get(), sh->share, blocks, sh->out.get());
                detail::check(cudaGetLastError(), "kernel launch");
                std::vector<Real> partial(S * n * blocks);
                detail::check(cudaMemcpy(partial.data(), sh->out.get(), partial.size() * sizeof(Real),
                                         cudaMemcpyDeviceToHost),
                              "cudaMemcpy");
                for (std::size_t row = 0; row < S * n; ++row)
                    for (uint64_t b = 0; b < blocks; ++b)
                        top[row] = std::max(top[row], partial[row * blocks + b]);
            }

            // Card 0 holds the search: the tops and solved scales of every
            // (subset, date), the search's state, and the other cards'
            // partials copied to it pass by pass.
            if (shares.size() > static_cast<std::size_t>(kMaxWrongWayDevices))
                throw GpuUnavailable("exposure on GPU: wrong-way risk on more than " +
                                     std::to_string(kMaxWrongWayDevices) + " cards");
            WrongWayShare &zero = *shares.front();
            detail::check(cudaSetDevice(zero.device), "cudaSetDevice");
            std::size_t gathered = 0;
            for (std::size_t k = 1; k < shares.size(); ++k)
                gathered += 3 * S * (shares[k]->last - shares[k]->first);
            const DeviceArray<Real> top_on_card(top), state(6 * S + 1), scale(S * n);
            // The two cards share no peer access on this server (nvidia-smi
            // topo: "SYS", peer-to-peer "not supported"), and a peer copy then
            // goes through a host buffer the driver synchronises: the
            // exchange is pinned host memory, written and read by DMA queued
            // on each card's stream, the partials read in place by the fold.
            const bool several = shares.size() > 1;
            const MappedHostArray<Real> gather(gathered), mirror(several ? 5 * S + 1 : 0);
            WrongWayFold fold{};
            fold.n_parts = static_cast<int>(shares.size());
            fold.subsets = static_cast<int>(S);
            fold.params = zero.params.get();
            fold.mirror = mirror.get();
            fold.state = state.get();
            for (std::size_t k = 0, at = 0; k < shares.size(); ++k)
            {
                fold.blocks[k] = shares[k]->last - shares[k]->first;
                fold.parts[k] = k == 0 ? zero.out.get() : gather.get() + at;
                if (k > 0)
                    at += 3 * S * fold.blocks[k];
            }
            const unsigned search_threads = static_cast<unsigned>(std::min<std::size_t>(1024, (S + 31) / 32 * 32));

            // Card 0's parameters (mirrored in host memory by its last queued
            // kernel) to the other cards; a card's next pass waits for them.
            const auto broadcast = [&]
            {
                if (!several)
                    return;
                detail::check(cudaSetDevice(zero.device), "cudaSetDevice");
                detail::check(cudaEventRecord(zero.done, 0), "cudaEventRecord");
                for (std::size_t k = 1; k < shares.size(); ++k)
                {
                    WrongWayShare &sh = *shares[k];
                    detail::check(cudaSetDevice(sh.device), "cudaSetDevice");
                    detail::check(cudaStreamWaitEvent(0, zero.done, 0), "cudaStreamWaitEvent");
                    detail::check(cudaMemcpyAsync(sh.params.get(), mirror.get(), (5 * S + 1) * sizeof(Real),
                                                  cudaMemcpyHostToDevice, 0),
                                  "cudaMemcpyAsync");
                }
            };
            // One pass on every card; the other cards' partials go to host memory and
            // card 0 folds them with the search's step: queued, no host synchronisation.
            const auto pass = [&](int date, bool advance, bool newton, Real target, Time dt)
            {
                for (std::size_t k = 0; k < shares.size(); ++k)
                {
                    WrongWayShare &sh = *shares[k];
                    detail::check(cudaSetDevice(sh.device), "cudaSetDevice");
                    WrongWayPass w{sh.e.get(), sh.discount.get(), sh.q.get(),          sh.share,           static_cast<int>(n),
                                   date,       advance,           newton,              sh.params.get(), static_cast<int>(S),
                                   sh.last - sh.first, sh.out.get()};
                    wrong_way_pass_kernel<<<static_cast<unsigned>(S * (sh.last - sh.first)), L::kThreadsPerBlock>>>(w);
                    detail::check(cudaGetLastError(), "kernel launch");
                    if (k > 0)
                    {
                        detail::check(cudaMemcpyAsync(const_cast<Real *>(fold.parts[k]), sh.out.get(),
                                                      3 * S * fold.blocks[k] * sizeof(Real), cudaMemcpyDeviceToHost,
                                                      0),
                                      "cudaMemcpyAsync");
                        detail::check(cudaEventRecord(sh.done, 0), "cudaEventRecord");
                    }
                }
                detail::check(cudaSetDevice(zero.device), "cudaSetDevice");
                for (std::size_t k = 1; k < shares.size(); ++k)
                    detail::check(cudaStreamWaitEvent(0, shares[k]->done, 0), "cudaStreamWaitEvent");
                fold.target = target;
                fold.dt = dt;
                fold.newton = newton;
                wrong_way_fold_kernel<<<1, search_threads>>>(fold);
                detail::check(cudaGetLastError(), "kernel launch");
                broadcast();
            };

            // Every survival starts at 1.
            {
                for (const auto &sh : shares)
                {
                    const std::vector<Real> ones(sh->share, 1.0);
                    detail::check(cudaSetDevice(sh->device), "cudaSetDevice");
                    for (std::size_t s = 0; s < S; ++s)
                        detail::check(cudaMemcpy(sh->q.get() + s * sh->share, ones.data(), sh->share * sizeof(Real),
                                                 cudaMemcpyHostToDevice),
                                      "cudaMemcpy");
                }
            }

            WrongWayTables out;
            out.scale.assign(S * n, 0.0);
            out.top = top;
            out.a.assign(n, 0.0);
            std::vector<Real> status(5 * S + 1);
            const std::vector<Real> targets = period_survivals(netting.survival_target);
            Time last = 0.0;
            for (std::size_t i = 0; i < n; ++i)
            {
                const Time dt = netting.times[i] - last;
                last = netting.times[i];
                const Real target = targets[i];
                // The scale and top of the date before, to step the paths on,
                // and the bracket's ends for the first pass.
                detail::check(cudaSetDevice(zero.device), "cudaSetDevice");
                wrong_way_prepare_kernel<<<1, search_threads>>>(zero.params.get(), mirror.get(), scale.get(),
                                                                top_on_card.get(),
                                                                static_cast<int>(S), static_cast<int>(n),
                                                                static_cast<int>(i), std::exp(kWrongWayLow) * dt,
                                                                std::exp(kWrongWayHigh) * dt);
                detail::check(cudaGetLastError(), "kernel launch");
                broadcast();
                pass(static_cast<int>(i), i > 0, false, target, dt);
                // At most 100 Newton passes, as the host's search had; the
                // host reads the state once a round.
                for (int iterations = 0, round = 0; iterations < 100; ++round)
                {
                    const int passes = std::min(kWrongWayRound, 100 - iterations);
                    for (int p = 0; p < passes; ++p)
                        pass(static_cast<int>(i), false, true, target, dt);
                    iterations += passes;
                    detail::check(cudaSetDevice(zero.device), "cudaSetDevice");
                    detail::check(cudaMemcpy(status.data(), state.get(), status.size() * sizeof(Real),
                                             cudaMemcpyDeviceToHost),
                                  "cudaMemcpy");
                    if (round == 0)
                        for (std::size_t s = 0; s < S; ++s)
                            if (status[4 * S + s] != 0.0)
                                throw InvalidInput(
                                    "wrong-way risk: no hazard level gives the market survival at t=" +
                                    std::to_string(netting.times[i]) +
                                    " (the survival curve rises there, or b is so large that the default "
                                    "probability of the period would sit on a handful of paths)");
                    if (status[5 * S] != 0.0)
                        break;
                }
                wrong_way_store_kernel<<<1, search_threads>>>(zero.params.get(), scale.get(), static_cast<int>(S),
                                                              static_cast<int>(n), static_cast<int>(i));
                detail::check(cudaGetLastError(), "kernel launch");
                out.a[i] = status[0] - top[i];
            }
            detail::check(cudaSetDevice(zero.device), "cudaSetDevice");
            detail::check(cudaMemcpy(out.scale.data(), scale.get(), out.scale.size() * sizeof(Real),
                                     cudaMemcpyDeviceToHost),
                          "cudaMemcpy");
            if (keep != nullptr)
                *keep = std::move(shares);
            return out;
        }

        // ── The calibration's noise in the wrong-way sums (#781) ──────────

        /// Each path's survival in place of its exponents, stepped as the
        /// netting set's launch steps it: e[(s n + i) share + u] becomes q_i.
        __global__ void wrong_way_survival_kernel(Real *e, const Real *scale, const Real *top, size_t share, int n,
                                                  int S)
        {
            const uint64_t t = static_cast<uint64_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (t >= static_cast<uint64_t>(S) * share)
                return;
            const uint64_t s = t / share, u = t % share;
            Real q = 1.0;
            for (int i = 0; i < n; ++i)
            {
                Real &cell = e[(s * n + i) * share + u];
                q = wrong_way_step(q, cell, scale[s * n + i], top[s * n + i]);
                cell = q;
            }
        }

        /**
         * One date of hazard_calibration_influence()'s backward pass, for
         * every noisy sum k (CUDA block k * blocks + logical block): first
         * date + 1's update with its multiplier y, y D (q - ρ q_before)
         * taken off carried and noise, ρ = S(t_i) / S(t_{i-1}); then, at
         * `date` >= 0, d~ = d q + carried (carried keeps it) and the
         * partials Σ d~ h and Σ D q h of the
         * multiplier, h = ln q_{i-1} - ln q_i. d is the derivative of the
         * sum Σ_r A_r (q_{r-1} - q_r) + B_r q_{r-1} in q_i: -A_r + A_{r+1} +
         * B_{r+1} at reporting date r, 0 elsewhere; the terms are A for the
         * positive sums and B for the negative one.
         */
        struct NoisePass
        {
            const Real *q;     ///< the survivals, [(s n + i) share + u]
            const Real *discount; ///< the discount weights, [i share + u]
            const Real *terms; ///< [(k m + r) share + u]
            Real *carried, *noise; ///< [k share + u]
            const int *subset;     ///< per sum, whose survival
            const int *negative;   ///< per sum, 1 when its terms are B
            const int *reporting;  ///< per grid date, its reporting date or -1
            const Real *target;    ///< per grid date, S(t_i) / S(t_{i-1})
            const Real *y;         ///< per sum, date + 1's multiplier
            size_t share;
            int n, m, date, sums;
            bool apply;
            uint64_t blocks;
            Real *out; ///< [(k blocks + b) 2 + c]
        };

        __global__ void __launch_bounds__(L::kThreadsPerBlock) wrong_way_noise_kernel(NoisePass w)
        {
            const uint64_t k = blockIdx.x / w.blocks, lb = blockIdx.x % w.blocks;
            const uint64_t s = static_cast<uint64_t>(w.subset[k]);
            const Real *q = w.q + s * static_cast<uint64_t>(w.n) * w.share;
            const Real *terms = w.terms + k * static_cast<uint64_t>(w.m) * w.share;
            Real *carried = w.carried + k * w.share, *noise = w.noise + k * w.share;
            const bool negative = w.negative[k] != 0;
            const int r = w.date >= 0 ? w.reporting[w.date] : -1;
            Real a0 = 0.0, a1 = 0.0;
            for (int j = 0; j < L::kUnitsPerThread; ++j)
            {
                const uint64_t u = lb * L::kUnitsPerBlock + threadIdx.x + static_cast<uint64_t>(j) * L::kThreadsPerBlock;
                if (u >= w.share)
                    continue;
                Real c = carried[u];
                if (w.apply)
                {
                    const int later = w.date + 1;
                    const Real ql = q[static_cast<uint64_t>(later) * w.share + u];
                    const Real qb = later > 0 ? q[static_cast<uint64_t>(later - 1) * w.share + u] : 1.0;
                    const Real residual =
                        __dmul_rn(__dmul_rn(w.y[k], w.discount[static_cast<uint64_t>(later) * w.share + u]),
                                  __dsub_rn(ql, __dmul_rn(w.target[later], qb)));
                    c = __dsub_rn(c, residual);
                    noise[u] = __dsub_rn(noise[u], residual);
                }
                if (w.date >= 0)
                {
                    const Real now = q[static_cast<uint64_t>(w.date) * w.share + u];
                    const Real before = w.date > 0 ? q[static_cast<uint64_t>(w.date - 1) * w.share + u] : 1.0;
                    // A path whose survival underflowed to zero weighs nothing.
                    const Real h = now > 0.0 ? __dsub_rn(log(before), log(now)) : 0.0;
                    Real d = 0.0;
                    if (r >= 0)
                    {
                        const Real next = r + 1 < w.m ? terms[static_cast<uint64_t>(r + 1) * w.share + u] : 0.0;
                        d = negative ? next : __dadd_rn(-terms[static_cast<uint64_t>(r) * w.share + u], next);
                    }
                    c = __dadd_rn(__dmul_rn(d, now), c);
                    a0 += c * h;
                    a1 += w.discount[static_cast<uint64_t>(w.date) * w.share + u] * now * h;
                }
                carried[u] = c;
            }
            __shared__ Real tree[2][L::kThreadsPerBlock];
            tree[0][threadIdx.x] = a0;
            tree[1][threadIdx.x] = a1;
            __syncthreads();
            for (unsigned half = L::kThreadsPerBlock / 2; half > 0; half /= 2)
            {
                if (threadIdx.x < half)
                    for (int c = 0; c < 2; ++c)
                        tree[c][threadIdx.x] += tree[c][threadIdx.x + half];
                __syncthreads();
            }
            if (threadIdx.x == 0)
                for (int c = 0; c < 2; ++c)
                    w.out[blockIdx.x * 2 + c] = tree[c][0];
        }

        /// The multipliers of a date on card 0: every card's partials folded
        /// in block order, card by card, y = Σ d~ h / Σ D q h (0 when no path
        /// can default in the period), mirrored for the other cards.
        struct NoiseFold
        {
            const Real *parts[kMaxWrongWayDevices];
            uint64_t blocks[kMaxWrongWayDevices];
            int n_parts, sums;
            Real *y, *mirror;
        };

        __global__ void wrong_way_noise_fold_kernel(NoiseFold f)
        {
            for (int k = threadIdx.x; k < f.sums; k += blockDim.x)
            {
                Real on_mean = 0.0, on_survival = 0.0;
                for (int c = 0; c < f.n_parts; ++c)
                    for (uint64_t b = 0; b < f.blocks[c]; ++b)
                    {
                        const Real *p = f.parts[c] + (static_cast<uint64_t>(k) * f.blocks[c] + b) * 2;
                        on_mean = __dadd_rn(on_mean, p[0]);
                        on_survival = __dadd_rn(on_survival, p[1]);
                    }
                f.y[k] = on_survival > 0.0 ? __ddiv_rn(on_mean, on_survival) : 0.0;
                if (f.mirror != nullptr)
                    f.mirror[k] = f.y[k];
            }
        }

        /// One card's buffers for the noise and the Euler shares (#781).
        struct NoiseShare
        {
            NoiseShare(int dev, uint64_t first_block, uint64_t last_block, std::size_t paths, std::size_t sums,
                       std::size_t m, bool backward)
                : device(dev), first(first_block), last(last_block), share(paths), on(dev),
                  terms(backward ? sums * m * paths : 0), x(sums * paths), carried(backward ? sums * paths : 0),
                  noise(backward ? sums * paths : 0), y(backward ? sums : 0),
                  out(backward ? 2 * sums * (last_block - first_block) : 0)
            {
                if (backward)
                {
                    detail::check(cudaMemset(carried.get(), 0, sums * paths * sizeof(Real)), "cudaMemset");
                    detail::check(cudaMemset(noise.get(), 0, sums * paths * sizeof(Real)), "cudaMemset");
                }
                detail::check(cudaEventCreateWithFlags(&done, cudaEventDisableTiming), "cudaEventCreate");
            }
            ~NoiseShare()
            {
                cudaSetDevice(device);
                cudaEventDestroy(done);
            }
            NoiseShare(const NoiseShare &) = delete;
            NoiseShare &operator=(const NoiseShare &) = delete;

            int device;
            uint64_t first, last;
            std::size_t share;
            OnDevice on;
            DeviceArray<Real> terms, x, carried, noise, y, out;
            cudaEvent_t done = nullptr;
        };

        /**
         * hazard_calibration_influence() on the devices (#781): the
         * multipliers y_i date by date, backward, each a fold over all the
         * paths on card 0; per path, its share of each sum's noise, left in
         * NoiseShare::noise. Every survival is first rebuilt in place of the
         * exponents the calibration kept. Queued without a host
         * synchronisation, as the calibration's passes.
         */
        void wrong_way_noise(const NettingSetGpuRequest &netting, const WrongWayTables &tables,
                             const std::vector<std::unique_ptr<WrongWayShare>> &survival,
                             const std::vector<std::unique_ptr<NoiseShare>> &shares, std::size_t S,
                             const std::vector<int> &subset_of, const std::vector<int> &negative)
        {
            const std::size_t n = netting.times.size(), m = netting.plan.reporting.size(), sums = subset_of.size();
            std::vector<int> reporting(n, -1);
            for (std::size_t r = 0; r < m; ++r)
                reporting[static_cast<std::size_t>(netting.plan.reporting[r])] = static_cast<int>(r);
            if (shares.size() > static_cast<std::size_t>(kMaxWrongWayDevices))
                throw GpuUnavailable("exposure on GPU: wrong-way risk on more than " +
                                     std::to_string(kMaxWrongWayDevices) + " cards");
            struct Inputs
            {
                Inputs(int dev, const std::vector<int> &s, const std::vector<int> &neg, const std::vector<int> &rep,
                       const std::vector<Real> &t, const std::vector<Real> &sc, const std::vector<Real> &tp)
                    : device(dev), on(dev), subset(s), negative(neg), reporting(rep), target(t), scale(sc), top(tp)
                {
                }
                ~Inputs() { cudaSetDevice(device); }
                Inputs(const Inputs &) = delete;
                Inputs &operator=(const Inputs &) = delete;
                int device;
                OnDevice on;
                DeviceArray<int> subset, negative, reporting;
                DeviceArray<Real> target, scale, top;
            };
            std::vector<std::unique_ptr<Inputs>> inputs;
            for (std::size_t k = 0; k < shares.size(); ++k)
            {
                detail::check(cudaSetDevice(shares[k]->device), "cudaSetDevice");
                inputs.push_back(std::make_unique<Inputs>(shares[k]->device, subset_of, negative, reporting,
                                                          period_survivals(netting.survival_target), tables.scale, tables.top));
                const std::size_t threads = S * shares[k]->share;
                wrong_way_survival_kernel<<<grid_of(threads), L::kThreadsPerBlock>>>(
                    survival[k]->e.get(), inputs[k]->scale.get(), inputs[k]->top.get(), shares[k]->share,
                    static_cast<int>(n), static_cast<int>(S));
                detail::check(cudaGetLastError(), "kernel launch");
            }
            NoiseShare &zero = *shares.front();
            std::size_t gathered = 0;
            for (std::size_t k = 1; k < shares.size(); ++k)
                gathered += 2 * sums * (shares[k]->last - shares[k]->first);
            const bool several = shares.size() > 1;
            const MappedHostArray<Real> gather(gathered), mirror(several ? sums : 0);
            NoiseFold fold{};
            fold.n_parts = static_cast<int>(shares.size());
            fold.sums = static_cast<int>(sums);
            fold.y = zero.y.get();
            fold.mirror = mirror.get();
            for (std::size_t k = 0, at = 0; k < shares.size(); ++k)
            {
                fold.blocks[k] = shares[k]->last - shares[k]->first;
                fold.parts[k] = k == 0 ? zero.out.get() : gather.get() + at;
                if (k > 0)
                    at += 2 * sums * fold.blocks[k];
            }
            const unsigned fold_threads = static_cast<unsigned>(std::min<std::size_t>(1024, (sums + 31) / 32 * 32));
            for (int date = static_cast<int>(n) - 1; date >= -1; --date)
            {
                for (std::size_t k = 0; k < shares.size(); ++k)
                {
                    NoiseShare &sh = *shares[k];
                    detail::check(cudaSetDevice(sh.device), "cudaSetDevice");
                    NoisePass w{survival[k]->e.get(),
                                survival[k]->discount.get(),
                                sh.terms.get(),
                                sh.carried.get(),
                                sh.noise.get(),
                                inputs[k]->subset.get(),
                                inputs[k]->negative.get(),
                                inputs[k]->reporting.get(),
                                inputs[k]->target.get(),
                                sh.y.get(),
                                sh.share,
                                static_cast<int>(n),
                                static_cast<int>(m),
                                date,
                                static_cast<int>(sums),
                                date + 1 < static_cast<int>(n),
                                sh.last - sh.first,
                                sh.out.get()};
                    wrong_way_noise_kernel<<<static_cast<unsigned>(sums * (sh.last - sh.first)), L::kThreadsPerBlock>>>(w);
                    detail::check(cudaGetLastError(), "kernel launch");
                    if (k > 0 && date >= 0)
                    {
                        detail::check(cudaMemcpyAsync(const_cast<Real *>(fold.parts[k]), sh.out.get(),
                                                      2 * sums * fold.blocks[k] * sizeof(Real), cudaMemcpyDeviceToHost,
                                                      0),
                                      "cudaMemcpyAsync");
                        detail::check(cudaEventRecord(sh.done, 0), "cudaEventRecord");
                    }
                }
                if (date < 0)
                    break;
                detail::check(cudaSetDevice(zero.device), "cudaSetDevice");
                for (std::size_t k = 1; k < shares.size(); ++k)
                    detail::check(cudaStreamWaitEvent(0, shares[k]->done, 0), "cudaStreamWaitEvent");
                wrong_way_noise_fold_kernel<<<1, fold_threads>>>(fold);
                detail::check(cudaGetLastError(), "kernel launch");
                if (several)
                {
                    detail::check(cudaEventRecord(zero.done, 0), "cudaEventRecord");
                    for (std::size_t k = 1; k < shares.size(); ++k)
                    {
                        NoiseShare &sh = *shares[k];
                        detail::check(cudaSetDevice(sh.device), "cudaSetDevice");
                        detail::check(cudaStreamWaitEvent(0, zero.done, 0), "cudaStreamWaitEvent");
                        detail::check(cudaMemcpyAsync(sh.y.get(), mirror.get(), sums * sizeof(Real),
                                                      cudaMemcpyHostToDevice, 0),
                                      "cudaMemcpyAsync");
                    }
                }
            }
            for (const auto &sh : shares)
            {
                detail::check(cudaSetDevice(sh->device), "cudaSetDevice");
                detail::check(cudaDeviceSynchronize(), "cudaDeviceSynchronize");
            }
        }

        /// The samples of the noisy errors and of the Euler shares, per path
        /// of a card's share (#781): segment 0 the netting set's two sums
        /// plus their noise; 1 + s subset s's positive sum (trade j alone at
        /// s = 2j, the incremental one at 2j + 1) plus its noise; then each
        /// trade's share, and in `value` the share plus its noise.
        struct NoiseUnit
        {
            const Real *x, *noise; // [k share + u]; noise null for zeros
            uint64_t share;
            uint64_t subsets, shares;

            __device__ Real with(uint64_t k, uint64_t u) const
            {
                const Real v = x[k * share + u];
                return noise != nullptr ? __dadd_rn(v, noise[k * share + u]) : v;
            }

            __device__ ExposureSample operator()(uint64_t segment, uint64_t u) const
            {
                if (segment == 0)
                    return {with(0, u), with(1, u), 0.0};
                if (segment <= subsets)
                {
                    const uint64_t s = segment - 1;
                    if (s % 2 == 0)
                        return {with(2 + s, u), 0.0, 0.0};
                    // The netting set minus the netting set without trade j,
                    // path by path, each with its own noise.
                    const Real dx = __dsub_rn(x[u], x[(2 + s) * share + u]);
                    const Real dn = noise != nullptr ? __dsub_rn(noise[u], noise[(2 + s) * share + u]) : 0.0;
                    return {__dadd_rn(dx, dn), 0.0, 0.0};
                }
                const uint64_t k = 2 + subsets + (segment - 1 - subsets);
                return {x[k * share + u], 0.0, with(k, u)};
            }
        };
    } // namespace

    int simulate_exposure_cube(const ExposureGpuRequest &req, const ExposureCubeTarget &target)
    {
        require(req);
        const std::size_t n = req.program->dates, K = req.program->trades.size();
        const bool flows = !target.cashflows.empty();
        if (target.discount_weight == nullptr || target.values.size() != K || (flows && target.cashflows.size() != K))
            throw InvalidInput("exposure on GPU: the cube needs one matrix per trade");
        const bool simm = target.simm != nullptr;
        if (simm != (target.simm_posted != nullptr))
            throw InvalidInput("exposure on GPU: SIMM is computed received and posted, both or neither");
        if (simm && (target.simm_maturities == nullptr || target.simm_maturities->times.size() != n))
            throw InvalidInput("exposure on GPU: SIMM needs the bonds' maturities, on the program's grid");
        const uint64_t N = req.paths;

        const auto job = [&](int device, uint64_t first, uint64_t last)
        {
            detail::require_device(device);
            detail::check(cudaSetDevice(device), "cudaSetDevice");
            const DeviceProgram program(*req.program);
            const DeviceDynamics dynamics(*req.dynamics);
            // State, weight, the values (and flows) of every trade, and SIMM
            // received and posted.
            const std::size_t matrices = 2 + K * (flows ? 2 : 1) + (simm ? 2 : 0);
            const std::size_t path_bytes = matrices * n * sizeof(Real) + (simm ? K * sizeof(int) : 0);
            const uint64_t per_launch =
                blocks_per_launch(device, path_bytes, last - first, req.max_blocks_per_launch);
            const std::size_t rows = static_cast<std::size_t>(per_launch) * L::kUnitsPerBlock;
            const DeviceArray<Real> state(rows * n), weight(rows * n), values(K * rows * n),
                cashflows(flows ? K * rows * n : 0), margin(simm ? 2 * rows * n : 0);
            const DeviceArray<int> exercised(simm ? K * rows : 0);
            const std::vector<Time> none;
            const DeviceArray<Time> times(simm ? target.simm_maturities->times : none),
                exp_to(simm ? target.simm_maturities->exps : none),
                accrued_to(simm ? target.simm_maturities->accrued : none),
                option_bond_to(simm ? target.simm_maturities->option_bonds : none);
            for (uint64_t b = first; b < last; b += per_launch)
            {
                // Never past `last`: the blocks after it are another device's.
                const uint64_t launch_blocks = std::min(per_launch, last - b);
                const uint64_t first_path = b * L::kUnitsPerBlock;
                const uint64_t count = std::min(N, (b + launch_blocks) * L::kUnitsPerBlock) - first_path;
                cube_kernel<<<grid_of(count), L::kThreadsPerBlock>>>(program.view(), dynamics.view(), req.seed,
                                                                     first_path, static_cast<uint32_t>(count), rows,
                                                                     state.get(), weight.get(), values.get(),
                                                                     cashflows.get());
                detail::check(cudaGetLastError(), "kernel launch");
                if (simm)
                {
                    simm_kernel<<<grid_of(count), L::kThreadsPerBlock>>>(
                        program.view(), {times.get(), exp_to.get(), accrued_to.get(), option_bond_to.get()},
                        target.simm_table, static_cast<uint32_t>(count), rows, state.get(), exercised.get(),
                        margin.get(), static_cast<std::size_t>(count) * n);
                    detail::check(cudaGetLastError(), "kernel launch");
                }
                const std::size_t cells = static_cast<std::size_t>(count) * n;
                const std::size_t at = static_cast<std::size_t>(first_path) * n;
                if (simm)
                {
                    detail::check(cudaMemcpy(target.simm + at, margin.get(), cells * sizeof(Real),
                                             cudaMemcpyDeviceToHost),
                                  "cudaMemcpy");
                    detail::check(cudaMemcpy(target.simm_posted + at, margin.get() + cells, cells * sizeof(Real),
                                             cudaMemcpyDeviceToHost),
                                  "cudaMemcpy");
                }
                detail::check(cudaMemcpy(target.discount_weight + at, weight.get(), cells * sizeof(Real),
                                         cudaMemcpyDeviceToHost),
                              "cudaMemcpy");
                for (std::size_t k = 0; k < K; ++k)
                {
                    detail::check(cudaMemcpy(target.values[k] + at, values.get() + k * cells, cells * sizeof(Real),
                                             cudaMemcpyDeviceToHost),
                                  "cudaMemcpy");
                    if (flows)
                        detail::check(cudaMemcpy(target.cashflows[k] + at, cashflows.get() + k * cells,
                                                 cells * sizeof(Real), cudaMemcpyDeviceToHost),
                                      "cudaMemcpy");
                }
            }
        };
        return share_blocks(req.devices, L::count(N), job);
    }

    NettingSetGpuProfile simulate_netting_set(const ExposureGpuRequest &req, const NettingSetGpuRequest &netting)
    {
        require(req);
        const std::size_t n = req.program->dates, m = netting.plan.reporting.size();
        const CollateralPlan &plan = netting.plan;
        if (netting.trades.empty() || m == 0)
            throw InvalidInput("exposure on GPU: the netting set has no trade or no reporting date");
        for (const int k : netting.trades)
            if (k < 0 || static_cast<std::size_t>(k) >= req.program->trades.size())
                throw InvalidInput("exposure on GPU: trade index out of range");
        for (const int i : plan.reporting)
            if (i < 0 || static_cast<std::size_t>(i) >= n)
                throw InvalidInput("exposure on GPU: reporting date out of the grid");
        if (netting.collateralised && (plan.lagged.size() != n || plan.is_call_date.size() != n))
            throw InvalidInput("exposure on GPU: the collateral plan is not on the program's grid");
        const auto per_reporting_date = [m](const std::vector<Real> &v)
        { return v.empty() || v.size() == m; };
        if (!per_reporting_date(netting.initial_margin_received) ||
            !per_reporting_date(netting.initial_margin_posted) || !per_reporting_date(netting.positive_weights) ||
            !per_reporting_date(netting.negative_weights) || !per_reporting_date(netting.unilateral_weights) || !per_reporting_date(netting.funding_positive_weights) ||
            !per_reporting_date(netting.funding_negative_weights) || !per_reporting_date(netting.collateral_weights))
            throw InvalidInput("exposure on GPU: margins and weights need one value per reporting date");
        const std::size_t K = netting.trades.size();
        const bool margined = !netting.initial_margin_received.empty() || !netting.initial_margin_posted.empty();
        const bool fitted_margin = netting.margin_fit.has_value();
        const bool dynamic_margin = netting.dynamic_margin || fitted_margin;
        if (fitted_margin)
        {
            const MarginFitRequest &fit = *netting.margin_fit;
            if (!netting.collateralised || margined || netting.dynamic_margin)
                throw InvalidInput("exposure on GPU: an initial margin fitted on the paths needs the collateral "
                                   "and replaces the margin profiles and the margin model");
            if (fit.times.size() != n || fit.trade_values_today.size() != K || !(fit.margin_period_of_risk > 0.0))
                throw InvalidInput("exposure on GPU: fitting the initial margin needs the grid's times, the "
                                   "margin period of risk and each trade's value today");
            if (fit.simm && (fit.simm_maturities == nullptr || fit.simm_maturities->times.size() != n ||
                             K != req.program->trades.size()))
                throw InvalidInput("exposure on GPU: SIMM needs the bonds' maturities, on the program's grid, and "
                                   "is that of all the trades");
            if (!per_reporting_date(netting.margin_weights))
                throw InvalidInput("exposure on GPU: margin weights need one value per reporting date");
        }
        if (netting.dynamic_margin)
        {
            const InitialMarginTable &t = netting.margin_model;
            if (!netting.collateralised || margined)
                throw InvalidInput("exposure on GPU: a dynamic initial margin needs the collateral and replaces "
                                   "the margin profiles");
            if (t.dates() != m)
                throw InvalidInput("exposure on GPU: the margin model needs one date per reporting date");
            for (std::size_t r = 0; r < m; ++r)
                if (t.date[r] != plan.reporting[r] || t.lagged[r] >= t.date[r] ||
                    static_cast<std::size_t>(t.date[r]) >= n)
                    throw InvalidInput("exposure on GPU: the margin model is not on the reporting dates");
            if (!per_reporting_date(netting.margin_weights))
                throw InvalidInput("exposure on GPU: margin weights need one value per reporting date");
        }
        if ((netting.contributions || netting.euler) && (margined || netting.dynamic_margin))
            throw InvalidInput("exposure on GPU: the trades' contributions under initial margin need each "
                               "subset's own margin model: ask for its fit");
        if (netting.euler && netting.collateralised)
            throw InvalidInput("exposure on GPU: no Euler allocation under a CSA (the exposure is not "
                               "homogeneous in the trades)");
        if (netting.contributions && netting.collateralised && netting.subset_held_today.size() != 2 * K)
            throw InvalidInput("exposure on GPU: the contributions need the balance today of each of the 2K "
                               "subsets");
        const bool wrong_way = netting.wrong_way;
        if (wrong_way)
        {
            if (!std::isfinite(netting.wrong_way_b))
                throw InvalidInput("wrong-way risk: b must be finite");
            if (netting.times.size() != n || netting.survival_target.size() != n)
                throw InvalidInput("exposure on GPU: wrong-way risk needs the time and the market survival of "
                                   "every grid date");
            if (!per_reporting_date(netting.wrong_way_positive_weights) ||
                !per_reporting_date(netting.wrong_way_negative_weights))
                throw InvalidInput("exposure on GPU: the wrong-way weights need one value per reporting date");
            if (netting.euler)
                throw InvalidInput("exposure on GPU: no Euler allocation under wrong-way risk (the hazard "
                                   "depends on the whole netting set); ask for wrong_way_euler");
        }
        if (netting.wrong_way_euler && (!wrong_way || !netting.contributions || netting.collateralised))
            throw InvalidInput("exposure on GPU: the wrong-way Euler shares need wrong-way risk, the "
                               "contributions and no CSA");
        const bool per_trade = netting.contributions || netting.euler;
        const bool trade_flows = netting.contributions && netting.collateralised && plan.needs_cashflows();
        const std::size_t subsets = netting.contributions ? 2 * K : 0, shares = netting.euler ? K : 0;
        const bool running = !netting.funding_positive_weights.empty() ||
                             !netting.funding_negative_weights.empty() || !netting.collateral_weights.empty();
        const std::size_t ww_pairs = wrong_way ? 1 + subsets : 0;
        const bool capital = netting.capital;
        if (capital)
        {
            const CapitalPathTable &t = netting.capital_table;
            if (margined)
                throw InvalidInput("exposure on GPU: capital takes the initial margin as a model, not as profiles");
            if (t.dates() != m || t.option_first.size() != m + 1 || !per_reporting_date(netting.capital_weights))
                throw InvalidInput("exposure on GPU: the capital table needs one date per reporting date");
            if (netting.capital_option_trade.size() != netting.capital_exercise_date.size())
                throw InvalidInput("exposure on GPU: each option of the capital table needs its exercise date");
            for (const int k : netting.capital_option_trade)
                if (k < 0 || static_cast<std::size_t>(k) >= req.program->trades.size() ||
                    req.program->trades[static_cast<std::size_t>(k)].annuity_begin < 0)
                    throw InvalidInput("exposure on GPU: an option of the capital table has no underlying price");
        }
        // The unilateral sum, then the capital's, come last: the other sums
        // stay where they are.
        const bool unilateral = !netting.unilateral_weights.empty();
        const std::size_t sums = 2 + 2 * subsets + shares + (running ? 4 : 0) + (dynamic_margin ? 1 : 0) +
                                 2 * ww_pairs + (unilateral ? 1 : 0) + (capital ? 1 : 0);

        const uint64_t N = req.paths;
        const uint64_t n_blocks = L::count(N);
        // Partials of (logical block, segment): the reporting dates, the
        // netting set's weighted sums, each subset's, each trade's share,
        // the funding sums and the collateral's.
        // and, with the dynamic margin, D IM per date and the MVA's sum.
        // and, with wrong-way risk, the pairs of its sums.
        const std::size_t segments =
            m + 1 + subsets + shares + (running ? 2 : 0) + (dynamic_margin ? m + 1 : 0) + ww_pairs +
            (capital ? m : 0);

        // The batches' sums, per piece and per row (the reporting dates, then
        // the capital's sum).
        const std::vector<BatchPiece> pieces = batch_pieces(N, netting.batches);
        const std::size_t batch_rows = m + (capital ? 1 : 0);
        std::vector<Real> piece_sums(pieces.size() * batch_rows);

        // The initial margin of the netting set and of each subset, fitted on
        // all the paths before the launch that reduces them.
        const MarginTables margins = fitted_margin ? fit_margins(req, netting) : MarginTables{};
        const bool simm = fitted_margin && netting.margin_fit->simm;

        // Wrong-way risk: a(t) of the netting set and of each subset, solved
        // on all the paths before the launch that reduces them.
        WrongWayTables tables;
        // #781: the calibration's noise needs each path's survival under
        // every subset's hazard, kept from the calibration; the noisy sums
        // and the Euler shares, each path's value of them.
        const bool ww_noise = wrong_way && netting.wrong_way_noise && netting.wrong_way_b != 0.0;
        const bool ww_euler = netting.wrong_way_euler;
        const bool ww_paths = ww_noise || ww_euler;
        const std::size_t noisy_sums = ww_paths ? 2 + subsets + (ww_euler ? K : 0) : 0;
        std::vector<std::unique_ptr<WrongWayShare>> ww_survival;
        if (wrong_way && netting.wrong_way_b != 0.0)
            tables = solve_wrong_way(req, netting, 1 + subsets, ww_noise ? &ww_survival : nullptr);
        std::vector<std::unique_ptr<NoiseShare>> noise_shares;
        if (ww_paths)
        {
            const std::vector<int> devs = req.devices.empty() ? std::vector<int>{0} : req.devices;
            const std::size_t used = static_cast<std::size_t>(std::min<uint64_t>(devs.size(), n_blocks));
            for (std::size_t k = 0; k < used; ++k)
            {
                const uint64_t first = n_blocks * k / used, last = n_blocks * (k + 1) / used;
                const std::size_t paths =
                    static_cast<std::size_t>(std::min(N, last * L::kUnitsPerBlock) - first * L::kUnitsPerBlock);
                detail::require_device(devs[k]);
                const std::size_t need =
                    noisy_sums * paths * (ww_noise ? m + 3 : 1) * sizeof(Real);
                if (need > free_memory(devs[k]) / 2)
                    throw GpuUnavailable("exposure on GPU: the wrong-way sums' noise keeps " +
                                         std::to_string(noisy_sums) + " sums over " + std::to_string(m) +
                                         " dates for " + std::to_string(paths) + " paths on the device, " +
                                         std::to_string(need >> 20) +
                                         " MiB, more than half of what is free: fewer paths, or the CPU");
                noise_shares.push_back(
                    std::make_unique<NoiseShare>(devs[k], first, last, paths, noisy_sums, m, ww_noise));
            }
        }
        std::vector<ExposureDateStats> partials(static_cast<std::size_t>(n_blocks) * segments);

        // The sorted distributions, one slot per device (in block order).
        const std::size_t n_devices = std::max<std::size_t>(req.devices.size(), 1);
        std::vector<std::vector<SortedExposures>> sorted(netting.distribution ? n_devices : 0);
        std::vector<uint64_t> device_first(n_devices, 0);
        for (std::size_t k = 0; k < n_devices; ++k)
            device_first[k] = n_blocks * k / std::min<uint64_t>(n_devices, std::max<uint64_t>(n_blocks, 1));

        const auto job = [&](int device, uint64_t first, uint64_t last)
        {
            detail::require_device(device);
            detail::check(cudaSetDevice(device), "cudaSetDevice");
            const DeviceProgram program(*req.program);
            const DeviceDynamics dynamics(*req.dynamics);
            // This device's whole share of the paths, kept for the sort.
            const std::size_t share = static_cast<std::size_t>(std::min(N, last * L::kUnitsPerBlock) -
                                                                first * L::kUnitsPerBlock);
            if (netting.distribution)
            {
                const std::size_t need = 2 * share * m * sizeof(Real);
                // the sort's own scratch is as large again
                if (2 * need > free_memory(device) / 2)
                    throw GpuUnavailable("exposure on GPU: the distribution of " + std::to_string(share) +
                                         " paths over " + std::to_string(m) + " dates needs " +
                                         std::to_string((2 * need) >> 20) +
                                         " MiB on the device, more than half of what is free: fewer paths, "
                                         "or the CPU");
            }
            const DeviceArray<Real> dist_value(netting.distribution ? share * m : 0),
                dist_weight(netting.distribution ? share * m : 0);
            const DeviceArray<int> trades(netting.trades), lagged(plan.lagged), reporting(plan.reporting);
            const DeviceArray<unsigned char> is_call_date(plan.is_call_date);
            const DeviceArray<Real> im_received(netting.initial_margin_received),
                im_posted(netting.initial_margin_posted), positive_weights(netting.positive_weights),
                negative_weights(netting.negative_weights), unilateral_weights(netting.unilateral_weights),
                subset_held_today(netting.subset_held_today),
                funding_positive_weights(netting.funding_positive_weights),
                funding_negative_weights(netting.funding_negative_weights),
                collateral_weights(netting.collateral_weights), margin_weights(netting.margin_weights);
            const InitialMarginTable &mt = fitted_margin ? margins.table : netting.margin_model;
            const DeviceArray<int> m_lagged(mt.lagged), m_mean_first(mt.mean_first), m_mean_buckets(mt.mean_buckets),
                m_variance_first(mt.variance_first), m_variance_buckets(mt.variance_buckets), m_degree(mt.degree),
                m_term_first(mt.term_first), m_terms(mt.terms), m_power(mt.power);
            const DeviceArray<Real> m_average(mt.average_variance), m_edge(mt.edge), m_center(mt.center),
                m_scale(mt.scale), m_beta(mt.beta);

            NettingView ns;
            ns.plan = view(plan);
            ns.plan.lagged = lagged.get();
            ns.plan.is_call_date = is_call_date.get();
            ns.plan.reporting = reporting.get();
            ns.plan.dates = static_cast<int>(n);
            ns.trades = trades.get();
            ns.n_trades = static_cast<int>(netting.trades.size());
            ns.collateralised = netting.collateralised;
            ns.flows = netting.collateralised && (plan.needs_cashflows() || fitted_margin);
            ns.im_received = im_received.get();
            ns.im_posted = im_posted.get();
            ns.positive_weights = positive_weights.get();
            ns.negative_weights = negative_weights.get();
            const std::size_t unilateral_sum = sums - 1 - (capital ? 1 : 0);
            ns.unilateral_weights = unilateral_weights.get();
            ns.unilateral_sum = static_cast<int>(unilateral_sum);
            ns.contributions = netting.contributions;
            ns.euler = netting.euler;
            ns.subset_held_today = subset_held_today.get();
            ns.funding_positive_weights = funding_positive_weights.get();
            ns.funding_negative_weights = funding_negative_weights.get();
            ns.collateral_weights = collateral_weights.get();
            ns.running = running;
            ns.dynamic_margin = dynamic_margin;
            ns.margin = {m_lagged.get(),   m_mean_first.get(), m_mean_buckets.get(), m_variance_first.get(),
                         m_variance_buckets.get(), m_average.get(), m_edge.get(), m_center.get(),
                         m_scale.get(),    m_degree.get(),     m_term_first.get(),   m_terms.get(),
                         m_power.get(),    m_beta.get(),       mt.today,             mt.scaling,
                         mt.quantile,      mt.today_posted,    mt.scaling_posted};
            ns.margin_weights = margin_weights.get();
            const DeviceArray<Real> m_today(margins.today), n_mean(simm ? std::vector<Real>{} : margins.noise_mean),
                n_variance(simm ? std::vector<Real>{} : margins.noise_variance), n_average(margins.noise_average),
                n_expected(margins.expected), n_on_today(margins.on_today);
            ns.subset_margin_today = m_today.get();
            ns.noise_mean = n_mean.get();
            ns.noise_variance = n_variance.get();
            ns.noise_average = n_average.get();
            ns.noise_expected = n_expected.get();
            ns.noise_on_today = n_on_today.get();
            ns.noise_today_average = margins.today_average;
            ns.noise_today_date = margins.today_date;
            ns.value_today = 0.0;
            if (fitted_margin)
                for (const Real v : netting.margin_fit->trade_values_today)
                    ns.value_today += v;
            const std::vector<Time> none;
            const xva::SimmMaturities *const maturities = simm ? netting.margin_fit->simm_maturities : nullptr;
            const DeviceArray<Time> times(simm ? maturities->times : none), exp_to(simm ? maturities->exps : none),
                accrued_to(simm ? maturities->accrued : none), option_bond_to(simm ? maturities->option_bonds : none);
            const DeviceArray<Real> ww_scale(tables.scale), ww_top(tables.top),
                ww_market(wrong_way && netting.wrong_way_b == 0.0 ? netting.survival_target : std::vector<Real>{}),
                ww_positive_weights(netting.wrong_way_positive_weights),
                ww_negative_weights(netting.wrong_way_negative_weights);
            ns.wrong_way = wrong_way;
            ns.wrong_way_b = netting.wrong_way_b;
            ns.wrong_way_scale = ww_scale.get();
            ns.wrong_way_top = ww_top.get();
            ns.wrong_way_market = ww_market.get();
            ns.wrong_way_positive_weights = ww_positive_weights.get();
            ns.wrong_way_negative_weights = ww_negative_weights.get();
            NoiseShare *noisy = nullptr;
            for (const auto &sh : noise_shares)
                if (sh->first == first)
                    noisy = sh.get();
            ns.wrong_way_euler = ww_euler;
            ns.wrong_way_terms = noisy != nullptr ? noisy->terms.get() : nullptr;
            ns.wrong_way_x = noisy != nullptr ? noisy->x.get() : nullptr;

            const CapitalPathTable &ct = netting.capital_table;
            const DeviceArray<Real> c_unmargined(ct.add_on_unmargined), c_margined(ct.add_on_margined),
                c_rate_unmargined(ct.rate_unmargined), c_rate_margined(ct.rate_margined), c_factor(ct.set_factor),
                c_weights(netting.capital_weights);
            const DeviceArray<int> c_first(ct.option_first), c_trade(netting.capital_option_trade),
                c_exercise(netting.capital_exercise_date);
            const DeviceArray<CapitalPathOption> c_options(ct.options);
            ns.capital = capital;
            ns.capital_view = {c_unmargined.get(),      c_margined.get(),      c_first.get(),
                               c_options.get(),         c_rate_unmargined.get(), c_rate_margined.get(),
                               c_factor.get(),          static_cast<int>(ct.set_factor.size()),
                               ct.margined,             ct.largest_uncalled};
            ns.capital_weights = c_weights.get();
            ns.capital_sum = static_cast<int>(sums) - 1;
            ns.capital_option_trade = c_trade.get();
            ns.capital_exercise_date = c_exercise.get();
            const std::size_t capital_options = netting.capital_option_trade.size();
            ns.capital_options = static_cast<int>(capital_options);

            // Per path: the four blocks of n dates, the discount weight of
            // each reporting date and each trade's values (and flows) with
            // lot G1, the discounted values, the sums.
            const std::size_t trade_cells = per_trade ? K * n * (trade_flows ? 2 : 1) : 0;
            const std::size_t survival_cells = ww_euler ? m : 0;
            const std::size_t scratch_cells =
                4 * n + (per_trade ? m : 0) + trade_cells + survival_cells + capital_options;
            const std::size_t bytes_per_path =
                (scratch_cells + m * (1 + (dynamic_margin ? 1 : 0) + (capital ? 1 : 0)) + sums +
                 (fitted_margin ? 2 * m + 1 : 0) + (simm ? 2 * n : 0)) *
                    sizeof(Real) +
                (simm ? K * sizeof(int) : 0);
            const uint64_t per_launch =
                blocks_per_launch(device, bytes_per_path, last - first, req.max_blocks_per_launch);
            const std::size_t rows = static_cast<std::size_t>(per_launch) * L::kUnitsPerBlock;
            const DeviceArray<Real> scratch(rows * scratch_cells), discounted(rows * m), weighted(rows * sums),
                discounted_margin(dynamic_margin ? rows * m : 0), discounted_ead(capital ? rows * m : 0),
                linear_margin(fitted_margin ? rows * (2 * m + 1) : 0), simm_margin(simm ? 2 * rows * n : 0);
            const DeviceArray<int> simm_exercised(simm ? K * rows : 0);
            ns.linear_margin = linear_margin.get();
            ns.simm = simm_margin.get();
            ns.discounted_margin = discounted_margin.get();
            ns.discounted_ead = discounted_ead.get();
            const DeviceArray<BatchPiece> device_pieces(pieces);
            // A launch of B logical blocks holds at most B + batches pieces.
            const std::size_t launch_pieces =
                pieces.empty() ? 0 : std::min<std::size_t>(pieces.size(), per_launch + netting.batches);
            const DeviceArray<Real> piece_out(launch_pieces * batch_rows);
            // The trades' blocks follow the five of the kernel's scratch.
            Real *const trades_base = scratch.get() + rows * (4 * n + (per_trade ? m : 0));
            ns.trade_values = per_trade ? trades_base : nullptr;
            ns.trade_flows = trade_flows ? trades_base + rows * K * n : nullptr;
            ns.wrong_way_survival = ww_euler ? trades_base + rows * trade_cells : nullptr;
            ns.capital_at_exercise = trades_base + rows * (trade_cells + survival_cells);
            const ReduceUnit unit{discounted.get(), weighted.get(), m,       rows,
                                  1 + subsets,     shares,         running, discounted_margin.get(),
                                  linear_margin.get(),
                                  ww_pairs,        discounted_ead.get(),
                                  unilateral ? weighted.get() + unilateral_sum * rows : nullptr};
            // (the wrong-way pairs come last, after the margin's segments)
            for (uint64_t b = first; b < last; b += per_launch)
            {
                const uint64_t launch_blocks = std::min(per_launch, last - b);
                const uint64_t first_path = b * L::kUnitsPerBlock;
                const uint64_t count = std::min(N, (b + launch_blocks) * L::kUnitsPerBlock) - first_path;
                if (simm)
                {
                    state_kernel<<<grid_of(count), L::kThreadsPerBlock>>>(dynamics.view(), static_cast<int>(n), req.seed,
                                                                          first_path, static_cast<uint32_t>(count),
                                                                          rows, scratch.get());
                    detail::check(cudaGetLastError(), "kernel launch");
                    ns.simm_offset = static_cast<std::size_t>(count) * n;
                    simm_kernel<<<grid_of(count), L::kThreadsPerBlock>>>(
                        program.view(), {times.get(), exp_to.get(), accrued_to.get(), option_bond_to.get()},
                        netting.margin_fit->simm_table, static_cast<uint32_t>(count), rows, scratch.get(),
                        simm_exercised.get(), simm_margin.get(), ns.simm_offset);
                    detail::check(cudaGetLastError(), "kernel launch");
                }
                netting_kernel<<<grid_of(count), L::kThreadsPerBlock>>>(program.view(), dynamics.view(), ns,
                                                                        req.seed, first_path,
                                                                        static_cast<uint32_t>(count), rows, scratch.get(),
                                                                        discounted.get(), weighted.get(),
                                                                        dist_value.get(), dist_weight.get(), share,
                                                                        static_cast<std::size_t>(
                                                                            first_path - first * L::kUnitsPerBlock));
                detail::check(cudaGetLastError(), "kernel launch");
                // The paths of the launch are `launch_blocks` whole logical
                // blocks (the last one of the run may be short): reducing
                // them as a run of their own gives each block the partial it
                // has in the whole run.
                const std::vector<ExposureDateStats> reduced = detail::run_block_range<ExposureDateStats>(
                    device, 0, segments * launch_blocks, launch_blocks, count, unit, 0);
                for (std::size_t s = 0; s < segments; ++s)
                    for (uint64_t j = 0; j < launch_blocks; ++j)
                        partials[static_cast<std::size_t>(b + j) * segments + s] =
                            reduced[s * static_cast<std::size_t>(launch_blocks) + static_cast<std::size_t>(j)];
                if (!pieces.empty())
                {
                    const auto from = [&](uint64_t path)
                    {
                        return static_cast<std::size_t>(
                            std::lower_bound(pieces.begin(), pieces.end(), path,
                                             [](const BatchPiece &piece, uint64_t v) { return piece.first < v; }) -
                            pieces.begin());
                    };
                    const std::size_t begin = from(first_path), n_pieces = from(first_path + count) - begin;
                    batch_sum_kernel<<<static_cast<unsigned>(n_pieces * batch_rows), L::kThreadsPerBlock>>>(
                        discounted.get(), rows, static_cast<uint32_t>(m), weighted.get() + (sums - 1) * rows,
                        device_pieces.get() + begin, static_cast<uint32_t>(n_pieces), first_path, piece_out.get());
                    detail::check(cudaGetLastError(), "kernel launch");
                    std::vector<Real> home(n_pieces * batch_rows);
                    detail::check(cudaMemcpy(home.data(), piece_out.get(), home.size() * sizeof(Real),
                                             cudaMemcpyDeviceToHost),
                                  "cudaMemcpy");
                    for (std::size_t q = 0; q < batch_rows; ++q)
                        for (std::size_t k = 0; k < n_pieces; ++k)
                            piece_sums[(begin + k) * batch_rows + q] = home[q * n_pieces + k];
                }
            }
            if (netting.distribution)
            {
                // Each date sorted by value on the device, its weights
                // carried along (a radix sort: deterministic), then home.
                std::size_t slot = 0;
                while (slot + 1 < n_devices && device_first[slot] != first)
                    ++slot;
                std::vector<SortedExposures> &out = sorted[slot];
                out.resize(m);
                for (std::size_t r = 0; r < m; ++r)
                {
                    Real *v = dist_value.get() + r * share, *w = dist_weight.get() + r * share;
                    thrust::sort_by_key(thrust::device, v, v + share, w);
                    out[r].value.resize(share);
                    out[r].weight.resize(share);
                    detail::check(cudaMemcpy(out[r].value.data(), v, share * sizeof(Real), cudaMemcpyDeviceToHost),
                                  "cudaMemcpy");
                    detail::check(cudaMemcpy(out[r].weight.data(), w, share * sizeof(Real), cudaMemcpyDeviceToHost),
                                  "cudaMemcpy");
                }
            }
        };

        NettingSetGpuProfile out;
        out.gpus = share_blocks(req.devices, n_blocks, job);
        if (ww_noise)
        {
            std::vector<int> subset_of(noisy_sums, 0), negative(noisy_sums, 0);
            negative[1] = 1;
            for (std::size_t s = 0; s < subsets; ++s)
                subset_of[2 + s] = static_cast<int>(1 + s);
            wrong_way_noise(netting, tables, ww_survival, noise_shares, 1 + subsets, subset_of, negative);
        }
        if (ww_paths)
        {
            // Each card's partials of the noisy sums and the shares, folded
            // in block order across the cards, as the launch's.
            const std::size_t noisy_segments = 1 + subsets + (ww_euler ? K : 0);
            std::vector<ExposureDateStats> totals(noisy_segments);
            for (const auto &sh : noise_shares)
            {
                const uint64_t blocks = sh->last - sh->first;
                const NoiseUnit unit{sh->x.get(), ww_noise ? sh->noise.get() : nullptr, sh->share, subsets,
                                     ww_euler ? K : 0};
                const std::vector<ExposureDateStats> reduced = detail::run_block_range<ExposureDateStats>(
                    sh->device, 0, noisy_segments * blocks, blocks, sh->share, unit, 0);
                for (std::size_t s = 0; s < noisy_segments; ++s)
                    for (uint64_t b = 0; b < blocks; ++b)
                        totals[s].merge(reduced[s * static_cast<std::size_t>(blocks) + static_cast<std::size_t>(b)]);
            }
            if (ww_noise)
            {
                out.wrong_way_with_noise = totals[0];
                out.wrong_way_subsets_with_noise.assign(totals.begin() + 1,
                                                        totals.begin() + 1 + static_cast<std::ptrdiff_t>(subsets));
            }
            if (ww_euler)
                out.wrong_way_euler.assign(totals.begin() + 1 + static_cast<std::ptrdiff_t>(subsets), totals.end());
        }
        // The host folds the partials in block order, date by date.
        const auto fold = [&](std::size_t s)
        {
            ExposureDateStats total;
            for (uint64_t b = 0; b < n_blocks; ++b)
                total.merge(partials[static_cast<std::size_t>(b) * segments + s]);
            return total;
        };
        out.dates.reserve(m);
        for (std::size_t s = 0; s < m; ++s)
            out.dates.push_back(fold(s));
        out.weighted = fold(m);
        for (std::size_t q = 0; q < subsets; ++q)
            out.subsets.push_back(fold(m + 1 + q));
        for (std::size_t j = 0; j < shares; ++j)
            out.euler.push_back(fold(m + 1 + subsets + j));
        if (running)
        {
            out.funding = fold(m + 1 + subsets + shares);
            out.collateral = fold(m + 1 + subsets + shares + 1);
        }
        if (dynamic_margin)
        {
            const std::size_t first = m + 1 + subsets + shares + (running ? 2 : 0);
            for (std::size_t r = 0; r < m; ++r)
                out.margin_dates.push_back(fold(first + r));
            out.margin = fold(first + m);
            if (fitted_margin)
                out.margin_model = netting_set_table(margins.table, m);
        }
        if (wrong_way)
        {
            const std::size_t first = m + 1 + subsets + shares + (running ? 2 : 0) + (dynamic_margin ? m + 1 : 0);
            out.wrong_way = fold(first);
            for (std::size_t q = 0; q < subsets; ++q)
                out.wrong_way_subsets.push_back(fold(first + 1 + q));
            if (netting.wrong_way_b != 0.0)
                out.wrong_way_a = tables.a;
        }
        if (capital)
            for (std::size_t r = 0; r < m; ++r)
                out.capital_dates.push_back(fold(segments - m + r));
        if (!pieces.empty())
        {
            // In path order.
            out.batch_positive.assign(netting.batches, std::vector<Real>(m, 0.0));
            out.batch_capital.assign(capital ? netting.batches : 0, 0.0);
            for (std::size_t k = 0; k < pieces.size(); ++k)
            {
                for (std::size_t r = 0; r < m; ++r)
                    out.batch_positive[pieces[k].batch][r] += piece_sums[k * batch_rows + r];
                if (capital)
                    out.batch_capital[pieces[k].batch] += piece_sums[k * batch_rows + m];
            }
        }
        out.sorted = std::move(sorted);
        return out;
    }

} // namespace quantModeling::gpu
