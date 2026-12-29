// The smoothing width of the Pricing page's greeks under Heston and SLV on a
// frozen market (issue #892; WP 26 §5), on the CPU. There the greeks of every
// product with a threshold come from a second run smoothed at the script's
// `# eps:` (pricing_service._knock_out_library, _last_step_fallback): what the
// width costs the delta and the gamma, against the error the page reports.
//
//   qm_smoothing_width_sv_bench [key=value...]
//     model [heston|slv, heston]   only []        products whose name contains it
//     eps []    widths, comma separated, fractions of s0 (default: the script's)
//     terms []  "name=value;...", assignments of the script replaced
//     paths [50000] seeds [16]     the page's run, seeds 1 to n
//     ref_paths [262144] ref_seeds [16] h [0.01]    the reference
//     threads [4] library [api/app/product_library]
//     market [benchmarks/data/slv_spy_2026-12-04.txt] particles [50000]
//     pre [0]   1: the page's greeks against the analytic preintegration's
//               (issue #747) instead of a sweep of widths; both greeks runs then
//               step as the page's do since #888, 504 times a year under Heston
//               too, and the reference steps with them
//     device [cpu]   gpu, with pre=1: every run on one V100, as the page's
//               `mean d.`: the delta averaged over s0 +- 1 %, which the
//               reference is at h = 0.01 (its bias against the delta at s0)
//     cache []  a file that keeps the SLV leverage from one run to the next
//
//   greek      per 1 % of the initial level: delta s0 / 100, gamma (s0 / 100)^2
//   reference  central differences, +- h s0 on common draws, of the price with
//              no width (knock-outs and last steps conditioned) under the greeks
//              run's own scheme (Euler, the page's steps), so that a gap is the
//              width's and not the scheme's; its error from its seeds
//   page       the smoothed run's adjoint delta and the +- 1 % bump of that
//              adjoint, averaged over the seeds; `error`: one run's reported
//              error (root mean square), what the page displays
//   bias/err   (page - reference) / one run's error; `z`: over the error of the
//              difference; `rmse`: sqrt(bias^2 + error^2)
//
// Every script is started on the valuation date and fixed there on the spot, as
// on the page. The products the page prices as parts (under every model or under
// Heston alone, `# parts-models:`) are measured on their knock-out part.

#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/engines/mc/variance_risks_crn.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "slv_market.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <regex>
#include <string>
#include <vector>

namespace qm = quantModeling;
using qm::Real;
using qm::aad::Number;

namespace
{
    const char *const kLibraryStart = "2027-01-04"; // every script's first event

    struct Script
    {
        std::string name, text;
        double eps = 0.0;
        double sign = 1.0; ///< of the part measured
        std::string greeks;
    };

    std::string header(const std::string &text, const std::string &key)
    {
        const std::string head = "# " + key + ": ";
        const std::size_t at = text.find(head);
        return at == std::string::npos ? std::string{}
                                       : text.substr(at + head.size(), text.find('\n', at) - at - head.size());
    }

    /// The products on one underlying smoothed under `model`.
    std::vector<Script> scripts(const std::string &dir, const std::string &model, const std::string &only,
                                const std::string &terms)
    {
        std::vector<Script> out;
        for (const auto &file : std::filesystem::directory_iterator(dir))
        {
            if (file.path().extension() != ".qms" || file.path().stem().string().find(only) == std::string::npos)
                continue;
            std::ifstream in(file.path());
            std::stringstream buffer;
            buffer << in.rdbuf();
            const std::string all = buffer.str(), eps = header(all, "eps");
            if (eps.empty() || header(all, "underlyings") != "1")
                continue;
            Script s{file.path().stem().string(), all, std::stod(eps), 1.0, header(all, "greeks")};
            const std::string where = header(all, "parts-models");
            std::size_t at = all.find("# part: ");
            const std::size_t first = at;
            if (first != std::string::npos)
                s.text = all.substr(0, first);
            if (first != std::string::npos && (where.empty() || where.find(model) != std::string::npos))
                while (at != std::string::npos)
                {
                    const std::size_t next = all.find("# part: ", at + 1);
                    const std::string part = all.substr(at, next == std::string::npos ? next : next - at);
                    if (part.find("    knockOut") != std::string::npos)
                        s.name += " (part)", s.text = part, s.sign = part[8] == '-' ? -1.0 : 1.0;
                    at = next;
                }
            std::stringstream list(terms);
            for (std::string term; std::getline(list, term, ';');)
            {
                const std::size_t eq = term.find('=');
                s.text = std::regex_replace(s.text, std::regex("\n    " + term.substr(0, eq) + " = [^\n]*"),
                                            "\n    " + term.substr(0, eq) + " = " + term.substr(eq + 1),
                                            std::regex_constants::format_first_only);
            }
            out.push_back(std::move(s));
        }
        std::sort(out.begin(), out.end(), [](const Script &a, const Script &b)
                  { return a.name < b.name; });
        return out;
    }

