// The smoothing width of fuzzy scripts: what each eps costs the price (its
// bias) and buys the adjoint delta and vega (their bias and their noise), on
// every library script that carries a width (`# eps:`), started on the
// valuation date as the Price page prices it (blueprint/wp/26-performance.md,
// §5 follow-ups; issues #226, #324, #376).
//
//   build-cuda/qm_gpu_fuzzy_eps_bench [seeds=16]
//
//   QM_BENCH_ONLY=<substring>   only the scripts whose name contains it
//   QM_BENCH_S0=<level>         the initial level (100): the strikes of the
//                               local-vol grid scale with it, so the same
//                               relative width must give the same relative
//                               numbers at 20, 100 or 700 (#376)
//   QM_BENCH_EPS=<a,b,...>      the relative widths (fractions of s0)
//
// The protocol of the other Sobol benches: local vol (52 steps a year), on
// the GPU, Sobol + bridge, 16 replicates, 2^16 points (the site's 50 000
// paths, rounded). Each script is started on the valuation date as
// product_templates.start_on starts it: every date moved by the same number
// of days so that the first is the valuation date, fixed there on the spot
// (a historical fixing: the levels are then fixed amounts, and the delta is
// taken at fixed levels, as the site's).
//
//   reference delta  central difference of the hard price at the spot
//                    +- 1 %, the same draws on both sides, 2^18 points,
//                    averaged over `seeds` seeds;
//   reference vega   the same, every node of the local-vol grid +- 1 vol
//                    point (a parallel shift);
//   price bias       (mean smoothed price - mean hard price) / |mean hard
//                    price|, in % of the price. NOT the joint / separate
//                    criterion: that one is in the error the Price page
//                    reports (#676). The sd of one hard 2^16-point run used
//                    here before is about ten times the page's error under
//                    local vol, whose multilevel run prices to a relative
//                    target, and it let the down-and-in put go joint at
//                    +3.3 page errors. Divide this column by the page's
//                    relative error (the se price_scripted_product returns
//                    at the page's defaults, over the price) for each model
//                    the page offers; WP 26 §5 has those measured, and
//                    api/tests/test_smoothing_joint_bias.py checks every
//                    joint product against its unsmoothed price;
//   delta bias       (mean adjoint delta - reference) / |reference|;
//   delta noise      the adjoint delta's own standard error / |reference|;
//   rmse             sqrt(bias^2 + noise^2): what one run's delta misses;
//   vega bias, noise the same for the adjoint vega (the sum of the grid
//                    nodes' risks; its error from the run's replicates).
//
// eps is relative: the ramp's half-width is eps * s0 (`# eps:` since #376).
// What is smoothed is what the site smooths (pricing_service):
//   greeks joint / separate      every comparison (fuzzy);
//   greeks knock-out             the knock-outs as their thresholds, fuzzy
//                                (the models that cannot condition, and
//                                Heston / SLV below Feller);
//   greeks knock-out-separate    the comparisons, the knock-outs conditioned
//                                (local vol);
//   greeks last-step             lastStepDigital as the threshold
//                                smooth(spot() - K, eps s0)
//                                (product_templates.smoothed_last_step: the
//                                fallback under Heston, SLV, rough Bergomi).
// The hard price is the file's own (knock-outs conditioned, lastStepDigital):
// the smoothed run's bias is measured against the product's price.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/vanilla_bs.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"

namespace qm = quantModeling;
using qm::Real;

namespace
{
    double mean(const std::vector<double> &x)
    {
        double m = 0.0;
        for (double a : x)
            m += a / static_cast<double>(x.size());
        return m;
    }
    double sd(const std::vector<double> &x)
    {
        const double m = mean(x);
        double v = 0.0;
        for (double a : x)
            v += (a - m) * (a - m) / static_cast<double>(x.size() - 1);
        return std::sqrt(v);
    }

    const std::regex kIso(R"(\b\d{4}-\d{2}-\d{2}\b)");

    /// product_templates.start_on: every date moved by the same number of
    /// days so that the first is `start`.
    std::string start_on(const std::string &script, const qm::Date &start)
    {
        std::string first;
        for (auto it = std::sregex_iterator(script.begin(), script.end(), kIso); it != std::sregex_iterator(); ++it)
            if (first.empty() || it->str() < first)
                first = it->str();
        if (first.empty())
            return script;
        const int shift = start - qm::Date::from_iso(first);
        std::string out;
        std::size_t pos = 0;
        for (auto it = std::sregex_iterator(script.begin(), script.end(), kIso); it != std::sregex_iterator(); ++it)
        {
            out += script.substr(pos, static_cast<std::size_t>(it->position()) - pos);
            out += (qm::Date::from_iso(it->str()) + shift).to_iso();
            pos = static_cast<std::size_t>(it->position() + it->length());
        }
        return out + script.substr(pos);
    }

