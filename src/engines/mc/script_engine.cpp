#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/gpu/kernel_log.hpp"
#include "quantModeling/models/equity/curve_carry.hpp"

#include "quantModeling/scripting/ir_ad.hpp"

#include <algorithm>
#include <exception>
#include <numeric>
#include <sstream>
#include <thread>

#include "quantModeling/engines/mc/importance_sampling.hpp"
#include "quantModeling/engines/mc/logical_blocks.hpp"
#include "quantModeling/engines/mc/mlmc.hpp"
#include "quantModeling/engines/mc/mlqmc.hpp"
#include "quantModeling/engines/mc/line_preintegration.hpp"
#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/script_adjoint.hpp"
#include "quantModeling/engines/mc/sobol_bridge_host.hpp"
#include "quantModeling/engines/mc/spot_controls.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/script.hpp"
#include "quantModeling/models/device_model.hpp"
#include "quantModeling/scripting/ir_preintegration.hpp"

namespace quantModeling
{

    namespace
    {
        std::vector<std::vector<Time>> discount_lists(const ScriptedProduct<Real> &product)
        {
            std::vector<std::vector<Time>> mats;
            for (const SampleDef &def : product.defline())
                mats.push_back(def.discount_mats);
            return mats;
        }

        /// Sobol RQMC replicates, as the generic engine counts them.
        int rqmc_replicates(const PricingSettings &s)
        {
            return std::max(2, s.mc_rqmc_batches);
        }

        /**
         * One GPU run of a script: the generic engine's units, draws and
         * estimators (engines/mc/simulation_engine.hpp) -- Philox, stratified
         * or Sobol RQMC, with spot controls and an importance-sampling drift
         * when given -- so that it gives the CPU's numbers. `integrated`: the
         * script with its payoff preintegrated (integrate_on_device()), run in
         * place of the product's own; empty: the product's.
         */
        SimulationMCResult run_on_gpu(const ScriptedProduct<Real> &product, ISimulationModel<Real> &model,
                                      const DeviceModel &dm, const std::vector<std::vector<Time>> &mats,
                                      const scripting::ir::Script &integrated, const PricingSettings &settings,
                                      const std::vector<double> *theta)
        {
            const bool pre = !integrated.empty();
            const int requested = settings.mc_paths > 0 ? settings.mc_paths : 100000;
            const bool sobol = settings.mc_sampler == SamplerKind::Sobol;
            const bool stratified = settings.mc_sampler == SamplerKind::Stratified;
            gpu::ScriptGpuRequest req;
            req.program = &product.program();
            req.ir = pre ? &integrated : &product.ir();
            req.model = &dm;
            req.baseline = product.baseline();
            req.discount_mats = mats;
            req.antithetic = settings.mc_antithetic && !sobol; // the CPU's Sobol has no mirror
            req.seed = static_cast<uint64_t>(settings.mc_seed > 0 ? settings.mc_seed : 1);
            // the same bits on one card or all, whichever (lot G4)
            req.devices = gpu::devices_for(settings.mc_gpus, settings.mc_first_gpu);
            const auto n_units = static_cast<uint64_t>(req.antithetic ? (requested + 1) / 2 : requested);
            req.n_units = n_units;
            if (theta)
                req.is_theta = *theta;

            mc::SpotControlSet controls;
            std::string cv_off;
            // A preintegrated payoff takes no control, as on the CPU.
            if (settings.mc_spot_control && !pre)
            {
                controls = mc::choose_spot_controls(product.timeline(), product.defline(), model);
                req.controls = controls.sel;
                if (controls.sel.n == 0)
                    cv_off = " (no spot control: " + controls.why_none + ")";
            }
            else if (settings.mc_spot_control)
                cv_off = " (no spot control: the payoff is preintegrated)";
            // The script's analytic control (WP 26 P2), as on the CPU.
            {
                Real mean = 0.0;
                if (!pre && settings.mc_control_variate && product.analytic_control(mean) &&
                    controls.sel.n < mc::SpotControls::kMax)
                {
                    const int c = controls.sel.n++;
                    controls.sel.event[c] = -1;
                    controls.sel.asset[c] = -static_cast<int>(product.control_variable() + 1);
                    controls.mean[c] = mean;
                    req.controls = controls.sel;
                    cv_off.clear();
                }
            }
            const int k = controls.sel.n;
            bool analytic = false;
            for (int c = 0; c < k; ++c)
                analytic = analytic || controls.sel.asset[c] < 0;
            const std::string cv_label =
                analytic ? (k > 1 ? " + analytic and spot controls" : " + analytic control") : " + spot control";

            std::optional<mc::SobolTables> tables;
            int B = 1;
            if (stratified)
            {
                req.stratified = true;
                req.replicates = B = rqmc_replicates(settings);
                req.n_units = std::max<uint64_t>(1, n_units / static_cast<uint64_t>(B));
            }
            if (sobol)
            {
                B = rqmc_replicates(settings);
                req.n_units = static_cast<uint64_t>(
                    sobol_points_per_replicate(static_cast<std::size_t>(requested), static_cast<std::size_t>(B)));
                tables = mc::sobol_tables(model.sim_dim(), req.seed, B, model.brownian_layout(),
                                          settings.mc_brownian_bridge, settings.mc_sobol_owen,
                                          settings.mc_sobol_owen_nested, settings.mc_brownian_pca);
                req.sobol = &*tables;
            }
            const gpu::ScriptGpuStats st = gpu::simulate_script(req);

            SimulationMCResult res;
            res.labels = product.payoff_labels();
            std::string note = "SimulationMCEngine on GPU (" +
                               gpu::devices_label(std::vector<int>(req.devices.begin(),
                                                                   req.devices.begin() + gpu::gpus_used(req))) +
                               ")";
            std::string cv_note = k > 0 ? cv_label : "";
            if (!stratified && !sobol)
            {
                if (k > 0)
                {
                    const auto e = st.controlled.front().estimate(controls.mean, k);
                    res.values = {e.value};
                    res.std_errors = {e.std_error};
                    cv_note = cv_label + " (" + std::to_string(e.used) + " of " + std::to_string(k) + " kept" +
                              detail::variance_ratio_note(e) + ")";
                }
                else
                {
                    res.values = {st.plain.front().mean};
                    res.std_errors = {st.plain.front().std_error()};
                }
                res.n_paths = static_cast<long long>(n_units) * (req.antithetic ? 2 : 1);
                note += " + Philox";
            }
            else
            {
                // Independent replicates: the error is their spread.
                // Kept in replicate order: two runs with the same seed pair
                // up replicate by replicate (SimulationMCResult::replicates).
                WelfordAccumulator reps;
                for (const auto &c : st.stratified_controlled)
                    res.replicates.push_back(c.estimate(controls.mean, k));
                for (const auto &c : st.controlled)
                    res.replicates.push_back(c.estimate(controls.mean, k).value);
                for (const auto &w : st.plain)
                    res.replicates.push_back(w.mean);
                for (const Real x : res.replicates)
                    reps.add(x);
                res.values = {reps.mean};
                res.std_errors = {reps.std_error()};
                res.n_paths = static_cast<long long>(req.n_units) * B * (req.antithetic ? 2 : 1);
                if (stratified)
                {
                    note += " + Philox + stratified W(T) (" + std::to_string(B) + " replicates of " +
                            std::to_string(req.n_units) + " strata)";
                    if (k > 0)
                        cv_note = cv_label + " (within-stratum slope)";
                }
                else
                    note += " + Sobol RQMC (" + std::to_string(B) + " batches of " + std::to_string(req.n_units) +
                            " points, dim=" +
                            std::to_string(model.sim_dim()) + ")" +
                            (tables->bridged() ? " + Brownian bridge" : "") +
                            (tables->owen ? " + Owen scrambling" : "");
            }
            res.diagnostics = note + (req.antithetic ? " + antithetic" : "") + cv_note + cv_off +
                              (pre ? " + analytic preintegration" : "") +
                              (st.events_note.empty() ? "" : " + " + st.events_note);
            res.device = "gpu";
            res.gpus = gpu::gpus_used(req);
            return res;
        }
    } // namespace

    namespace
    {
        /// The device model of a risk run: its variance stepped by Euler
        /// whatever the price runs use (#317) -- QE's branch switch and its
        /// atom at 0 make the pathwise derivatives discontinuous.
        /// The risk labels of a run the kernels compiled from the IR take: the
        /// model's own parameters. On a forward curve (WP 32 F4) the pillars'
        /// shifts, appended last (zero[t], div_yield[t]), are the CPU tape's
        /// only; the kernels take the rate and the dividend as parallel shifts.
        std::vector<std::string> device_risk_labels(const ISimulationModel<Real> &model, bool on_curve)
        {
            std::vector<std::string> labels = model.parameter_labels();
            if (on_curve)
                while (!labels.empty() &&
                       (labels.back().rfind("zero[", 0) == 0 || labels.back().rfind("div_yield[", 0) == 0))
                    labels.pop_back();
            return labels;
        }

        /// What a device run says when it leaves the pillars to the tape.
        std::string curve_risks_note(bool on_curve)
        {
            return on_curve ? " | on the forward curve: rate and dividend as parallel shifts; the risks per expiry "
                              "run on the CPU's tape (device cpu)"
                            : "";
        }

        /// The curve's pillar shifts a device model's adjoint differentiates
        /// (WP 32): every one of its CurveCarry's, 0 off a curve.
        int pillar_count(const DeviceModel &dm)
        {
            return dm.curve ? static_cast<int>(CurveCarry(*dm.curve).n_shifts()) : 0;
        }

        /// The label of each of the adjoint's parameters: the kernels hold
        /// the model's scalars, then the pillars, then the grid
        /// (PathLayout::th_pillar0); the CPU model's labels put the pillars
        /// last. `base`: the scalars.
        std::vector<std::size_t> labels_of_device(std::size_t n_device, std::size_t n_labels, std::size_t base,
                                                  std::size_t pillars)
        {
            std::vector<std::size_t> to(n_device, n_labels);
            for (std::size_t g = 0; g < n_device; ++g)
                to[g] = g < base ? g : g < base + pillars ? n_labels - pillars + (g - base)
                                                          : g - pillars;
            return to;
        }