    /// product_templates.smoothed_last_step, on one underlying: each
    /// last-step quantity as its payoff on the smoothed threshold.
    std::string smoothed_last_step(std::string text, double width)
    {
        char eps[32];
        std::snprintf(eps, sizeof eps, "%.17g", width);
        for (const std::string name : {"lastStepDigital(", "lastStepCall(", "lastStepPut("})
            for (std::size_t at = 0; (at = text.find(name, at)) != std::string::npos;)
            {
                const std::size_t start = at + name.size();
                std::size_t end = start;
                for (int depth = 1; depth > 0; ++end)
                    depth += (text.at(end) == '(') - (text.at(end) == ')');
                const std::string level = "(" + text.substr(start, end - 1 - start) + ")";
                const std::string gain =
                    name == "lastStepPut(" ? "(" + level + " - spot())" : "(spot() - " + level + ")";
                std::string smooth = "smooth(" + gain + ", " + eps + ")";
                if (name != "lastStepDigital(")
                    smooth = gain + " * " + smooth;
                text.replace(at, end - at, smooth);
                at += smooth.size();
            }
        return text;
    }

    /// The script as the page prices it (width 0) or as its greeks run smooths
    /// it: every comparison, the knock-outs and the last step as thresholds.
    template <class T>
    qm::ScriptedProduct<T> product(const Script &s, double s0, double width, bool pre = false)
    {
        const qm::Date start = qm::Date::from_iso(kLibraryStart);
        qm::ScriptSettings set;
        set.terms_as_parameters = true;
        set.preintegration = pre;
        std::string text = s.text;
        if (width > 0.0)
        {
            set.fuzzy = set.knock_outs_as_thresholds = true;
            set.default_eps = width;
            text = smoothed_last_step(text, width);
        }
        return qm::ScriptedProduct<T>(text, qm::ValuationContext{start}, set, {{start, {s0}}});
    }

    struct World
    {
        qm_bench::Market market;
        std::optional<qm::SLVLeverageGrid> leverage; ///< SLV; none: Heston
        double heston_steps = 64.0;                  ///< HESTON_STEPS_PER_YEAR

        template <class T>
        std::unique_ptr<qm::ISimulationModel<T>> model(double spot, double life) const
        {
            const auto &h = market.heston;
            std::unique_ptr<qm::ISimulationModel<T>> m;
            if (leverage)
                m = std::make_unique<qm::SLVSimModel<T>>(
                    T(spot), T(0.0), T(0.0), T(h.v0), T(h.kappa), T(h.theta), T(h.xi), T(h.rho), leverage->K_grid,
                    leverage->T_grid, std::vector<T>(leverage->leverage.begin(), leverage->leverage.end()), 1.0 / 504);
            else // and HESTON_MIN_STEPS
                m = std::make_unique<qm::BatesSimModel<T>>(T(spot), T(0.0), T(0.0), T(h.v0), T(h.kappa), T(h.theta),
                                                           T(h.xi), T(h.rho), T(0.0), T(0.0), T(0.0),
                                                           1.0 / std::max(heston_steps, std::ceil(32.0 / life)));
            m->set_forward_curve(*market.curve);
            return m;
        }
        /// The bumped prices of the variance parameters below Feller
        /// (pricing_service._risk_run_steps): by QE, on twice the price's steps.
        qm::scripting::ScriptModelSpec bumped() const
        {
            qm::scripting::ScriptModelSpec spec;
            spec.model = leverage ? "slv" : "heston";
            spec.spot = market.spot, spec.heston = market.heston, spec.forward_curve = market.curve;
            spec.max_dt = leverage ? 1.0 / 504 : 1.0 / 128;
            spec.variance_scheme = qm::mc::VarianceScheme::QE;
            if (leverage)
                spec.K_grid = leverage->K_grid, spec.T_grid = leverage->T_grid, spec.leverage_flat = leverage->leverage;
            return spec;
        }
    };

