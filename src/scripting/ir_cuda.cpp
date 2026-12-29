#include "quantModeling/scripting/cuda_codegen.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <sstream>
#include <vector>

#include "quantModeling/scripting/ir_ad.hpp"

// The IR's CUDA backend (blueprint/wp/27-ir-ad.md §4 and §6, lots L1-L4):
// every block of a path -- the state's start, the model's step, the script's
// events, and their tangents or adjoints -- as a device function on a
// QmFrame, each SSA value a local double. The operations are the IR's, in
// its order, as plain C++ operators: the device compiler may contract a
// product and a sum into an FMA and schedule them freely. They used to go
// through __dadd_rn / __dsub_rn / __dmul_rn, which it never contracts, to
// give the interpreter's bits; since 2026-11-16 the GPU agrees with the CPU
// within a tolerance (issue #361, lot 1).

namespace quantModeling::scripting
{

    namespace
    {
        std::string lit(double x)
        {
            char buf[64];
            if (std::isfinite(x))
                std::snprintf(buf, sizeof buf, "%a", x);
            else
            {
                std::uint64_t bits = 0;
                std::memcpy(&bits, &x, sizeof bits);
                std::snprintf(buf, sizeof buf, "__longlong_as_double(0x%016llxLL)",
                              static_cast<unsigned long long>(bits));
            }
            return buf;
        }

        std::string x(std::int32_t i)
        {
            return "x" + std::to_string(i);
        }
        std::string m(std::int32_t i)
        {
            return "m" + std::to_string(i);
        }

        const char *cmp(ir::Op op)
        {
            switch (op)
            {
                case ir::Op::Eq:
                    return "==";
                case ir::Op::Ne:
                    return "!=";
                case ir::Op::Gt:
                    return ">";
                case ir::Op::Ge:
                    return ">=";
                case ir::Op::Lt:
                    return "<";
                default:
                    return "<=";
            }
        }

        // QmFrame is src/gpu/script_units.cuh's: the two must be laid out the
        // same way.
        constexpr const char *kPrelude = R"(// Generated from a script's IR (quantModeling, scripting/ir_cuda.cpp).
// Plain operators: the compiler may contract them into FMAs.

struct QmFrame
{
    double *st;             // the path's state: the model's, the script's variables, the payoff
    double *dst;            // its tangents, [slot x directions + d]
    double *ast;            // its adjoints
    double *lth;            // the scalar parameters' adjoints, this path's
    double *ath;            // unused: the grid's adjoints go to the path's trail (qm_theta_add)
    long ath_stride;
    const double *z;        // the step's gaussians
    const double *dat;      // the step's or the date's data row
    const double *th;       // the model's parameters
    const double *tm;       // the date's terms
    const double *gK;       // the local-vol grid's strikes and times
    const double *gT;
    int nK, nT, grid0;
    int pil_stride;         // pillar j's adjoint at lpil[j * pil_stride]
    void *cell;             // the adjoint's backward sweep: the grid cell of the step
    void *hint;             // the path's last grid indices, for the lookups (not read here)
    const double *gS;       // the strike nodes' slope coefficients (not read here)
    double *lpil;           // the forward curve's pillars' adjoints, this path's (their count is data)
    const int *gA;          // local vol on several assets: each asset's grid (not read here)
};

extern "C" __device__ double qm_grid_vol(const QmFrame *f, double spot, double t);
extern "C" __device__ double qm_grid_slope(const QmFrame *f, double spot, double t);
extern "C" __device__ void qm_grid_accumulate(const QmFrame *f, double spot, double t, double adjoint);
extern "C" __device__ double qm_grid_curvature(const QmFrame *f, double spot, double t);
extern "C" __device__ void qm_grid_slope_accumulate(const QmFrame *f, double spot, double t, double adjoint);
extern "C" __device__ void qm_grid_and_slope_accumulate(const QmFrame *f, double spot, double t, double adjoint);
extern "C" __device__ double qm_grid_vol_of(const QmFrame *f, int asset, double spot, double t);
extern "C" __device__ double qm_grid_slope_of(const QmFrame *f, int asset, double spot, double t);
extern "C" __device__ void qm_grid_accumulate_of(const QmFrame *f, int asset, double spot, double t, double adjoint);
extern "C" __device__ double qm_grid_leverage(const QmFrame *f, double spot, double t);
extern "C" __device__ double qm_grid_leverage_slope(const QmFrame *f, double spot, double t);
extern "C" __device__ void qm_grid_leverage_accumulate(const QmFrame *f, double spot, double t, double adjoint);
extern "C" __device__ void qm_grid_leverage_slope_accumulate(const QmFrame *f, double spot, double t, double adjoint);
extern "C" __device__ void qm_theta_add(const QmFrame *f, int index, double adjoint);

static __device__ __forceinline__ double qm_clamp01(double v)
{
    if (v <= 0.0)
        return 0.0;
    if (v >= 1.0)
        return 1.0;
    return v;
}
static __device__ __forceinline__ double qm_tent(double x, double eps)
{
    return qm_clamp01(1.0 - fabs(x) / eps);
}
static __device__ __forceinline__ double qm_up(double x, double eps, double two_eps)
{
    return qm_clamp01((x + eps) / two_eps);
}

)";