        /// `rows` (replicate-major, n_device a replicate) in the labels' order.
        std::vector<double> rows_to_labels(const std::vector<double> &rows, const std::vector<std::size_t> &to,
                                           std::size_t n_labels)
        {
            const std::size_t nd = to.size();
            if (nd == 0 || rows.size() % nd != 0)
                return rows;
            std::vector<double> out(rows.size() / nd * n_labels, 0.0);
            for (std::size_t r = 0; r < rows.size() / nd; ++r)
                for (std::size_t g = 0; g < nd; ++g)
                    if (to[g] < n_labels)
                        out[r * n_labels + to[g]] = rows[r * nd + g];
            return out;
        }

        /// The model's scalar risks in the kernels' layout (no pillars).
        std::size_t device_scalars(const ScriptedProduct<Real> &product, const DeviceModel &dm)
        {
            return static_cast<std::size_t>(scripting::ir::path_layout(dm.kind, dm.n_assets, product.ir(), true).n_risks);
        }

        bool describe_for_risks(const ISimulationModel<Real> &model, DeviceModel &dm)
        {
            if (!model.describe_device(dm))
                return false;
            dm.variance_scheme = mc::VarianceScheme::Euler;
            return true;
        }

        /**
         * The analytic preintegration (#747) in the generated code: the
         * product's IR with its payoff integrated
         * (scripting/ir_preintegration.hpp), and the described model and
         * discount lists with the pieces' steps and events. What this route
         * does not cover comes back as the reason.
         */
        std::string integrate_payoff(const ScriptedProduct<Real> &product, DeviceModel &dm,
                                     std::vector<std::vector<Time>> &mats, scripting::ir::Script &integrated)
        {
            namespace ir = scripting::ir;
            const bool on_line = dm.kind == DeviceModel::Kind::SLV;
            std::string why = ir::preintegration_unsupported(dm.kind, dm.n_assets, on_line);
            if (why.empty())
                integrated = ir::preintegrated_script(product.ir(), *product.preintegration_plan(), why, on_line);
            if (!why.empty())
                return "analytic preintegration (#747): " + why;
            dm = ir::with_piece_steps(std::move(dm), integrated);
            mats = ir::with_piece_events(std::move(mats), integrated);
            return "";
        }

        /// integrate_payoff() for the kernels: the interpreter has no
        /// preintegrated payoff, it would price the path's own.
        std::string integrate_on_device(const ScriptedProduct<Real> &product, DeviceModel &dm,
                                        std::vector<std::vector<Time>> &mats, scripting::ir::Script &integrated)
        {
            if (!gpu::script_jit_enabled())
                return "the analytic preintegration runs in the GPU kernels compiled from the IR, and compilation is "
                       "off (QM_SCRIPT_JIT=0)";
            return integrate_payoff(product, dm, mats, integrated);
        }

        /// Why multilevel Monte Carlo cannot take this script (WP 26 P4c),
        /// empty if it can.
        std::string mlmc_unsuitable(const ScriptedProduct<Real> &product, const ISimulationModel<Real> &model)
        {
            if (product.preintegration_plan() != nullptr && preintegrates(product, *model.clone()))
                return "the payoff is preintegrated (#747), on one level";
            if (product.has_exercise())
                return "early exercise";
            if (product.payoff_labels().size() != 1)
                return "several payoff labels (the estimator takes one)";
            if (!model.clone()->set_refinement(2))
                return "the model has no time-step bias to remove (or cannot refine its grid yet: MLMC runs "
                       "under local vol)";
            return {};
        }

        /**
         * One multilevel QMC level on the GPU (WP 26 P6, §10). The fine and
         * the coarse grids are two ordinary Sobol runs of the script's
         * kernel on the same points (mc::coupled_sobol_tables): replicate
         * b's sample of the correction is the difference of its two means.
         * More points are a run of the new points alone (the tables'
         * first_point, §10.3).
         */
        class GpuQmcLevel final : public IQmcLevel
        {
          public:
            /// What the levels of a run report of their launches.
            struct Note
            {
                int gpus = 0;
                std::string events; ///< compiled or interpreted, and why
            };

            /// The risks of a run's levels (§10.2): per level, each
            /// replicate's fine-minus-coarse risks, replicate-major. The
            /// run's levels are released with it; this outlives them.
            struct Risks
            {
                std::vector<std::vector<double>> levels;
                int replicates = 0;
            };

            /// With `risks`, every launch is the per-path adjoint instead
            /// of the price kernel (local vol), and the level's risks are
            /// kept there.
            GpuQmcLevel(const ScriptedProduct<Real> &product, const ISimulationModel<Real> &base, int level,
                        const MlqmcSettings &s, int max_gpus, Note &note, Risks *risks = nullptr)
                : product_(product), mats_(discount_lists(product)), devices_(gpu::devices_for(max_gpus)), note_(note), risks_(risks), level_(level)
            {
                if (product.smoothing_plan() != nullptr)
                    throw InvalidInput("numerical smoothing runs on the CPU only (issue #748)");
                if (risks_)
                {
                    risks_->replicates = s.replicates;
                    if (risks_->levels.size() <= static_cast<std::size_t>(level))
                        risks_->levels.resize(static_cast<std::size_t>(level) + 1);
                }
                fine_ = describe(base, level, dm_fine_);
                cost_ = static_cast<double>(fine_->sim_dim());
                std::vector<uint64_t> keys; // the CPU levels' keys (QmcLevel)
                for (int r = 0; r < s.replicates; ++r)
                    keys.push_back((s.seed << 32) ^ (static_cast<std::uint64_t>(level) << 16) ^
                                   static_cast<std::uint64_t>(r));
                if (level == 0)
                {
                    tables_.fine = mc::sobol_tables(fine_->sim_dim(), keys, fine_->brownian_layout(), true, s.owen);
                    return;
                }
                coarse_ = describe(base, level - 1, dm_coarse_);
                cost_ += static_cast<double>(coarse_->sim_dim());
                const BrownianLayout lf = fine_->brownian_layout(), lc = coarse_->brownian_layout();
                tables_ = mc::coupled_sobol_tables(lf, lc, keys, s.owen);
                // Giles & Szpruch (2012): the coarse path's step quantities
                // conditioned on the fine one, as the CPU levels do
                // (LevelSampler, WP 26 §26.1). The coarse run then reads the
                // fine tables -- the same Brownian path, two fine draws a
                // coarse step -- and its kernel combines them (WP 26 §26.2).
                // Local vol, compiled kernels, a script with step quantities.
                if (s.coarse_conditioning && product_.program().has_monitor &&
                    dm_coarse_.kind == DeviceModel::Kind::LocalVol && dm_coarse_.n_assets == 1 &&
                    gpu::script_jit_enabled() &&
                    dm_coarse_.t.size() == lc.times.size() && lf.times.size() == 2 * lc.times.size())
                {
                    dm_coarse_.half_share.resize(lc.times.size());
                    for (std::size_t c = 0; c < lc.times.size(); ++c)
                    {
                        const Time start = c > 0 ? lc.times[c - 1] : 0.0;
                        dm_coarse_.half_share[c] = (lf.times[2 * c] - start) / (lc.times[c] - start);
                    }
                    coarse_conditioned_ = true;
                }
            }

            /// Points points_ .. points_ + n - 1 of every replicate, folded
            /// into the level's means (and risks).
            void add(long long n) override
            {
                std::vector<double> *rows = risks_ ? &risks_->levels[static_cast<std::size_t>(level_)] : nullptr;
                std::vector<double> more_rows, coarse_rows;
                tables_.fine.first_point = tables_.coarse.first_point = static_cast<uint32_t>(points_);
                std::vector<double> more = run(dm_fine_, tables_.fine, n, rows ? &more_rows : nullptr);
                if (coarse_)
                {
                    const std::vector<double> coarse = run(dm_coarse_, coarse_conditioned_ ? tables_.fine : tables_.coarse,
                                                           n, rows ? &coarse_rows : nullptr);
                    for (std::size_t r = 0; r < more.size(); ++r)
                        more[r] -= coarse[r];
                    for (std::size_t i = 0; i < coarse_rows.size(); ++i)
                        more_rows[i] -= coarse_rows[i];
                }
                // Each mean over all the points so far.
                const double had = static_cast<double>(points_), got = static_cast<double>(n);
                auto fold = [&](std::vector<double> &all, const std::vector<double> &extra)
                {
                    if (all.empty())
                        all.assign(extra.size(), 0.0);
                    for (std::size_t i = 0; i < all.size(); ++i)
                        all[i] = (had * all[i] + got * extra[i]) / (had + got);
                };
                fold(means_, more);
                if (rows)
                    fold(*rows, more_rows);
                points_ += n;
            }

            long long points() const override { return points_; }
            double cost() const override { return cost_; }
            double mean() const override { return mlqmc_detail::replicate_mean(means_); }
            double estimator_variance() const override { return mlqmc_detail::replicate_variance(means_); }

          private:
            /// The model of `level`'s fine grid, as the device steps it.
            std::unique_ptr<ISimulationModel<Real>> describe(const ISimulationModel<Real> &base, int level,
                                                             DeviceModel &dm) const
            {
                auto m = mlmc_detail::at_refinement(base, mlmc_detail::refinement_of(level), product_);
                if (!m->describe_device(dm))
                    throw InvalidInput("this model runs on the CPU only");
                if (risks_ && dm.kind != DeviceModel::Kind::LocalVol)
                    throw InvalidInput("multilevel risks run under local vol (the GPU's per-path adjoint)");
                if (risks_) // the risks per pillar of a forward curve (WP 32)
                    dm.curve_pillars = pillar_count(dm);
                const std::string why = gpu::script_gpu_unsupported(product_.program(), dm, mats_);
                if (!why.empty())
                    throw InvalidInput(why);
                return m;
            }

            /// Each replicate's mean over the `n` points from the tables'
            /// first_point; with `rows`, by the adjoint, and each
            /// replicate's risks there.
            std::vector<double> run(const DeviceModel &dm, const mc::SobolTables &tables, long long n,
                                    std::vector<double> *rows)
            {
                gpu::ScriptGpuRequest req;
                req.program = &product_.program();
                req.ir = &product_.ir();
                req.model = &dm;
                req.baseline = product_.baseline();
                req.discount_mats = mats_;
                req.antithetic = false;
                req.devices = devices_;
                req.n_units = static_cast<uint64_t>(n);
                req.sobol = &tables;
                note_.gpus = std::max(note_.gpus, gpu::gpus_used(req));
                if (rows)
                {
                    gpu::ScriptAdjointGpuResult r = gpu::simulate_script_adjoint(req);
                    note_.gpus = std::max(note_.gpus, r.gpus);
                    *rows = std::move(r.replicate_risks);
                    return r.replicate_prices;
                }
                const gpu::ScriptGpuStats st = gpu::simulate_script(req);
                note_.events = st.events_note;
                std::vector<double> means;
                for (const WelfordAccumulator &w : st.plain)
                    means.push_back(w.mean);
                return means;
            }