    /// product_templates.smoothed_last_step for lastStepDigital(K) on one
    /// underlying, the only form the library's last-step products use:
    /// smooth(spot() - (K), eps). The width is written in full (%.17g).
    std::string smoothed_last_step(const std::string &script, double eps)
    {
        const std::string name = "lastStepDigital(";
        char width[64];
        std::snprintf(width, sizeof width, "%.17g", eps);
        std::string out;
        std::size_t pos = 0, start;
        while ((start = script.find(name, pos)) != std::string::npos)
        {
            std::size_t i = start + name.size();
            int depth = 1;
            while (depth)
            {
                depth += (script[i] == '(') - (script[i] == ')');
                ++i;
            }
            const std::string level = script.substr(start + name.size(), i - 1 - start - name.size());
            out += script.substr(pos, start - pos) + "smooth(spot() - (" + level + "), " + width + ")";
            pos = i;
        }
        return out + script.substr(pos);
    }

    /// The header line `# key: value`, or "".
    std::string header(const std::string &text, const std::string &key)
    {
        const std::regex re("^# " + key + ": (.+)$", std::regex::multiline);
        std::smatch m;
        return std::regex_search(text, m, re) ? m[1].str() : std::string{};
    }

    std::vector<double> parse_list(const char *s, std::vector<double> fallback)
    {
        if (!s || !*s)
            return fallback;
        std::vector<double> out;
        std::stringstream in(s);
        std::string item;
        while (std::getline(in, item, ','))
            out.push_back(std::atof(item.c_str()));
        return out;
    }
} // namespace

