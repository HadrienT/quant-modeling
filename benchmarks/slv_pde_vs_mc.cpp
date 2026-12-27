// Issue #681: the SLV leverage of the forward PDE (calibrate_slv_leverage_pde)
// read three ways, on one maturity at a time (the calibration's horizon):
//
//   fwd   the forward Fokker-Planck density at T itself, sum p * payoff: what
//         the calibration believes (the transpose of its own backward step);
//   bwd   the backward 2D ADI PDE (solve_pde_2d) on the exported staircase
//         leverage, as price_pde_stoch_vol reads it;
//   mc    SLVSimModel on the same exported leverage, Sobol RQMC.
//
// and the target: Black-Scholes on a flat surface (case=flat), or the local
// vol Monte Carlo on a frozen market's Dupire grid (case=<fixture>).
//
//     build/qm_slv_pde_vs_mc [key=value...]
//
// case [flat]  vol [0.55] (flat surface's vol), r [0.04] q [0.01]
// v0 kappa theta xi rho: the Heston (NVDA 2026-11-20 by default, #681)
// mats [0.25,0.5,1]  moneyness [0.9,1,1.1] (K / F(T))
// pde_nx [400] pde_nv [100] pde_steps [200] pde_power [2] pde_xc [0.5]
// bwd_nx [400] bwd_nv [200] bwd_nt [800]   the backward solve's grid
// paths [1048576] seed [7] threads [16] price_dt [1/1008] scheme [qe] lv [1]
// vmax [5] the v grids' v_max_floor (forward density and backward solve;
//          the exported leverage keeps the library's)
// vtail [1e-5] the v grids' tail probability (v_max_tail, #681; 0: off)
// zcap [library's] the calibration's max_diffusion_number (#678)
// pde_vc, bwd_vc [0.002] the v grids' concentration
// heston [0]  1: leverage 1 everywhere (pure Heston), against COS
// corr [0] the calibration's corrector_iterations (#694)
// horizon [0] >0: the leverage is calibrated once on the local vol up to this
//          horizon (the site calibrates on the surface's whole horizon, 4 y
//          on SPY), its grid and steps sized on it, and read at each of mats
//          by the backward PDE and the Monte Carlo; fwd is then not printed

#include "quantModeling/engines/analytic/heston_cos.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/pde/core/payoff.hpp"
#include "quantModeling/engines/pde/pde_solver_2d.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/market/slv_calibration.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/models/volatility.hpp"
#include "quantModeling/utils/thread_pool.hpp"
#include "slv_market.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    std::vector<Real> list(const std::string &s)
    {
        std::vector<Real> out;
        std::stringstream in(s);
        std::string tok;
        while (std::getline(in, tok, ','))
            out.push_back(std::stod(tok));
        return out;
    }

    struct Calls final : ISimulatableProduct<Real>
    {
        std::vector<Real> K;
        TimeLine tl_;
        std::vector<SampleDef> dl_;
        std::vector<std::string> labels_;
        Calls(Time T, std::vector<Real> strikes)
            : K(std::move(strikes)), tl_{T}, dl_(1)
        {
            for (std::size_t i = 0; i < K.size(); ++i)
                labels_.push_back("c" + std::to_string(i));
        }
        const TimeLine &timeline() const override { return tl_; }
        const std::vector<SampleDef> &defline() const override { return dl_; }
        const std::vector<std::string> &payoff_labels() const override { return labels_; }
        std::size_t n_underlyings() const override { return 1; }
        std::unique_ptr<PayoffState> make_payoff_state() const override { return std::make_unique<PayoffState>(); }
        void payoffs(const Scenario<Real> &p, std::vector<Real> &out) const override
        {
            out.resize(K.size());
            for (std::size_t i = 0; i < K.size(); ++i)
                out[i] = std::max(p[0].spots[0] - K[i], 0.0) / p[0].numeraire;
        }
    };
} // namespace

