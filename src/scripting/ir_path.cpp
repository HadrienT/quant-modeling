#include "quantModeling/scripting/ir_path.hpp"
#include "quantModeling/scripting/ir_preintegration.hpp"
#include "quantModeling/models/equity/curve_carry.hpp"
#include "quantModeling/models/equity/knock_out.hpp"
#include "quantModeling/models/hybrid/heston_hull_white_sim_model.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "quantModeling/engines/mc/script_path.hpp"

namespace quantModeling::scripting::ir
{

    std::string path_program_unsupported(DeviceModel::Kind kind, int n_assets)
    {
        switch (kind)
        {
            case DeviceModel::Kind::BlackScholes:
                return "";
            case DeviceModel::Kind::LocalVol: // one grid per asset (#644)
                return n_assets >= 1 && n_assets <= mc::ScriptLimits::kAssets ? "" : "too many underlyings";
            case DeviceModel::Kind::Heston:
            case DeviceModel::Kind::SLV:
            case DeviceModel::Kind::HestonHullWhite:
                return n_assets == 1 ? "" : "Heston, SLV and Heston-Hull-White have one underlying";
            case DeviceModel::Kind::RoughBergomi:
                return n_assets == 1 ? "" : "rough Bergomi has one underlying";
        }
        return "unknown model";
    }

    std::string path_program_unsupported(const Script &script, DeviceModel::Kind kind, int n_assets)
    {
        std::string why = path_program_unsupported(kind, n_assets);
        if (!why.empty())
            return why;
        if (script.preintegration)
            return preintegration_unsupported(kind, n_assets, script.preintegration->on_line);
        if (script.has_knock_out && n_assets != 1)
            return "knockOutAbove() / knockOutBelow() cover one underlying";
        if (script.has_knock_out && kind == DeviceModel::Kind::HestonHullWhite)
            return "knockOutAbove() / knockOutBelow(): Heston-Hull-White does not condition its steps on a knock-out";
        if (script.has_knock_out && kind == DeviceModel::Kind::RoughBergomi)
            return "knockOutAbove() / knockOutBelow() do not run under rough Bergomi";
        if (script.has_knock_out)
        {
            std::ptrdiff_t ref_var = -1;
            for (const Block &b : script.blocks)
                for (const StepMonitor &q : b.quantities)
                    if (q.kind == StepQuantity::KnockOut && q.ref_var >= 0)
                    {
                        if (ref_var >= 0 && q.ref_var != ref_var)
                            return "knockOutAbove() / knockOutBelow() on more than one fixing still to come";
                        ref_var = q.ref_var;
                    }
        }
        if (!script.has_bridge)
            return why;
        if (n_assets != 1)
            return "survivalAbove() / survivalBelow() cover one underlying";
        if (kind != DeviceModel::Kind::BlackScholes && kind != DeviceModel::Kind::LocalVol)
            return "survivalAbove() / survivalBelow() run under Black-Scholes and local vol";
        return "";
    }

    namespace
    {
        /// x plus the pillar shifts of the row's pairs from column col0 (WP
        /// 32): kPillarTerms CurveShift(slot, coef), zero at the shifts'
        /// value, so x's bits are unchanged; x itself without pillars.
        std::int32_t with_pillars(Builder &b, const PathLayout &l, int col0, std::int32_t x)
        {
            if (l.n_pillars <= 0)
                return x;
            for (int j = 0; j < PathLayout::kPillarTerms; ++j)
                x = b.add(x, b.value(Op::CurveShift, b.input(Op::Data, col0 + 2 * j),
                                     b.input(Op::Data, col0 + 2 * j + 1), static_cast<double>(l.th_pillar0)));
            return x;
        }

        /// The first pair column of date factor f (its data column).
        int pillar_col(const PathLayout &l, int f)
        {
            return l.pil_event_col0 + 2 * PathLayout::kPillarTerms * f;
        }

        /// The survival slots of a block: their positions among its
        /// quantities, in order.
        std::vector<std::size_t> survival_slots(const Block &b)
        {
            std::vector<std::size_t> out;
            for (std::size_t k = 0; k < b.quantities.size(); ++k)
                if (b.quantities[k].kind == StepQuantity::Survival)
                    out.push_back(k);
            return out;
        }
    } // namespace

    PathLayout path_layout(DeviceModel::Kind kind, int n_assets, const Script &script, bool risk, bool last_step,
                           bool half, bool milstein, bool curve, int pillars)
    {
        if (script.preintegration)
        {
            if (last_step || half || milstein)
                throw InvalidInput("script IR: a preintegrated payoff has no Vibrato, multilevel or Milstein path");
            return preintegrated_layout(kind, n_assets, script, risk, curve, pillars);
        }
        PathLayout l;
        l.kind = kind;
        l.n_assets = n_assets;
        l.n_vars = script.n_vars;
        l.risk = risk;
        l.last_step = script.has_last_step || last_step;
        const int n = n_assets;
        switch (kind)
        {
            case DeviceModel::Kind::BlackScholes:
                l.n_model = n;
                l.factors = n;
                if (n == 1)
                {
                    l.th_spot = 0, l.th_rate = 1, l.th_div = 2, l.th_vol = 3;
                    l.n_theta = l.n_risks = 4;
                }
                else
                {
                    l.th_rate = 0, l.th_spot = 1, l.th_div = 1 + n, l.th_vol = 1 + 2 * n;
                    l.th_chol = 1 + 3 * n;
                    l.n_risks = 1 + 3 * n;
                    l.n_theta = l.n_risks + n * n;
                }
                l.step_cols = risk ? 2 : 2 * n;
                break;
            case DeviceModel::Kind::LocalVol:
                if (n == 1)
                {
                    l.n_model = 1;
                    l.factors = 1;
                    l.th_spot = 0, l.th_rate = 1, l.th_div = 2;
                    l.n_theta = l.n_risks = 3;
                    l.th_grid = 3;
                    l.step_cols = 3;
                    break;
                }
                // Several assets (#644), MultiAssetLocalVolSimModel's label
                // order: rate, the spots, the dividends, then each asset's
                // grid in turn; the correlation factor in the step row.
                l.n_model = n;
                l.factors = n;
                l.th_rate = 0, l.th_spot = 1, l.th_div = 1 + n;
                l.n_theta = l.n_risks = 1 + 2 * n;
                l.th_grid = l.n_theta;
                l.chol_col0 = 3;
                l.step_cols = 3 + n * n;
                break;
            case DeviceModel::Kind::Heston:
            case DeviceModel::Kind::SLV:
                l.n_model = 2;
                l.factors = 2;
                l.th_spot = 0, l.th_rate = 1, l.th_div = 2;
                l.th_heston = 3;
                l.n_theta = l.n_risks = 8;
                // SLV: t, dt, sqrt(dt), dt^2 / 6, then e^{-kappa dt} and
                // sqrt(1 - rho^2) as step_rows writes them (step_block's
                // invariant terms, issue #695)
                l.step_cols = kind == DeviceModel::Kind::SLV ? 10 : 2;
                if (kind == DeviceModel::Kind::SLV)
                    l.th_grid = 8; // the leverage
                break;
            case DeviceModel::Kind::HestonHullWhite:
                if (risk)
                    throw InvalidInput("script IR: Heston-Hull-White prices only");
                l.n_model = 4;
                l.factors = 5;
                l.last_step = false; // the simulated payoff (HestonHullWhiteSimModel::write_event)
                l.th_spot = 0, l.th_rate = 1, l.th_div = 2;
                l.th_heston = 3;
                l.th_rates = 8; // rho_{v,r}, then the spot's loading on the rate's own noise
                l.n_theta = 10;
                l.th_table = 10; // the coupling tables follow the scalars
                l.step_cols = DeviceModel::HhwStep::kCols;
                break;
            case DeviceModel::Kind::RoughBergomi:
                // The spot and the Volterra Gaussian; the factors apart
                // (PathLayout::n_rough). Three draws: the two W1 reads, the
                // spot's own.
                l.n_model = 2;
                l.factors = 3;
                l.th_spot = 0, l.th_rate = 1, l.th_div = 2;
                l.th_rough = 3;
                l.n_theta = l.n_risks = 6;
                l.n_rough = DeviceModel::Roughness::kFactors;
                // dt, sqrt(dt), dt / 2, the forward variance and the
                // compensator at the step's start, then sqrt(1 - rho^2) as
                // step_block's invariant term
                l.rough_scheme_col0 = 8;
                l.step_cols = l.rough_scheme_col0 + 2 + 3 * l.n_rough;
                break;
        }
        int max_df = -1, max_fwd = -1;
        for (const Block &b : script.blocks)
        {
            max_df = std::max(max_df, static_cast<int>(b.max_df));
            max_fwd = std::max(max_fwd, static_cast<int>(b.max_fwd));
            l.n_surv = std::max(l.n_surv, static_cast<int>(survival_slots(b).size()));
        }
        l.fwd_col0 = 2 + max_df;
        l.event_cols = 2 + max_df + (max_fwd + 1);
        if (kind == DeviceModel::Kind::HestonHullWhite) // a pair (a, G) a slot
        {
            l.fwd_col0 = 1 + 2 * (max_df + 1);
            l.event_cols = l.fwd_col0 + 2 * (max_fwd + 1);
        }
        l.surv_col0 = l.step_cols;
        l.step_cols += 2 * l.n_surv;
        if (script.has_knock_out)
        {
            l.knock_out = true;
            l.ko_col0 = l.step_cols;
            l.step_cols += 5;
            for (const Block &b : script.blocks)
                for (const StepMonitor &q : b.quantities)
                    if (q.kind == StepQuantity::KnockOut && q.ref_var >= 0)
                    {
                        if (l.ko_ref_var >= 0 && q.ref_var != l.ko_ref_var)
                            throw InvalidInput("script IR: knock-outs on more than one fixing still to come");
                        l.ko_ref_var = static_cast<int>(q.ref_var);
                    }
            if (l.ko_ref_var >= 0)
                l.step_cols += 2;
        }
        if (half)
        {
            if (kind != DeviceModel::Kind::LocalVol || n_assets != 1)
                throw InvalidInput("script IR: the coarse path's conditioning on the fine one runs under local vol");
            l.half = true;
            l.half_col = l.step_cols++;
        }
        if (milstein)
        {
            if (kind != DeviceModel::Kind::LocalVol || n_assets != 1)
                throw InvalidInput("script IR: Milstein before the dates is local vol's");
            l.milstein = true;
            l.mil_col = l.step_cols++;
        }
        if (curve)
        {
            if (kind == DeviceModel::Kind::LocalVol && n_assets != 1)
                throw InvalidInput("script IR: local vol on several underlyings steps on a flat rate");
            l.curve = true;
            if (kind != DeviceModel::Kind::BlackScholes || risk)
                l.carry_col = l.step_cols++;
            if (risk)
            {
                l.factor_col0 = l.event_cols;
                l.event_cols *= 2;
            }
        }
        if (pillars > 0)
        {
            if (!curve || !risk || n_assets != 1 || l.n_theta != l.n_risks)
                throw InvalidInput("script IR: the risks per pillar are a risk program's on a forward curve, one "
                                   "underlying");
            l.n_pillars = pillars;
            l.th_pillar0 = l.n_risks;
            l.n_risks += pillars;
            l.n_theta += pillars;
            if (l.th_grid >= 0)
                l.th_grid = l.n_theta; // the grid after the pillars
            l.pil_step_col0 = l.step_cols;
            l.step_cols += 2 * PathLayout::kPillarTerms;
            l.n_factor_cols = l.factor_col0;
            l.pil_event_col0 = l.event_cols;
            l.event_cols += 2 * PathLayout::kPillarTerms * l.n_factor_cols;
        }
        if (l.n_rough > 0 && script.has_vol)
        {
            l.rough_vol_col0 = l.event_cols;
            l.event_cols += 2;
        }
        if (script.has_vol && (kind == DeviceModel::Kind::LocalVol || kind == DeviceModel::Kind::SLV))
            l.vol_col = risk ? 0 : l.event_cols++;
        return l;
    }