    /// The leverage grid a former run kept in `file`; none without one.
    std::optional<qm::SLVLeverageGrid> cached(const std::string &file)
    {
        std::ifstream in(file, std::ios::binary);
        if (file.empty() || !in)
            return std::nullopt;
        qm::SLVLeverageGrid g;
        for (auto *v : {&g.K_grid, &g.T_grid, &g.leverage})
        {
            std::size_t n = 0;
            in.read(reinterpret_cast<char *>(&n), sizeof n);
            v->resize(n);
            in.read(reinterpret_cast<char *>(v->data()), static_cast<std::streamsize>(n * sizeof(double)));
        }
        return g;
    }
    void keep(const std::string &file, const qm::SLVLeverageGrid &g)
    {
        if (file.empty())
            return;
        std::ofstream out(file, std::ios::binary);
        for (const auto *v : {&g.K_grid, &g.T_grid, &g.leverage})
        {
            const std::size_t n = v->size();
            out.write(reinterpret_cast<const char *>(&n), sizeof n);
            out.write(reinterpret_cast<const char *>(v->data()), static_cast<std::streamsize>(n * sizeof(double)));
        }
    }

    struct Moments
    {
        double n = 0, s1 = 0, s2 = 0, reported = 0;
        void add(double x, double se = 0.0) { n += 1, s1 += x, s2 += x * x, reported += se * se; }
        double mean() const { return s1 / n; }
        double error() const { return std::sqrt(std::max(s2 / n - mean() * mean(), 0.0) / (n - 1)); }
        double run_error() const { return std::sqrt(reported / n); } ///< one run's, root mean square
    };

    struct Greeks
    {
        Moments price, delta, gamma;
    };

    Greeks page(const World &w, const qm::ScriptedProduct<Number> &p, double life, int paths, int seeds,
                qm::ThreadPool *pool)
    {
        Greeks g;
        const double s0 = w.market.spot, h = 0.01 * s0, unit = s0 / 100.0;
        for (int k = 1; k <= seeds; ++k)
        {
            std::vector<std::vector<Real>> up, down;
            const auto run = [&](double spot, std::vector<std::vector<Real>> *batches)
            {
                const auto m = w.model<Number>(spot, life);
                return qm::simulate_aad(p, *m, static_cast<std::size_t>(paths), static_cast<std::uint64_t>(k),
                                        qm::first_aad_payoff, qm::RngKind::Philox, qm::SamplerKind::Sobol, batches,
                                        pool);
            };
            const auto r = run(s0, nullptr);
            (void)run(s0 + h, &up), (void)run(s0 - h, &down);
            Moments second;
            for (std::size_t b = 0; b < up.size(); ++b)
                second.add((up[b][0] - down[b][0]) / (2.0 * h));
            g.price.add(r.price, r.price_std_error);
            g.delta.add(r.risks[0] * unit, r.risk_std_errors[0] * unit);
            g.gamma.add(second.mean() * unit * unit, second.error() * unit * unit);
        }
        return g;
    }

    Greeks reference(const World &w, const qm::ScriptedProduct<Real> &p, double life, int paths, int seeds, double rel,
                     qm::ThreadPool *pool, bool gpu = false)
    {
        Greeks g;
        const double s0 = w.market.spot, h = rel * s0, unit = s0 / 100.0;
        for (int k = 1; k <= seeds; ++k)
        {
            qm::PricingSettings set;
            set.mc_paths = paths;
            set.mc_seed = 1000 + k; // the page's runs keep their own draws
            set.mc_rng = qm::RngKind::Philox;
            set.mc_sampler = qm::SamplerKind::Sobol;
            set.mc_device = gpu ? qm::ComputeDevice::Gpu : qm::ComputeDevice::Cpu;
            set.mc_gpus = 1;
            const auto price = [&](double spot)
            {
                const auto m = w.model<Real>(spot, life);
                return gpu ? qm::simulate_script(p, *m, set).npv() : qm::simulate<Real>(p, *m, set, pool).npv();
            };
            const double mid = price(s0), up = price(s0 + h), down = price(s0 - h);
            g.price.add(mid);
            g.delta.add((up - down) / (2.0 * h) * unit);
            g.gamma.add((up - 2.0 * mid + down) / (h * h) * unit * unit);
        }
        return g;
    }

