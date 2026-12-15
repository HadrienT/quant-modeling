#include "quantModeling/engines/mc/variance_risks_crn.hpp"

#include "quantModeling/engines/mc/script_engine.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{

    std::optional<CrnBumpRisks> variance_parameter_risks_crn(const ScriptedProduct<Real> &product,
                                                             const scripting::ScriptModelSpec &spec,
                                                             const PricingSettings &settings, ThreadPool *pool,
                                                             std::string &why, const VarianceBumpSizes &bumps)
    {
        if (spec.model != "heston" && spec.model != "slv")
        {
            why = "variance-parameter risks by bumping cover Heston and SLV only";
            return std::nullopt;
        }

        // The plain engine on Sobol replicates, nothing that would make a
        // replicate depend on the run as a whole.
        PricingSettings s = settings;
        s.mc_sampler = SamplerKind::Sobol;
        s.mc_rqmc_batches = std::max(2, settings.mc_rqmc_batches);
        s.mc_bias_estimate = false;
        s.mc_mlmc_eps = 0.0;
        s.mc_mlmc_rel_eps = 0.0;
        s.mc_spot_control = false;
        s.mc_importance_drift = false;

        // The adjoint run's variance step (its price is the one these risks
        // belong to): full-truncation Euler.
        scripting::ScriptModelSpec base = spec;
        base.variance_scheme = mc::VarianceScheme::Euler;

        const HestonParams &h0 = spec.heston;
        struct Param
        {
            const char *label;
            double HestonParams::*field;
            double h;
        };
        const double rho_room = 0.5 * (1.0 - std::fabs(h0.rho));
        const std::array<Param, 5> params{{
            {"v0", &HestonParams::v0, bumps.v0 * std::fabs(h0.v0)},
            {"kappa", &HestonParams::kappa, bumps.kappa * std::fabs(h0.kappa)},
            {"theta", &HestonParams::theta, bumps.theta * std::fabs(h0.theta)},
            {"xi", &HestonParams::xi, bumps.xi * std::fabs(h0.xi)},
            {"rho", &HestonParams::rho, std::min(bumps.rho, rho_room)},
        }};

        CrnBumpRisks out;
        auto price = [&](double HestonParams::*field, double value) -> SimulationMCResult
        {
            scripting::ScriptModelSpec bumped = base;
            bumped.heston.*field = value;
            auto model = scripting::make_script_model<Real>(bumped);
            SimulationMCResult r = simulate_script(product, *model, s, pool);
            ++out.pricings;
            if (out.device.empty())
                out.device = r.device;
            else if (out.device != r.device)
                out.device = "mixed";
            return r;
        };

        for (const Param &p : params)
        {
            if (!(p.h > 0.0))
            {
                why = std::string("a zero bump for ") + p.label + " (the parameter is zero)";
                return std::nullopt;
            }
            const double x = h0.*(p.field);
            const SimulationMCResult up = price(p.field, x + p.h);
            const SimulationMCResult down = price(p.field, x - p.h);
            const std::size_t R = up.replicates.size();
            if (R < 2 || down.replicates.size() != R)
            {
                why = "the bumped runs gave no Sobol replicates to pair (" + up.diagnostics + ")";
                return std::nullopt;
            }
            // Replicate b's central difference; the replicates are i.i.d.
            // and share their points between the two runs.
            double mean = 0.0;
            std::vector<double> d(R);
            for (std::size_t b = 0; b < R; ++b)
            {
                d[b] = (up.replicates[b] - down.replicates[b]) / (2.0 * p.h);
                mean += d[b];
            }
            mean /= static_cast<double>(R);
            double m2 = 0.0;
            for (std::size_t b = 0; b < R; ++b)
                m2 += (d[b] - mean) * (d[b] - mean);
            out.labels.emplace_back(p.label);
            out.values.push_back(mean);
            out.std_errors.push_back(std::sqrt(m2 / static_cast<double>(R - 1) / static_cast<double>(R)));
            out.bumps.push_back(p.h);
        }
        return out;
    }

} // namespace quantModeling