    namespace
    {
        /// lastStepCall / Put / Digital from the forward F and log-variance
        /// v the step left (models/equity/last_step.hpp, Black's formula):
        /// sd = sqrt(max(v, 1e-200)) so that an event with no step before it
        /// (v = 0) gets the payoff of F as the limit, with no branch and no
        /// infinity for the derivatives to multiply by zero.
        std::int32_t last_step_expectation(Builder &b, const PathLayout &l, const StepMonitor &q)
        {
            if (!l.last_step)
                throw InvalidInput("script IR: a last-step expectation in a layout without the step's forward");
            const int a = static_cast<int>(q.asset);
            if (a >= l.n_assets)
                throw InvalidInput("script IR: a last-step expectation on asset " + std::to_string(a) +
                                   ", but the model simulates " + std::to_string(l.n_assets));
            const std::int32_t F = b.input(Op::State, l.last0() + 2 * a);
            const std::int32_t v = b.input(Op::State, l.last0() + 2 * a + 1);
            const std::int32_t K = b.constant(q.level);
            const std::int32_t sd = b.value(Op::Sqrt, b.value(Op::Max, v, b.constant(1e-200)));
            const std::int32_t d1 = b.add(b.div(b.value(Op::Log, b.div(F, K)), sd), b.mul(b.constant(0.5), sd));
            const std::int32_t d2 = b.sub(d1, sd);
            const auto N = [&](std::int32_t x)
            { return b.value(Op::Ncdf, x); };
            switch (q.kind)
            {
                case StepQuantity::LastStepCall:
                    return b.sub(b.mul(F, N(d1)), b.mul(K, N(d2)));
                case StepQuantity::LastStepPut:
                    return b.sub(b.mul(K, N(b.neg(d2))), b.mul(F, N(b.neg(d1))));
                default:
                    return N(d2);
            }
        }
    } // namespace

    namespace
    {
        /// Rough Bergomi's variance xi exp(eta I - eta^2 / 2 v), I the
        /// state's Gaussian, xi and v from the data row.
        std::int32_t rough_variance(Builder &b, const PathLayout &l, int xi_col, int compensator_col)
        {
            const std::int32_t eta = b.input(Op::Theta, l.th_rough + 1);
            const std::int32_t half_eta2 = b.mul(b.mul(b.constant(0.5), eta), eta);
            const std::int32_t wick =
                b.value(Op::Exp, b.sub(b.mul(eta, b.input(Op::State, 1)),
                                       b.mul(half_eta2, b.input(Op::Data, compensator_col))));
            return b.mul(b.input(Op::Data, xi_col), wick);
        }

        /// vol() (issue #691): the volatility of spot(0) at the date, from the
        /// path's state as the CPU models fill Sample::inst_vol, operation
        /// for operation.
        std::int32_t instantaneous_vol(Builder &b, const PathLayout &l)
        {
            const auto sqrt_variance = [&](double floor)
            { return b.value(Op::Sqrt, b.value(Op::Max, b.input(Op::State, l.n_assets), b.constant(floor))); };
            switch (l.kind)
            {
                case DeviceModel::Kind::BlackScholes:
                    return b.input(Op::Theta, l.th_vol);
                case DeviceModel::Kind::LocalVol:
                    return b.value(Op::GridVol, b.input(Op::State, 0), b.input(Op::Data, l.vol_col));
                case DeviceModel::Kind::Heston:
                    return sqrt_variance(mc::variance_floor());
                case DeviceModel::Kind::HestonHullWhite:
                    return sqrt_variance(0.0);
                case DeviceModel::Kind::SLV:
                    return b.mul(b.value(Op::GridLev, b.input(Op::State, 0), b.input(Op::Data, l.vol_col)),
                                 sqrt_variance(mc::variance_floor()));
                case DeviceModel::Kind::RoughBergomi:
                    return b.value(Op::Sqrt, rough_variance(b, l, l.rough_vol_col0, l.rough_vol_col0 + 1));
            }
            throw InvalidInput("script IR: vol() under an unknown model");
        }
    } // namespace

    /// A monitored quantity of a model without a closed form over its
    /// last step: the payoff of the simulated spot S, last_step_expectation
    /// at zero variance.
    std::int32_t simulated_quantity(Builder &b, const StepMonitor &q, std::int32_t S)
    {
        const std::int32_t zero = b.constant(0.0), K = b.constant(q.level);
        switch (q.kind)
        {
            case StepQuantity::LastStepForward:
                return S;
            case StepQuantity::LastStepVariance:
                return zero;
            case StepQuantity::LastStepCall:
                return b.value(Op::Max, b.sub(S, K), zero);
            case StepQuantity::LastStepPut:
                return b.value(Op::Max, b.sub(K, S), zero);
            case StepQuantity::LastStepDigital:
                return b.value(Op::Gt, S, K);
            default:
                throw InvalidInput("script IR: a bridge survival or a knock-out under a model without them");
        }
    }

    Block bind_event(const Block &event, const PathLayout &l)
    {
        Rebuilder r(event);
        Builder &b = r.b;
        // Heston-Hull-White (#751): the state holds D = S e^{-I}, x and I
        // = int x; the date's row 1 / P(0, t) and the bonds' exponents.
        const bool hhw = l.kind == DeviceModel::Kind::HestonHullWhite;
        const auto growth = [&]
        { return b.value(Op::Exp, b.input(Op::State, 3)); };
        const auto hhw_spot = [&]
        { return b.mul(b.input(Op::State, 0), growth()); };
        // exp(a + sign G x) from the pair at data column `col`
        const auto hhw_bond = [&](int col, bool plus)
        {
            const std::int32_t a = b.input(Op::Data, col);
            const std::int32_t g = b.mul(b.input(Op::Data, col + 1), b.input(Op::State, 2));
            return b.value(Op::Exp, plus ? b.add(a, g) : b.sub(a, g));
        };
        const auto n = static_cast<std::int32_t>(event.code.size());
        for (std::int32_t k = 0; k < n; ++k)
        {
            const Inst &in = event.code[static_cast<std::size_t>(k)];
            std::int32_t id = -1;
            switch (in.op)
            {
                case Op::VarIn:
                    id = b.input(Op::State, l.var0() + in.a);
                    break;
                case Op::PayIn:
                    id = b.input(Op::State, l.pay());
                    break;
                case Op::Spot:
                    id = hhw ? hhw_spot() : b.input(Op::State, in.a);
                    break;
                case Op::Num: // exp(r t), as script_path computes it
                    if (hhw)
                    {
                        id = b.mul(b.input(Op::Data, 0), growth());
                        break;
                    }
                    id = l.risk ? b.value(Op::Exp, with_pillars(b, l, pillar_col(l, 0),
                                                                b.mul(b.input(Op::Theta, l.th_rate),
                                                                      b.input(Op::Data, 0))))
                                : b.input(Op::Data, 0);
                    if (l.risk && l.factor_col0 >= 0) // 1/DF(t) e^{r t}, ModelCurve::write_rates
                        id = b.mul(b.input(Op::Data, l.factor_col0), id);
                    break;
                case Op::Df: // exp(-r (T - t))
                    if (hhw)
                    {
                        id = hhw_bond(1 + 2 * in.a, false);
                        break;
                    }
                    id = l.risk ? b.value(Op::Exp, with_pillars(b, l, pillar_col(l, 1 + in.a),
                                                                b.mul(b.neg(b.input(Op::Theta, l.th_rate)),
                                                                      b.input(Op::Data, 1 + in.a))))
                                : b.input(Op::Data, 1 + in.a);
                    if (l.risk && l.factor_col0 >= 0) // DF(T)/DF(t) e^{-r (T - t)}
                        id = b.mul(b.input(Op::Data, l.factor_col0 + 1 + in.a), id);
                    break;
                case Op::Fwd: // spot(0) exp((r - q) (T - t)), as the CPU models fill it
                {
                    if (hhw)
                    {
                        id = b.mul(hhw_spot(), hhw_bond(l.fwd_col0 + 2 * in.a, true));
                        break;
                    }
                    const std::int32_t S = b.input(Op::State, 0);
                    const std::int32_t col = b.input(Op::Data, l.fwd_col0 + in.a);
                    // on a curve, S F(T)/F(t) e^{(r - q)(T - t)} (ModelCurve::write_rates)
                    const std::int32_t S_g =
                        l.risk && l.factor_col0 >= 0 ? b.mul(S, b.input(Op::Data, l.factor_col0 + l.fwd_col0 + in.a))
                                                     : S;
                    id = l.risk ? b.mul(S_g, b.value(Op::Exp, with_pillars(b, l, pillar_col(l, l.fwd_col0 + in.a),
                                                                           b.mul(b.sub(b.input(Op::Theta, l.th_rate),
                                                                                       b.input(Op::Theta, l.th_div)),
                                                                                 col))))
                                : b.mul(S, col);
                    break;
                }
                case Op::Vol:
                    id = instantaneous_vol(b, l);
                    break;
                case Op::Surv:
                {
                    const auto slot = static_cast<std::size_t>(in.a);
                    if (slot >= event.quantities.size())
                        throw InvalidInput("script IR: a monitored quantity out of the date's slots");
                    const StepMonitor &q = event.quantities[slot];
                    if (hhw)
                    {
                        // No closed form over the last step: the simulated
                        // spot's payoff, as mc::fill_last_step at no variance.
                        id = simulated_quantity(b, q, hhw_spot());
                        break;
                    }
                    if (q.kind == StepQuantity::LastStepForward || q.kind == StepQuantity::LastStepVariance)
                    {
                        // A strike the script computes (issue #363): the
                        // step's forward or variance itself, the date's
                        // block applies Black's formula.
                        if (!l.last_step)
                            throw InvalidInput("script IR: a last-step forward in a layout without the step's forward");
                        const int a = static_cast<int>(q.asset);
                        if (a >= l.n_assets)
                            throw InvalidInput("script IR: a last-step forward on asset " + std::to_string(a) +
                                               ", but the model simulates " + std::to_string(l.n_assets));
                        id = b.input(Op::State, l.last0() + 2 * a + (q.kind == StepQuantity::LastStepVariance ? 1 : 0));
                        break;
                    }
                    if (q.kind == StepQuantity::KnockOut)
                    {
                        // The probability the step into the date left: in
                        // the corridor's first slot, 1 in the others (they
                        // multiply the same weight), as write_knock_out.
                        if (!l.knock_out)
                            throw InvalidInput("script IR: a knock-out in a layout without its state");
                        std::size_t first = 0;
                        while (event.quantities[first].kind != StepQuantity::KnockOut)
                            ++first;
                        id = slot == first ? b.input(Op::State, l.ko()) : b.constant(1.0);
                        break;
                    }
                    if (q.kind != StepQuantity::Survival)
                    {
                        id = last_step_expectation(b, l, q);
                        break;
                    }
                    // The running product of the steps' bridge factors,
                    // times the spot of the date on the safe side: what the
                    // CPU model gives a date with no step before it (its
                    // bridge has no variance), and 1 -- the same bits --
                    // after a step, which already required it.
                    const std::vector<std::size_t> slots = survival_slots(event);
                    const auto j = static_cast<int>(std::find(slots.begin(), slots.end(), slot) - slots.begin());
                    const std::int32_t S = b.input(Op::State, static_cast<int>(q.asset));
                    const std::int32_t L = b.constant(q.level);
                    const std::int32_t unsafe = b.value(q.above ? Op::Le : Op::Ge, S, L);
                    id = b.select(unsafe, b.constant(0.0), b.input(Op::State, l.surv0() + j));
                    break;
                }
                default:
                    r.copy(k);
                    continue;
            }
            r.map[static_cast<std::size_t>(k)] = id;
        }
        // The next date's survivals start from 1.
        std::vector<std::int32_t> reset;
        for (int j = 0; j < l.n_surv; ++j)
            reset.push_back(b.constant(1.0));
        Block out = b.take();
        for (const Out &o : event.outs)
            out.outs.push_back({Op::State, o.cls == Op::VarIn ? l.var0() + o.index : l.pay(), kPrimal, r[o.value], false});
        for (int j = 0; j < l.n_surv; ++j)
            out.outs.push_back({Op::State, l.surv0() + j, kPrimal, reset[static_cast<std::size_t>(j)], false});
        out.max_spot = event.max_spot;
        out.max_df = event.max_df;
        remove_dead_code(out);
        return out;
    }