            const ScriptedProduct<Real> &product_;
            std::vector<std::vector<Time>> mats_;
            std::vector<int> devices_;
            std::unique_ptr<ISimulationModel<Real>> fine_, coarse_;
            DeviceModel dm_fine_, dm_coarse_;
            mc::CoupledSobolTables tables_;
            bool coarse_conditioned_ = false; ///< the coarse run reads tables_.fine, two draws a step
            std::vector<double> means_;
            long long points_ = 0;
            double cost_ = 0.0;
            Note &note_;
            Risks *risks_ = nullptr;
            int level_ = 0;
        };

        /// What the user reads when a multilevel run stopped short of its
        /// bias target (issue #383); empty when it reached it.
        std::string mlmc_bias_warning(const MlmcResult &r)
        {
            if (r.bias_converged)
                return {};
            const std::string where =
                r.stop == MlmcStop::TimeLimit
                    ? "at its time limit"
                    : "at level " + std::to_string(r.finest_level()) +
                          (r.stop == MlmcStop::DeviceCapacity ? ", the finest its Sobol points reach"
                                                              : ", the finest allowed");
            std::ostringstream os;
            os.precision(3);
            os << "The multilevel run did not reach its time-step bias target: it stopped " << where
               << ", with an estimated remaining bias of " << r.bias;
            if (r.bias_std_error > 0.0)
                os << " +- " << r.bias_std_error;
            os << " against a target of " << r.eps / std::sqrt(2.0) << ".";
            return os.str();
        }

        /// Points per replicate a GPU level starts with: a launch has a
        /// fixed cost that 16 points (the CPU's start) would not repay.
        constexpr long long kGpuMlqmcInitialPoints = 1024;

        SimulationMCResult run_mlmc(const ScriptedProduct<Real> &product, const ISimulationModel<Real> &model,
                                    const PricingSettings &settings, ThreadPool *pool)
        {
            const std::uint64_t seed = static_cast<std::uint64_t>(settings.mc_seed > 0 ? settings.mc_seed : 1);
            // Sobol (the default sampler): multilevel QMC (WP 26 P5), 15-25x
            // cheaper than MLMC on the measured cases, its replicates on the
            // pool; MLMC when a level needs more draws than Sobol has
            // dimensions, or when pseudo-random draws were asked for.
            MlmcResult r;
            std::string sampler_note = " (CPU, pseudo-random)";
            bool done = false;
            std::string device = "cpu";
            int gpus = 0;
            if (settings.mc_sampler == SamplerKind::Sobol)
            {
                MlqmcSettings q;
                q.eps = settings.mc_mlmc_eps;
                q.rel_eps = settings.mc_mlmc_rel_eps;
                q.seed = seed;
                q.owen = settings.mc_sobol_owen;
                q.coarse_conditioning = settings.mc_mlmc_coarse_conditioning;
                q.deadline = settings.mc_deadline;
                // On the GPU when asked for and the device can take the
                // script and the model (WP 26 P6); otherwise the CPU, saying
                // why.
                const bool explicit_gpu = settings.mc_device == ComputeDevice::Gpu;
                std::string gpu_off;
                if (explicit_gpu || (settings.mc_device == ComputeDevice::Auto && gpu::device_count() > 0))
                {
                    MlqmcSettings g = q;
                    g.initial_points = kGpuMlqmcInitialPoints;
                    GpuQmcLevel::Note note;
                    try
                    {
                        r = simulate_mlqmc_levels(
                            [&](int level) -> std::unique_ptr<IQmcLevel>
                            {
                                return std::make_unique<GpuQmcLevel>(product, model, level, g, settings.mc_gpus, note);
                            },
                            g);
                        done = true;
                        device = "gpu";
                        gpus = note.gpus;
                        const std::vector<int> all = gpu::devices_for(settings.mc_gpus);
                        sampler_note = " (GPU: " +
                                       gpu::devices_label(std::vector<int>(all.begin(), all.begin() + gpus)) +
                                       (note.events.empty() ? "" : ", " + note.events) + ")";
                    }
                    catch (const InvalidInput &e)
                    {
                        if (explicit_gpu)
                            throw InvalidInput(std::string("GPU: ") + e.what());
                        gpu_off = std::string("; not on the GPU: ") + e.what();
                    }
                    catch (const gpu::GpuUnavailable &e)
                    {
                        // a card that fails during the run (out of memory:
                        // the cards are shared): Auto starts over on the CPU
                        // (#485)
                        if (explicit_gpu)
                            throw;
                        gpu_off = std::string("; the GPU failed: ") + e.what();
                    }
                }
                if (!done)
                    try
                    {
                        r = simulate_mlqmc(product, model, q, pool);
                        sampler_note = " (CPU" + gpu_off + ")";
                        done = true;
                    }
                    catch (const InvalidInput &e)
                    {
                        sampler_note = std::string(" (CPU, pseudo-random: ") + e.what() + gpu_off + ")";
                    }
            }
            if (!done)
            {
                MlmcSettings s;
                s.eps = settings.mc_mlmc_eps;
                s.seed = seed;
                s.coarse_conditioning = settings.mc_mlmc_coarse_conditioning;
                s.deadline = settings.mc_deadline;
                if (settings.mc_mlmc_rel_eps > 0.0)
                {
                    // A relative target needs the price's scale: level 0's.
                    const MlmcResult pilot = simulate_mlmc_fixed(product, model, {4000}, seed);
                    s.eps = std::max(s.eps, settings.mc_mlmc_rel_eps * std::fabs(pilot.value));
                }
                r = simulate_mlmc(product, model, s);
            }
            SimulationMCResult res;
            res.labels = product.payoff_labels();
            res.values = {r.value};
            res.std_errors = {r.std_error};
            res.discretisation_bias = r.bias;
            if (r.bias_std_error > 0.0)
                res.discretisation_bias_std_error = r.bias_std_error;
            res.discretisation_bias_warning = mlmc_bias_warning(r);
            res.n_paths = 0;
            for (const MlmcLevel &l : r.levels)
                res.n_paths += l.n;
            std::ostringstream os;
            os << "SimulationMCEngine, " << r.diagnostics << "; target RMS error " << r.eps
               << ", estimated remaining bias " << r.bias << sampler_note;
            res.diagnostics = os.str();
            res.device = device;
            res.gpus = gpus;
            return res;
        }

        /// Why the GPU cannot take this plain run, if it cannot (empty: it
        /// can); `dm`, `mats` and `integrated` filled for run_on_gpu when it can.
        std::string gpu_refusal(const ScriptedProduct<Real> &product, ISimulationModel<Real> &model, DeviceModel &dm,
                                std::vector<std::vector<Time>> &mats, scripting::ir::Script &integrated)
        {
            const bool pre = preintegrates(product, model);
            if (!pre)
                model.init(product.timeline(), product.defline());
            if (product.has_exercise() && product.ir().empty())
                return product.ir_refusal().empty() ? "early exercise without a fitted rule" : product.ir_refusal();
            if (!model.describe_device(dm))
                return "this model runs on the CPU only (the GPU simulates Black-Scholes with a flat rate, "
                       "local vol, Heston, SLV, rough Bergomi and, for a script with no event today, Heston-Hull-White)";
            // No limit on the draws per path: past the Joe-Kuo table's 21 201
            // dimensions the Sobol points are padded with Philox, on the
            // device as on the CPU (issue #707).
            mats = discount_lists(product);
            const std::string why = gpu::script_gpu_unsupported(product.program(), dm, mats);
            return why.empty() && pre ? integrate_on_device(product, dm, mats, integrated) : why;
        }

        /// The logical blocks of run_on_gpu's request (its units and
        /// replicates, counted the same way).
        uint64_t gpu_logical_blocks(const PricingSettings &settings)
        {
            const auto requested = static_cast<uint64_t>(settings.mc_paths > 0 ? settings.mc_paths : 100000);
            const bool sobol = settings.mc_sampler == SamplerKind::Sobol;
            const auto B = static_cast<uint64_t>(rqmc_replicates(settings));
            if (sobol)
                return mc::LogicalBlocks::count(sobol_points_per_replicate(requested, B)) * B;
            const uint64_t n_units = settings.mc_antithetic ? (requested + 1) / 2 : requested;
            if (settings.mc_sampler == SamplerKind::Stratified)
                return mc::LogicalBlocks::count(std::max<uint64_t>(1, n_units / B)) * B;
            return mc::LogicalBlocks::count(n_units);
        }

        /**
         * @brief Whether the bias's two runs go side by side, one per card
         *        (issue #419): a run of the page's size fills 40 % of one
         *        V100 (65 536 threads against ~80 000 at 64 registers), and
         *        sharing it between two cards does not shorten it -- each
         *        thread's chain of steps stays as long. Two independent runs
         *        at once do: -6 to -12 % on the Pricing page's SLV products
         *        (one V100 each, 2026-12-02), the same bits.
         *
         * Only when both runs go to the GPU: that path only reads the
         * product (its program, IR and timeline), never its per-path
         * buffers, and uses no thread pool. Not with importance sampling,
         * whose drift search runs the product on the CPU. Not when a run
         * would use more than one card by itself, nor when the request
         * limits itself to one.
         */
        bool bias_runs_side_by_side(const ScriptedProduct<Real> &product, ISimulationModel<Real> &fine,
                                    ISimulationModel<Real> &coarse, const PricingSettings &settings)
        {
            const int cards = gpu::device_count();
            if (settings.mc_device == ComputeDevice::Cpu || cards < 2 || settings.mc_gpus == 1 ||
                settings.mc_importance_drift)
                return false;
            if (gpu::devices_used(static_cast<std::size_t>(cards), gpu_logical_blocks(settings)) > 1)
                return false;
            DeviceModel dm;
            std::vector<std::vector<Time>> mats;
            scripting::ir::Script integrated;
            return gpu_refusal(product, fine, dm, mats, integrated).empty() &&
                   gpu_refusal(product, coarse, dm, mats, integrated).empty();
        }