        struct Emit
        {
            int K = 0;             ///< tangent directions
            int local_thetas = 0;  ///< parameters below this accumulate in f->lth ...
            int pillar0 = 1 << 30; ///< ... those from this one (the curve's pillars) in f->lpil
        };

        std::string slot(const Emit &e, std::int32_t index, std::int32_t tag)
        {
            const int d = ir::direction_of(tag);
            if (ir::is_adjoint(tag))
            {
                if (d >= 0)
                    throw InvalidInput("script IR: second-order blocks have no CUDA backend yet");
                return "f->ast[" + std::to_string(index) + "]";
            }
            if (d < 0)
                return "f->st[" + std::to_string(index) + "]";
            return "f->dst[" + std::to_string(index * e.K + d) + "]";
        }

        /// One path-level block's statements.
        void block_body(std::ostringstream &o, const ir::Block &b, const Emit &e, const char *indent)
        {
            using ir::Op;
            const auto n = static_cast<std::int32_t>(b.code.size());
            // Every value up front, at 0: a phi and a reversed region read
            // values a block defined, and a Select may name one that did not
            // run.
            int declared = 0;
            for (std::int32_t k = 0; k < n; ++k)
                if (ir::defines_value(b.code[static_cast<std::size_t>(k)].op))
                {
                    o << (declared == 0 ? std::string(indent) + "double "
                                        : (declared % 8 == 0 ? ",\n" + std::string(indent) + "    " : ", "))
                      << x(k) << " = 0.0";
                    ++declared;
                }
            if (declared > 0)
                o << ";\n";
            std::string pad = indent;
            // A block that holds a slope's adjoint (a Milstein step's
            // backward sweep, #725) writes it with the vol's: its GridAccum
            // calls the fused accumulation, every other block the plain one.
            const bool slope_adjoint = std::any_of(b.code.begin(), b.code.end(), [](const ir::Inst &i)
                                                   { return i.op == Op::GridSlopeAccum; });
            if (slope_adjoint)
            {
                // The held adjoint is written by the vol's accumulation that
                // follows it: check that one does, on the same cell.
                std::int32_t held = -1;
                for (std::int32_t k = 0; k < n; ++k)
                {
                    const ir::Inst &in = b.code[static_cast<std::size_t>(k)];
                    if (in.op == Op::GridSlopeAccum)
                        held = k;
                    else if (in.op == Op::GridAccum && held >= 0)
                    {
                        const ir::Inst &h = b.code[static_cast<std::size_t>(held)];
                        if (h.b != in.b || h.c != in.c)
                            throw InvalidInput("script IR: a slope's adjoint on another cell than its vol's");
                        held = -1;
                    }
                }
                if (held >= 0)
                    throw InvalidInput("script IR: a slope's adjoint with no vol accumulation after it");
            }
            for (std::int32_t k = 0; k < n; ++k)
            {
                const ir::Inst &in = b.code[static_cast<std::size_t>(k)];
                const unsigned operands = ir::value_operands(in.op);
                const std::string a = (operands & 1u) && in.a >= 0 ? x(in.a) : "",
                                  c = (operands & 2u) && in.b >= 0 ? x(in.b) : "";
                if (in.op == Op::Else || in.op == Op::EndIf || in.op == Op::FuzzyElse || in.op == Op::FuzzyEnd)
                    pad.resize(pad.size() - 4);
                o << pad;
                switch (in.op)
                {
                    case Op::Const:
                        o << x(k) << " = " << lit(in.x) << ";";
                        break;
                    case Op::Param:
                        o << x(k) << " = f->tm[" << in.a << "];";
                        break;
                    case Op::State:
                        o << x(k) << " = " << slot(e, in.a, in.c) << ";";
                        break;
                    case Op::Draw:
                        o << x(k) << " = f->z[" << in.a << "];";
                        break;
                    case Op::Data:
                        o << x(k) << " = f->dat[" << in.a << "];";
                        break;
                    case Op::Theta:
                        o << x(k) << " = f->th[" << in.a << "];";
                        break;
                    case Op::VarIn:
                    case Op::PayIn:
                    case Op::Spot:
                    case Op::Df:
                    case Op::Fwd:
                    case Op::Vol:
                    case Op::Surv:
                    case Op::Num:
                        throw InvalidInput("script IR: a script-level block reached the CUDA backend unbound");
                    case Op::Add:
                        o << x(k) << " = " << a << " + " << c << ";";
                        break;
                    case Op::Sub:
                        o << x(k) << " = " << a << " - " << c << ";";
                        break;
                    case Op::Mul:
                        o << x(k) << " = " << a << " * " << c << ";";
                        break;
                    case Op::Div:
                        o << x(k) << " = " << a << " / " << c << ";";
                        break;
                    case Op::Pow:
                        o << x(k) << " = pow(" << a << ", " << c << ");";
                        break;
                    case Op::Neg:
                        o << x(k) << " = -" << a << ";";
                        break;
                    case Op::Min:
                        o << x(k) << " = (" << c << " < " << a << ") ? " << c << " : " << a << ";";
                        break;
                    case Op::Max:
                        o << x(k) << " = (" << a << " < " << c << ") ? " << c << " : " << a << ";";
                        break;
                    case Op::Log:
                        o << x(k) << " = log(" << a << ");";
                        break;
                    case Op::Exp:
                        o << x(k) << " = exp(" << a << ");";
                        break;
                    case Op::Sqrt:
                        o << x(k) << " = sqrt(" << a << ");";
                        break;
                    case Op::Abs:
                        o << x(k) << " = fabs(" << a << ");";
                        break;
                    case Op::Ncdf: // the host's formula (ir.hpp), not CUDA's normcdf
                        o << x(k) << " = 0.5 * erfc(-" << a << " * 0.70710678118654752440);";
                        break;
                    case Op::Floor:
                        o << x(k) << " = floor(" << a << ");";
                        break;
                    case Op::Hold:
                        o << x(k) << " = " << a << ";";
                        break;
                    case Op::ThetaAt:
                        o << x(k) << " = f->th[" << static_cast<long>(in.x) << " + static_cast<long>(" << a << ")];";
                        break;
                    case Op::InvNcdf: // as the device's draws: libdevice's inverse (utils/inverse_normal.hpp)
                        o << x(k) << " = normcdfinv(" << a << ");";
                        break;
                    case Op::Smooth:
                        o << "if (" << c << " <= 0.0) " << x(k) << " = " << a << " > 0.0 ? 1.0 : 0.0; else " << x(k)
                          << " = qm_clamp01((" << a << " + " << c << ") / (" << c << " + " << c << "));";
                        break;
                    case Op::Eq:
                    case Op::Ne:
                    case Op::Gt:
                    case Op::Ge:
                    case Op::Lt:
                    case Op::Le:
                        o << x(k) << " = (" << a << " " << cmp(in.op) << " " << c << ") ? 1.0 : 0.0;";
                        break;
                    case Op::And:
                        o << x(k) << " = (" << a << " != 0.0) && (" << c << " != 0.0) ? 1.0 : 0.0;";
                        break;
                    case Op::Or:
                        o << x(k) << " = (" << a << " != 0.0) || (" << c << " != 0.0) ? 1.0 : 0.0;";
                        break;
                    case Op::Not:
                        o << x(k) << " = (" << a << " != 0.0) ? 0.0 : 1.0;";
                        break;
                    case Op::Select:
                        o << x(k) << " = (" << a << " != 0.0) ? " << c << " : " << x(in.c) << ";";
                        break;
                    case Op::Up:
                        o << x(k) << " = qm_up(" << a << ", " << c << ", 2.0 * " << c << ");";
                        break;
                    case Op::Tent:
                        o << x(k) << " = qm_tent(" << a << ", " << c << ");";
                        break;
                    // Asset 0's grid is the frame's own; another asset's
                    // (local vol on several, #644) the _of lookups'.
                    case Op::GridVol:
                        if (in.x == 0.0)
                            o << x(k) << " = qm_grid_vol(f, " << a << ", " << c << ");";
                        else
                            o << x(k) << " = qm_grid_vol_of(f, " << static_cast<int>(in.x) << ", " << a << ", " << c
                              << ");";
                        break;
                    case Op::GridSlope:
                        if (in.x == 0.0)
                            o << x(k) << " = qm_grid_slope(f, " << a << ", " << c << ");";
                        else
                            o << x(k) << " = qm_grid_slope_of(f, " << static_cast<int>(in.x) << ", " << a << ", " << c
                              << ");";
                        break;
                    case Op::GridAccum:
                        if (in.x == 0.0)
                            o << (slope_adjoint ? "qm_grid_and_slope_accumulate(f, " : "qm_grid_accumulate(f, ") << c
                              << ", " << x(in.c) << ", " << a << ");";
                        else
                            o << "qm_grid_accumulate_of(f, " << static_cast<int>(in.x) << ", " << c << ", " << x(in.c)
                              << ", " << a << ");";
                        break;
                    case Op::GridCurv: // a Milstein step's (#725): local vol on one asset
                        if (in.x != 0.0)
                            throw InvalidInput("script IR: Milstein before the dates is local vol's on one asset");
                        o << x(k) << " = qm_grid_curvature(f, " << a << ", " << c << ");";
                        break;
                    case Op::GridSlopeAccum: // held, written by the vol's GridAccum (above)
                        if (in.x != 0.0)
                            throw InvalidInput("script IR: Milstein before the dates is local vol's on one asset");
                        o << "qm_grid_slope_accumulate(f, " << c << ", " << x(in.c) << ", " << a << ");";
                        break;
                    case Op::GridThird:
                    case Op::GridAccumDir:
                    case Op::GridSlopeAccumDir:
                    case Op::GridCurvAccumDir:
                        throw InvalidInput("script IR: the second order through the local-vol grid runs on the "
                                           "host only (no device code)");
                    case Op::GridLev:
                        o << x(k) << " = qm_grid_leverage(f, " << a << ", " << c << ");";
                        break;
                    case Op::GridLevSlope:
                        o << x(k) << " = qm_grid_leverage_slope(f, " << a << ", " << c << ");";
                        break;
                    case Op::GridLevAccum:
                        o << "qm_grid_leverage_accumulate(f, " << c << ", " << x(in.c) << ", " << a << ");";
                        break;
                    case Op::GridLevSlopeAccum:
                        o << "qm_grid_leverage_slope_accumulate(f, " << c << ", " << x(in.c) << ", " << a << ");";
                        break;
                    case Op::CurveShift: // a pillar shift, at zero (WP 32)
                        o << x(k) << " = 0.0;";
                        break;
                    case Op::CurveAccum: // coefficient x adjoint into the pillar's scalar parameter
                    {
                        const int base = static_cast<int>(in.x);
                        if (base != e.pillar0 || base >= e.local_thetas)
                            throw InvalidInput("script IR: the forward curve's pillars are the adjoint's scalar "
                                               "parameters");
                        // Their own array (#361): an index known only at run
                        // time puts the whole array in memory, and f->lth, the
                        // model's parameters, stays in registers. Strided by
                        // the launch's rows in global memory (#560), so that
                        // their count is data: one kernel whatever the curve.
                        // (A local array of a fixed bound, 128, instead cost
                        // the adjoints 3 to 28 %, one V100, 2026-12-13.)
                        o << "if (" << c << " >= 0.0) f->lpil[static_cast<int>(" << c << ") * f->pil_stride] += "
                          << x(in.c) << " * " << a << ";";
                        break;
                    }

                    case Op::If:
                        o << "if (" << a << " != 0.0)\n"
                          << pad << "{";
                        pad += "    ";
                        break;
                    case Op::Else:
                        o << "}\n"
                          << pad << "else\n"
                          << pad << "{";
                        pad += "    ";
                        break;
                    case Op::EndIf:
                        o << "}";
                        break;
                    case Op::Phi:
                        o << x(k) << " = (" << x(b.code[static_cast<std::size_t>(in.c)].a) << " != 0.0) ? " << a
                          << " : " << c << ";";
                        break;

                    case Op::FuzzyIf: // 0: then only, 1: else only, 2: both, blended
                        o << "const int " << m(k) << " = " << a << " <= 0.0 ? 1 : (" << a << " >= 1.0 ? 0 : 2);\n"
                          << pad << "if (" << m(k) << " != 1)\n"
                          << pad << "{";
                        pad += "    ";
                        break;
                    case Op::FuzzyElse:
                        o << "}\n"
                          << pad << "if (" << m(in.a) << " != 0)\n"
                          << pad << "{";
                        pad += "    ";
                        break;
                    case Op::FuzzyEnd:
                        o << "}";
                        break;
                    case Op::FuzzyPhi:
                    {
                        const std::string d = x(b.code[static_cast<std::size_t>(in.c)].a);
                        o << x(k) << " = " << m(in.c) << " == 0 ? " << a << " : (" << m(in.c) << " == 1 ? " << c
                          << " : " << d << " * " << a << " + (1.0 - " << d << ") * " << c << ");";
                        break;
                    }
                    case Op::FuzzyPhiPay:
                    {
                        const ir::Inst &fi = b.code[static_cast<std::size_t>(in.c)];
                        const std::string d = x(fi.a), p0 = x(fi.b);
                        o << x(k) << " = " << m(in.c) << " == 0 ? " << a << " : (" << m(in.c) << " == 1 ? " << c
                          << " : " << p0 << " + " << d << " * (" << a << " - " << p0 << ") + (1.0 - " << d
                          << ") * (" << c << " - " << p0 << "));";
                        break;
                    }
                }
                o << "\n";
            }
            for (const ir::Out &out : b.outs)
            {
                o << indent;
                if (out.cls == Op::State)
                    o << slot(e, out.index, out.tag) << (out.add ? " += " : " = ") << x(out.value) << ";\n";
                else if (out.cls == Op::Theta && out.index < e.local_thetas) // a scalar parameter's adjoint
                {
                    if (out.index < e.pillar0)
                        o << "f->lth[" << out.index << "] += " << x(out.value) << ";\n";
                    else
                        o << "f->lpil[" << out.index - e.pillar0 << " * f->pil_stride] += " << x(out.value) << ";\n";
                }
                else if (out.cls == Op::Theta)
                    o << "qm_theta_add(f, " << out.index << ", " << x(out.value) << ");\n";
                else
                    throw InvalidInput("script IR: a script-level block reached the CUDA backend unbound");
            }
        }