    namespace
    {
        Block init_block(const PathLayout &l)
        {
            Builder b;
            Block &out = b.block();
            for (int k = 0; k < l.n_assets; ++k)
                out.outs.push_back({Op::State, k, kPrimal, b.input(Op::Theta, l.th_spot + k), false});
            if (l.th_heston >= 0)
                out.outs.push_back({Op::State, l.n_assets, kPrimal, b.input(Op::Theta, l.th_heston), false});
            for (int k = l.n_assets + 1; l.th_heston >= 0 && k < l.n_model; ++k) // Hull-White's x and int x
                out.outs.push_back({Op::State, k, kPrimal, b.constant(0.0), false});
            if (l.n_rough > 0)
                out.outs.push_back({Op::State, 1, kPrimal, b.constant(0.0), false});
            for (int i = 0; i < l.n_rough; ++i)
                out.outs.push_back({Op::State, l.rough0() + i, kPrimal, b.constant(0.0), false});
            for (int i = 0; i < l.n_vars; ++i)
                out.outs.push_back({Op::State, l.var0() + i, kPrimal, b.input(Op::Data, i), false});
            out.outs.push_back({Op::State, l.pay(), kPrimal, b.constant(0.0), false});
            if (l.last_step) // before any step: F = S0, v = 0 (an event at t = 0 pays its payoff of S0)
                for (int k = 0; k < l.n_assets; ++k)
                {
                    out.outs.push_back({Op::State, l.last0() + 2 * k, kPrimal, b.input(Op::Theta, l.th_spot + k), false});
                    out.outs.push_back({Op::State, l.last0() + 2 * k + 1, kPrimal, b.constant(0.0), false});
                }
            for (int j = 0; j < l.n_surv; ++j)
                out.outs.push_back({Op::State, l.surv0() + j, kPrimal, b.constant(1.0), false});
            if (l.knock_out)
                out.outs.push_back({Op::State, l.ko(), kPrimal, b.constant(1.0), false});
            return b.take();
        }