        /// A plain run with its discretisation bias (WP 26 §9.4): a model
        /// that refines its grid is priced with every step halved, the bias
        /// estimated as the difference from the unhalved run on the same
        /// seed (weak order one: bias(h/2) ~ P(h/2) - P(h)); a model exact
        /// between the product's dates (exact_between_dates) has bias 0.
        SimulationMCResult run_with_bias(const ScriptedProduct<Real> &product, ISimulationModel<Real> &model,
                                         const PricingSettings &settings, ThreadPool *pool)
        {
            PricingSettings plain = settings;
            plain.mc_bias_estimate = false;
            std::unique_ptr<ISimulationModel<Real>> halved = model.clone();
            if (!product.has_exercise() && halved->set_refinement(2))
            {
                SimulationMCResult fine, coarse;
                // false: a card or a kernel failed, and the request lets the
                // CPU take over.
                const auto side_by_side = [&]() -> bool
                {
                    // Held to the cards: falling back to the CPU from here,
                    // the two runs would share the product's per-path buffers.
                    PricingSettings first = plain, second = plain;
                    first.mc_device = second.mc_device = ComputeDevice::Gpu;
                    first.mc_gpus = second.mc_gpus = 1;
                    second.mc_first_gpu = plain.mc_first_gpu + 1;
                    std::exception_ptr fine_failed, coarse_failed;
                    // its kernels count in the caller's kernel log (#626)
                    std::shared_ptr<gpu::KernelScope> scope = gpu::current_kernel_scope();
                    std::thread beside(
                        [&]
                        {
                            const gpu::KernelScopeAdopt adopt(scope);
                            try
                            {
                                coarse = simulate_script(product, model, second, nullptr);
                            }
                            catch (...)
                            {
                                coarse_failed = std::current_exception();
                            }
                        });
                    try
                    {
                        fine = simulate_script(product, *halved, first, pool);
                    }
                    catch (...)
                    {
                        fine_failed = std::current_exception();
                    }
                    beside.join();
                    for (const std::exception_ptr &failed : {fine_failed, coarse_failed})
                    {
                        if (!failed)
                            continue;
                        try
                        {
                            std::rethrow_exception(failed);
                        }
                        catch (const gpu::GpuUnavailable &)
                        {
                            if (plain.mc_device == ComputeDevice::Gpu)
                                throw;
                        }
                        catch (const InvalidInput &)
                        {
                            if (plain.mc_device == ComputeDevice::Gpu)
                                throw;
                        }
                    }
                    if (fine_failed || coarse_failed)
                        return false;
                    fine.gpus += coarse.gpus;
                    fine.diagnostics += " | the unhalved run on a second GPU, side by side";
                    return true;
                };
                if (!bias_runs_side_by_side(product, *halved, model, plain) || !side_by_side())
                {
                    fine = simulate_script(product, *halved, plain, pool);
                    coarse = simulate_script(product, model, plain, pool);
                }
                fine.discretisation_bias = std::fabs(fine.npv() - coarse.npv());
                // Its own error: one seed's |fine - coarse| moves by 0.1-0.3 %
                // of the price from seed to seed on SPY's SLV products, about
                // the size of the bias itself (WP 26 §20). Sobol replicates
                // share their points between the two runs, so the spread of
                // their differences is the difference's error.
                const std::size_t R = fine.replicates.size();
                if (R > 1 && coarse.replicates.size() == R)
                {
                    double mean = 0.0, m2 = 0.0;
                    for (std::size_t i = 0; i < R; ++i)
                        mean += fine.replicates[i] - coarse.replicates[i];
                    mean /= static_cast<double>(R);
                    for (std::size_t i = 0; i < R; ++i)
                    {
                        const double d = fine.replicates[i] - coarse.replicates[i] - mean;
                        m2 += d * d;
                    }
                    fine.discretisation_bias_std_error = std::sqrt(m2 / static_cast<double>(R - 1) / static_cast<double>(R));
                }
                else
                    fine.discretisation_bias_std_error = std::hypot(fine.std_error(), coarse.std_error());
                fine.diagnostics += " | steps halved, discretisation bias estimated from the unhalved run";
                return fine;
            }
            SimulationMCResult res = simulate_script(product, model, plain, pool);
            if (model.exact_between_dates())
                res.discretisation_bias = 0.0;
            else if (product.has_exercise())
                res.diagnostics += " | discretisation bias not estimated (early exercise: the halved run would "
                                   "need its own exercise rule)";
            else
                res.diagnostics += " | discretisation bias not estimated (the model cannot refine its grid)";
            return res;
        }
    } // namespace

    SimulationMCResult simulate_script(const ScriptedProduct<Real> &product, ISimulationModel<Real> &model,
                                       const PricingSettings &settings, ThreadPool *pool)
    {
        // Multilevel Monte Carlo (WP 26 P4c, §9.4): when the script suits
        // it, otherwise the usual route, saying why.
        if (settings.mc_mlmc_eps < 0.0 || settings.mc_mlmc_rel_eps < 0.0)
            throw InvalidInput("mc_mlmc_eps and mc_mlmc_rel_eps must be >= 0 (0: no multilevel Monte Carlo)");
        if (settings.mc_mlmc_rel_eps > 0.0 && !(settings.mc_mlmc_eps > 0.0))
            throw InvalidInput("a relative multilevel target (mc_mlmc_rel_eps) needs mc_mlmc_eps > 0 as its floor");
        if (settings.mc_mlmc_eps > 0.0)
        {
            const std::string why = mlmc_unsuitable(product, model);
            if (why.empty())
                return run_mlmc(product, model, settings, pool);
            PricingSettings plain = settings;
            plain.mc_mlmc_eps = 0.0;
            plain.mc_mlmc_rel_eps = 0.0;
            SimulationMCResult res = simulate_script(product, model, plain, pool);
            res.diagnostics += " (no multilevel Monte Carlo: " + why + ")";
            return res;
        }
        if (settings.mc_bias_estimate)
            return run_with_bias(product, model, settings, pool);

        const bool explicit_gpu = settings.mc_device == ComputeDevice::Gpu;
        const bool want_gpu = explicit_gpu || (settings.mc_device == ComputeDevice::Auto && gpu::device_count() > 0);
        if (!want_gpu)
            return simulate<Real>(product, model, settings, pool);

        DeviceModel dm;
        std::vector<std::vector<Time>> mats;
        scripting::ir::Script integrated;
        const std::string why = gpu_refusal(product, model, dm, mats, integrated);
        if (!why.empty())
        {
            if (explicit_gpu)
                throw InvalidInput("GPU: " + why);
            SimulationMCResult res = simulate<Real>(product, model, settings, pool);
            res.diagnostics += " (on the CPU: " + why + ")";
            return res;
        }

        auto on_gpu = [&]() -> SimulationMCResult
        {
            if (!settings.mc_importance_drift)
                return run_on_gpu(product, model, dm, mats, integrated, settings, nullptr);
            if (!integrated.empty())
            {
                SimulationMCResult res = run_on_gpu(product, model, dm, mats, integrated, settings, nullptr);
                res.diagnostics += " (no importance sampling: the payoff is preintegrated)";
                return res;
            }

            // Importance sampling as simulate() decides it: the drift
            // searched on the host, the pilot -- same seed and draws as the
            // CPU's -- on the device.
            const mc::ImportanceDrift drift = mc::find_importance_drift(product, model);
            if (drift.theta.empty())
            {
                SimulationMCResult res = run_on_gpu(product, model, dm, mats, integrated, settings, nullptr);
                res.diagnostics += " (no importance sampling: " + drift.why_none + ")";
                return res;
            }
            const PricingSettings pilot = detail::importance_pilot(settings);
            const Real plain_se = run_on_gpu(product, model, dm, mats, integrated, pilot, nullptr).std_error();
            const Real is_se = run_on_gpu(product, model, dm, mats, integrated, pilot, &drift.theta).std_error();
            if (!mc::importance_sampling_pays(plain_se, is_se))
            {
                SimulationMCResult res = run_on_gpu(product, model, dm, mats, integrated, settings, nullptr);
                res.diagnostics += " (no importance sampling: the drift did not lower the pilot's variance)";
                return res;
            }
            SimulationMCResult res = run_on_gpu(product, model, dm, mats, integrated, settings, &drift.theta);
            res.diagnostics += mc::importance_note(drift, plain_se, is_se);
            return res;
        };
        const auto on_cpu = [&](const char *reason, const std::exception &e)
        {
            SimulationMCResult res = simulate<Real>(product, model, settings, pool);
            res.diagnostics += std::string(" (on the CPU: ") + reason + e.what() + ")";
            return res;
        };
        try
        {
            return on_gpu();
        }
        catch (const gpu::GpuUnavailable &e)
        {
            // A card that fails during the run (out of memory: the cards are
            // shared with other services) is no error of the request under
            // Auto: the CPU prices it, within the CPU/GPU tolerance of what
            // the card would have given. Gpu keeps the error (#485).
            if (explicit_gpu)
                throw;
            return on_cpu("the GPU failed: ", e);
        }
        catch (const InvalidInput &e)
        {
            // What only the compiled kernels cover (rough Bergomi, several
            // underlyings under local vol), when their compilation fails. A
            // request wrong in itself is refused by the CPU too.
            if (explicit_gpu)
                throw;
            return on_cpu("not on the GPU: ", e);
        }
    }

    std::string preintegrated_risks_refusal(const ScriptedProduct<Real> &product, const ISimulationModel<Real> &model,
                                            bool on_gpu)
    {
        if (!product.preintegration_refusal().empty())
            return product.preintegration_refusal();
        if (product.preintegration_plan() == nullptr)
            return "the preintegration was not asked for";
        if (product.has_exercise())
            return "early exercise";
        const std::unique_ptr<ISimulationModel<Real>> m = model.clone();
        if (!preintegrates(product, *m) && !preintegrates_on_line(product, *m))
            return "the preintegration needs one underlying, one payoff and a model whose log-spot follows one "
                   "Brownian motion";
        if (!on_gpu || gpu::device_count() == 0)
            return "";
        DeviceModel dm;
        if (!describe_for_risks(*m, dm))
            return "this model's risks run on the CPU only";
        auto mats = discount_lists(product);
        if (std::string why = gpu::script_gpu_unsupported(product.program(), dm, mats); !why.empty())
            return why;
        scripting::ir::Script integrated;
        return integrate_on_device(product, dm, mats, integrated);
    }