int main(int argc, char **argv)
{
    std::map<std::string, std::string> kv{
        {"case", "flat"}, {"vol", "0.55"}, {"r", "0.04"}, {"q", "0.01"}, {"v0", "0.83"}, {"kappa", "4.71"}, {"theta", "0.319"}, {"xi", "4.0"}, {"rho", "-0.57"}, {"mats", "0.25,0.5,1"}, {"moneyness", "0.9,1,1.1"}, {"pde_nx", "400"}, {"pde_nv", "100"}, {"pde_steps", "200"}, {"pde_power", "2"}, {"pde_xc", "0.5"}, {"bwd_nx", "400"}, {"bwd_nv", "200"}, {"bwd_nt", "800"}, {"paths", "1048576"}, {"seed", "7"}, {"threads", "16"}, {"price_dt", "0.000992063492063492"}, {"scheme", "qe"}, {"lv", "1"}, {"mc", "1"}, {"heston", "0"}, {"vmax", "5"}, {"vtail", "1e-5"}, {"zcap", "-1"}, {"bwd_vc", "0.002"}, {"pde_vc", "0.002"}, {"corr", "0"}, {"horizon", "0"}};
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        const auto eq = a.find('=');
        if (eq == std::string::npos || !kv.count(a.substr(0, eq)))
        {
            std::fprintf(stderr, "unknown argument %s (see the header comment)\n", argv[i]);
            return 2;
        }
        kv[a.substr(0, eq)] = a.substr(eq + 1);
    }
    qm_bench::Market m;
    if (kv["case"] == "flat")
    {
        m.name = "flat";
        m.spot = 100.0;
        m.rate = std::stod(kv["r"]);
        m.dividend = std::stod(kv["q"]);
        m.flat_vol = std::stod(kv["vol"]);
        m.heston = HestonParams{std::stod(kv["v0"]), std::stod(kv["kappa"]), std::stod(kv["theta"]),
                                std::stod(kv["xi"]), std::stod(kv["rho"])};
        m.curve = ForwardCurve::flat(m.spot, m.rate, m.dividend);
        for (Real K = 10.0; K <= 600.0 + 1e-9; K += 2.0)
            m.K_grid.push_back(K);
        for (int j = 1; j <= 80; ++j)
            m.T_grid.push_back(0.05 * static_cast<Real>(j));
        m.sigma_loc.assign(m.K_grid.size() * m.T_grid.size(), m.flat_vol);
    }
    else
        m = qm_bench::read_fixture(kv["case"]);
    const HestonParams h = m.heston;
    const bool on_curve = !m.curve->is_flat();
    const Real r_model = on_curve ? 0.0 : m.rate, q_model = on_curve ? 0.0 : m.dividend;

    SLVPdeCalibrationSettings cs;
    cs.x_intervals = std::stoul(kv["pde_nx"]);
    cs.v_intervals = std::stoul(kv["pde_nv"]);
    cs.steps_per_year = std::stod(kv["pde_steps"]);
    cs.time_power = std::stod(kv["pde_power"]);
    cs.x_concentration = std::stod(kv["pde_xc"]);
    cs.v_max_tail = std::stod(kv["vtail"]);
    if (std::stod(kv["zcap"]) >= 0.0)
        cs.max_diffusion_number = std::stod(kv["zcap"]);
    cs.corrector_iterations = std::stoul(kv["corr"]);
    PricingSettings ps;
    ps.mc_paths = std::stoi(kv["paths"]);
    ps.mc_seed = std::stoi(kv["seed"]);
    ps.mc_rqmc_batches = 32;
    ThreadPool pool;
    pool.start(static_cast<std::size_t>(std::max(1, std::stoi(kv["threads"]) - 1)));
    const Time price_dt = std::stod(kv["price_dt"]);
    std::printf("%s: Heston v0 %.4f kappa %.3f theta %.4f xi %.3f rho %.3f; calibration %zu x %zu, %g steps/y, "
                "power %g, xc %g; backward %s x %s x %s; MC %d paths, dt %.6f, %s\n",
                m.name.c_str(), h.v0, h.kappa, h.theta, h.xi, h.rho, cs.x_intervals, cs.v_intervals, cs.steps_per_year,
                cs.time_power, cs.x_concentration, kv["bwd_nx"].c_str(), kv["bwd_nv"].c_str(), kv["bwd_nt"].c_str(),
                ps.mc_paths, price_dt, kv["scheme"].c_str());
    std::printf("%6s %6s | %10s | %9s %9s %9s %14s %14s | clamped\n", "T", "K/F", "target", "fwd %", "bwd %",
                "bwd-fwd %", "mc % (se)", "lv % (se)");

    for (Time T : list(kv["mats"]))
    {
        // The local vol up to T: its grid cut at T (T a node of the flat
        // case's grid; a fixture's T is moved to its next node).
        std::vector<Real> Tg;
        for (Time t : m.T_grid)
        {
            Tg.push_back(t);
            if (t >= T - 1e-12)
                break;
        }
        const Time TT = Tg.back();
        const std::size_t nT_full = m.T_grid.size(), nTg = Tg.size();
        std::vector<Real> sig(m.K_grid.size() * nTg);
        for (std::size_t i = 0; i < m.K_grid.size(); ++i)
            for (std::size_t j = 0; j < nTg; ++j)
                sig[i * nTg + j] = m.sigma_loc[i * nT_full + j];

        const bool heston_only = kv["heston"] != "0";
        // The calibration's own grid: up to TT, or up to the horizon.
        const Real horizon = std::stod(kv["horizon"]);
        std::vector<Real> Tc, sigc;
        for (Time t : m.T_grid)
            if (Tc.empty() || Tc.back() < std::max(TT, horizon) - 1e-12)
                Tc.push_back(t);
        sigc.resize(m.K_grid.size() * Tc.size());
        for (std::size_t i = 0; i < m.K_grid.size(); ++i)
            for (std::size_t j = 0; j < Tc.size(); ++j)
                sigc[i * Tc.size() + j] = m.sigma_loc[i * nT_full + j];
        const auto t_cal = std::chrono::steady_clock::now();
        SLVLeverageGrid g =
            calibrate_slv_leverage_pde(m.spot, m.rate, m.dividend, h, m.K_grid, Tc, sigc, cs, &*m.curve);
        std::printf("calibration to %.3f: %.3f s\n", Tc.back(),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t_cal).count());
        // The same forward solve, for its density at TT.
        const GridLocalVol vol(m.K_grid, Tg, sig);
        pde::PdeModel2D fm;
        fm.curve = *m.curve;
        fm.heston = h;
        pde::SlvPdeSettings st;
        st.x_intervals = cs.x_intervals;
        st.x_concentration = cs.x_concentration;
        st.v_intervals = cs.v_intervals;
        st.time_steps = std::max<std::size_t>(50, static_cast<std::size_t>(std::ceil(cs.steps_per_year * TT)));
        st.leverage_floor = cs.leverage_floor;
        st.leverage_cap = cs.leverage_cap;
        st.time_power = cs.time_power;
        st.v_max_floor = std::stod(kv["vmax"]);
        st.v_max_tail = cs.v_max_tail;
        st.max_diffusion_number = cs.max_diffusion_number;
        st.corrector_iterations = cs.corrector_iterations;
        st.v_concentration = std::stod(kv["pde_vc"]);
        const pde::SlvPdeCalibration cal = horizon > 0.0 ? pde::SlvPdeCalibration{}
                                                         : pde::solve_forward_2d(fm, TT, heston_only ? nullptr : &vol, st);
        if (heston_only)
            std::fill(g.leverage.begin(), g.leverage.end(), 1.0);
        const std::size_t nx = cal.xgrid.size(), nv = cal.vgrid.size();

        const Real F = m.forward(TT), df = m.discount(TT);
        std::vector<Real> strikes;
        for (Real mny : list(kv["moneyness"]))
            strikes.push_back(mny * F);

        pde::PdeModel2D bm;
        bm.curve = *m.curve;
        bm.heston = h;
        if (!heston_only)
            pde::set_staircase_leverage(bm, g.K_grid, g.T_grid, g.leverage);
        pde::PdeSettings2D bs;
        bs.x_intervals = std::stoul(kv["bwd_nx"]);
        bs.v_intervals = std::stoul(kv["bwd_nv"]);
        bs.time_steps = std::stoul(kv["bwd_nt"]);
        bs.v_max_floor = std::stod(kv["vmax"]);
        bs.v_max_tail = cs.v_max_tail;
        bs.v_concentration = std::stod(kv["bwd_vc"]);

        std::vector<Real> mc(strikes.size(), NAN), mc_se(strikes.size(), NAN), lv(strikes.size(), NAN),
            lv_se(strikes.size(), NAN);
        const Calls product(TT, strikes);
        if (kv["mc"] != "0")
        {
            SLVSimModel<Real> slv{m.spot, r_model, q_model, h.v0, h.kappa, h.theta, h.xi, h.rho,
                                  g.K_grid, g.T_grid, g.leverage, price_dt};
            if (on_curve)
                slv.set_forward_curve(*m.curve);
            slv.set_variance_scheme(kv["scheme"] == "qe" ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler);
            const SimulationMCResult r = simulate(product, slv, ps, &pool);
            mc = r.values;
            mc_se = r.std_errors;
        }
        if (kv["lv"] != "0" && kv["case"] != "flat")
        {
            LocalVolSimModel<Real> lvm{m.spot, r_model, q_model, m.K_grid, Tg, sig, price_dt};
            if (on_curve)
                lvm.set_forward_curve(*m.curve);
            const SimulationMCResult r = simulate(product, lvm, ps, &pool);
            lv = r.values;
            lv_se = r.std_errors;
        }
        for (std::size_t b = 0; b < strikes.size(); ++b)
        {
            const Real K = strikes[b];
            const Real target = heston_only            ? heston_cos_price(F, K, TT, df, h, true)
                                : kv["case"] == "flat" ? black76_call_price(F, K, TT, m.flat_vol, df)
                                                       : lv[b];
            const auto payoff = [&](Real x)
            { return std::max(F * std::exp(x) - K, 0.0); };
            Real fwd = NAN;
            if (horizon <= 0.0)
            {
                const std::vector<Real> line = pde::cell_average_payoff(cal.xgrid, payoff, {std::log(K / F)});
                fwd = 0.0;
                for (std::size_t j = 0; j < nv; ++j)
                    for (std::size_t i = 0; i < nx; ++i)
                        fwd += cal.p[i + nx * j] * line[i];
                fwd *= df;
            }
            pde::PdeProblem1D p;
            p.maturity = TT;
            p.payoff = [K](Real S)
            { return std::max(S - K, Real(0.0)); };
            p.kinks = {K};
            const Real bwd = pde::solve_pde_2d(p, bm, bs).value;
            const auto pct = [&](Real x)
            { return 100.0 * (x / target - 1.0); };
            std::printf("%6.3f %6.3f | %10.5f | %+9.4f %+9.4f %+9.4f %+8.4f (%.4f) %+8.4f (%.4f) | %.4f\n", TT, K / F,
                        target, pct(fwd), pct(bwd), 100.0 * (bwd / fwd - 1.0), pct(mc[b]), 100.0 * mc_se[b] / target,
                        pct(lv[b]), 100.0 * lv_se[b] / target, g.clamped_mass);
        }
    }
    return 0;
}