        /// The models' steps, operation for operation as script_path and
        /// path_steps.hpp compute them.
        Block step_block(const PathLayout &l)
        {
            Builder b;
            const auto theta = [&](int i)
            { return b.input(Op::Theta, i); };
            const auto data = [&](int i)
            { return b.input(Op::Data, i); };
            const auto draw = [&](int i)
            { return b.input(Op::Draw, i); };
            const auto state = [&](int i)
            { return b.input(Op::State, i); };
            const auto exp = [&](std::int32_t x)
            { return b.value(Op::Exp, x); };
            const auto out = [&](int slot, std::int32_t v)
            { b.block().outs.push_back({Op::State, slot, kPrimal, v, false}); };
            // A path-invariant function g(p) of one model parameter p, from
            // the step row's g(p0), g'(p0) and p0 (columns col, col + 1,
            // col + 2, step_rows): g(p0) + g'(p0) (p - p0). p is p0, so the
            // value is g(p0) itself, the host's (the CPU model's bits), and
            // the derivative in p g'(p0), exact to first order -- the only
            // order the SLV leverage has (no second order through it). It
            // takes a subtraction and a multiply-add a step where g took an
            // exp or a square root, and their adjoint a multiply where g's
            // took a division (issue #695).
            const auto invariant = [&](int col, std::int32_t p)
            { return b.add(data(col), b.mul(data(col + 1), b.sub(p, data(col + 2)))); };
            // A step S' = S exp(m + s z), z ~ N(0, 1) given the path so far:
            // with last-step expectations, also F = S exp(m + s^2 / 2) and
            // v = s^2 (extra values only; the primal's operations are not
            // touched, so the prices keep their bits).
            // Conditioned on the fine path (PathLayout::half): a, the part
            // of the draw its first sub-step carries, and w, its share.
            const std::int32_t half_a = l.half ? draw(l.factors) : -1;
            const std::int32_t half_w = l.half ? data(l.half_col) : -1;
            const auto last = [&](int a, std::int32_t S, std::int32_t m, std::int32_t sz)
            {
                if (!l.last_step)
                    return;
                if (l.half) // given a: S' lognormal around S e^{m + sz a}, log-variance sz^2 (1 - w)
                {
                    const std::int32_t v = b.mul(b.mul(sz, sz), b.sub(b.constant(1.0), half_w));
                    out(l.last0() + 2 * a,
                        b.mul(S, exp(b.add(b.add(m, b.mul(sz, half_a)), b.mul(b.constant(0.5), v)))));
                    out(l.last0() + 2 * a + 1, v);
                    return;
                }
                const std::int32_t v = b.mul(sz, sz);
                out(l.last0() + 2 * a, b.mul(S, exp(b.add(m, b.mul(b.constant(0.5), v)))));
                out(l.last0() + 2 * a + 1, v);
            };
            // The bridge factor of every survival slot over this step from
            // a to b with log-variance var: mc::bridge_survival, operation
            // for operation (the level and the side are the step row's).
            const auto bridge = [&](int j, std::int32_t a, std::int32_t b2, std::int32_t var)
            {
                const std::int32_t L = data(l.surv_col0 + 2 * j);
                const std::int32_t above = data(l.surv_col0 + 2 * j + 1);
                const std::int32_t unsafe =
                    b.select(above, b.value(Op::Or, b.value(Op::Le, a, L), b.value(Op::Le, b2, L)),
                             b.value(Op::Or, b.value(Op::Ge, a, L), b.value(Op::Ge, b2, L)));
                const std::int32_t exponent =
                    b.div(b.mul(b.mul(b.constant(-2.0), b.value(Op::Log, b.div(L, a))), b.value(Op::Log, b.div(L, b2))),
                          var);
                return b.select(unsafe, b.constant(0.0),
                                b.select(b.value(Op::Lt, exponent, b.constant(0.0)),
                                         b.sub(b.constant(1.0), b.value(Op::Exp, exponent)), b.constant(0.0)));
            };
            const auto survive = [&](std::int32_t a, std::int32_t b2, std::int32_t var)
            {
                for (int j = 0; j < l.n_surv; ++j)
                    out(l.surv0() + j, b.mul(state(l.surv0() + j), bridge(j, a, b2, var)));
            };
            // Conditioned (PathLayout::half): through the midpoint the fine
            // path fixes, S e^{m w + sz a}, two bridges of log-variances
            // var w and var (1 - w).
            const auto survive_through_midpoint = [&](std::int32_t S, std::int32_t S_next, std::int32_t m,
                                                      std::int32_t sz)
            {
                const std::int32_t var = b.mul(sz, sz);
                const std::int32_t S_mid = b.mul(S, exp(b.add(b.mul(m, half_w), b.mul(sz, half_a))));
                for (int j = 0; j < l.n_surv; ++j)
                    out(l.surv0() + j,
                        b.mul(state(l.surv0() + j),
                              b.mul(bridge(j, S, S_mid, b.mul(var, half_w)),
                                    bridge(j, S_mid, S_next, b.mul(var, b.sub(b.constant(1.0), half_w))))));
            };
            // A knock-out (#369): the draw z of a step S' = e^{ls + mean + sd
            // z} conditioned on S' in the corridor the step row holds, as
            // mc::condition_on_survival computes it operation for operation,
            // and the survival probability. Inside a region on the step
            // row's flag (#380): a step that reaches no knock-out date skips
            // it -- the flag is the same for every path of a step, so the
            // GPU's threads do not diverge -- keeps z itself, its bits, and
            // leaves 1. Inside, every branch is computed on finite inputs and
            // the path's selected.
            const std::int32_t ko_one = l.knock_out ? b.constant(1.0) : -1;
            // Opens the region; `then` computes the values the region gives
            // a knock-out step, `otherwise` holds those of the other steps
            // (defined before it); returns their phis.
            const auto on_knock_out_step = [&](const auto &then, const std::vector<std::int32_t> &otherwise)
            {
                const std::int32_t head = b.raw(Op::If, data(l.ko_col0));
                b.open_scope();
                const std::vector<std::int32_t> values = then();
                b.close_scope();
                const std::int32_t mid = b.raw(Op::Else, head);
                const std::int32_t end = b.raw(Op::EndIf, head);
                b.at(mid).c = end;
                b.at(head).b = mid;
                b.at(head).c = end;
                std::vector<std::int32_t> out_values;
                for (std::size_t k = 0; k < values.size(); ++k)
                    out_values.push_back(values[k] == otherwise[k] ? values[k]
                                                                   : b.raw(Op::Phi, values[k], otherwise[k], head));
                return out_values;
            };
            // The conditioned draw and the probability, inside the region.
            const auto conditioned_draw = [&](std::int32_t z, std::int32_t ls, std::int32_t mean, std::int32_t sd)
            {
                const std::int32_t zero = b.constant(0.0), one = b.constant(1.0), half = b.constant(0.5);
                const std::int32_t has_lo = data(l.ko_col0 + 1), has_hi = data(l.ko_col0 + 3);
                std::int32_t ln_lo = data(l.ko_col0 + 2), ln_hi = data(l.ko_col0 + 4);
                if (l.ko_ref_var >= 0)
                {
                    // A level on a fixing still to come (#370 L2): ln factor
                    // + ln fixing, as mc::condition_on_survival; the fixing
                    // read as 1 where the side does not use it (finite).
                    const std::int32_t fixing = b.input(Op::State, l.var0() + l.ko_ref_var);
                    const auto on_fixing = [&](std::int32_t rel, std::int32_t ln_level)
                    {
                        const std::int32_t ln_ref = b.value(Op::Log, b.select(rel, fixing, one));
                        return b.select(rel, b.add(ln_level, ln_ref), ln_level);
                    };
                    ln_lo = on_fixing(data(l.ko_col0 + 5), ln_lo);
                    ln_hi = on_fixing(data(l.ko_col0 + 6), ln_hi);
                }
                const std::int32_t dl = b.div(b.sub(b.sub(ln_lo, ls), mean), sd);
                const std::int32_t du = b.div(b.sub(b.sub(ln_hi, ls), mean), sd);
                const auto N = [&](std::int32_t x)
                { return b.value(Op::Ncdf, x); };
                const std::int32_t A = b.select(has_lo, N(dl), zero), Ac = b.select(has_lo, N(b.neg(dl)), one);
                const std::int32_t B = b.select(has_hi, N(du), one), Bc = b.select(has_hi, N(b.neg(du)), zero);
                const std::int32_t p = b.select(b.value(Op::Lt, A, half), b.sub(B, A), b.sub(Ac, Bc));
                const std::int32_t alive = b.value(Op::Gt, p, b.constant(1e-14));
                const std::int32_t u = N(z), uc = N(b.neg(z));
                const std::int32_t lower = b.value(Op::Le, u, half);
                // the branch not taken reads 0.5: N^-1 stays finite there
                const std::int32_t cdf = b.select(b.value(Op::And, alive, lower), b.add(A, b.mul(u, p)), half);
                const std::int32_t sf =
                    b.select(b.value(Op::And, alive, b.value(Op::Not, lower)), b.add(Bc, b.mul(uc, p)), half);
                const std::int32_t zc =
                    b.select(lower, b.value(Op::InvNcdf, cdf), b.neg(b.value(Op::InvNcdf, sf)));
                return std::vector<std::int32_t>{b.select(alive, zc, z), b.select(alive, p, zero)};
            };
            // The step's draw at a knock-out date, conditioned; its weight
            // into the state. `ls` gives ln S, computed inside the region.
            const auto knock_out = [&](std::int32_t z, const auto &ls, std::int32_t mean, std::int32_t sd)
            {
                const std::vector<std::int32_t> v =
                    on_knock_out_step([&]
                                      { return conditioned_draw(z, ls(), mean, sd); }, {z, ko_one});
                out(l.ko(), v[1]);
                return v[0];
            };
            // The variance's QE draw and the log-spot's mean and variance given
            // it: mc::qe_variance_step, operation for operation. Both branches
            // are computed and the step's selected, as the price kernels have
            // no derivative to keep (risk layouts never take QE). `leverage`,
            // `decay` (e^{-kappa dt}, from kappa) and `carry` (the log-spot's
            // drift over the step) are the model's.
            struct QeDraw
            {
                std::int32_t v_next, mean, var;
            };
            const auto qe_draw = [&](std::int32_t V, std::int32_t dt, const auto &leverage, const auto &decay,
                                     const auto &carry)
            {
                const int h = l.th_heston;
                const std::int32_t L = leverage();
                const std::int32_t k = theta(h + 1), th = theta(h + 2), xi = theta(h + 3), rho = theta(h + 4);
                const std::int32_t one = b.constant(1.0), two = b.constant(2.0), half = b.constant(0.5);
                const std::int32_t zero = b.constant(0.0);
                const std::int32_t ekt = decay(k);
                const std::int32_t one_m = b.sub(one, ekt);
                const std::int32_t m = b.add(th, b.mul(b.sub(V, th), ekt));
                const std::int32_t s2 =
                    b.add(b.div(b.mul(b.mul(b.mul(b.mul(V, xi), xi), ekt), one_m), k),
                          b.div(b.mul(b.mul(b.mul(b.mul(th, xi), xi), one_m), one_m), b.mul(two, k)));
                const std::int32_t psi = b.div(s2, b.mul(m, m));
                const std::int32_t Lr = b.mul(L, rho);
                const std::int32_t K0 = b.div(b.mul(b.mul(b.mul(b.neg(Lr), k), th), dt), xi);
                const std::int32_t c = b.mul(b.mul(half, dt), b.sub(b.div(b.mul(k, Lr), xi), b.mul(b.mul(half, L), L)));
                const std::int32_t K1 = b.sub(c, b.div(Lr, xi));
                const std::int32_t K2 = b.add(c, b.div(Lr, xi));
                const std::int32_t K3 = b.mul(b.mul(b.mul(b.mul(half, dt), L), L), b.sub(one, b.mul(rho, rho)));
                const std::int32_t K4 = K3;
                const std::int32_t A = b.add(K2, b.mul(half, K4));
                const std::int32_t zv = draw(0);
                // quadratic branch
                const std::int32_t inv = b.div(one, psi);
                const std::int32_t two_inv = b.mul(two, inv);
                const std::int32_t b2 = b.add(b.sub(two_inv, one), b.mul(b.value(Op::Sqrt, two_inv),
                                                                         b.value(Op::Sqrt, b.sub(two_inv, one))));
                const std::int32_t a = b.div(m, b.add(one, b2));
                const std::int32_t bb = b.value(Op::Sqrt, b2);
                const std::int32_t vq = b.mul(b.mul(a, b.add(bb, zv)), b.add(bb, zv));
                const std::int32_t cq = b.value(Op::Lt, A, b.div(one, b.mul(two, a)));
                const std::int32_t om = b.sub(one, b.mul(b.mul(two, A), a));
                const std::int32_t lq = b.sub(b.div(b.mul(b.mul(A, b2), a), om), b.mul(half, b.value(Op::Log, om)));
                // exponential branch
                const std::int32_t p = b.div(b.sub(psi, one), b.add(psi, one));
                const std::int32_t beta = b.div(b.sub(one, p), m);
                const std::int32_t tail = b.value(Op::Ncdf, b.neg(zv)); // 0.5 erfc(zv / sqrt 2)
                const std::int32_t ve = b.select(b.value(Op::Le, b.sub(one, tail), p), zero,
                                                 b.div(b.value(Op::Log, b.div(b.sub(one, p), tail)), beta));
                const std::int32_t ce = b.value(Op::Lt, A, beta);
                const std::int32_t le =
                    b.value(Op::Log, b.add(p, b.div(b.mul(beta, b.sub(one, p)), b.sub(beta, A))));
                const std::int32_t quad = b.value(Op::Le, psi, b.constant(mc::qe_psi_c()));
                const std::int32_t v_next = b.select(quad, vq, ve);
                const std::int32_t corrected = b.select(quad, cq, ce);
                const std::int32_t log_mgf = b.select(quad, lq, le);
                const std::int32_t K0s =
                    b.select(corrected, b.sub(b.neg(log_mgf), b.mul(b.add(K1, b.mul(half, K3)), V)), K0);
                const std::int32_t var = b.add(b.mul(K3, V), b.mul(K4, v_next));
                const std::int32_t mean =
                    b.add(b.add(b.add(carry(), K0s), b.mul(K1, V)),
                          b.mul(K2, v_next));
                return QeDraw{v_next, mean, var};
            };
            // Preintegrated (#747): ln S after the step, and what its own
            // Brownian motion adds to c and w, given the standard deviation
            // `sd` and the draw `z` of that part of the step.
            const auto own_motion = [&](std::int32_t log_spot, std::int32_t sd, std::int32_t z)
            {
                const std::int32_t dir = data(l.dir_col);
                out(0, log_spot);
                out(l.n_model - 2, b.add(state(l.n_model - 2), b.mul(sd, dir)));
                out(l.n_model - 1, b.add(state(l.n_model - 1), b.mul(z, dir)));
            };
            const int n = l.n_assets;
            // The step's rate: r, or on a forward curve the curve's carry
            // over the step plus r (WP 32 F4), as the CPU model's T(c_k) + r.
            const auto rate = [&]
            {
                return l.carry_col >= 0
                           ? with_pillars(b, l, l.pil_step_col0, b.add(data(l.carry_col), theta(l.th_rate)))
                           : theta(l.th_rate);
            };
            switch (l.kind)
            {
                case DeviceModel::Kind::BlackScholes:
                    for (int a = 0; a < n; ++a)
                    {
                        std::int32_t z = -1;
                        if (n == 1)
                            z = draw(0);
                        else
                        {
                            z = b.constant(0.0); // acc = 0.0; acc += chol * w
                            for (int c = 0; c < n; ++c)
                                z = b.add(z, b.mul(theta(l.th_chol + a * n + c), draw(c)));
                        }
                        std::int32_t m = -1, sz = -1;
                        if (!l.risk) // drift[s] + vol_sqrt_dt[s] * z, tabulated by the CPU model
                            m = data(a), sz = data(n + a);
                        else
                        {
                            const std::int32_t vol = theta(l.th_vol + a);
                            const std::int32_t mu = b.sub(b.sub(rate(), theta(l.th_div + a)),
                                                          b.mul(b.mul(b.constant(0.5), vol), vol));
                            m = b.mul(mu, data(0)), sz = b.mul(vol, data(1));
                        }
                        if (l.knock_out) // one asset (path_program_unsupported)
                            z = knock_out(z, [&]
                                          { return b.value(Op::Log, state(a)); }, m, sz);
                        const std::int32_t x = b.add(m, b.mul(sz, z));
                        if (l.preintegrated) // one asset
                        {
                            own_motion(b.add(state(0), x), sz, z);
                            continue;
                        }
                        last(a, state(a), m, sz);
                        const std::int32_t S_next = b.mul(state(a), exp(x));
                        out(a, S_next);
                        if (a == 0 && l.n_surv > 0)
                            survive(state(0), S_next, b.mul(sz, sz));
                    }
                    break;
                case DeviceModel::Kind::LocalVol:
                    if (n > 1)
                    {
                        // MultiAssetLocalVolSimModel::generate_path (#644):
                        // z = chol u, the full rows (acc = 0.0; acc +=
                        // chol * u), then mc::local_vol_step on each asset's
                        // own grid (the instruction's x) and dividend.
                        std::int32_t z[mc::ScriptLimits::kAssets];
                        for (int a = 0; a < n; ++a)
                        {
                            z[a] = b.constant(0.0);
                            for (int c = 0; c < n; ++c)
                                z[a] = b.add(z[a], b.mul(data(l.chol_col0 + a * n + c), draw(c)));
                        }
                        for (int a = 0; a < n; ++a)
                        {
                            const std::int32_t S = state(a);
                            const std::int32_t sig = b.value(Op::GridVol, S, data(0), static_cast<double>(a));
                            const std::int32_t drift =
                                b.mul(b.sub(b.sub(rate(), theta(l.th_div + a)), b.mul(b.mul(b.constant(0.5), sig), sig)),
                                      data(1));
                            const std::int32_t vol_sqrt_dt = b.mul(sig, data(2));
                            const std::int32_t S_next = b.mul(S, exp(b.add(drift, b.mul(vol_sqrt_dt, z[a]))));
                            out(a, S_next);
                            last(a, S, drift, vol_sqrt_dt);
                        }
                        break;
                    }
                    {
                        const std::int32_t S = state(0);
                        const std::int32_t sig = b.value(Op::GridVol, S, data(0));
                        const std::int32_t drift =
                            b.mul(b.sub(b.sub(rate(), theta(l.th_div)), b.mul(b.mul(b.constant(0.5), sig), sig)),
                                  data(1));
                        const std::int32_t vol_sqrt_dt = b.mul(sig, data(2));
                        // drift + sd z, and with Milstein before the dates (#371),
                        // on a step that reaches no date, Milstein's term
                        // 1/2 sigma (S dsigma/dS) dt (z^2 - 1), as
                        // mc::local_vol_milstein_step: in a region on the step
                        // row's flag, the same for every path of a step.
                        const auto log_return = [&](std::int32_t z)
                        {
                            const std::int32_t x = b.add(drift, b.mul(vol_sqrt_dt, z));
                            if (!l.milstein)
                                return x;
                            const std::int32_t head = b.raw(Op::If, data(l.mil_col));
                            b.open_scope();
                            const std::int32_t slope = b.value(Op::GridSlope, S, data(0));
                            const std::int32_t correction =
                                b.mul(b.mul(b.mul(b.mul(b.constant(0.5), sig), b.mul(S, slope)), data(1)),
                                      b.sub(b.mul(z, z), b.constant(1.0)));
                            const std::int32_t xm = b.add(x, correction);
                            b.close_scope();
                            const std::int32_t mid = b.raw(Op::Else, head);
                            const std::int32_t end = b.raw(Op::EndIf, head);
                            b.at(mid).c = end;
                            b.at(head).b = mid;
                            b.at(head).c = end;
                            return b.raw(Op::Phi, xm, x, head);
                        };
                        std::int32_t S_next = -1;
                        if (!l.knock_out)
                            S_next = b.mul(S, exp(log_return(draw(0))));
                        else if (!l.half) // LocalVolSimModel: local_vol_step on the conditioned draw
                            S_next = b.mul(S, exp(log_return(knock_out(draw(0), [&]
                                                                       { return b.value(Op::Log, S); }, drift, vol_sqrt_dt))));
                        else
                        {
                            // A coarse path conditioned on the fine one: only the
                            // part of the step after the fine sub-step a is
                            // conditioned, from S e^{drift w + sd a}, with the
                            // fine path's own last draw (z - a) / sqrt(1 - w).
                            // The CPU model conditions a step whose share w < 1
                            // and takes w = a = 0 otherwise; so does this one.
                            const std::int32_t S_plain = b.mul(S, exp(log_return(draw(0))));
                            const std::vector<std::int32_t> v = on_knock_out_step(
                                [&]
                                {
                                    const std::int32_t split = b.value(Op::Lt, half_w, b.constant(1.0));
                                    const std::int32_t w = b.select(split, half_w, b.constant(0.0));
                                    const std::int32_t a = b.select(split, half_a, b.constant(0.0));
                                    const std::int32_t rest = b.sub(b.constant(1.0), w);
                                    const std::int32_t S_start =
                                        b.mul(S, exp(b.add(b.mul(drift, w), b.mul(vol_sqrt_dt, a))));
                                    const std::int32_t mean = b.mul(drift, rest);
                                    const std::int32_t sd = b.mul(vol_sqrt_dt, b.value(Op::Sqrt, rest));
                                    const std::int32_t z2 = b.div(b.sub(draw(0), a), b.value(Op::Sqrt, rest));
                                    const std::vector<std::int32_t> c =
                                        conditioned_draw(z2, b.value(Op::Log, S_start), mean, sd);
                                    return std::vector<std::int32_t>{b.mul(S_start, exp(b.add(mean, b.mul(sd, c[0])))),
                                                                     c[1]};
                                },
                                {S_plain, ko_one});
                            S_next = v[0];
                            out(l.ko(), v[1]);
                        }
                        out(0, S_next);
                        last(0, S, drift, vol_sqrt_dt);
                        if (l.n_surv > 0)
                        {
                            if (l.half)
                                survive_through_midpoint(S, S_next, drift, vol_sqrt_dt);
                            else
                                survive(S, S_next, b.mul(vol_sqrt_dt, vol_sqrt_dt));
                        }
                        break;
                    }
                case DeviceModel::Kind::HestonHullWhite:
                {
                    // HestonHullWhiteSimModel::generate_path, on the state
                    // (D, V, x, I): D = S e^{-I} grows by the step's log-return
                    // without int x, so that D over the date's 1 / P(0, t) is
                    // the deflated spot, the control the kernels read, and
                    // the dates alone take the exponential of I.
                    using C = DeviceModel::HhwStep;
                    const std::int32_t D = state(0), V = state(1), xr = state(2), I = state(3);
                    const std::int32_t dt = data(C::Dt), zero = b.constant(0.0), one = b.constant(1.0);
                    const std::int32_t half = b.constant(0.5);
                    // HhwCouplingTable::lookup: the cell of s on log(1 + s / s0),
                    // interpolated between its nodes, or to the limit on s's
                    // side in the cell of QE's switch of branch.
                    using Table = quantModeling::detail::HhwCouplingTable;
                    constexpr auto kCells = static_cast<double>(Table::kPoints);
                    const std::int32_t sv = b.value(Op::Sqrt, b.value(Op::Max, V, zero));
                    const std::int32_t s = b.mul(sv, data(C::InvScale));
                    const std::int32_t pos =
                        b.mul(b.div(b.value(Op::Log, b.add(one, b.div(s, b.constant(Table::kS0)))),
                                    b.constant(std::log1p(Table::kSMax / Table::kS0))),
                              b.constant(kCells));
                    const std::int32_t cell = b.value(Op::Min, b.constant(kCells - 1.0), b.value(Op::Floor, pos));
                    const std::int32_t at_jump = b.value(Op::Eq, cell, data(C::JumpCell));
                    const std::int32_t below = b.value(Op::Lt, pos, data(C::JumpPos));
                    const std::int32_t from_jump = b.value(Op::And, at_jump, b.value(Op::Not, below));
                    const std::int32_t to_jump = b.value(Op::And, at_jump, below);
                    const std::int32_t x0 = b.select(from_jump, data(C::JumpPos), cell);
                    const std::int32_t x1 = b.select(to_jump, data(C::JumpPos), b.add(cell, one));
                    const std::int32_t w = b.select(b.value(Op::Gt, x1, x0), b.div(b.sub(pos, x0), b.sub(x1, x0)), zero);
                    const std::int32_t node = b.add(data(C::Table), cell);
                    const auto factor = [&](int row, int below_col, int above_col)
                    {
                        const double at = static_cast<double>(l.th_table + row * static_cast<int>(Table::kPoints + 1));
                        const std::int32_t y0 = b.select(from_jump, data(above_col), b.value(Op::ThetaAt, node, -1, at));
                        const std::int32_t y1 =
                            b.select(to_jump, data(below_col), b.value(Op::ThetaAt, node, -1, at + 1.0));
                        return b.add(y0, b.mul(w, b.sub(y1, y0)));
                    };
                    const std::int32_t copula_in = factor(0, C::BelowC, C::AboveC);
                    const std::int32_t trapezoid_in = factor(1, C::BelowT, C::AboveT);
                    // Past the table (rare: a region), the mean path's closed
                    // form, HhwCouplingTable::drift_factors.
                    const int hp = l.th_heston;
                    const std::int32_t kappa = theta(hp + 1), th = theta(hp + 2);
                    const std::int32_t head = b.raw(Op::If, b.value(Op::Gt, s, b.constant(Table::kSMax)));
                    b.open_scope();
                    const std::int32_t st = b.value(Op::Sqrt, th), ekt = data(C::Ekt), one_m = b.sub(one, ekt);
                    const std::int32_t w1 = b.value(Op::Sqrt, b.add(th, b.mul(b.sub(V, th), ekt)));
                    const std::int32_t log_ratio = b.value(Op::Log, b.div(b.add(w1, st), b.add(sv, st)));
                    const std::int32_t integral =
                        b.add(b.mul(st, dt), b.mul(b.div(b.constant(2.0), kappa),
                                                   b.add(b.sub(sv, w1), b.mul(st, log_ratio))));
                    const std::int32_t trapezoid_far = b.div(integral, b.mul(b.mul(half, dt), b.add(sv, w1)));
                    const std::int32_t s2_xi2 =
                        b.add(b.div(b.mul(b.mul(V, ekt), one_m), kappa),
                              b.div(b.mul(b.mul(th, one_m), one_m), b.mul(b.constant(2.0), kappa)));
                    const std::int32_t copula_far =
                        b.div(integral, b.mul(b.add(one, b.mul(b.mul(half, kappa), dt)),
                                              b.value(Op::Sqrt, b.mul(s2_xi2, dt))));
                    b.close_scope();
                    const std::int32_t mid = b.raw(Op::Else, head);
                    const std::int32_t end = b.raw(Op::EndIf, head);
                    b.at(mid).c = end;
                    b.at(head).b = mid;
                    b.at(head).c = end;
                    const std::int32_t copula = b.raw(Op::Phi, copula_far, copula_in, head);
                    const std::int32_t trapezoid = b.raw(Op::Phi, trapezoid_far, trapezoid_in, head);

                    // HestonHullWhiteSimModel::variance_step
                    const std::int32_t c = b.value(Op::Max, b.constant(-1.0),
                                                   b.value(Op::Min, one, b.mul(theta(l.th_rates), copula)));
                    const std::int32_t s_r = b.value(Op::Sqrt, b.value(Op::Max, zero, b.sub(one, b.mul(c, c))));
                    const QeDraw qe = qe_draw(
                        V, dt, [&]
                        { return one; },
                        [&](std::int32_t)
                        { return data(C::Ekt); },
                        [&]
                        { return b.mul(b.neg(theta(l.th_div)), dt); });
                    const std::int32_t rho = theta(hp + 4);
                    const std::int32_t m2 = b.mul(half, b.add(V, qe.v_next));
                    const std::int32_t m1 = b.mul(b.mul(trapezoid, half), b.add(sv, b.value(Op::Sqrt, qe.v_next)));
                    const std::int32_t total = b.mul(b.sub(one, b.mul(rho, rho)), m2);
                    const std::int32_t raw_load =
                        b.select(b.value(Op::Gt, s_r, zero), b.div(b.mul(theta(l.th_rates + 1), m1), s_r), zero);
                    const std::int32_t cap = b.value(Op::Sqrt, total);
                    const std::int32_t capped = b.value(Op::Gt, b.mul(raw_load, raw_load), total);
                    const std::int32_t load =
                        b.select(capped, b.select(b.value(Op::Lt, raw_load, zero), b.neg(cap), cap), raw_load);
                    const std::int32_t own = // 0 at the cap, not its rounding's root
                        b.select(capped, zero, b.value(Op::Sqrt, b.value(Op::Max, zero, b.sub(total, b.mul(load, load)))));

                    // the draws: z_v, the rate's own, the spot's own, x's and I's
                    const std::int32_t z_rp = draw(1);
                    const std::int32_t z_w = b.add(b.mul(c, draw(0)), b.mul(s_r, z_rp));
                    const std::int32_t I_step =
                        b.add(b.add(b.add(b.add(b.mul(xr, data(C::G)), data(C::MeanI)), b.mul(data(C::Iw), z_w)),
                                    b.mul(data(C::Ix), draw(3))),
                              b.mul(data(C::Ii), draw(4)));
                    const std::int32_t noise = b.mul(data(C::SqrtDt), b.add(b.mul(load, z_rp), b.mul(own, draw(2))));
                    out(0, b.mul(D, exp(b.add(b.add(data(C::Drift), qe.mean), noise))));
                    out(1, qe.v_next);
                    out(2, b.add(b.add(b.add(b.mul(xr, data(C::Decay)), data(C::MeanX)), b.mul(data(C::Xw), z_w)),
                                 b.mul(data(C::Xx), draw(3))));
                    out(3, b.add(I, I_step));
                    break;
                }
                case DeviceModel::Kind::Heston:
                case DeviceModel::Kind::SLV:
                {
                    const bool slv = l.kind == DeviceModel::Kind::SLV;
                    const std::int32_t S = state(0), V = state(1);
                    const std::int32_t dt = data(slv ? 1 : 0), sqdt = data(slv ? 2 : 1);
                    if (l.on_line)
                    {
                        // SLVSimModel's step on a line (#747): the draws of W
                        // moved by the pass's shift of y, the variance's as
                        // they are; and d ln S / dy, which no adjoint enters.
                        const int h = l.th_heston;
                        const std::int32_t k = theta(h + 1), th = theta(h + 2), xi = theta(h + 3), rho = theta(h + 4);
                        const std::int32_t zero = b.constant(0.0), one = b.constant(1.0), half = b.constant(0.5);
                        const std::int32_t floor = b.constant(1e-4), dir = data(l.dir_col), z_v = draw(1);
                        const std::int32_t shift =
                            b.value(Op::Hold, state(l.integral0() + Preintegration::kShift));
                        const std::int32_t z_own = b.add(draw(0), b.mul(shift, dir));
                        // the leverage: slv_corrected_leverage with e = rise covariance
                        const std::int32_t L0 = b.value(Op::GridLev, S, data(0));
                        const std::int32_t rise = b.mul(b.value(Op::GridLevSlope, S, data(0)), S);
                        const std::int32_t vq = b.value(Op::Max, V, zero);
                        const std::int32_t mean = b.add(th, b.mul(b.sub(vq, th), invariant(4, k)));
                        const std::int32_t vbar = b.value(Op::Max, b.mul(half, b.add(vq, mean)), b.constant(1e-14));
                        const std::int32_t w =
                            b.mul(b.add(b.mul(b.mul(half, vq), dt), b.mul(b.mul(k, b.sub(th, vq)), data(3))),
                                  b.div(one, vbar));
                        const std::int32_t covariance = b.mul(b.mul(b.mul(b.constant(2.0), rho), xi), w);
                        const std::int32_t inside = b.add(one, b.mul(rise, covariance));
                        const std::int32_t correction = b.value(Op::Sqrt, b.value(Op::Max, inside, floor));
                        const std::int32_t L = b.mul(L0, correction);
                        const std::int32_t v_plus = b.value(Op::Max, V, b.constant(mc::variance_floor()));
                        const std::int32_t sd = b.mul(b.value(Op::Sqrt, v_plus), sqdt);
                        const std::int32_t half_var = b.mul(b.mul(half, v_plus), dt);
                        const std::int32_t own = b.mul(sd, invariant(7, rho));
                        const std::int32_t shock = b.add(b.mul(b.mul(sd, rho), z_v), b.mul(own, z_own));
                        const std::int32_t drift = b.mul(b.sub(rate(), theta(l.th_div)), dt);
                        out(0, b.mul(S, exp(b.add(b.sub(drift, b.mul(b.mul(L, L), half_var)), b.mul(L, shock)))));
                        out(1, b.add(b.add(V, b.mul(b.mul(k, b.sub(th, v_plus)), dt)), b.mul(b.mul(xi, sd), z_v)));
                        const std::int32_t dL =
                            b.add(b.mul(rise, correction),
                                  b.select(b.value(Op::Gt, inside, floor),
                                           b.div(b.mul(b.mul(b.mul(half, L0), rise), covariance), correction), zero));
                        const std::int32_t c = state(2);
                        const std::int32_t moved =
                            b.mul(b.mul(dL, c), b.sub(shock, b.mul(b.mul(b.constant(2.0), L), half_var)));
                        out(2, b.value(Op::Hold, b.add(c, b.add(moved, b.mul(b.mul(L, own), dir)))));
                        out(l.own_y(), b.add(state(l.own_y()), b.mul(draw(0), dir)));
                        break;
                    }
                    // slv_step reads its leverage before anything else:
                    // mc::slv_step_leverage, operation for operation (#672)
                    std::int32_t lev = -1;
                    if (slv)
                    {
                        const int h = l.th_heston;
                        const std::int32_t k = theta(h + 1), th = theta(h + 2), xi = theta(h + 3), rho = theta(h + 4);
                        const std::int32_t L0 = b.value(Op::GridLev, S, data(0));
                        const std::int32_t slope = b.value(Op::GridLevSlope, S, data(0));
                        const std::int32_t half = b.constant(0.5);
                        const std::int32_t vq = b.value(Op::Max, V, b.constant(0.0));
                        const std::int32_t ekt = invariant(4, k);
                        const std::int32_t m = b.add(th, b.mul(b.sub(vq, th), ekt));
                        const std::int32_t vbar = b.value(Op::Max, b.mul(half, b.add(vq, m)), b.constant(1e-14));
                        // w's numerator times 1 / vbar, as the CPU's: its
                        // adjoint takes one division where a quotient took two
                        const std::int32_t w =
                            b.mul(b.add(b.mul(b.mul(half, vq), dt), b.mul(b.mul(k, b.sub(th, vq)), data(3))),
                                  b.div(b.constant(1.0), vbar));
                        const std::int32_t e =
                            b.mul(b.mul(b.mul(b.mul(b.mul(b.constant(2.0), slope), S), rho), xi), w);
                        lev = b.mul(L0, b.value(Op::Sqrt, b.value(Op::Max, b.add(b.constant(1.0), e),
                                                                  b.constant(1e-4))));
                    }
                    if (l.qe)
                    {
                        // mc::qe_step (slv_qe_step), operation for operation:
                        // draw 0 sets the variance, draw 1 the spot's
                        // independent part. Both branches are computed and
                        // the step's selected, as the price kernels have no
                        // derivative to keep (risk layouts never take QE).
                        const QeDraw qe = qe_draw(
                            V, dt, [&]
                            { return slv ? lev : b.constant(1.0); },
                            // SLV: from the step's row, the host's value (the
                            // same expression as the leverage's above, so one
                            // value), not an exp per path (#695). Heston's row
                            // has no such column.
                            [&](std::int32_t k)
                            { return slv ? invariant(4, k) : exp(b.mul(b.neg(k), dt)); },
                            [&]
                            { return b.mul(b.sub(rate(), theta(l.th_div)), dt); });
                        const std::int32_t qe_mean = qe.mean, var = qe.var, v_next = qe.v_next;
                        const std::int32_t L = slv ? lev : b.constant(1.0);
                        const std::int32_t zero = b.constant(0.0), half = b.constant(0.5), zs = draw(1);
                        const std::int32_t qe_sd = b.value(Op::Sqrt, b.value(Op::Max, var, zero));
                        // a knock-out conditions the spot's draw given V' (mc::qe_variance_step)
                        const std::int32_t zs_eff = l.knock_out ? knock_out(zs, [&]
                                                                            { return b.value(Op::Log, S); }, qe_mean, qe_sd)
                                                                : zs;
                        const std::int32_t x = b.add(qe_mean, b.mul(qe_sd, zs_eff));
                        if (l.preintegrated)
                        {
                            own_motion(b.add(S, x), qe_sd, zs);
                            out(1, v_next);
                            break;
                        }
                        out(0, b.mul(S, exp(x)));
                        if (l.last_step) // as the Euler step leaves them: forward S e^{(r-q)dt}, L^2 v+ dt
                        {
                            const std::int32_t v_plus = b.value(Op::Max, V, b.constant(mc::variance_floor()));
                            const std::int32_t sqrt_v = b.value(Op::Sqrt, v_plus);
                            const std::int32_t Lv = b.mul(b.mul(L, L), v_plus);
                            const std::int32_t mm =
                                b.mul(b.sub(b.sub(rate(), theta(l.th_div)), b.mul(half, Lv)), dt);
                            last(0, S, mm, b.mul(b.mul(L, sqrt_v), sqdt));
                        }
                        out(1, v_next);
                        break;
                    }
                    const std::int32_t v_plus = b.value(Op::Max, V, b.constant(mc::variance_floor()));
                    const std::int32_t sqrt_v = b.value(Op::Sqrt, v_plus);
                    if (l.preintegrated)
                    {
                        // The two gaussians read as W's and the variance's,
                        // as BatesSimModel::affine_log_spot: the same law.
                        const int h = l.th_heston;
                        const std::int32_t rho = theta(h + 4), z_own = draw(0), z_v = draw(1);
                        const std::int32_t rho_c = b.value(Op::Sqrt, b.sub(b.constant(1.0), b.mul(rho, rho)));
                        const std::int32_t sd = b.mul(sqrt_v, sqdt), own = b.mul(sd, rho_c);
                        const std::int32_t mean =
                            b.mul(b.sub(b.sub(rate(), theta(l.th_div)), b.mul(b.constant(0.5), v_plus)), dt);
                        own_motion(b.add(S, b.add(mean, b.add(b.mul(b.mul(sd, rho), z_v), b.mul(own, z_own)))), own,
                                   z_own);
                        out(1, b.add(b.add(V, b.mul(b.mul(theta(h + 1), b.sub(theta(h + 2), v_plus)), dt)),
                                     b.mul(b.mul(theta(h + 3), sd), z_v)));
                        break;
                    }
                    std::int32_t log_return = -1, m = -1, sz = -1;
                    // the spot's draw, conditioned at a knock-out date; it
                    // drives the variance below too (heston_variance_step)
                    std::int32_t z_spot = draw(0);
                    if (slv) // (r - q - 0.5 L L v+) dt + L sqrt(v+) (sqrt(dt) z)
                    {
                        m = b.mul(b.sub(b.sub(rate(), theta(l.th_div)),
                                        b.mul(b.mul(b.mul(b.constant(0.5), lev), lev), v_plus)),
                                  dt);
                        if (l.knock_out)
                            z_spot = knock_out(z_spot, [&]
                                               { return b.value(Op::Log, S); }, m, b.mul(b.mul(lev, sqrt_v), sqdt));
                        log_return = b.add(m, b.mul(b.mul(lev, sqrt_v), b.mul(sqdt, z_spot)));
                        if (l.last_step)
                            sz = b.mul(b.mul(lev, sqrt_v), sqdt);
                    }
                    else
                    {
                        // heston_log_return with lambda = k = 0, written out
                        const std::int32_t zero = b.constant(0.0);
                        const std::int32_t mu =
                            b.sub(b.sub(b.sub(rate(), theta(l.th_div)), b.mul(zero, zero)),
                                  b.mul(b.constant(0.5), v_plus));
                        m = b.mul(mu, dt);
                        if (l.knock_out)
                            z_spot = knock_out(z_spot, [&]
                                               { return b.value(Op::Log, S); }, m, b.mul(sqrt_v, sqdt));
                        log_return = b.add(m, b.mul(sqrt_v, b.mul(sqdt, z_spot)));
                        if (l.last_step)
                            sz = b.mul(sqrt_v, sqdt);
                    }
                    out(0, b.mul(S, exp(log_return)));
                    last(0, S, m, sz);
                    // heston_variance_step
                    const int h = l.th_heston;
                    const std::int32_t rho = theta(h + 4);
                    const std::int32_t rho_c = slv ? invariant(7, rho)
                                                   : b.value(Op::Sqrt, b.sub(b.constant(1.0), b.mul(rho, rho)));
                    const std::int32_t dW = b.add(b.mul(rho, z_spot), b.mul(rho_c, draw(1)));
                    out(1, b.add(b.add(V, b.mul(b.mul(theta(h + 1), b.sub(theta(h + 2), v_plus)), dt)),
                                 b.mul(b.mul(theta(h + 3), sqrt_v), b.mul(sqdt, dW))));
                    break;
                }
                case DeviceModel::Kind::RoughBergomi:
                {
                    // RoughBergomiSimModel::generate_path by the factors: the
                    // spot from V at the step's start, then the Gaussian the
                    // next variance reads (mc::RoughFactorScheme).
                    const std::int32_t S = state(0), z0 = draw(0), z1 = draw(1);
                    const std::int32_t V = rough_variance(b, l, 3, 4);
                    const std::int32_t rho = theta(l.th_rough + 2);
                    const std::int32_t dW = b.add(b.mul(rho, b.mul(data(1), z0)),
                                                  b.mul(invariant(5, rho), b.mul(data(1), draw(2))));
                    const std::int32_t drift = b.mul(b.sub(rate(), theta(l.th_div)), data(0));
                    out(0, b.mul(S, exp(b.add(b.sub(b.mul(b.value(Op::Sqrt, V), dW), b.mul(V, data(2))), drift))));
                    if (l.last_step) // given V: forward S e^{(r - q) dt}, log-variance V dt
                    {
                        out(l.last0(), b.mul(S, exp(drift)));
                        out(l.last0() + 1, b.mul(V, data(0)));
                    }
                    const int c = l.rough_scheme_col0, decay = c + 2, gain0 = decay + l.n_rough, gain1 = gain0 + l.n_rough;
                    std::int32_t gaussian = b.add(b.mul(data(c), z0), b.mul(data(c + 1), z1));
                    for (int m = 0; m < l.n_rough; ++m)
                    {
                        const std::int32_t past = b.mul(data(decay + m), state(l.rough0() + m));
                        gaussian = b.add(gaussian, past);
                        out(l.rough0() + m,
                            b.add(past, b.add(b.mul(data(gain0 + m), z0), b.mul(data(gain1 + m), z1))));
                    }
                    out(1, gaussian);
                    break;
                }
            }
            return b.take();
        }
    } // namespace