    std::optional<AADSimulResults> simulate_script_aad_gpu(const ScriptedProduct<Real> &product,
                                                           ISimulationModel<Real> &model, std::size_t n_paths,
                                                           std::uint64_t seed, std::string &why,
                                                           SamplerKind sampler, int max_gpus, bool vibrato)
    {
        if (gpu::device_count() == 0)
        {
            why = "this server has no usable CUDA device";
            return std::nullopt;
        }
        // Under SLV on a line, for the risks alone (ir_preintegration.hpp).
        const bool pre = preintegrates(product, model) || preintegrates_on_line(product, model);
        if (pre && vibrato)
        {
            why = "a preintegrated payoff needs no Vibrato (#747)";
            return std::nullopt;
        }
        if (!pre)
            model.init(product.timeline(), product.defline());
        DeviceModel dm;
        if (!describe_for_risks(model, dm))
        {
            why = "this model's risks run on the CPU only (the GPU differentiates Black-Scholes, Heston, local "
                  "vol, SLV and rough Bergomi)";
            return std::nullopt;
        }
        if (dm.kind == DeviceModel::Kind::HestonHullWhite)
        {
            why = "Heston-Hull-White's adjoint runs on the CPU's tape only";
            return std::nullopt;
        }
        auto mats = discount_lists(product);
        why = gpu::script_gpu_unsupported(product.program(), dm, mats);
        scripting::ir::Script integrated;
        if (why.empty() && pre)
            why = integrate_on_device(product, dm, mats, integrated);
        if (!why.empty())
            return std::nullopt;
        // A model with a grid (every sigma_loc point, every leverage point)
        // takes the adjoint; the others the tangent, a pass per parameter.
        // Both are generated from the script's IR (WP 27, lots L3-L5).
        // vibrato: the tangent's blocks driven by Vibrato, over the scalar
        // risks only (WP 27 §14.11).
        // On a forward curve every model takes the adjoint, which gives the
        // risks per pillar (WP 32); the tangent would need a pass per pillar.
        const bool on_curve = dm.curve.has_value();
        // A preintegrated payoff under Heston takes the adjoint: its pieces
        // cost the tangent more than its steps save (phoenix 21.4 ms against
        // 47.0, double knock-out call 48.3 against 90.7, no library product
        // slower; 262,144 paths, one V100, 2026-12-28, WP 26 § #747).
        const bool adjoint = !vibrato && (dm.kind == DeviceModel::Kind::LocalVol ||
                                          dm.kind == DeviceModel::Kind::SLV ||
                                          dm.kind == DeviceModel::Kind::RoughBergomi || (on_curve && dm.n_assets == 1) ||
                                          (pre && dm.kind == DeviceModel::Kind::Heston));
        if (adjoint && on_curve)
            dm.curve_pillars = pillar_count(dm);
        const int dirs = !vibrato                                     ? mc::dual_directions(dm.kind, dm.n_assets)
                         : dm.n_assets != 1                           ? 0
                         : dm.kind == DeviceModel::Kind::BlackScholes ? 4
                         : dm.kind == DeviceModel::Kind::LocalVol     ? 3
                                                                      : 0;
        if (vibrato && dirs == 0)
        {
            why = "Vibrato covers one underlying under Black-Scholes or local vol";
            return std::nullopt;
        }
        if (dm.kind == DeviceModel::Kind::Heston && dm.jump_k != 0.0)
        {
            why = "jump parameters are set: the GPU does not differentiate the jump compensator";
            return std::nullopt;
        }
        if (!adjoint && dirs <= 0)
        {
            why = "this model's risks run on the CPU only";
            return std::nullopt;
        }
        const bool sobol = sampler == SamplerKind::Sobol;

        gpu::ScriptGpuRequest req;
        req.program = &product.program();
        req.ir = pre ? &integrated : &product.ir();
        req.model = &dm;
        req.baseline = product.baseline();
        req.discount_mats = mats;
        req.antithetic = false; // the CPU adjoint's paths, one per unit
        req.n_units = static_cast<uint64_t>(n_paths);
        req.seed = seed;
        req.devices = gpu::devices_for(max_gpus);
        // Sobol: simulate_aad's replicates (engines/mc/simulation_engine_aad.hpp).
        std::optional<mc::SobolTables> tables;
        if (sobol)
        {
            req.n_units = static_cast<uint64_t>(
                sobol_points_per_replicate(n_paths, static_cast<std::size_t>(kAadRqmcReplicates)));
            tables = mc::sobol_tables(model.sim_dim(), seed, kAadRqmcReplicates, model.brownian_layout(), true);
            req.sobol = &*tables;
        }
        const std::string draws = sobol ? " + Sobol RQMC (" + std::to_string(kAadRqmcReplicates) + " batches)" +
                                              (tables->bridged() ? " + Brownian bridge" : "")
                                        : " + Philox";

        auto run = [&]() -> AADSimulResults
        {
            AADSimulResults res;
            res.risk_labels = dm.curve_pillars > 0 ? model.parameter_labels()
                                                   : device_risk_labels(model, dm.curve.has_value());
            res.n_paths = static_cast<long long>(req.n_units) * (sobol ? kAadRqmcReplicates : 1);
            res.risks.assign(res.risk_labels.size(), 0.0);
            res.risk_std_errors.assign(res.risk_labels.size(), 0.0);
            res.gpus = gpu::gpus_used(req);
            std::string card = gpu::devices_label(std::vector<int>(req.devices.begin(), req.devices.begin() + res.gpus));
            if (adjoint)
            {
                gpu::ScriptAdjointGpuResult r = gpu::simulate_script_adjoint(req);
                // the adjoint may take every card where its launches queue (#756)
                if (r.gpus != res.gpus && r.gpus <= static_cast<int>(req.devices.size()))
                {
                    res.gpus = r.gpus;
                    card = gpu::devices_label(std::vector<int>(req.devices.begin(), req.devices.begin() + res.gpus));
                }
                res.price = r.price.mean;
                res.price_std_error = r.price.std_error();
                const std::size_t n_labels = res.risks.size();
                if (dm.curve_pillars > 0) // the kernels' order into the labels'
                {
                    const auto to = labels_of_device(r.risks.size(), n_labels, device_scalars(product, dm),
                                                     static_cast<std::size_t>(dm.curve_pillars));
                    r.risks = rows_to_labels(r.risks, to, n_labels);
                    r.risk_std_errors = rows_to_labels(r.risk_std_errors, to, n_labels);
                    r.replicate_risks = rows_to_labels(r.replicate_risks, to, n_labels);
                }
                else if (r.risks.size() < n_labels) // 0 for what the kernel does not differentiate, as the tangent's
                {
                    std::vector<std::size_t> to(r.risks.size());
                    std::iota(to.begin(), to.end(), std::size_t{0});
                    r.risks = rows_to_labels(r.risks, to, n_labels);
                    r.risk_std_errors = rows_to_labels(r.risk_std_errors, to, n_labels);
                    r.replicate_risks = rows_to_labels(r.replicate_risks, to, n_labels);
                }
                for (std::size_t i = 0; i < res.risks.size() && i < r.risks.size(); ++i)
                {
                    res.risks[i] = r.risks[i];
                    res.risk_std_errors[i] = r.risk_std_errors[i];
                }
                if (sobol && !r.risks.empty() && r.risks.size() == res.risks.size())
                    res.replicate_risks = r.replicate_risks;
                res.diagnostics = "per-path adjoint on GPU (" + card + ", " + std::to_string(r.risks.size()) +
                                  (sobol ? " risks)" : " risks, batches of 512)") + draws + " + " + r.note;
            }
            else
            {
                std::string how;
                const auto reps =
                    vibrato ? gpu::simulate_script_vibrato(req, dirs, &how) : gpu::simulate_script_duals(req, &how);
                if (!sobol)
                {
                    const std::vector<WelfordAccumulator> &w = reps.front();
                    res.price = w[0].mean;
                    res.price_std_error = w[0].std_error();
                    for (std::size_t i = 0; i + 1 < w.size() && i < res.risks.size(); ++i)
                    {
                        res.risks[i] = w[i + 1].mean;
                        res.risk_std_errors[i] = w[i + 1].std_error();
                    }
                }
                else
                {
                    // Replicate means are i.i.d.: their spread is the error.
                    std::vector<WelfordAccumulator> acc(reps.front().size());
                    for (const auto &w : reps)
                    {
                        for (std::size_t i = 0; i < w.size(); ++i)
                            acc[i].add(w[i].mean);
                        // every risk per replicate, 0 for what the kernel does not differentiate
                        for (std::size_t i = 0; i < res.risks.size(); ++i)
                            res.replicate_risks.push_back(i + 1 < w.size() ? w[i + 1].mean : 0.0);
                    }
                    res.price = acc[0].mean;
                    res.price_std_error = acc[0].std_error();
                    for (std::size_t i = 0; i + 1 < acc.size() && i < res.risks.size(); ++i)
                    {
                        res.risks[i] = acc[i + 1].mean;
                        res.risk_std_errors[i] = acc[i + 1].std_error();
                    }
                }
                res.diagnostics = std::string(vibrato ? "Vibrato" : "forward-mode") + " risks on GPU (" + card + ", " +
                                  std::to_string(dirs) + " directions)" + draws + " + " + how;
            }
            if (pre)
                res.diagnostics += " + analytic preintegration";
            res.diagnostics += curve_risks_note(dm.curve.has_value() && dm.curve_pillars == 0);
            return res;
        };
        // A card short of memory (the LLM shares it) is a reason to stay on
        // the CPU, not an error of the request.
        try
        {
            return run();
        }
        catch (const gpu::GpuUnavailable &e)
        {
            why = e.what();
            return std::nullopt;
        }
        catch (const InvalidInput &e) // what only the compiled kernels cover, with compilation off
        {
            why = e.what();
            return std::nullopt;
        }
    }