int main(int argc, char **argv)
{
    const int seeds = argc > 1 ? std::atoi(argv[1]) : 16;
    const char *only = std::getenv("QM_BENCH_ONLY");
    const double S0 = std::getenv("QM_BENCH_S0") ? std::atof(std::getenv("QM_BENCH_S0")) : 100.0;
    const std::vector<double> eps_grid =
        parse_list(std::getenv("QM_BENCH_EPS"), {0.001, 0.003, 0.01, 0.02, 0.03, 0.05});
    if (qm::gpu::device_count() == 0)
    {
        std::fprintf(stderr, "no CUDA device\n");
        return 1;
    }
    for (int d = 0; d < qm::gpu::device_count(); ++d)
        qm::gpu::warm_up(d);

    const qm::Date today = qm::Date::from_iso("2026-06-01");
    const qm::ValuationContext ctx{today};
    // The surface of the earlier runs, its strikes in % of s0.
    const std::vector<Real> Kp{60, 80, 90, 100, 110, 120, 150}, T{0.25, 0.5, 1.0, 2.0, 5.0};
    std::vector<Real> K, grid;
    for (Real k : Kp)
        K.push_back(k * S0 / 100.0);
    for (Real k : Kp)
        for (Real t : T)
            grid.push_back(0.22 + 0.3 * (100.0 - k) / 100.0 + 0.005 * t);
    const int points = 16 << 12, ref_points = 16 << 14;
    const double h = 0.01, dv = 0.01;
    const std::map<qm::Date, std::vector<double>> fixings{{today, {S0}}};

    std::vector<std::filesystem::path> files;
    for (const auto &e : std::filesystem::directory_iterator(QM_PRODUCT_LIBRARY_DIR))
        if (e.path().extension() == ".qms")
            files.push_back(e.path());
    std::sort(files.begin(), files.end());

    std::printf("Fuzzy eps (relative, width eps * s0), started on the valuation date, s0 = %g: price bias (%% of "
                "the price, not the page's error: WP 26 §5), adjoint delta and vega bias / noise / rmse (%% of the reference), %d seeds, %d "
                "points.\n\n",
                S0, seeds, points);
    std::printf("%-28s %-19s %7s %8s | %8s %8s %8s | %8s %8s %8s | %18s %18s\n", "script", "greeks", "eps", "p bias %",
                "d bias", "d noise", "d rmse", "v bias", "v noise", "v rmse", "ref delta * s0", "ref vega");
    for (const auto &path : files)
    {
        if (only && path.stem().string().find(only) == std::string::npos)
            continue;
        std::ifstream in(path);
        std::stringstream buf;
        buf << in.rdbuf();
        std::string file = buf.str();
        // the product as one script: its signed parts (# part:) are other runs
        if (const auto part = file.find("\n# part:"); part != std::string::npos)
            file.resize(part + 1);
        if (header(file, "eps").empty() || header(file, "underlyings") != "1")
            continue;
        const std::string mode = header(file, "greeks").empty() ? "joint" : header(file, "greeks");
        const std::string text = start_on(file, today);

        qm::ScriptSettings hard_settings;
        hard_settings.terms_as_parameters = true;
        const qm::ScriptedProduct<Real> hard(text, ctx, hard_settings, fixings);
        if (hard.has_exercise())
            continue;
        auto make = [&](double bump, double vol_shift) -> std::unique_ptr<qm::ISimulationModel<Real>>
        {
            std::vector<Real> g(grid);
            for (Real &v : g)
                v += vol_shift;
            return std::make_unique<qm::LocalVolSimModel<Real>>(S0 * bump, 0.03, 0.01, K, T, g, 1.0 / 52.0);
        };
        auto price = [&](const qm::ScriptedProduct<Real> &p, double bump, double vol_shift, int s, int pts)
        {
            qm::PricingSettings set;
            set.mc_paths = pts;
            set.mc_seed = s;
            set.mc_sampler = qm::SamplerKind::Sobol;
            set.mc_device = qm::ComputeDevice::Gpu;
            auto m = make(bump, vol_shift);
            return qm::simulate_script(p, *m, set).npv();
        };

        std::vector<double> fd, fv, hard_price;
        for (int s = 1; s <= seeds; ++s)
        {
            fd.push_back((price(hard, 1 + h, 0, s, ref_points) - price(hard, 1 - h, 0, s, ref_points)) /
                         (2 * h * S0));
            fv.push_back((price(hard, 1, dv, s, ref_points) - price(hard, 1, -dv, s, ref_points)) / (2 * dv));
            hard_price.push_back(price(hard, 1.0, 0, s, points));
        }
        const double ref = mean(fd), ref_se = sd(fd) / std::sqrt(seeds);
        const double vref = mean(fv), vref_se = sd(fv) / std::sqrt(seeds);
        const double hard_mean = mean(hard_price);
        if (std::abs(ref) < 1e-12)
        {
            std::printf("%-28s skipped: no delta\n", path.stem().string().c_str());
            continue;
        }
        for (const double eps : eps_grid)
        {
            const double width = eps * S0;
            qm::ScriptSettings ss;
            ss.terms_as_parameters = true;
            std::string script = text;
            if (mode == "last-step")
                script = smoothed_last_step(text, width);
            else
            {
                ss.fuzzy = true;
                ss.default_eps = width;
                ss.knock_outs_as_thresholds = mode == "knock-out";
            }
            const qm::ScriptedProduct<Real> fuzzy(script, ctx, ss, fixings);
            std::vector<double> p, d, se, v, vse;
            std::string why;
            for (int s = 1; s <= seeds; ++s)
            {
                auto m = make(1.0, 0);
                const auto r = qm::simulate_script_aad_gpu(fuzzy, *m, static_cast<std::size_t>(points),
                                                           static_cast<std::uint64_t>(s), why, qm::SamplerKind::Sobol);
                if (!r)
                    break;
                const std::size_t n = r->risk_labels.size();
                double delta = 0.0, delta_se = 0.0, vega = 0.0;
                std::vector<char> is_vol(n, 0);
                for (std::size_t k = 0; k < n; ++k)
                {
                    if (r->risk_labels[k] == "spot")
                        delta = r->risks[k], delta_se = r->risk_std_errors[k];
                    if (r->risk_labels[k].rfind("lvol[", 0) == 0)
                        vega += r->risks[k], is_vol[k] = 1;
                }
                // the vega's error from the replicates' own sums
                std::vector<double> reps;
                for (std::size_t j = 0; n > 0 && j + n <= r->replicate_risks.size(); j += n)
                {
                    double sum = 0.0;
                    for (std::size_t k = 0; k < n; ++k)
                        sum += is_vol[k] ? r->replicate_risks[j + k] : 0.0;
                    reps.push_back(sum);
                }
                p.push_back(r->price);
                d.push_back(delta);
                se.push_back(delta_se);
                v.push_back(vega);
                vse.push_back(reps.size() > 1 ? sd(reps) / std::sqrt(static_cast<double>(reps.size())) : 0.0);
            }
            if (p.size() < 2)
            {
                std::printf("%-28s %7.4f  no GPU adjoint: %s\n", path.stem().string().c_str(), eps, why.c_str());
                break;
            }
            const double bias = (mean(d) - ref) / std::abs(ref), noise = mean(se) / std::abs(ref);
            const double vden = std::abs(vref) > 1e-12 ? std::abs(vref) : NAN;
            const double vbias = (mean(v) - vref) / vden, vnoise = mean(vse) / vden;
            std::printf("%-28s %-19s %7.4f %8.4f | %7.1f%% %7.1f%% %7.1f%% | %7.1f%% %7.1f%% %7.1f%% | %9.4f+-%.4f "
                        "%9.3f+-%.3f\n",
                        path.stem().string().c_str(), mode.c_str(), eps,
                        std::abs(hard_mean) > 0 ? 100 * (mean(p) - hard_mean) / std::abs(hard_mean) : 0.0, 100 * bias, 100 * noise,
                        100 * std::hypot(bias, noise), 100 * vbias, 100 * vnoise, 100 * std::hypot(vbias, vnoise),
                        ref * S0, ref_se * S0, vref, vref_se);
            std::fflush(stdout);
        }
    }
    return 0;
}