    PathProgram path_program(const Script &script, DeviceModel::Kind kind, int n_assets, bool risk, bool last_step,
                             bool qe, bool half, bool milstein, bool curve, int pillars)
    {
        const std::string why = path_program_unsupported(script, kind, n_assets);
        if (!why.empty())
            throw InvalidInput("script IR: " + why);
        PathProgram p;
        p.layout = path_layout(kind, n_assets, script, risk, last_step, half, milstein, curve, pillars);
        p.layout.qe = (qe && !risk && (kind == DeviceModel::Kind::Heston || kind == DeviceModel::Kind::SLV)) ||
                      kind == DeviceModel::Kind::HestonHullWhite;
        p.step = step_block(p.layout);
        if (script.preintegration)
        {
            preintegrated_blocks(script, p, curve, pillars);
            return p;
        }
        p.init = init_block(p.layout);
        for (const Block &b : script.blocks)
            p.events.push_back(hoist_invariants(bind_event(b, p.layout)));
        return p;
    }

    namespace
    {
        /// kPillarTerms (slot, coef) pairs from `row`, -1 and 0 past the terms.
        void write_pairs(double *row, const CurveCarry::Terms &terms)
        {
            if (terms.size() > static_cast<std::size_t>(PathLayout::kPillarTerms))
                throw InvalidInput("script IR: a step or a date reads more forward-curve pillars than the kernels "
                                   "hold");
            for (int j = 0; j < PathLayout::kPillarTerms; ++j)
            {
                const bool used = static_cast<std::size_t>(j) < terms.size();
                row[2 * j] = used ? static_cast<double>(terms[static_cast<std::size_t>(j)].index) : -1.0;
                row[2 * j + 1] = used ? terms[static_cast<std::size_t>(j)].coef : 0.0;
            }
        }