    std::optional<AADSimulResults> simulate_script_aad_mlqmc_gpu(const ScriptedProduct<Real> &product,
                                                                 const ISimulationModel<Real> &model, double eps,
                                                                 double rel_eps, std::uint64_t seed,
                                                                 std::string &why, int max_gpus,
                                                                 std::optional<std::chrono::steady_clock::time_point>
                                                                     deadline)
    {
        if (gpu::device_count() == 0)
        {
            why = "this server has no usable CUDA device";
            return std::nullopt;
        }
        why = mlmc_unsuitable(product, model);
        if (!why.empty())
            return std::nullopt;

        MlqmcSettings s;
        s.eps = eps;
        s.rel_eps = rel_eps;
        s.seed = seed;
        s.initial_points = kGpuMlqmcInitialPoints;
        s.deadline = deadline;
        GpuQmcLevel::Note note;
        GpuQmcLevel::Risks risks;
        MlmcResult r;
        try
        {
            r = simulate_mlqmc_levels(
                [&](int level) -> std::unique_ptr<IQmcLevel>
                { return std::make_unique<GpuQmcLevel>(product, model, level, s, max_gpus, note, &risks); },
                s);
        }
        catch (const InvalidInput &e)
        {
            why = e.what();
            return std::nullopt;
        }
        catch (const gpu::GpuUnavailable &e)
        {
            why = e.what();
            return std::nullopt;
        }

        AADSimulResults res;
        res.price = r.value;
        res.price_std_error = r.std_error;
        res.discretisation_bias = r.bias;
        if (r.bias_std_error > 0.0)
            res.discretisation_bias_std_error = r.bias_std_error;
        res.discretisation_bias_warning = mlmc_bias_warning(r);
        res.gpus = note.gpus;
        for (const MlmcLevel &l : r.levels)
            res.n_paths += l.n;
        {
            // The levels' adjoints carry the pillars of a forward curve (WP 32):
            // every label, the kernels' order put into the labels'.
            auto m = model.clone();
            m->init(product.timeline(), product.defline());
            DeviceModel dm;
            const bool described = m->describe_device(dm);
            res.risk_labels = m->parameter_labels();
            const int P = described ? pillar_count(dm) : 0;
            if (P > 0)
            {
                const std::size_t R = static_cast<std::size_t>(risks.replicates), nl = res.risk_labels.size();
                for (std::vector<double> &rows : risks.levels)
                    if (R > 0 && rows.size() % R == 0 && !rows.empty())
                        rows = rows_to_labels(rows, labels_of_device(rows.size() / R, nl, device_scalars(product, dm), static_cast<std::size_t>(P)),
                                              nl);
            }
        }
        // A risk is the sum of its levels' estimates, each the mean of the
        // level's replicates; its variance the sum of theirs.
        const std::size_t np = res.risk_labels.size(), R = static_cast<std::size_t>(risks.replicates);
        res.risks.assign(np, 0.0);
        std::vector<double> var(np, 0.0), column(R);
        for (const std::vector<double> &rows : risks.levels)
            for (std::size_t p = 0; p < np && rows.size() == R * np; ++p)
            {
                for (std::size_t b = 0; b < R; ++b)
                    column[b] = rows[b * np + p];
                res.risks[p] += mlqmc_detail::replicate_mean(column);
                var[p] += mlqmc_detail::replicate_variance(column);
            }
        for (const double v : var)
            res.risk_std_errors.push_back(std::sqrt(v));

        const std::vector<int> all = gpu::devices_for(max_gpus);
        std::ostringstream os;
        os << r.diagnostics << "; target RMS error " << r.eps << ", estimated remaining bias " << r.bias
           << "; risks by the per-path adjoint of every level (" << np << " risks, GPU: "
           << gpu::devices_label(std::vector<int>(all.begin(), all.begin() + note.gpus)) << ")";
        res.diagnostics = os.str();
        return res;
    }

    std::optional<AADSimulResults> simulate_script_aad_ir(const ScriptedProduct<Real> &product,
                                                          ISimulationModel<Real> &model, std::size_t n_paths,
                                                          std::uint64_t seed, std::string &why)
    {
        namespace ir = scripting::ir;
        if (n_paths == 0)
            throw InvalidInput("simulate_script_aad_ir: need at least one path");
        const bool pre = preintegrates(product, model) || preintegrates_on_line(product, model);
        if (!pre)
            model.init(product.timeline(), product.defline());
        DeviceModel dm;
        auto mats = discount_lists(product);
        ir::Script integrated;
        if (product.has_exercise() || product.ir().empty())
            why = "early exercise: the IR's CPU adjoint does not cover it (the tape and the GPU do)";
        else if (!describe_for_risks(model, dm))
            why = "this model's step is not in the IR";
        else if (dm.kind == DeviceModel::Kind::Heston && dm.jump_k != 0.0)
            why = "jump parameters are set: the IR's Heston step has no jumps";
        else if (dm.kind == DeviceModel::Kind::HestonHullWhite)
            why = "Heston-Hull-White's adjoint runs on the CPU's tape only";
        else if (pre)
            why = integrate_payoff(product, dm, mats, integrated);
        else
            why = ir::path_program_unsupported(product.ir(), dm.kind, dm.n_assets);
        if (!why.empty())
            return std::nullopt;
        const ir::Script &script = pre ? integrated : product.ir();

        // On a forward curve, its pillar shifts too (WP 32), as the tape's.
        const int P = dm.n_assets == 1 ? pillar_count(dm) : 0;
        // Milstein before the dates (#371) steps as the model does (#725):
        // without it the program stepped log-Euler on a Milstein model.
        const ir::PathProgram primal = ir::path_program(script, dm.kind, dm.n_assets, true, false, false, false,
                                                        dm.milstein_before_dates, dm.curve.has_value(), P);
        const ir::PathProgram adjoint = ir::adjoint(primal);
        const ir::PathData data = ir::path_data(primal.layout, dm, script, mats, product.baseline());
        const std::size_t n_gradient = data.theta.size();
        const auto n_risks = static_cast<std::size_t>(primal.layout.n_risks - P);

        AADSimulResults res;
        res.risk_labels = P > 0 ? model.parameter_labels() : device_risk_labels(model, dm.curve.has_value());
        const std::size_t n_labels = res.risk_labels.size();
        // The labels: the layout's risks, then the grid's points (a model
        // with more labels -- Bates's jumps -- has zero risks there), then
        // the pillars, which the layout holds after the scalars.
        const auto gradient_index = [&](std::size_t label) -> std::size_t
        {
            if (label < n_risks)
                return label;
            if (P > 0 && label >= n_labels - static_cast<std::size_t>(P))
                return static_cast<std::size_t>(primal.layout.th_pillar0) + (label - (n_labels - P));
            return primal.layout.th_grid >= 0 ? static_cast<std::size_t>(primal.layout.th_grid) + (label - n_risks)
                                              : n_gradient;
        };

        constexpr std::size_t kBatch = 64; // simulate_aad's
        ir::DerivativeScratch scratch;
        mc::PathDraws draws;
        draws.seed = seed;
        draws.stride = dm.stride;
        std::vector<double> gradient(n_gradient);
        WelfordAccumulator price_acc;
        std::vector<WelfordAccumulator> risk_acc(n_labels);
        for (std::size_t done = 0; done < n_paths; done += kBatch)
        {
            const std::size_t batch = std::min(kBatch, n_paths - done);
            std::fill(gradient.begin(), gradient.end(), 0.0);
            WelfordAccumulator batch_price;
            for (std::size_t p = 0; p < batch; ++p)
            {
                draws.begin(static_cast<std::uint64_t>(done + p));
                batch_price.add(ir::run_path_adjoint(primal, adjoint, data, dm, script, draws, 1.0, 1.0, scratch,
                                                     gradient.data()));
            }
            for (std::size_t j = 0; j < n_labels; ++j)
            {
                const std::size_t at = gradient_index(j);
                risk_acc[j].add(at < n_gradient ? gradient[at] / static_cast<Real>(batch) : 0.0);
            }
            price_acc.add(batch_price.mean);
        }
        res.price = price_acc.mean;
        res.price_std_error = price_acc.std_error();
        res.risks.resize(n_labels);
        res.risk_std_errors.resize(n_labels);
        for (std::size_t j = 0; j < n_labels; ++j)
        {
            res.risks[j] = risk_acc[j].mean;
            res.risk_std_errors[j] = risk_acc[j].std_error();
        }
        res.n_paths = static_cast<long long>(n_paths);
        res.diagnostics = "adjoint from the script's IR on the CPU (batches of 64) + Philox";
        if (pre)
            res.diagnostics += " + analytic preintegration";
        return res;
    }

    namespace
    {
        /// Per replicate, (up - down) / (2 h) of the risks `pick` sums; the
        /// replicates' mean and error. Empty when a run has no replicates.
        template <class Pick>
        std::optional<WelfordAccumulator> paired_difference(const AADSimulResults &up, const AADSimulResults &down,
                                                            double h, Pick pick)
        {
            const std::size_t n = up.risks.size();
            if (n == 0 || up.replicate_risks.empty() || up.replicate_risks.size() % n != 0 ||
                down.replicate_risks.size() != up.replicate_risks.size())
                return std::nullopt;
            WelfordAccumulator acc;
            for (std::size_t r = 0; r < up.replicate_risks.size() / n; ++r)
                acc.add((pick(up.replicate_risks.data() + r * n) - pick(down.replicate_risks.data() + r * n)) /
                        (2.0 * h));
            return acc;
        }
    } // namespace

    namespace
    {
        /// The asset index of a label `prefix` + digits + `end` ("spot[2]",
        /// "lvol[1:"), or nullopt.
        std::optional<std::size_t> indexed_label(const std::string &label, const std::string &prefix, char end)
        {
            if (label.rfind(prefix, 0) != 0)
                return std::nullopt;
            std::size_t at = prefix.size(), value = 0;
            const std::size_t first = at;
            while (at < label.size() && label[at] >= '0' && label[at] <= '9')
                value = value * 10 + static_cast<std::size_t>(label[at++] - '0');
            if (at == first || at >= label.size() || label[at] != end)
                return std::nullopt;
            return value;
        }

        /// One underlying's directions in the model's risks: its spot, and
        /// its vol (Black-Scholes) or every point of its local-vol grid.
        struct SecondOrderAsset
        {
            std::size_t spot = 0;
            bool has_spot = false;
            std::vector<std::size_t> vol;
        };