    void line(const Script &s, double eps, const char *greek, const Moments &page, const Moments &ref)
    {
        const double bias = page.mean() - ref.mean(), err = page.run_error();
        std::printf("%-32s %7.2f%s %-6s | %10.5g %9.2g | %10.5g %9.2g | %10.2g %8.1f%% %8.2f %7.1f | %9.3g\n",
                    s.name.c_str(), 100.0 * eps, eps == s.eps ? "*" : " ", greek, s.sign * ref.mean(), ref.error(),
                    s.sign * page.mean(), err, s.sign * bias, 100.0 * bias / std::abs(ref.mean()) * s.sign, s.sign * bias / err,
                    s.sign * bias / std::hypot(page.error(), ref.error()), std::hypot(bias, err));
    }

    /// One route's greeks: the adjoint's delta and parallel rate risks, the
    /// gamma by the page's bump, then the variance parameters by theirs.
    struct Route
    {
        std::vector<std::string> labels;
        std::vector<Moments> greeks;
        double seconds = 0.0; ///< the fastest adjoint run
        std::string note;     ///< of the engine, on the method it took
    };
    void add(Route &r, std::size_t &at, const std::string &label, double x, double se)
    {
        if (at == r.greeks.size())
            r.labels.push_back(label), r.greeks.emplace_back();
        r.greeks[at++].add(x, se);
    }
    Route route(const World &w, const Script &s, double width, double life, int paths, int seeds, qm::ThreadPool *pool,
                bool gpu)
    {
        Route out;
        out.seconds = 1e300;
        const auto p = product<Number>(s, w.market.spot, width, width == 0.0);
        const auto real = product<Real>(s, w.market.spot, width, width == 0.0);
        const double s0 = w.market.spot, h = 0.01 * s0, unit = s0 / 100.0;
        for (int k = 1; k <= seeds; ++k)
        {
            std::vector<std::vector<Real>> up, down;
            const auto run = [&](double spot, std::vector<std::vector<Real>> *batches)
            {
                if (gpu)
                {
                    const auto m = w.model<Real>(spot, life);
                    std::string why;
                    const auto r = qm::simulate_script_aad_gpu(real, *m, static_cast<std::size_t>(paths),
                                                               static_cast<std::uint64_t>(k), why,
                                                               qm::SamplerKind::Sobol, 1);
                    if (!r)
                        throw qm::InvalidInput(why);
                    if (batches != nullptr)
                        for (std::size_t b = 0; b < r->replicate_risks.size(); b += r->risks.size())
                            batches->push_back({r->replicate_risks[b]});
                    return *r;
                }
                const auto m = w.model<Number>(spot, life);
                return qm::simulate_aad(p, *m, static_cast<std::size_t>(paths), static_cast<std::uint64_t>(k),
                                        qm::first_aad_payoff, qm::RngKind::Philox, qm::SamplerKind::Sobol, batches,
                                        pool);
            };
            const auto t0 = std::chrono::steady_clock::now();
            const auto r = run(s0, nullptr);
            out.seconds = std::min(
                out.seconds, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
            out.note = r.diagnostics;
            (void)run(s0 + h, &up), (void)run(s0 - h, &down);
            Moments second;
            double ends = 0.0; // the deltas at s0 +- h, summed
            for (std::size_t b = 0; b < up.size(); ++b)
            {
                second.add((up[b][0] - down[b][0]) / (2.0 * h));
                ends += (up[b][0] + down[b][0]) / static_cast<double>(up.size());
            }
            std::size_t at = 0;
            add(out, at, "delta", r.risks[0] * unit, r.risk_std_errors[0] * unit);
            // The delta averaged over s0 +- h by Simpson's rule: what the
            // reference's central difference is, its own bias included.
            add(out, at, "mean d.", (ends + 4.0 * r.risks[0]) / 6.0 * unit, r.risk_std_errors[0] * unit);
            add(out, at, "gamma", second.mean() * unit * unit, second.error() * unit * unit);
            for (std::size_t j = 1; j < r.risks.size(); ++j)
                if (r.risk_labels[j] == "rate" || r.risk_labels[j] == "div") // the pillars sum to these
                    add(out, at, r.risk_labels[j], r.risks[j], r.risk_std_errors[j]);
            qm::PricingSettings set;
            set.mc_paths = paths, set.mc_seed = k, set.mc_sampler = qm::SamplerKind::Sobol;
            set.mc_device = gpu ? qm::ComputeDevice::Gpu : qm::ComputeDevice::Cpu;
            set.mc_gpus = 1;
            std::string why;
            const auto v = qm::variance_parameter_risks_crn(real, w.bumped(), set, pool, why);
            if (!v)
                throw qm::InvalidInput(why);
            for (std::size_t j = 0; j < v->labels.size(); ++j)
                add(out, at, v->labels[j] + "*", v->values[j], v->std_errors[j]);
        }
        return out;
    }

    /// Before and after: the page's greeks, the preintegration's, the hard
    /// price's central differences.
    void compare(const World &w, const std::vector<Script> &list, int paths, int seeds, int ref_paths, int ref_seeds,
                 double h, qm::ThreadPool *pool, bool gpu)
    {
        std::printf("%-32s %-8s | %10s %8s | %10s %8s %6s | %10s %8s %6s | %7s\n", "product", "greek", "reference",
                    "error", "page", "error", "z", "pre", "error", "z", "var");
        for (const Script &s : list)
        {
            const double s0 = w.market.spot;
            const auto hard = product<Real>(s, s0, 0.0);
            const auto pre = product<Number>(s, s0, 0.0, true);
            if (!pre.preintegration_refusal().empty())
            {
                std::printf("%-32s refused: %s\n", s.name.c_str(), pre.preintegration_refusal().c_str());
                continue;
            }
            const double life = hard.timeline().back(), width = s.eps * s0;
            const Route b = route(w, s, 0.0, life, paths, seeds, pool, gpu);
            if (b.note.find("preintegration") == std::string::npos)
            {
                std::printf("%-32s not preintegrated: %s\n", s.name.c_str(), b.note.c_str());
                continue;
            }
            const Route a = route(w, s, width, life, paths, seeds, pool, gpu);
            const Greeks ref = reference(w, hard, life, ref_paths, ref_seeds, h, pool, gpu);
            for (std::size_t j = 0; j < a.greeks.size(); ++j)
            {
                const Moments &x = a.greeks[j], &y = b.greeks[j];
                std::printf("%-32s %-8s | ", s.name.c_str(), a.labels[j].c_str());
                const Moments *r = j <= 1 ? &ref.delta : j == 2 ? &ref.gamma
                                                                : nullptr;
                const auto z = [&](const Moments &m)
                { return r ? (m.mean() - r->mean()) / std::hypot(m.error(), r->error()) : 0.0; };
                if (r)
                    std::printf("%10.5g %8.2g | ", s.sign * r->mean(), r->error());
                else
                    std::printf("%10s %8s | ", "", "");
                std::printf("%10.5g %8.2g %6.1f | %10.5g %8.2g %6.1f | %7.2f\n", s.sign * x.mean(), x.run_error(),
                            s.sign * z(x), s.sign * y.mean(), y.run_error(), s.sign * z(y),
                            x.reported / std::max(y.reported, 1e-300));
            }
            std::printf("%-32s ms       | %10s %8s | %10.2f %8s %6s | %10.2f\n", s.name.c_str(), "", "", 1e3 * a.seconds, "", "",
                        1e3 * b.seconds);
        }
    }
} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::map<std::string, std::string> kv{
        {"model", "heston"}, {"only", ""}, {"eps", ""}, {"terms", ""}, {"paths", "50000"}, {"seeds", "16"}, {"ref_paths", "262144"}, {"ref_seeds", "16"}, {"h", "0.01"}, {"threads", "4"}, {"library", "api/app/product_library"}, {"market", "benchmarks/data/slv_spy_2026-12-04.txt"}, {"particles", "50000"}, {"pre", "0"}, {"cache", ""}, {"device", "cpu"}};
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        const std::size_t eq = a.find('=');
        if (eq == std::string::npos || !kv.count(a.substr(0, eq)))
        {
            std::fprintf(stderr, "unknown argument %s (see the header comment)\n", argv[i]);
            return 2;
        }
        kv[a.substr(0, eq)] = a.substr(eq + 1);
    }
    qm::ThreadPool pool;
    if (std::stoi(kv["threads"]) > 1)
        pool.start(static_cast<std::size_t>(std::stoi(kv["threads"]) - 1));

    World w{qm_bench::read_fixture(kv["market"]), {}};
    const auto &h = w.market.heston;
    if (kv["model"] == "slv")
    {
        qm::SLVCalibrationSettings cal;
        cal.n_particles = std::stoul(kv["particles"]);
        cal.max_dt = 1.0 / 504;
        cal.estimator = qm::SLVConditionalEstimator::exact_gaussian;
        w.leverage = cached(kv["cache"]);
        if (!w.leverage)
        {
            w.leverage = qm::calibrate_slv_leverage(w.market.spot, w.market.rate, w.market.dividend, h, w.market.K_grid,
                                                    w.market.T_grid, w.market.sigma_loc, cal, &*w.market.curve);
            keep(kv["cache"], *w.leverage);
        }
    }
    const int paths = std::stoi(kv["paths"]), seeds = std::stoi(kv["seeds"]);
    if (kv["pre"] == "1")
    {
        std::printf("%s, %s: %d paths, %d seeds; reference %s paths, %s seeds, h %s. error: one run's; *: bumped prices\n",
                    w.market.name.c_str(), kv["model"].c_str(), paths, seeds, kv["ref_paths"].c_str(),
                    kv["ref_seeds"].c_str(), kv["h"].c_str());
        w.heston_steps = 504.0; // HESTON_ADJOINT_STEPS_PER_YEAR
        compare(w, scripts(kv["library"], kv["model"], kv["only"], kv["terms"]), paths, seeds,
                std::stoi(kv["ref_paths"]), std::stoi(kv["ref_seeds"]), std::stod(kv["h"]), &pool, kv["device"] == "gpu");
        return 0;
    }
    std::printf("%s, %s (Feller %.2f): %d paths, %d seeds; reference %s paths, %s seeds, h %s%s%s\n"
                "%-32s %7s  %-6s | %10s %9s | %10s %9s | %10s %9s %8s %7s | %9s\n",
                w.market.name.c_str(), kv["model"].c_str(), 2.0 * h.kappa * h.theta / (h.xi * h.xi), paths, seeds,
                kv["ref_paths"].c_str(), kv["ref_seeds"].c_str(), kv["h"].c_str(), kv["terms"].empty() ? "" : ", ",
                kv["terms"].c_str(), "product", "eps %", "greek", "reference", "error", "page", "error", "bias", "",
                "bias/err", "z", "rmse");
    for (const Script &s : scripts(kv["library"], kv["model"], kv["only"], kv["terms"]))
    {
        std::vector<double> widths;
        std::stringstream list(kv["eps"]);
        for (std::string e; std::getline(list, e, ',');)
            widths.push_back(std::stod(e));
        if (widths.empty())
            widths.push_back(s.eps);
        const auto hard = product<Real>(s, w.market.spot, 0.0);
        const double life = hard.timeline().back();
        const Greeks ref = reference(w, hard, life, std::stoi(kv["ref_paths"]), std::stoi(kv["ref_seeds"]),
                                     std::stod(kv["h"]), &pool);
        for (const double eps : widths)
        {
            const Greeks g = page(w, product<Number>(s, w.market.spot, eps * w.market.spot), life, paths, seeds, &pool);
            line(s, eps, "delta", g.delta, ref.delta);
            line(s, eps, "gamma", g.gamma, ref.gamma);
        }
    }
    return 0;
}