        void pillar_rows(const PathLayout &l, const DeviceModel &m, const Script &script,
                         const std::vector<std::vector<Time>> &discount_mats, const std::vector<Time> &event_time,
                         PathData &d)
        {
            if (!m.curve)
                throw InvalidInput("script IR: the risks per pillar need the model's forward curve");
            CurveCarry cc(*m.curve);
            if (cc.n_shifts() != static_cast<std::size_t>(l.n_pillars))
                throw InvalidInput("script IR: the layout's pillars are not the curve's");
            const bool rough = l.n_rough > 0; // t holds the events' own dates there
            if (rough)
                cc.set_uniform_steps(m.roughness.xi.size() - 1, m.roughness.dt);
            else
                cc.set_steps(m.t);
            const auto scols = static_cast<std::size_t>(l.step_cols);
            std::size_t drawn = 0;
            for (std::size_t s = 0; s < m.t.size(); ++s)
            {
                if (rough && !m.draws[s])
                    continue;
                write_pairs(d.step_rows.data() + s * scols + l.pil_step_col0, cc.step_terms(rough ? drawn : s));
                ++drawn;
            }
            const std::size_t n_events = script.n_events();
            std::vector<SampleDef> defline(n_events);
            for (std::size_t e = 0; e < n_events; ++e)
            {
                if (e < discount_mats.size())
                    defline[e].discount_mats = discount_mats[e];
                if (e < script.event_fwd_mats.size())
                    defline[e].forward_mats = script.event_fwd_mats[e];
            }
            cc.set_events(TimeLine(event_time.begin(), event_time.end()), defline);
            const auto ecols = static_cast<std::size_t>(l.event_cols);
            for (std::size_t e = 0; e < n_events; ++e)
            {
                double *row = d.event_rows.data() + e * ecols;
                const auto at = [&](int f)
                { return row + l.pil_event_col0 + 2 * PathLayout::kPillarTerms * f; };
                write_pairs(at(0), cc.inv_discount_terms(e));
                for (std::size_t i = 0; i < defline[e].discount_mats.size(); ++i)
                    if (1 + static_cast<int>(i) < l.fwd_col0)
                        write_pairs(at(1 + static_cast<int>(i)), cc.discount_terms(e, i));
                for (std::size_t i = 0; i < defline[e].forward_mats.size(); ++i)
                    if (l.fwd_col0 + static_cast<int>(i) < l.n_factor_cols)
                        write_pairs(at(l.fwd_col0 + static_cast<int>(i)), cc.growth_terms(e, i));
            }
        }
    } // namespace