        /// The model's underlyings, from its labels: "spot" first (one
        /// asset; "vol" or "lvol[i,j]"), or "spot[i]" ("vol[i]" or
        /// "lvol[i:a,b]", issue #696). Empty when the labels have no spot.
        /// (Vibrato differentiates the scalar risks only: no grid vega.)
        std::vector<SecondOrderAsset> second_order_assets(const std::vector<std::string> &labels, bool vibrato)
        {
            std::vector<SecondOrderAsset> assets;
            if (!labels.empty() && labels.front() == "spot")
            {
                SecondOrderAsset a;
                a.has_spot = true;
                for (std::size_t i = 0; i < labels.size(); ++i)
                    if (labels[i] == "vol" || (!vibrato && labels[i].rfind("lvol[", 0) == 0))
                        a.vol.push_back(i);
                assets.push_back(std::move(a));
                return assets;
            }
            const auto at = [&](std::size_t k) -> SecondOrderAsset &
            {
                if (assets.size() <= k)
                    assets.resize(k + 1);
                return assets[k];
            };
            for (std::size_t i = 0; i < labels.size(); ++i)
                if (const auto k = indexed_label(labels[i], "spot[", ']'))
                {
                    at(*k).spot = i;
                    at(*k).has_spot = true;
                }
            if (assets.empty())
                return assets;
            for (std::size_t i = 0; i < labels.size(); ++i)
            {
                std::optional<std::size_t> k = indexed_label(labels[i], "vol[", ']');
                if (!k && !vibrato)
                    k = indexed_label(labels[i], "lvol[", ':');
                if (k && *k < assets.size())
                    assets[*k].vol.push_back(i);
            }
            for (const SecondOrderAsset &a : assets)
                if (!a.has_spot)
                    return {};
            return assets;
        }

        /// The replicates' mean and error of f(r), r over the replicates.
        template <class F>
        WelfordAccumulator over_replicates(std::size_t replicates, F f)
        {
            WelfordAccumulator acc;
            for (std::size_t r = 0; r < replicates; ++r)
                acc.add(f(r));
            return acc;
        }
    } // namespace

    std::optional<ScriptSecondOrderResults> simulate_script_second_order_gpu(const ScriptedProduct<Real> &product,
                                                                             const ISimulationModel<Real> &model,
                                                                             std::size_t n_paths, std::uint64_t seed,
                                                                             std::string &why, double rel_spot_bump,
                                                                             double vol_bump, int max_gpus,
                                                                             bool vibrato, bool jumps_measured)
    {
        if (!(rel_spot_bump > 0.0) || !(vol_bump > 0.0))
            throw InvalidInput("second-order risks: the bumps must be positive");
        // A payoff that jumps has a pathwise delta of 0 on every path, and so
        // a bumped one: the second order would read 0 +- 0, a wrong number
        // shown as an exact one.
        // Preintegrated (#747), the delta has the jumps.
        if (!vibrato && !jumps_measured && product.analysis().spot_comparison && !product.program().fuzzy &&
            !preintegrated_risks_refusal(product, model, true).empty())
        {
            why = "the payoff jumps where the script compares the spot to a level, and a pathwise delta (so its "
                  "bump) sees none of the jump: tick fuzzy, or write the digital with lastStepDigital";
            return std::nullopt;
        }
        const std::vector<std::string> &labels = model.parameter_labels();
        const std::vector<SecondOrderAsset> assets = second_order_assets(labels, vibrato);
        if (assets.empty())
        {
            why = "second-order risks need a model whose parameters include the spot of each underlying";
            return std::nullopt;
        }
        const std::size_t n_assets = assets.size();
        // Vanna and volga when every underlying has its vol direction:
        // Black-Scholes's vol, or every point of a local-vol grid.
        bool with_vol = true;
        for (const SecondOrderAsset &a : assets)
            with_vol = with_vol && !a.vol.empty();
        const auto run_bumped = [&](const std::vector<std::size_t> &which, double h) -> std::optional<AADSimulResults>
        {
            std::unique_ptr<ISimulationModel<Real>> m = model.clone();
            for (std::size_t i : which)
                *m->parameters()[i] += h;
            return simulate_script_aad_gpu(product, *m, n_paths, seed, why, SamplerKind::Sobol, max_gpus, vibrato);
        };
        std::vector<double> hs(n_assets);
        std::vector<AADSimulResults> ups, downs;
        for (std::size_t a = 0; a < n_assets; ++a)
        {
            hs[a] = rel_spot_bump * std::abs(*model.parameters()[assets[a].spot]);
            auto up = run_bumped({assets[a].spot}, hs[a]);
            if (!up)
                return std::nullopt;
            auto down = run_bumped({assets[a].spot}, -hs[a]);
            if (!down)
                return std::nullopt;
            ups.push_back(std::move(*up));
            downs.push_back(std::move(*down));
        }

        ScriptSecondOrderResults res;
        res.labels = labels;
        const std::size_t n = labels.size();
        const char *no_replicates = "second-order risks need the first-order runs' Sobol replicates";
        for (std::size_t a = 0; a < n_assets; ++a)
        {
            std::vector<Real> row(n, 0.0), row_errors(n, 0.0);
            for (std::size_t i = 0; i < n; ++i)
            {
                const auto d = paired_difference(ups[a], downs[a], hs[a], [i](const Real *r)
                                                 { return r[i]; });
                if (!d)
                {
                    why = no_replicates;
                    return std::nullopt;
                }
                row[i] = d->mean;
                row_errors[i] = d->std_error();
            }
            res.spot_rows.push_back(row);
            if (a == 0)
            {
                res.spot_row = std::move(row);
                res.spot_row_std_errors = std::move(row_errors);
            }
        }
        // Every run on the same replicates: their count is the first's.
        const std::size_t replicates = ups.front().replicate_risks.size() / n;
        for (std::size_t a = 0; a < n_assets; ++a)
            if (ups[a].replicate_risks.size() != replicates * n || downs[a].replicate_risks.size() != replicates * n)
            {
                why = no_replicates;
                return std::nullopt;
            }
        // The cross term of a and b: bump a read on delta b, bump b read on
        // delta a -- the same quantity, so their mean, replicate by
        // replicate on the same Sobol points (its error the replicates').
        const auto bumped_on = [&](std::size_t a, std::size_t k, std::size_t r)
        {
            return (ups[a].replicate_risks[r * n + k] - downs[a].replicate_risks[r * n + k]) / (2.0 * hs[a]);
        };
        res.gamma_matrix.assign(n_assets * n_assets, 0.0);
        res.gamma_matrix_std_errors.assign(n_assets * n_assets, 0.0);
        for (std::size_t a = 0; a < n_assets; ++a)
            for (std::size_t b = 0; b < n_assets; ++b)
            {
                double value, error;
                if (a == b)
                {
                    value = res.spot_rows[a][assets[a].spot];
                    const auto d = paired_difference(ups[a], downs[a], hs[a],
                                                     [&](const Real *r)
                                                     { return r[assets[a].spot]; });
                    error = d->std_error();
                }
                else
                {
                    const WelfordAccumulator c = over_replicates(
                        replicates, [&](std::size_t r)
                        { return 0.5 * (bumped_on(a, assets[b].spot, r) + bumped_on(b, assets[a].spot, r)); });
                    value = c.mean;
                    error = c.std_error();
                }
                res.gamma_matrix[a * n_assets + b] = value;
                res.gamma_matrix_std_errors[a * n_assets + b] = error;
            }
        res.gamma = res.spot_row[assets[0].spot];
        res.gamma_std_error = res.spot_row_std_errors[assets[0].spot];
        for (const SecondOrderAsset &a : assets)
            res.spot_labels.push_back(labels[a.spot]);
        res.spot_bump = hs[0];
        res.spot_bumps = hs;
        if (with_vol)
        {
            for (std::size_t a = 0; a < n_assets; ++a)
            {
                const std::vector<std::size_t> &vol_index = assets[a].vol;
                const auto vega = [&](const Real *row)
                {
                    double v = 0.0;
                    for (std::size_t i : vol_index)
                        v += row[i];
                    return v;
                };
                const auto vanna = paired_difference(ups[a], downs[a], hs[a], vega);
                const auto vup = run_bumped(vol_index, vol_bump);
                const auto vdown = vup ? run_bumped(vol_index, -vol_bump) : std::nullopt;
                if (!vup || !vdown)
                    return std::nullopt;
                const auto volga = paired_difference(*vup, *vdown, vol_bump, vega);
                if (!volga)
                {
                    why = no_replicates;
                    return std::nullopt;
                }
                res.vannas.push_back(vanna->mean);
                res.vanna_std_errors.push_back(vanna->std_error());
                res.volgas.push_back(volga->mean);
                res.volga_std_errors.push_back(volga->std_error());
            }
            res.vol_bump = vol_bump;
            // The scalars: one underlying's only (several have a vanna each).
            if (n_assets == 1)
            {
                res.vanna = res.vannas[0];
                res.vanna_std_error = res.vanna_std_errors[0];
                res.volga = res.volgas[0];
                res.volga_std_error = res.volga_std_errors[0];
            }
        }
        const bool grid = assets[0].vol.size() > 1;
        const std::string each = n_assets > 1 ? " each underlying's" : "";
        std::ostringstream method;
        if (vibrato)
            method << "Vibrato on the GPU: each path pathwise up to the last step and a likelihood ratio over it, "
                      "so that the payoff's jump at its final date has its greeks; central differences of those "
                      "risks, spot +-"
                   << rel_spot_bump * 100.0 << " %";
        else
            method << "bump on the adjoint: central differences of the GPU's first-order risks," << each << " spot +-"
                   << rel_spot_bump * 100.0 << " %";
        if (with_vol)
            method << "," << each << " vol +-" << vol_bump * 1e4 << " bp"
                   << (grid ? (n_assets > 1 ? " (a parallel shift of its local-vol grid)"
                                            : " (a parallel shift of the local-vol grid)")
                            : "");
        if (n_assets > 1)
            method << ", " << 4 * n_assets / (with_vol ? 1 : 2)
                   << " runs; a cross gamma is the mean of its two estimates (bump i on delta j, bump j on delta i)";
        method << ", each pair on the same Sobol points (the error is the " << kAadRqmcReplicates
               << " replicates' spread)";
        res.method = method.str();
        res.diagnostics = ups.front().diagnostics;
        return res;
    }

    namespace
    {
        bool crisp_comparison(scripting::ir::Op op)
        {
            using scripting::ir::Op;
            return op == Op::Eq || op == Op::Ne || op == Op::Gt || op == Op::Ge || op == Op::Lt || op == Op::Le;
        }