        /// The (parameter, adjoint) pairs one run of `b` can add to the
        /// adjoint's sparse trail (CudaSource::grid_writes_*).
        int grid_writes(const ir::Block &b, int local_thetas)
        {
            int n = 0;
            for (const ir::Inst &in : b.code)
                n += in.op == ir::Op::GridAccum
                         ? 8
                         : (in.op == ir::Op::GridLevAccum ? 2 : 0);
            for (const ir::Out &out : b.outs)
                n += out.cls == ir::Op::Theta && out.index >= local_thetas ? 1 : 0;
            return n;
        }

        void function(std::ostringstream &o, const char *name, const ir::Block &b, const Emit &e)
        {
            o << "extern \"C\" __device__ void " << name << "(const QmFrame *__restrict__ f)\n{\n";
            block_body(o, b, e, "    ");
            o << "}\n\n";
        }

        /// One `case` per distinct block: which block a date runs is data,
        /// so the source does not depend on the number of dates.
        void events(std::ostringstream &o, const char *name, const std::vector<ir::Block> &blocks, const Emit &e)
        {
            o << "extern \"C\" __device__ void " << name << "(int kind, const QmFrame *__restrict__ f)\n{\n"
              << "    switch (kind)\n    {\n";
            for (std::size_t g = 0; g < blocks.size(); ++g)
            {
                o << "    case " << g << ":\n    {\n";
                block_body(o, blocks[g], e, "        ");
                o << "        return;\n    }\n";
            }
            o << "    default:\n        return;\n    }\n}\n\n";
        }