    PathData path_data(const PathLayout &l, const DeviceModel &m, const Script &script,
                       const std::vector<std::vector<Time>> &discount_mats, const std::vector<Real> &baseline)
    {
        if (script.preintegration)
            return preintegrated_data(l, m, script, discount_mats, baseline);
        PathData d;
        const int n = l.n_assets;
        d.theta.assign(static_cast<std::size_t>(l.n_theta), 0.0);
        d.theta[static_cast<std::size_t>(l.th_rate)] = m.r;
        for (int k = 0; k < n; ++k)
            d.theta[static_cast<std::size_t>(l.th_spot + k)] = m.s0[static_cast<std::size_t>(k)];
        if (l.kind == DeviceModel::Kind::BlackScholes)
        {
            for (int k = 0; k < n; ++k)
            {
                d.theta[static_cast<std::size_t>(l.th_div + k)] = m.divs.empty() ? 0.0 : m.divs[static_cast<std::size_t>(k)];
                d.theta[static_cast<std::size_t>(l.th_vol + k)] = m.vols.empty() ? 0.0 : m.vols[static_cast<std::size_t>(k)];
            }
            if (l.th_chol >= 0)
                std::copy(m.chol.begin(), m.chol.end(), d.theta.begin() + l.th_chol);
        }
        else if (n > 1) // local vol on several assets (#644)
            for (int k = 0; k < n; ++k)
                d.theta[static_cast<std::size_t>(l.th_div + k)] = m.divs.at(static_cast<std::size_t>(k));
        else
            d.theta[static_cast<std::size_t>(l.th_div)] = m.q;
        if (l.th_heston >= 0)
        {
            const double h[5] = {m.heston.v0, m.heston.kappa, m.heston.theta, m.heston.xi, m.heston.rho};
            std::copy(h, h + 5, d.theta.begin() + l.th_heston);
        }
        if (l.n_rough > 0)
        {
            const DeviceModel::Roughness &rb = m.roughness;
            if (rb.scheme.terms() != static_cast<std::size_t>(l.n_rough) || rb.xi.size() != rb.scheme.variance.size())
                throw InvalidInput("script IR: rough Bergomi needs its factor scheme and a forward variance a step");
            const double p[3] = {rb.xi0, rb.eta, rb.rho};
            std::copy(p, p + 3, d.theta.begin() + l.th_rough);
        }
        if (l.th_grid >= 0)
            d.theta.insert(d.theta.end(), m.grid.begin(), m.grid.end());
        if (l.th_table >= 0) // Heston-Hull-White (#751)
        {
            d.theta[static_cast<std::size_t>(l.th_rates)] = m.hhw.rho_vr;
            d.theta[static_cast<std::size_t>(l.th_rates + 1)] = m.hhw.beta_svr;
            d.theta.insert(d.theta.end(), m.hhw.tables.begin(), m.hhw.tables.end());
        }
        if (l.chol_col0 >= 0)
        {
            // One grid per asset (#644): where each starts, as the frames read it.
            if (m.n_grids() != n || m.chol.size() != static_cast<std::size_t>(n * n))
                throw InvalidInput("script IR: local vol on several underlyings needs one grid per asset and the "
                                   "correlation factor");
            int k0 = 0, t0 = 0, v0 = l.th_grid;
            for (int a = 0; a < n; ++a)
            {
                const int nK = m.nK_of(a), nT = m.nT_of(a);
                d.grid_table.insert(d.grid_table.end(), {k0, nK, t0, nT, v0});
                k0 += nK, t0 += nT, v0 += nK * nT;
            }
            if (static_cast<std::size_t>(k0) != m.K.size() || static_cast<std::size_t>(t0) != m.T_grid.size() ||
                static_cast<std::size_t>(v0) != d.theta.size())
                throw InvalidInput("script IR: the assets' grids do not add up to the model's");
        }

        const std::size_t n_steps = m.t.size(), cols = static_cast<std::size_t>(l.step_cols);
        d.step_rows.assign(n_steps * cols, 0.0);
        std::vector<Time> event_time(script.n_events(), 0.0);
        std::vector<std::size_t> event_grid(script.n_events(), 0); // rough Bergomi: the grid date an event is read at
        Time t_prev = 0.0;
        std::size_t drawn = 0;
        for (std::size_t s = 0; s < n_steps; ++s)
        {
            const Time ts = m.t[s], dt = ts - t_prev;
            double *row = d.step_rows.data() + s * cols;
            if (l.kind == DeviceModel::Kind::BlackScholes && !l.risk)
            {
                for (int a = 0; a < n; ++a)
                {
                    const std::size_t i = s * static_cast<std::size_t>(n) + static_cast<std::size_t>(a);
                    row[a] = i < m.drift.size() ? m.drift[i] : 0.0;
                    row[n + a] = i < m.vol_sqrt_dt.size() ? m.vol_sqrt_dt[i] : 0.0;
                }
            }
            else if (l.kind == DeviceModel::Kind::LocalVol || l.kind == DeviceModel::Kind::SLV)
            {
                row[0] = ts, row[1] = dt, row[2] = std::sqrt(dt);
                if (l.kind == DeviceModel::Kind::SLV)
                {
                    row[3] = dt * dt / 6.0; // as mc::slv_corrected_leverage computes it
                    // step_block's invariant terms: the value as the CPU model
                    // computes it, its derivative in the parameter, the
                    // parameter's value
                    const double kappa = m.heston.kappa, rho = m.heston.rho;
                    row[4] = std::exp(-kappa * dt), row[5] = -dt * row[4], row[6] = kappa;
                    // At |rho| = 1 the derivative is infinite: the largest
                    // double keeps the value 0 (0 x inf would be NaN) and
                    // gives the rho risk the CPU tape's overflow.
                    row[7] = std::sqrt(1.0 - rho * rho), row[9] = rho;
                    row[8] = row[7] > 0.0 ? -rho / row[7] : -rho * std::numeric_limits<double>::max();
                }
                if (l.chol_col0 >= 0)
                    std::copy(m.chol.begin(), m.chol.end(), row + l.chol_col0);
            }
            else if (l.kind == DeviceModel::Kind::HestonHullWhite)
            {
                const auto kCols = static_cast<std::size_t>(DeviceModel::HhwStep::kCols);
                if (m.hhw.steps.size() != n_steps * kCols)
                    throw InvalidInput("script IR: Heston-Hull-White needs each step's coefficients");
                std::copy_n(m.hhw.steps.data() + s * kCols, kCols, row);
            }
            else if (l.kind == DeviceModel::Kind::RoughBergomi)
            {
                const DeviceModel::Roughness &rb = m.roughness;
                if (m.draws[s])
                {
                    row[0] = rb.dt, row[1] = std::sqrt(rb.dt), row[2] = 0.5 * rb.dt;
                    row[3] = rb.xi.at(drawn), row[4] = rb.scheme.variance.at(drawn);
                    row[5] = std::sqrt(std::max(1.0 - rb.rho * rb.rho, 0.0)), row[7] = rb.rho;
                    row[6] = row[5] > 0.0 ? -rb.rho / row[5] : -rb.rho * std::numeric_limits<double>::max(); // as SLV's
                    double *at = row + l.rough_scheme_col0;
                    *at++ = rb.scheme.near0, *at++ = rb.scheme.near1;
                    for (const std::vector<Real> *v : {&rb.scheme.decay, &rb.scheme.gain0, &rb.scheme.gain1})
                        at = std::copy(v->begin(), v->end(), at);
                    ++drawn;
                }
            }
            else
                row[0] = dt, row[1] = std::sqrt(dt);
            if (l.half)
            {
                if (m.half_share.size() != n_steps)
                    throw InvalidInput("script IR: a conditioned coarse path needs each step's fine share");
                row[l.half_col] = m.half_share[s];
            }
            if (l.milstein) // Milstein on a step that reaches no date
                row[l.mil_col] = m.event[s] < 0 ? 1.0 : 0.0;
            if (l.carry_col >= 0) // the curve's carry rate over the step (WP 32 F4)
            {
                if (m.step_carry.size() != n_steps)
                    throw InvalidInput("script IR: a model on a forward curve needs each step's carry");
                row[l.carry_col] = m.step_carry[s];
            }
            t_prev = ts;
            if (m.event[s] >= 0)
                event_time[static_cast<std::size_t>(m.event[s])] = ts, event_grid[static_cast<std::size_t>(m.event[s])] = drawn;
        }
        if (l.n_surv > 0)
        {
            // Each step's levels are those of the date it leads to: the
            // first date at or after it. A slot that date does not use
            // gets a harmless level of 1, above.
            int next = -1;
            for (std::size_t s = n_steps; s-- > 0;)
            {
                if (m.event[s] >= 0)
                    next = m.event[s];
                double *row = d.step_rows.data() + s * cols + l.surv_col0;
                std::vector<std::size_t> slots;
                const Block *block = nullptr;
                if (next >= 0)
                {
                    block = &script.blocks[static_cast<std::size_t>(script.event_block[static_cast<std::size_t>(next)])];
                    slots = survival_slots(*block);
                }
                for (int j = 0; j < l.n_surv; ++j)
                {
                    const bool used = static_cast<std::size_t>(j) < slots.size();
                    const StepMonitor *q = used ? &block->quantities[slots[static_cast<std::size_t>(j)]] : nullptr;
                    row[2 * j] = used ? q->level : 1.0;
                    row[2 * j + 1] = used ? (q->above ? 1.0 : 0.0) : 1.0;
                }
            }
        }

        if (l.knock_out)
        {
            // The step that reaches a knock-out date: its corridor (the
            // tightest level on each side, mc::knock_out_corridor), the logs
            // of its levels; the other steps' flag is 0, their columns 0.
            for (std::size_t s = 0; s < n_steps; ++s)
            {
                if (m.event[s] < 0)
                    continue;
                const Block &block =
                    script.blocks[static_cast<std::size_t>(script.event_block[static_cast<std::size_t>(m.event[s])])];
                SampleDef def;
                def.monitors = block.quantities;
                const mc::KnockOutCorridor c = mc::knock_out_corridor(def);
                if (!c.active())
                    continue;
                const double lo = c.lo, hi = c.hi;
                double *row = d.step_rows.data() + s * cols + l.ko_col0;
                row[0] = 1.0;
                row[1] = lo > 0.0 ? 1.0 : 0.0;
                row[2] = lo > 0.0 ? std::log(lo) : 0.0;
                row[3] = std::isfinite(hi) ? 1.0 : 0.0;
                row[4] = std::isfinite(hi) ? std::log(hi) : 0.0;
                if (l.ko_ref_var >= 0)
                {
                    row[5] = lo > 0.0 && c.lo_ref >= 0 ? 1.0 : 0.0;
                    row[6] = std::isfinite(hi) && c.hi_ref >= 0 ? 1.0 : 0.0;
                }
            }
        }

        const std::size_t ecols = static_cast<std::size_t>(l.event_cols);
        d.event_rows.assign(script.n_events() * ecols, 0.0);
        for (std::size_t e = 0; e < script.n_events(); ++e)
        {
            double *row = d.event_rows.data() + e * ecols;
            if (l.kind == DeviceModel::Kind::HestonHullWhite) // the CPU model's own (describe_device)
            {
                const std::vector<Real> &df = m.hhw.discounts.at(e), &fwd = m.hhw.forwards.at(e);
                if (df.size() > static_cast<std::size_t>(l.fwd_col0 - 1) ||
                    fwd.size() > ecols - static_cast<std::size_t>(l.fwd_col0))
                    throw InvalidInput("script IR: a date reads more bonds than the script's blocks");
                row[0] = m.hhw.inv_discount.at(e);
                std::copy(df.begin(), df.end(), row + 1);
                std::copy(fwd.begin(), fwd.end(), row + l.fwd_col0);
                continue;
            }
            const Time ts = event_time[e];
            // On a forward curve (WP 32 F4), its factors times the shifts',
            // as the CPU model's ModelCurve::write_rates; a risk program's
            // rows keep the times, and the factors from factor_col0.
            const ForwardCurve *c = l.curve && m.curve ? &*m.curve : nullptr;
            const Real df_t = c ? c->discount(ts) : 1.0;
            if (c && l.risk)
            {
                double *f = row + l.factor_col0;
                f[0] = 1.0 / df_t;
                const std::vector<Time> &dm = discount_mats[e];
                for (std::size_t i = 0; i < dm.size() && 1 + i < static_cast<std::size_t>(l.factor_col0); ++i)
                    f[1 + i] = c->discount(dm[i]) / df_t;
                if (e < script.event_fwd_mats.size())
                    for (std::size_t i = 0; i < script.event_fwd_mats[e].size(); ++i)
                        if (static_cast<std::size_t>(l.fwd_col0) + i < static_cast<std::size_t>(l.factor_col0))
                            f[static_cast<std::size_t>(l.fwd_col0) + i] =
                                std::exp(c->carry(ts, script.event_fwd_mats[e][i]));
                c = nullptr; // the times below, as a flat risk program's
            }
            row[0] = l.risk ? ts : c ? (1.0 / df_t) * std::exp(m.r * ts)
                                     : std::exp(m.r * ts);
            const std::vector<Time> &mats = discount_mats[e];
            for (std::size_t i = 0; i < mats.size() && 1 + i < ecols; ++i)
                row[1 + i] = l.risk ? mats[i] - ts
                             : c    ? (c->discount(mats[i]) / df_t) * std::exp(-m.r * (mats[i] - ts))
                                    : std::exp(-m.r * (mats[i] - ts));
            if (e < script.event_fwd_mats.size())
            {
                const double carry = m.r - (m.n_assets > 1 ? m.divs[0] : m.q);
                const std::vector<Time> &fwds = script.event_fwd_mats[e];
                for (std::size_t i = 0; i < fwds.size(); ++i)
                {
                    const std::size_t col = static_cast<std::size_t>(l.fwd_col0) + i;
                    if (col < ecols)
                        row[col] = l.risk ? fwds[i] - ts
                                   : c    ? std::exp(c->carry(ts, fwds[i])) * std::exp(carry * (fwds[i] - ts))
                                          : std::exp(carry * (fwds[i] - ts));
                }
            }
        }

        if (l.vol_col > 0) // vol()'s date, of a price program
            for (std::size_t e = 0; e < script.n_events(); ++e)
                d.event_rows[e * ecols + static_cast<std::size_t>(l.vol_col)] = event_time[e];

        if (l.rough_vol_col0 >= 0)
            for (std::size_t e = 0; e < script.n_events(); ++e)
            {
                double *row = d.event_rows.data() + e * ecols + l.rough_vol_col0;
                row[0] = m.roughness.xi.at(event_grid[e]), row[1] = m.roughness.scheme.variance.at(event_grid[e]);
            }

        if (l.n_pillars > 0) // the pillar shifts' coefficients (WP 32), the CPU model's CurveCarry terms
            pillar_rows(l, m, script, discount_mats, event_time, d);

        d.baseline.assign(static_cast<std::size_t>(l.n_vars), 0.0);
        for (std::size_t i = 0; i < baseline.size() && i < d.baseline.size(); ++i)
            d.baseline[i] = baseline[i];
        d.terms.push_back(0.0); // never empty: a device pointer to give
        for (std::size_t e = 0; e < script.n_events(); ++e)
        {
            d.term_begin.push_back(static_cast<std::int32_t>(d.terms.size()));
            if (e < script.event_terms.size())
                d.terms.insert(d.terms.end(), script.event_terms[e].begin(), script.event_terms[e].end());
        }
        return d;
    }