        /// "" when Vibrato covers the product on this model, else why not.
        std::string vibrato_unsupported(const ScriptedProduct<Real> &product, const DeviceModel &dm)
        {
            const scripting::ir::Script &ir = product.ir();
            if (ir.empty() && !product.ir_refusal().empty())
                return product.ir_refusal();
            if (product.has_exercise() || ir.empty())
                return "early exercise is not covered by Vibrato";
            // Vibrato re-evaluates the final date at X, Z and -Z; the last
            // step's bridge factor is the step's, which it would not move.
            if (ir.has_bridge)
                return "survivalAbove() / survivalBelow() are not covered by Vibrato: tick fuzzy";
            // Several underlyings (issue #696): the bump on the adjoint takes
            // them once the comparison is smoothed.
            if (dm.n_assets != 1)
                return "the payoff jumps where the script compares the spots, and Vibrato (which takes such a jump) "
                       "covers one underlying: with the comparison smoothed (fuzzy, on the Scripting page) the bump on the "
                       "adjoint gives the gamma matrix";
            // Vibrato's weight is Z / s, s the last step's standard deviation.
            // Under Heston and SLV, s = sqrt(v dt) with a variance that comes
            // near 0 (always so when Feller's condition fails): E[1 / s]
            // diverges and the estimator has no finite variance (§14.11).
            if (dm.kind == DeviceModel::Kind::Heston || dm.kind == DeviceModel::Kind::SLV ||
                dm.kind == DeviceModel::Kind::HestonHullWhite)
                return "under a stochastic variance the last step's variance comes near zero, where Vibrato's "
                       "likelihood-ratio weight has no finite variance: tick fuzzy for this payoff";
            if (dm.kind == DeviceModel::Kind::RoughBergomi)
                return "Vibrato does not cover rough Bergomi, whose last step draws two normals for the spot";
            if (const std::string w = scripting::ir::path_program_unsupported(dm.kind, 1); !w.empty())
                return w;
            // A comparison at an earlier date: a jump that the pathwise part
            // of Vibrato would miss (a barrier observed on dates).
            for (std::size_t e = 0; e + 1 < ir.n_events(); ++e)
                for (const scripting::ir::Inst &in : ir.event(e).code)
                    if (crisp_comparison(in.op))
                        return "the payoff jumps before its final date (a comparison at an earlier date): Vibrato "
                               "covers a jump at the final date only; tick fuzzy for the others";
            // A level fixed from the spot at an earlier date and read at the
            // final one (a strike set at a later fixing, an average): the
            // jump's position then moves with the spot's path, a dependence
            // the likelihood ratio over the last step does not see. A digital
            // struck at 100 % of a later fixing priced with a gamma of -0.019
            // where its price does not depend on today's spot at all.
            if (product.analysis().path_dependent)
                return "the payoff reads the spot at an earlier date (a strike fixed later, an average), so where it "
                       "jumps moves with the path, which Vibrato does not follow; tick fuzzy for this payoff";
            return "";
        }
    } // namespace

    std::optional<ScriptSecondOrderResults> simulate_script_second_order_vibrato(
        const ScriptedProduct<Real> &product, const ISimulationModel<Real> &model_in, std::size_t n_paths,
        std::uint64_t seed, std::string &why, double rel_spot_bump, double vol_bump)
    {
        namespace ir = scripting::ir;
        if (n_paths == 0)
            throw InvalidInput("second-order risks: need at least one path");
        if (!(rel_spot_bump > 0.0) || !(vol_bump > 0.0))
            throw InvalidInput("second-order risks: the bumps must be positive");
        std::unique_ptr<ISimulationModel<Real>> model = model_in.clone();
        model->init(product.timeline(), product.defline());
        DeviceModel dm;
        if (!describe_for_risks(*model, dm))
        {
            why = "this model's step is not in the IR";
            return std::nullopt;
        }
        why = vibrato_unsupported(product, dm);
        if (!why.empty())
            return std::nullopt;

        const ir::PathProgram primal =
            ir::path_program(product.ir(), dm.kind, 1, true, true, false, false, dm.milstein_before_dates,
                             dm.curve.has_value());
        const ir::PathLayout &l = primal.layout;
        const int K = l.n_risks;
        std::vector<std::int32_t> dirs(static_cast<std::size_t>(K));
        std::iota(dirs.begin(), dirs.end(), 0);
        const ir::PathProgram tan = ir::tangent(primal, dirs);
        const ir::PathData base =
            ir::path_data(l, dm, product.ir(), discount_lists(product), product.baseline());
        const auto bumped = [&](int slot, double h)
        {
            ir::PathData d = base;
            d.theta[static_cast<std::size_t>(slot)] += h;
            return d;
        };
        const double S = base.theta[static_cast<std::size_t>(l.th_spot)];
        const double hs = rel_spot_bump * std::abs(S);
        const ir::PathData spot_up = bumped(l.th_spot, hs), spot_down = bumped(l.th_spot, -hs);
        const bool one_vol = dm.kind == DeviceModel::Kind::BlackScholes;
        const ir::PathData vol_up = one_vol ? bumped(l.th_vol, vol_bump) : base;
        const ir::PathData vol_down = one_vol ? bumped(l.th_vol, -vol_bump) : base;

        const auto nk = static_cast<std::size_t>(K);
        std::vector<WelfordAccumulator> row(nk), volga(1);
        std::vector<double> up(nk), down(nk), vup(nk), vdown(nk);
        ir::DerivativeScratch w;
        mc::PathDraws draws;
        draws.seed = seed;
        draws.stride = dm.stride;
        const auto run = [&](const ir::PathData &d, std::uint64_t p, std::vector<double> &out)
        {
            draws.begin(p);
            ir::run_path_vibrato(tan, K, d, dm, product.ir(), draws, w, out.data());
        };
        for (std::size_t p = 0; p < n_paths; ++p)
        {
            product.check_stop();
            run(spot_up, p, up);
            run(spot_down, p, down);
            for (std::size_t k = 0; k < nk; ++k)
                row[k].add((up[k] - down[k]) / (2.0 * hs));
            if (one_vol)
            {
                run(vol_up, p, vup);
                run(vol_down, p, vdown);
                const auto v = static_cast<std::size_t>(l.th_vol);
                volga[0].add((vup[v] - vdown[v]) / (2.0 * vol_bump));
            }
        }

        ScriptSecondOrderResults res;
        res.labels = model->parameter_labels();
        res.spot_row.assign(res.labels.size(), 0.0);
        res.spot_row_std_errors.assign(res.labels.size(), 0.0);
        for (std::size_t k = 0; k < nk && k < res.labels.size(); ++k)
        {
            res.spot_row[k] = row[k].mean;
            res.spot_row_std_errors[k] = row[k].std_error();
        }
        res.spot_bump = hs;
        res.gamma = row[static_cast<std::size_t>(l.th_spot)].mean;
        res.gamma_std_error = row[static_cast<std::size_t>(l.th_spot)].std_error();
        if (one_vol)
        {
            const auto v = static_cast<std::size_t>(l.th_vol);
            res.vanna = row[v].mean;
            res.vanna_std_error = row[v].std_error();
            res.volga = volga[0].mean;
            res.volga_std_error = volga[0].std_error();
            res.vol_bump = vol_bump;
        }
        std::ostringstream method;
        method << "Vibrato: each path pathwise up to the last step and a likelihood ratio over it, so that the "
                  "payoff's jump at its final date has its greeks; gamma by central differences of that delta at "
                  "spot +-"
               << rel_spot_bump * 100.0 << " %";
        if (one_vol)
            method << ", vanna and volga of its vega (vol +-" << vol_bump * 1e4 << " bp)";
        method << ", each pair on the same paths (" << n_paths << " Philox paths on the CPU, the error their spread)";
        res.method = method.str();
        res.diagnostics = "Vibrato from the script's IR on the CPU";
        return res;
    }

    std::optional<ScriptSecondOrderResults> simulate_script_second_order(const ScriptedProduct<Real> &product,
                                                                         const ISimulationModel<Real> &model,
                                                                         std::size_t n_paths, std::uint64_t seed,
                                                                         std::string &why, bool jumps_measured)
    {
        if (!(product.analysis().spot_comparison && !product.program().fuzzy) ||
            (product.preintegration_plan() != nullptr && preintegrated_risks_refusal(product, model, true).empty()))
            return simulate_script_second_order_gpu(product, model, n_paths, seed, why);
        if (jumps_measured)
        {
            std::optional<ScriptSecondOrderResults> so =
                simulate_script_second_order_gpu(product, model, n_paths, seed, why, 1e-2, 2.5e-3, 0, false, true);
            if (so)
                so->method += "; the payoff jumps where it compares the spot, and the bump differentiates the "
                              "hard adjoint, whose share of the jumps was measured to be below its error";
            return so;
        }
        // A payoff that jumps: Vibrato, on the GPU when it can take it (the
        // same checks first), else on the CPU.
        {
            std::unique_ptr<ISimulationModel<Real>> m = model.clone();
            m->init(product.timeline(), product.defline());
            DeviceModel dm;
            if (!describe_for_risks(*m, dm))
            {
                why = "this model's step is not in the IR";
                return std::nullopt;
            }
            why = vibrato_unsupported(product, dm);
            if (!why.empty())
                return std::nullopt;
        }
        std::string gpu_why;
        if (auto so = simulate_script_second_order_gpu(product, model, n_paths, seed, gpu_why, 1e-2, 2.5e-3, 0, true))
            return so;
        auto so = simulate_script_second_order_vibrato(product, model, n_paths, seed, why);
        if (so)
            so->diagnostics += " (on the CPU: " + gpu_why + ")";
        return so;
    }

    std::vector<QmcLevelStats> mlqmc_fixed_levels(const ScriptedProduct<Real> &product,
                                                  const ISimulationModel<Real> &model, int finest, long long points,
                                                  const MlqmcSettings &s, bool gpu)
    {
        if (finest < 0 || points < 1 || (points & (points - 1)) != 0)
            throw InvalidInput("mlqmc_fixed_levels: finest >= 0, points a power of two");
        std::vector<QmcLevelStats> out;
        GpuQmcLevel::Note note;
        for (int l = 0; l <= finest; ++l)
        {
            std::unique_ptr<IQmcLevel> level;
            if (gpu)
                level = std::make_unique<GpuQmcLevel>(product, model, l, s, 0, note);
            else
                level = std::make_unique<mlqmc_detail::QmcLevel>(product, model, l, s, nullptr);
            level->add(points);
            out.push_back({level->mean(), level->estimator_variance(), level->cost(), level->points()});
        }
        return out;
    }

} // namespace quantModeling
