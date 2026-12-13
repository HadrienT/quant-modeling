#include "quantModeling/engines/mc/sabr_path_distribution.hpp"

#include "quantModeling/core/sample.hpp"
#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/sabr.hpp"
#include "quantModeling/models/equity/sabr_sim_model.hpp"

#include <cmath>
#include <string>
#include <vector>

namespace quantModeling
{

    namespace
    {
        /// The paths of gpu::simulate_sabr_paths, simulated at init and
        /// handed out one by one.
        class GpuSabrSource final : public PathSource
        {
          public:
            GpuSabrSource(const SabrPathModel &m, std::uint64_t seed, int device)
                : m_(m), seed_(seed), device_(device)
            {
            }

            std::size_t n_underlyings() const override { return 1; }

            void init(const TimeLine &timeline, const std::vector<SampleDef> &defline, std::size_t n_paths) override
            {
                // The model's own step grid and its dates' places on it.
                SABRSimModel<Real> model(m_.forward, m_.rate, m_.alpha, m_.beta, m_.rho, m_.nu, m_.max_dt);
                model.init(timeline, defline);
                const TimeLine &sim = model.sim_timeline();
                const TimeLine dates = canonical_timeline(timeline);
                const std::vector<std::ptrdiff_t> events = event_index_of_step(sim, dates);
                gpu::SabrPathRequest req;
                req.f0 = m_.forward;
                req.alpha0 = m_.alpha;
                req.beta = m_.beta;
                req.rho = m_.rho;
                req.nu = m_.nu;
                req.times.assign(sim.begin(), sim.end());
                req.event_of_step.reserve(events.size());
                for (std::ptrdiff_t e : events)
                    req.event_of_step.push_back(static_cast<int>(e));
                req.n_events = static_cast<int>(dates.size());
                req.n_paths = n_paths;
                req.seed = seed_;
                req.inst_vol = true;
                req.device = device_;
                dates_ = dates;
                numeraire_.clear();
                for (Time t : dates)
                    numeraire_.push_back(std::exp(m_.rate * t)); // as SABRSimModel, once per date
                n_paths_ = n_paths;
                paths_ = gpu::simulate_sabr_paths(req);
                next_ = 0;
            }

            void next_path(Scenario<Real> &scenario) override
            {
                const std::size_t p = next_++;
                for (std::size_t e = 0; e < dates_.size(); ++e)
                {
                    Sample<Real> &smp = scenario[e];
                    smp.spots.assign(1, paths_.forward[e * paths_.stride + p]);
                    smp.numeraire = numeraire_[e];
                    smp.inst_vol = paths_.inst_vol[e * paths_.stride + p];
                }
            }

          private:
            SabrPathModel m_;
            std::uint64_t seed_;
            int device_;
            TimeLine dates_;
            std::vector<Real> numeraire_;
            std::size_t n_paths_ = 0, next_ = 0;
            gpu::SabrPaths paths_;
        };
    } // namespace

    PathDistribution simulate_sabr_path_distribution(const SabrPathModel &m, Real ttm,
                                                     const DistributionSettings &settings, ComputeDevice device,
                                                     int gpu)
    {
        std::string note;
        if (device == ComputeDevice::Gpu || (device == ComputeDevice::Auto && gpu::device_count() > 0))
        {
            try
            {
                GpuSabrSource source(m, settings.seed, gpu);
                PathDistribution out = simulate_path_distribution(source, m.forward, m.rate, m.rate, ttm, settings);
                out.device = "gpu (" + gpu::device_name(gpu) + ")";
                return out;
            }
            catch (const gpu::GpuUnavailable &e)
            {
                if (device == ComputeDevice::Gpu)
                    throw;
                note = std::string("not on the GPU: ") + e.what();
            }
        }
        SABRSimModel<Real> model(m.forward, m.rate, m.alpha, m.beta, m.rho, m.nu, m.max_dt);
        PathDistribution out = simulate_path_distribution(model, m.forward, m.rate, m.rate, ttm, settings);
        out.device = "cpu";
        out.device_note = note;
        return out;
    }

} // namespace quantModeling