    void set_grids(Frame &f, const PathLayout &l, const PathData &data, const DeviceModel &model)
    {
        f.grid_K = model.K.data();
        f.grid_nK = model.nK_of(0);
        f.grid_T = model.T_grid.data();
        f.grid_nT = model.nT_of(0);
        f.grid0 = l.th_grid;
        f.grid_table = data.grid_table.empty() ? nullptr : data.grid_table.data();
    }

    PathScratch::PathScratch(const PathProgram &p)
    {
        std::size_t longest = std::max(p.init.code.size(), p.step.code.size());
        for (const Block &b : p.events)
            longest = std::max(longest, b.code.size());
        state.assign(static_cast<std::size_t>(p.layout.n_slots()), 0.0);
        val.assign(std::max<std::size_t>(longest, 1), 0.0);
    }

    std::vector<std::vector<int>> event_writes(const PathProgram &p)
    {
        std::vector<std::vector<int>> out;
        for (const Block &event : p.events)
        {
            std::vector<int> &slots = out.emplace_back();
            for (const Out &o : event.outs)
                if (o.cls == Op::State && o.index < p.layout.n_state())
                    slots.push_back(o.index);
            std::sort(slots.begin(), slots.end());
            slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
        }
        return out;
    }

    double run_path(const PathProgram &p, const PathData &data, const DeviceModel &model, const Script &script,
                    mc::PathDraws &draws, double sign, PathScratch &scratch)
    {
        const PathLayout &l = p.layout;
        if (l.on_line)
            throw InvalidInput("script IR: a payoff preintegrated on a line has the adjoint's run only");
        double z[mc::ScriptLimits::kAssets] = {};
        Frame f;
        f.state = scratch.state.data();
        f.theta = data.theta.data();
        f.draws = z;
        set_grids(f, l, data, model);
        f.data = data.baseline.data();
        run_block(p.init, f, scratch.val.data());
        int d = 0;
        for (std::size_t s = 0; s < model.t.size(); ++s)
        {
            if (model.draws[s])
            {
                for (int k = 0; k < l.factors; ++k)
                    z[k] = draws.draw(d, k, sign);
                f.data = data.step_rows.data() + s * static_cast<std::size_t>(l.step_cols);
                run_block(p.step, f, scratch.val.data());
                ++d;
            }
            const int e = model.event[s];
            if (e < 0)
                continue;
            f.data = data.event_rows.data() + static_cast<std::size_t>(e) * static_cast<std::size_t>(l.event_cols);
            f.terms = data.terms.data() + data.term_begin[static_cast<std::size_t>(e)];
            run_block(p.events[static_cast<std::size_t>(script.event_block[static_cast<std::size_t>(e)])], f,
                      scratch.val.data());
        }
        return scratch.state[static_cast<std::size_t>(l.pay())];
    }

} // namespace quantModeling::scripting::ir