        void constant(std::ostringstream &o, const char *name, int value)
        {
            o << "extern \"C\" __device__ int " << name << "() { return " << value << "; }\n";
        }
    } // namespace

    CudaSource cuda_path_source(const ir::Script &script, int model_kind, int n_assets, PathKernel kernel, bool qe,
                                bool half, bool milstein, bool curve, int pillars)
    {
        CudaSource out;
        if (script.empty())
        {
            out.why = "the script is not compiled";
            return out;
        }
        const auto kind = static_cast<DeviceModel::Kind>(model_kind);
        out.why = ir::path_program_unsupported(script, kind, n_assets);
        if (!out.why.empty())
            return out;

        if (kernel == PathKernel::Vibrato &&
            (n_assets != 1 || (kind != DeviceModel::Kind::BlackScholes && kind != DeviceModel::Kind::LocalVol)))
        {
            out.why = "Vibrato covers one underlying under Black-Scholes or local vol";
            return out;
        }
        if (half && (kind != DeviceModel::Kind::LocalVol || n_assets != 1 || kernel == PathKernel::Vibrato))
        {
            out.why = "the coarse path's conditioning on the fine one runs under local vol, without Vibrato";
            return out;
        }
        if (milstein && (kind != DeviceModel::Kind::LocalVol || n_assets != 1))
        {
            out.why = "Milstein before the dates is local vol's, on one underlying";
            return out;
        }
        if (curve && kind == DeviceModel::Kind::LocalVol && n_assets != 1)
        {
            out.why = "local vol on several underlyings steps on a flat rate";
            return out;
        }
        const ir::PathProgram primal =
            ir::path_program(script, kind, n_assets, kernel != PathKernel::Price, kernel == PathKernel::Vibrato,
                             kernel == PathKernel::Price && qe, half, milstein, curve,
                             kernel == PathKernel::Adjoint ? pillars : 0);
        const ir::PathLayout &l = primal.layout;
        std::ostringstream src;
        src << kPrelude;
        src << "// The path's shape (ir::PathLayout).\n";
        constant(src, "qm_n_state", l.n_state());
        constant(src, "qm_n_model", l.n_model);
        constant(src, "qm_pay_slot", l.pay());
        constant(src, "qm_factors", l.factors);
        constant(src, "qm_step_cols", l.step_cols);
        constant(src, "qm_event_cols", l.event_cols);
        // The adjoint's: the model's scalar parameters alone. The forward
        // curve's pillars follow them, their adjoints kept apart (f->lpil,
        // #361), and their count is the request's data (PathUnit::n_pillars),
        // not a constant of the source: a kernel serves every curve (#560).
        constant(src, "qm_n_risks", kernel == PathKernel::Adjoint ? l.n_risks - l.n_pillars : l.n_risks);
        // The bridge survivals' running products: state a step both reads
        // and overwrites, which the adjoint checkpoints with the model's.
        constant(src, "qm_surv0", l.surv0());
        constant(src, "qm_n_surv", l.n_surv);
        // Multilevel's conditioned coarse path (PathLayout::half): the step
        // row's column of the fine sub-step's share, -1 without -- the
        // driver then draws one gaussian a step, as always.
        constant(src, "qm_half_col", l.half ? l.half_col : -1);
        // A preintegrated payoff on a line (SLV, #747): the steps run several
        // times on the same draws, and a pass's end overwrites the model's
        // state too.
        constant(src, "qm_passes", l.on_line ? 1 : 0);
        // ... and a date saves only the slots its block writes.
        src << "extern \"C\" __device__ int qm_event_saves(int kind, int slot)\n{\n    switch (kind)\n    {\n";
        if (l.on_line)
        {
            const std::vector<std::vector<int>> writes = ir::event_writes(primal);
            for (std::size_t k = 0; k < writes.size(); ++k)
            {
                src << "    case " << k << ":\n        return ";
                for (std::size_t i = 0; i < writes[k].size(); ++i)
                    src << (i ? " || " : "") << "slot == " << writes[k][i];
                src << (writes[k].empty() ? "0" : "") << ";\n";
            }
        }
        src << "    default:\n        return 1;\n    }\n}\n";
        const int ns = l.n_slots();
        src << "\n";
        Emit e;
        switch (kernel)
        {
            case PathKernel::Price:
                function(src, "qm_init", primal.init, e);
                function(src, "qm_step", primal.step, e);
                events(src, "qm_event", primal.events, e);
                src << "extern \"C\" __device__ double qm_drive(const void *unit, void *draws, double sign, double "
                       "*controls, double *st);\n"
                    << "extern \"C\" __device__ double qm_path(const void *unit, void *draws, double sign, double "
                       "*controls)\n{\n    double st["
                    << ns << "];\n    return qm_drive(unit, draws, sign, controls, st);\n}\n";
                break;
            case PathKernel::Tangent:
            case PathKernel::Vibrato:
            {
                std::vector<std::int32_t> dirs(static_cast<std::size_t>(l.n_risks));
                std::iota(dirs.begin(), dirs.end(), 0);
                const ir::PathProgram tan = ir::tangent(primal, dirs);
                e.K = l.n_risks;
                // the tangent kernel's Vibrato driver reads it (-1 without the slots)
                constant(src, "qm_last0", l.last_step ? l.last0() : -1);
                function(src, "qm_init", tan.init, e);
                function(src, "qm_step", tan.step, e);
                events(src, "qm_event", tan.events, e);
                if (kernel == PathKernel::Tangent)
                    src << "extern \"C\" __device__ void qm_drive(const void *unit, void *draws, double *out, double "
                           "*st, double *dst);\n"
                        << "extern \"C\" __device__ void qm_path(const void *unit, void *draws, double *out)\n{\n"
                        << "    double st[" << ns << "];\n    double dst[" << ns * e.K << "];\n"
                        << "    qm_drive(unit, draws, out, st, dst);\n}\n";
                else
                    src << "extern \"C\" __device__ void qm_drive_vibrato(const void *unit, void *draws, double "
                           "*out, double *st, double *dst, double *st0, double *dst0);\n"
                        << "extern \"C\" __device__ void qm_path(const void *unit, void *draws, double *out)\n{\n"
                        << "    double st[" << ns << "], st0[" << ns << "];\n    double dst[" << ns * e.K
                        << "], dst0[" << ns * e.K << "];\n"
                        << "    qm_drive_vibrato(unit, draws, out, st, dst, st0, dst0);\n}\n";
                break;
            }
            case PathKernel::Adjoint:
            {
                const ir::PathProgram adj = ir::adjoint(primal);
                e.local_thetas = l.n_risks;
                e.pillar0 = l.n_risks - l.n_pillars;
                function(src, "qm_init", primal.init, e);
                function(src, "qm_step", primal.step, e);
                events(src, "qm_event", primal.events, e);
                function(src, "qm_init_adjoint", adj.init, e);
                function(src, "qm_step_adjoint", adj.step, e);
                events(src, "qm_event_adjoint", adj.events, e);
                out.grid_writes_init = grid_writes(adj.init, l.n_risks);
                out.grid_writes_step = grid_writes(adj.step, l.n_risks);
                for (const ir::Block &b : adj.events)
                    out.grid_writes_event = std::max(out.grid_writes_event, grid_writes(b, l.n_risks));
                // The pillars' adjoints are the unit's rows (qm_drive), not
                // an array of the curve's count: the source does not depend
                // on the day's curve (#560).
                src << "extern \"C\" __device__ double qm_drive(const void *unit, void *draws, double *st, double "
                       "*ast, double *lth);\n"
                    << "extern \"C\" __device__ double qm_path(const void *unit, void *draws)\n{\n"
                    << "    double st[" << ns << "];\n    double ast[" << ns << "];\n    double lth["
                    << std::max(1, e.pillar0) << "];\n"
                    << "    return qm_drive(unit, draws, st, ast, lth);\n}\n";
                break;
            }
        }
        out.source = src.str();
        return out;
    }

    std::string cuda_spec_source(const CudaKernelSpec &spec)
    {
        std::ostringstream o;
        auto fn = [&](const char *name, int value)
        { o << "extern \"C\" __device__ int " << name << "() { return " << value << "; }\n"; };
        o << "\n// The request this kernel serves (CudaKernelSpec).\n";
        fn("qm_spec_kind", spec.model_kind);
        fn("qm_spec_n_assets", spec.n_assets);
        fn("qm_spec_sobol", spec.sobol ? 1 : 0);
        fn("qm_spec_stratified", spec.stratified ? 1 : 0);
        fn("qm_spec_importance", spec.importance ? 1 : 0);
        fn("qm_spec_antithetic", spec.antithetic ? 1 : 0);
        fn("qm_spec_controls", spec.controls);
        return o.str();
    }

} // namespace quantModeling::scripting
