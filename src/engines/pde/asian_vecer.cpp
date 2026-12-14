#include "quantModeling/engines/pde/asian_vecer.hpp"

#include "quantModeling/engines/pde/core/scheme.hpp"
#include "quantModeling/engines/pde/core/time_stepping.hpp"
#include "quantModeling/engines/pde/core/tridiagonal.hpp"
#include "quantModeling/instruments/base.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>

namespace quantModeling
{
    namespace
    {
        using pde::Tridiagonal;

        /// Q(t) of the contract (asian_vecer.hpp), as a function of t.
        struct Weights
        {
            Real r, q, T;
            std::vector<Time> fixings; // empty: continuous

            Real operator()(Time t) const
            {
                if (fixings.empty())
                {
                    // e^{-rT} / T int_t^T e^{(r - q) s} ds, without cancellation
                    // as r - q -> 0: e^{-rT + a t} (T - t) / T exprel(a (T - t)).
                    const Real a = r - q;
                    const Real len = T - t;
                    if (len <= 0.0)
                        return 0.0;
                    const Real x = a * len;
                    const Real exprel = std::abs(x) < 1e-8 ? 1.0 + 0.5 * x : std::expm1(x) / x;
                    return std::exp(-r * T + a * t) * (len / T) * exprel;
                }
                const Real w = 1.0 / static_cast<Real>(fixings.size());
                Real s = 0.0;
                for (Time ti : fixings)
                    if (ti > t)
                        s += w * std::exp(-r * (T - ti) - q * ti);
                return s;
            }

            /// dQ(t)/dr and dQ(t)/dq, for the adjoint (issue #568).
            void derivatives(Time t, Real &dr, Real &dq) const
            {
                dr = dq = 0.0;
                if (fixings.empty())
                {
                    // Q = e^{-rT} / T int_t^T e^{a s} ds, a = r - q; with s = T - v,
                    // int (s - T) e^{a s} ds = -e^{aT} E1 and int s e^{a s} ds =
                    // e^{aT} (T E0 - E1), E0 = int_0^L e^{-a v} dv = L exprel(-a L),
                    // E1 = int_0^L v e^{-a v} dv = L^2 phi(-a L).
                    const Real a = r - q;
                    const Real len = T - t;
                    if (len <= 0.0)
                        return;
                    const Real x = -a * len;
                    const Real exprel = std::abs(x) < 1e-8 ? 1.0 + 0.5 * x : std::expm1(x) / x;
                    // phi(x) = int_0^1 u e^{x u} du = (e^x (x - 1) + 1) / x^2.
                    const Real phi = std::abs(x) < 1e-2
                                         ? 0.5 + x * (1.0 / 3.0 + x * (1.0 / 8.0 + x * (1.0 / 30.0 + x * (1.0 / 144.0 + x / 840.0))))
                                         : (std::exp(x) * (x - 1.0) + 1.0) / (x * x);
                    const Real E0 = len * exprel, E1 = len * len * phi;
                    const Real scale = std::exp(-r * T + a * T) / T;
                    dr = -scale * E1;
                    dq = -scale * (T * E0 - E1);
                    return;
                }
                const Real w = 1.0 / static_cast<Real>(fixings.size());
                for (Time ti : fixings)
                    if (ti > t)
                    {
                        const Real e = w * std::exp(-r * (T - ti) - q * ti);
                        dr -= (T - ti) * e;
                        dq -= ti * e;
                    }
            }
        };

        /**
         * How the problem is cut, frozen across the bumps of the greeks so
         * that the bumped prices differ smoothly: the grid's ends, its sinh
         * width, its cell counts per piece between anchors, and the time
         * steps of each interval between knots.
         */
        struct Layout
        {
            Real lo = 0.0, hi = 0.0, alpha = 0.0;
            bool spot_anchor = true;        // Z0 a node besides the kink at 0
            std::vector<std::size_t> cells; // per piece, coarser grid
            std::vector<std::size_t> steps; // per time interval, coarser grid
        };

        /// J(x) = sum_c alpha asinh((x - c) / alpha), whose equal steps give
        /// the nodes: their density is J'(x).
        struct Map
        {
            std::vector<Real> centers;
            Real alpha;

            Real J(Real x) const
            {
                Real s = 0.0;
                for (Real c : centers)
                    s += alpha * std::asinh((x - c) / alpha);
                return s;
            }
            Real dJ(Real x) const
            {
                Real s = 0.0;
                for (Real c : centers)
                {
                    const Real u = (x - c) / alpha;
                    s += 1.0 / std::sqrt(1.0 + u * u);
                }
                return s;
            }
            /// The x in [a, b] with J(x) = target (J increasing): Newton,
            /// kept inside a shrinking bracket.
            Real inverse(Real target, Real a, Real b) const
            {
                Real x = 0.5 * (a + b);
                for (int it = 0; it < 200; ++it)
                {
                    const Real f = J(x) - target;
                    if (f > 0.0)
                        b = x;
                    else
                        a = x;
                    Real next = x - f / dJ(x);
                    if (!(next > a && next < b))
                        next = 0.5 * (a + b);
                    if (std::abs(next - x) <= 1e-15 * (std::abs(x) + alpha))
                        return next;
                    x = next;
                }
                return x;
            }
        };

        /// The nodes: pieces between lo, the anchors and hi, each cut in
        /// `refine * cells[k]` equal steps of J. refine = 2 inserts the
        /// J-midpoints of the coarser grid, so both grids share one map and
        /// Richardson extrapolation applies.
        std::vector<Real> make_nodes(const Layout &L, const std::vector<Real> &anchors,
                                     const std::vector<Real> &centers, std::size_t refine, std::size_t &spot_node,
                                     Real spot)
        {
            Map map{centers, L.alpha};
            std::vector<Real> cuts{L.lo};
            cuts.insert(cuts.end(), anchors.begin(), anchors.end());
            cuts.push_back(L.hi);
            std::vector<Real> x{L.lo};
            for (std::size_t k = 0; k + 1 < cuts.size(); ++k)
            {
                const std::size_t n = refine * L.cells[k];
                const Real a = cuts[k], b = cuts[k + 1];
                const Real Ja = map.J(a), Jb = map.J(b);
                for (std::size_t j = 1; j < n; ++j)
                    x.push_back(map.inverse(Ja + (Jb - Ja) * static_cast<Real>(j) / static_cast<Real>(n), a, b));
                x.push_back(b);
                if (b == spot)
                    spot_node = x.size() - 1;
            }
            return x;
        }

        /// L u = 1/2 sigma^2 (Q - z)^2 u_zz, three points on the nodes; both
        /// ends keep their value (u is linear there).
        class VecerOperator final : public pde::IOperatorProvider
        {
          public:
            VecerOperator(const std::vector<Real> &z, Real sigma, Real T, const Weights &Q, bool constant_Q,
                          Real Q_constant)
                : z_(z), half_var_(0.5 * sigma * sigma), T_(T), Q_(Q), constant_(constant_Q), Qc_(Q_constant), L_(z.size())
            {
            }

            const Tridiagonal &at(Time tau) override
            {
                const Real Qt = constant_ ? Qc_ : Q_(T_ - tau);
                if (built_ && Qt == last_Q_)
                    return L_;
                const std::size_t n = z_.size();
                for (std::size_t i = 1; i + 1 < n; ++i)
                {
                    const Real h0 = z_[i] - z_[i - 1], h1 = z_[i + 1] - z_[i];
                    const Real d = Qt - z_[i];
                    const Real a = half_var_ * d * d * 2.0 / (h0 + h1);
                    L_.lower[i] = a / h0;
                    L_.upper[i] = a / h1;
                    L_.diag[i] = -(L_.lower[i] + L_.upper[i]);
                }
                L_.diag[0] = L_.upper[0] = 0.0;
                L_.diag[n - 1] = L_.lower[n - 1] = 0.0;
                built_ = true;
                last_Q_ = Qt;
                return L_;
            }

            /// The adjoint's inputs: dz/dZ0 on the nodes, and dQ/dr, dQ/dq
            /// of the constant Q.
            void set_adjoint(const std::vector<Real> *dz, Real dQr, Real dQq)
            {
                dz_ = dz;
                dQr_ = dQr;
                dQq_ = dQq;
            }

            /// L's entries are kappa d^2 s / h0 (lower) and kappa d^2 s / h1
            /// (upper), kappa = sigma^2 / 2, d = Q - z_i, s = 2 / (h0 + h1),
            /// the diagonal minus their sum: L_bar goes to kappa, to Q (so r
            /// and q) and to the nodes (so Z0, which they move with).
            void adjoint(Time tau, const Tridiagonal &L_bar) override
            {
                // The map from L_bar is linear, its coefficients fixed while Q
                // is: the uses of one Q add up and are converted once (once
                // per interval for a discrete average).
                const std::size_t n = z_.size();
                if (acc_.size() != n)
                    acc_ = Tridiagonal(n);
                if (pending_ && !constant_ && tau != acc_tau_)
                    flush();
                for (std::size_t i = 0; i < n; ++i)
                {
                    acc_.lower[i] += L_bar.lower[i];
                    acc_.diag[i] += L_bar.diag[i];
                    acc_.upper[i] += L_bar.upper[i];
                }
                acc_tau_ = tau;
                pending_ = true;
            }

            void flush()
            {
                if (!pending_)
                    return;
                pending_ = false;
                convert(acc_tau_, acc_);
                std::fill(acc_.lower.begin(), acc_.lower.end(), 0.0);
                std::fill(acc_.diag.begin(), acc_.diag.end(), 0.0);
                std::fill(acc_.upper.begin(), acc_.upper.end(), 0.0);
            }

          private:
            void convert(Time tau, const Tridiagonal &L_bar)
            {
                const Real Qt = constant_ ? Qc_ : Q_(T_ - tau);
                Real dQr = dQr_, dQq = dQq_;
                if (!constant_)
                    Q_.derivatives(T_ - tau, dQr, dQq);
                const Real kappa = half_var_;
                const std::vector<Real> &dz = *dz_;
                Real Q_bar = 0.0;
                for (std::size_t i = 1; i + 1 < z_.size(); ++i)
                {
                    const Real h0 = z_[i] - z_[i - 1], h1 = z_[i + 1] - z_[i];
                    const Real sc = 2.0 / (h0 + h1);
                    const Real d = Qt - z_[i];
                    const Real l = L_bar.lower[i] - L_bar.diag[i], u = L_bar.upper[i] - L_bar.diag[i];
                    kappa_bar += d * d * sc * (l / h0 + u / h1);
                    Q_bar += 2.0 * d * kappa * sc * (l / h0 + u / h1);
                    // The nodes' motion with Z0.
                    const Real dd = -dz[i], dh0 = dz[i] - dz[i - 1], dh1 = dz[i + 1] - dz[i];
                    const Real ds = -0.5 * sc * sc * (dh0 + dh1);
                    const Real dlo = kappa * (2.0 * d * dd * sc / h0 + d * d * ds / h0 - d * d * sc * dh0 / (h0 * h0));
                    const Real dup = kappa * (2.0 * d * dd * sc / h1 + d * d * ds / h1 - d * d * sc * dh1 / (h1 * h1));
                    z0_bar += l * dlo + u * dup;
                }
                r_bar += Q_bar * dQr;
                q_bar += Q_bar * dQq;
            }

          public:
            /// Accumulated by adjoint() and flush(): dV/dkappa, dV/dr and
            /// dV/dq through Q, dV/dZ0 through the nodes.
            Real kappa_bar = 0.0, r_bar = 0.0, q_bar = 0.0, z0_bar = 0.0;

          private:
            Tridiagonal acc_;
            Time acc_tau_ = 0.0;
            bool pending_ = false;
            const std::vector<Real> &z_;
            Real half_var_, T_;
            const Weights &Q_;
            bool constant_;
            Real Qc_;
            Tridiagonal L_;
            bool built_ = false;
            Real last_Q_ = 0.0;
            const std::vector<Real> *dz_ = nullptr;
            Real dQr_ = 0.0, dQq_ = 0.0;
        };

        struct NodeValue
        {
            Real u = 0.0, uz = 0.0, uzz = 0.0;
            /// du/dsigma, du/dr, du/dq on the frozen layout, by adjoint.
            Real u_sigma = 0.0, u_r = 0.0, u_q = 0.0;
        };

        struct Problem
        {
            VecerAsianTerms terms;
            std::vector<Time> knots; // 0, the fixings in (0, T), T
            Weights Q;
            Real Z0 = 0.0, Q0 = 0.0;
            Real known = 0.0; // the average's part already fixed (fixings at t = 0), per unit of spot
        };

        Problem make_problem(const VecerAsianTerms &t)
        {
            Problem p;
            p.terms = t;
            std::sort(p.terms.fixings.begin(), p.terms.fixings.end());
            p.Q = Weights{t.rate, t.dividend, t.maturity, p.terms.fixings};
            p.knots.push_back(0.0);
            for (Time ti : p.terms.fixings)
                if (ti > 0.0 && ti < t.maturity && ti > p.knots.back())
                    p.knots.push_back(ti);
            p.knots.push_back(t.maturity);
            p.Q0 = p.Q(0.0);
            const Real w = p.terms.fixings.empty() ? 0.0 : 1.0 / static_cast<Real>(p.terms.fixings.size());
            for (Time ti : p.terms.fixings)
                if (ti <= 0.0)
                    p.known += w;
            // A fixing at 0 is the spot: it lowers the strike the rest must
            // beat by w S0, and Z0 = Q0 - e^{-rT} (K - known S0) / S0.
            p.Z0 = p.Q0 - std::exp(-t.rate * t.maturity) * (t.strike / t.spot - p.known);
            return p;
        }

        /// Z0 and the payoff's kink at 0 are nodes, and the nodes gather
        /// around both. On a kink that falls between nodes the error is not
        /// smooth in the step and Richardson extrapolation loses an order of
        /// magnitude (measured: 1.7e-8 relative with a cell-averaged payoff,
        /// 2e-9 with the kink on a node).
        std::vector<Real> anchors_of(const Problem &p, const Layout &L)
        {
            if (!L.spot_anchor)
                return {0.0};
            return p.Z0 < 0.0 ? std::vector<Real>{p.Z0, 0.0} : std::vector<Real>{0.0, p.Z0};
        }
        std::vector<Real> centers_of(const Problem &p)
        {
            return {p.Z0, 0.0};
        }

        Layout make_layout(const Problem &p, const VecerAsianSettings &s)
        {
            const auto &t = p.terms;
            const Real sd = t.vol * std::sqrt(t.maturity);
            const Real low_anchor = std::min(p.Z0, 0.0);
            const Real reach = p.Q0 - low_anchor; // > 0: Q0 > Z0 and Q0 > 0
            Layout L;
            L.hi = p.Q0 + 0.05 * reach; // above Q(t) u is linear: any end is exact
            L.lo = p.Q0 - reach * std::exp(s.domain_stddevs * sd);
            L.alpha = s.concentration * std::max(sd, 1e-3) * (p.Q0 - p.Z0);
            // Cells per piece in proportion to its J-length, so that the steps
            // of J are about equal across the anchors. When the gap between
            // the kink and Z0 rounds to no cell, only the kink is a node and
            // u(Z0) is interpolated: a kink between nodes sits at a different
            // fraction of a cell on the two grids, and Richardson
            // extrapolation then fails (7e-7 relative measured, against 2e-9).
            const auto allocate = [&](const std::vector<Real> &anchors)
            {
                Map map{centers_of(p), L.alpha};
                std::vector<Real> cuts{L.lo};
                cuts.insert(cuts.end(), anchors.begin(), anchors.end());
                cuts.push_back(L.hi);
                const Real total = map.J(L.hi) - map.J(L.lo);
                std::vector<std::size_t> cells;
                for (std::size_t k = 0; k + 1 < cuts.size(); ++k)
                {
                    const Real share = (map.J(cuts[k + 1]) - map.J(cuts[k])) / total;
                    cells.push_back(static_cast<std::size_t>(std::lround(share * static_cast<Real>(s.space_intervals))));
                }
                return cells;
            };
            L.spot_anchor = true;
            L.cells = allocate(anchors_of(p, L));
            if (L.cells[1] == 0)
            {
                L.spot_anchor = false;
                L.cells = allocate(anchors_of(p, L));
            }
            for (std::size_t &c : L.cells)
                c = std::max<std::size_t>(c, 1);
            for (std::size_t k = 0; k + 1 < p.knots.size(); ++k)
            {
                const Real len = p.knots[k + 1] - p.knots[k];
                L.steps.push_back(std::max(s.min_steps_per_interval,
                                           static_cast<std::size_t>(std::ceil(len * s.steps_per_year))));
            }
            return L;
        }

        /// dz_i/dZ0 of make_nodes's nodes: Z0 is a center of the map (and an
        /// anchor when spot_anchor), each node solves J(z) = (1 - f) J(a) +
        /// f J(b) on its piece [a, b], differentiated implicitly.
        std::vector<Real> node_tangents(const Problem &p, const Layout &L, std::size_t refine,
                                        const std::vector<Real> &z)
        {
            const std::vector<Real> anchors = anchors_of(p, L);
            Map map{centers_of(p), L.alpha};
            const Real Z0 = p.Z0;
            // dJ/dZ0 at x: the center Z0's term, alpha asinh((x - Z0) / alpha).
            const auto Jc = [&](Real x)
            {
                const Real v = (x - Z0) / L.alpha;
                return -1.0 / std::sqrt(1.0 + v * v);
            };
            std::vector<Real> cuts{L.lo};
            std::vector<Real> moves{0.0};
            for (Real c : anchors)
            {
                cuts.push_back(c);
                moves.push_back(L.spot_anchor && c == Z0 ? 1.0 : 0.0);
            }
            cuts.push_back(L.hi);
            moves.push_back(0.0);
            std::vector<Real> dz(z.size(), 0.0);
            std::size_t idx = 0;
            for (std::size_t k = 0; k + 1 < cuts.size(); ++k)
            {
                const std::size_t n = refine * L.cells[k];
                const Real a = cuts[k], b = cuts[k + 1];
                const Real Ja = map.dJ(a) * moves[k] + Jc(a), Jb = map.dJ(b) * moves[k + 1] + Jc(b);
                for (std::size_t j = 1; j < n; ++j)
                {
                    ++idx;
                    const Real f = static_cast<Real>(j) / static_cast<Real>(n);
                    dz[idx] = ((1.0 - f) * Ja + f * Jb - Jc(z[idx])) / map.dJ(z[idx]);
                }
                ++idx;
                dz[idx] = moves[k + 1];
            }
            return dz;
        }

        /// u, u_z, u_zz at (0, Z0) on the grid refined `refine` times, and
        /// with `adjoint` their price's derivatives in sigma, r and q on the
        /// frozen layout from one backward sweep (issue #568): through the
        /// operator (sigma, and r and q through Q), and through Z0, which
        /// moves the nodes, the payoff on them and the point read.
        NodeValue solve(const Problem &p, const Layout &L, std::size_t refine, bool adjoint = false)
        {
            const auto &t = p.terms;
            std::size_t k0 = 0;
            const std::vector<Real> z = make_nodes(L, anchors_of(p, L), centers_of(p), refine, k0, p.Z0);
            // The payoff on the nodes: its kink is one of them.
            std::vector<Real> u(z.size());
            for (std::size_t i = 0; i < z.size(); ++i)
                u[i] = t.is_call ? std::max(z[i], 0.0) : std::max(-z[i], 0.0);

            pde::MarchSettings march;
            march.scheme = PdeScheme::CrankNicolsonRannacher;
            const bool continuous = t.fixings.empty();
            const std::size_t intervals = p.knots.size() - 1;
            std::vector<std::unique_ptr<VecerOperator>> ops(adjoint ? intervals : 0);
            std::vector<pde::MarchTape> tapes(adjoint ? intervals : 0);
            // Backwards in calendar time: tau = T - t from 0 at maturity.
            for (std::size_t k = p.knots.size() - 1; k > 0; --k)
            {
                const Time t0 = p.knots[k - 1], t1 = p.knots[k];
                // Between two knots Q is constant when the average is discrete.
                auto op = std::make_unique<VecerOperator>(z, t.vol, t.maturity, p.Q, !continuous,
                                                          continuous ? 0.0 : p.Q(0.5 * (t0 + t1)));
                pde::march(u, t.maturity - t1, t.maturity - t0, refine * L.steps[k - 1], march, *op,
                           /*smooth_start=*/k == p.knots.size() - 1, nullptr, adjoint ? &tapes[k - 1] : nullptr);
                if (adjoint)
                    ops[k - 1] = std::move(op);
            }

            NodeValue v;
            std::vector<Real> u_bar(adjoint ? z.size() : 0, 0.0);
            Real z0_bar = 0.0;
            if (L.spot_anchor)
            {
                const Real h0 = z[k0] - z[k0 - 1], h1 = z[k0 + 1] - z[k0];
                v.u = u[k0];
                v.uz = (h0 * h0 * u[k0 + 1] - h1 * h1 * u[k0 - 1] + (h1 * h1 - h0 * h0) * u[k0]) /
                       (h0 * h1 * (h0 + h1));
                v.uzz = 2.0 * ((u[k0 + 1] - u[k0]) / h1 - (u[k0] - u[k0 - 1]) / h0) / (h0 + h1);
                if (!adjoint)
                    return v;
                u_bar[k0] = 1.0;
            }
            std::vector<Real> dz;
            if (adjoint)
                dz = node_tangents(p, L, refine, z);
            if (!L.spot_anchor)
            {
                // Z0 within half a cell of the kink's node: cubic Lagrange on the
                // four nodes around it (u is smooth at t = 0).
                const std::size_t j = static_cast<std::size_t>(std::upper_bound(z.begin(), z.end(), p.Z0) - z.begin());
                const std::size_t i0 = std::min(std::max<std::size_t>(j, 2) - 2, z.size() - 4);
                const Real x = p.Z0;
                for (std::size_t a = i0; a < i0 + 4; ++a)
                {
                    // l_a(x) = prod_{b != a} (x - z_b) / (z_a - z_b), and its two derivatives.
                    Real den = 1.0, l = 1.0, d1 = 0.0, d2 = 0.0;
                    for (std::size_t b = i0; b < i0 + 4; ++b)
                        if (b != a)
                            den *= z[a] - z[b];
                    for (std::size_t b = i0; b < i0 + 4; ++b)
                    {
                        if (b == a)
                            continue;
                        // product rule over the three factors (x - z_b)
                        d2 = d2 * (x - z[b]) + 2.0 * d1;
                        d1 = d1 * (x - z[b]) + l;
                        l *= x - z[b];
                    }
                    v.u += u[a] * l / den;
                    v.uz += u[a] * d1 / den;
                    v.uzz += u[a] * d2 / den;
                    if (!adjoint)
                        continue;
                    u_bar[a] = l / den;
                    // The point read and the nodes move with Z0: d l_a = (dN D - N dD) / D^2.
                    Real dN = 0.0, dD = 0.0;
                    for (std::size_t b = i0; b < i0 + 4; ++b)
                    {
                        if (b == a)
                            continue;
                        Real pn = 1.0, pd = 1.0;
                        for (std::size_t c = i0; c < i0 + 4; ++c)
                            if (c != a && c != b)
                            {
                                pn *= x - z[c];
                                pd *= z[a] - z[c];
                            }
                        dN += (1.0 - dz[b]) * pn;
                        dD += (dz[a] - dz[b]) * pd;
                    }
                    z0_bar += u[a] * (dN * den - l * dD) / (den * den);
                }
                if (!adjoint)
                    return v;
            }

            // The backward sweep, interval by interval from today.
            Real kappa_bar = 0.0, r_bar = 0.0, q_bar = 0.0;
            for (std::size_t k = 1; k < p.knots.size(); ++k)
            {
                const Time t0 = p.knots[k - 1], t1 = p.knots[k];
                VecerOperator &op = *ops[k - 1];
                Real dQr = 0.0, dQq = 0.0;
                if (!continuous)
                    p.Q.derivatives(0.5 * (t0 + t1), dQr, dQq);
                op.set_adjoint(&dz, dQr, dQq);
                pde::march_adjoint(u_bar, t.maturity - t1, t.maturity - t0, refine * L.steps[k - 1], march, op,
                                   k == p.knots.size() - 1, nullptr, tapes[k - 1]);
                op.flush();
                tapes[k - 1].states.clear();
                kappa_bar += op.kappa_bar;
                r_bar += op.r_bar;
                q_bar += op.q_bar;
                z0_bar += op.z0_bar;
            }
            // The payoff max(+-z, 0) on the moving nodes.
            for (std::size_t i = 0; i < z.size(); ++i)
                z0_bar += u_bar[i] * dz[i] * (t.is_call ? (z[i] < 0.0 ? 0.0 : 1.0) : (-z[i] < 0.0 ? 0.0 : -1.0));

            // Z0 = Q0 - e^{-rT} (K / S - known).
            Real dQ0r = 0.0, dQ0q = 0.0;
            p.Q.derivatives(0.0, dQ0r, dQ0q);
            const Real dZ0r = dQ0r + t.maturity * std::exp(-t.rate * t.maturity) * (t.strike / t.spot - p.known);
            v.u_sigma = kappa_bar * t.vol;
            v.u_r = r_bar + z0_bar * dZ0r;
            v.u_q = q_bar + z0_bar * dQ0q;
            return v;
        }

        NodeValue extrapolated(const Problem &p, const Layout &L, const VecerAsianSettings &s, bool adjoint = false)
        {
            const NodeValue fine = solve(p, L, 2, adjoint);
            if (!s.richardson)
                return fine;
            const NodeValue coarse = solve(p, L, 1, adjoint);
            const auto r = [](Real f, Real c)
            { return (4.0 * f - c) / 3.0; };
            NodeValue v;
            v.u = r(fine.u, coarse.u);
            v.uz = r(fine.uz, coarse.uz);
            v.uzz = r(fine.uzz, coarse.uzz);
            v.u_sigma = r(fine.u_sigma, coarse.u_sigma);
            v.u_r = r(fine.u_r, coarse.u_r);
            v.u_q = r(fine.u_q, coarse.u_q);
            return v;
        }

        void validate(const VecerAsianTerms &t)
        {
            if (!(t.spot > 0.0) || !(t.strike > 0.0) || !(t.vol > 0.0) || !(t.maturity > 0.0))
                throw InvalidInput("price_arithmetic_asian_vecer: needs positive spot, strike, vol and maturity");
            if (!std::isfinite(t.rate) || !std::isfinite(t.dividend))
                throw InvalidInput("price_arithmetic_asian_vecer: rate and dividend must be finite");
            for (Time ti : t.fixings)
                if (!(ti >= 0.0) || ti > t.maturity * (1.0 + 1e-12))
                    throw InvalidInput("price_arithmetic_asian_vecer: fixings must lie in [0, maturity]");
        }

        /// Z0 >= Q0: the fixings already made beat the strike, A - K > 0
        /// whatever happens, so u = z (call) or 0 (put), exactly.
        bool certain(const Problem &p)
        {
            return p.Z0 >= p.Q0;
        }

        /// The price on a frozen layout, the anchors moved with Z0.
        Real price_on(const VecerAsianTerms &t, const Layout &L, const VecerAsianSettings &s)
        {
            const Problem p = make_problem(t);
            if (certain(p))
                return t.is_call ? t.spot * p.Z0 : 0.0;
            return t.spot * extrapolated(p, L, s).u;
        }
    } // namespace

    std::vector<Time> even_fixings(Time maturity, int count)
    {
        if (count < 1)
            throw InvalidInput("even_fixings: at least one fixing");
        std::vector<Time> t;
        for (int k = 1; k <= count; ++k)
            t.push_back(k == count ? maturity : maturity * static_cast<Real>(k) / static_cast<Real>(count));
        return t;
    }

    PricingResult price_arithmetic_asian_vecer(const VecerAsianTerms &terms, const VecerAsianSettings &settings,
                                               bool compute_greeks)
    {
        validate(terms);
        const Problem p = make_problem(terms);
        if (certain(p))
        {
            // V = S Z0 = S (Q0 + e^{-rT} known) - e^{-rT} K for a call, a forward.
            PricingResult out;
            const Real S = p.terms.spot, df = std::exp(-terms.rate * terms.maturity);
            out.npv = terms.is_call ? S * p.Z0 : 0.0;
            out.diagnostics = "Arithmetic Asian whose fixings already beat the strike: a forward on the average";
            if (compute_greeks)
            {
                out.greeks.delta = terms.is_call ? p.Q0 + df * p.known : 0.0;
                out.greeks.gamma = 0.0;
                out.greeks.vega = 0.0;
                // dV/dr and -dV/dT of the forward, by the same central
                // differences as the general case.
                const auto value = [&](Real r, Real dT)
                {
                    VecerAsianTerms b = terms;
                    b.rate = r;
                    b.maturity += dT;
                    for (Time &ti : b.fixings)
                        if (ti > 0.0)
                            ti += dT;
                    const Problem q = make_problem(b);
                    return terms.is_call ? b.spot * q.Z0 : 0.0;
                };
                const Real hr = 1e-5, hT = 1e-5 * terms.maturity;
                out.greeks.rho = (value(terms.rate + hr, 0.0) - value(terms.rate - hr, 0.0)) / (2.0 * hr);
                out.greeks.theta = -(value(terms.rate, hT) - value(terms.rate, -hT)) / (2.0 * hT);
            }
            return out;
        }
        const Layout L = make_layout(p, settings);
        const bool adjoint = compute_greeks && !settings.greeks_by_bumping;
        const NodeValue v = extrapolated(p, L, settings, adjoint);

        const auto &t = p.terms;
        const Real S = t.spot;
        const Real c = std::exp(-t.rate * t.maturity) * t.strike; // Z0 = Q0 - c / S
        PricingResult out;
        out.npv = S * v.u;
        out.diagnostics = std::string("Arithmetic Asian ") + (t.is_call ? "call" : "put") +
                          ", Vecer PDE (Black-Scholes, " +
                          (t.fixings.empty() ? std::string("continuous average")
                                             : std::to_string(t.fixings.size()) + " fixings") +
                          ", Richardson on two grids)";
        if (!compute_greeks)
            return out;

        // V = S u(Z0), dZ0/dS = c / S^2.
        out.greeks.delta = v.u + v.uz * c / S;
        out.greeks.gamma = v.uzz * c * c / (S * S * S);

        if (adjoint)
        {
            // Vega, rho and the dividend's rho from the adjoint sweeps of the
            // two grids, extrapolated as the price is (issue #568).
            out.greeks.vega = S * v.u_sigma;
            out.greeks.rho = S * v.u_r;
            // Theta from the PDE itself. With N_t = S_t e^{q t} and
            // Z_t = Q(t) + e^{-r (T - t)} (A_past - K) / N_t, V(t, S) =
            // N_t u(t, Z_t) and u_t = -sigma^2 / 2 (Q - z)^2 u_zz: at t = 0,
            //   V_t = S (q u + u_t + u_z dZ/dt),
            //   dZ/dt = Q'(0) + (r - q) e^{-rT} (known - K / S).
            // The fixings move with the maturity: a discrete average keeps
            // its count, so theta = -dV/dT = V_t (a fixing today stays the
            // spot); a continuous one over [0, T + h] also reweighs by
            // T / (T + h) and lowers the strike that weight beats by K / T:
            //   theta = V / T + (K / T) e^{-rT} u_z + V_t, Q'(0) = -e^{-rT} / T.
            const Real r = t.rate, q = t.dividend, T = t.maturity, df = std::exp(-r * T);
            const Real ut = -0.5 * t.vol * t.vol * (p.Q0 - p.Z0) * (p.Q0 - p.Z0) * v.uzz;
            const bool continuous = t.fixings.empty();
            const Real dQ0 = continuous ? -df / T : 0.0;
            const Real dZ = dQ0 + (r - q) * df * (p.known - t.strike / S);
            const Real Vt = S * (q * v.u + ut + v.uz * dZ);
            out.greeks.theta = continuous ? S * v.u / T + (t.strike / T) * df * v.uz + Vt : Vt;
            if (settings.risk_report)
            {
                RiskReport risks;
                risks.labels = {"vol", "rate", "div"};
                risks.values = {S * v.u_sigma, S * v.u_r, S * v.u_q};
                risks.std_errors = {0.0, 0.0, 0.0};
                out.risks = risks;
            }
            return out;
        }

        // The rest by central differences on the same layout: the adjoint's
        // oracle (VecerAsianSettings::greeks_by_bumping).
        const auto bumped = [&](auto edit)
        {
            VecerAsianTerms b = t;
            edit(b);
            return price_on(b, L, settings);
        };
        const Real hv = 1e-4 * std::max(t.vol, 0.01);
        out.greeks.vega = (bumped([&](VecerAsianTerms &b)
                                  { b.vol += hv; }) -
                           bumped([&](VecerAsianTerms &b)
                                  { b.vol -= hv; })) /
                          (2.0 * hv);
        const Real hr = 1e-5;
        out.greeks.rho = (bumped([&](VecerAsianTerms &b)
                                 { b.rate += hr; }) -
                          bumped([&](VecerAsianTerms &b)
                                 { b.rate -= hr; })) /
                         (2.0 * hr);
        // theta = -dV/dT, the fixings moving with the maturity (the same
        // contract seen h later or earlier).
        const Real hT = 1e-5 * t.maturity;
        const auto shift = [&](Real h)
        {
            return [h](VecerAsianTerms &b)
            {
                b.maturity += h;
                for (Time &ti : b.fixings)
                    if (ti > 0.0)
                        ti += h;
            };
        };
        out.greeks.theta = -(bumped(shift(hT)) - bumped(shift(-hT))) / (2.0 * hT);
        if (settings.risk_report)
        {
            const Real hq = 1e-5;
            const Real div = (bumped([&](VecerAsianTerms &b)
                                     { b.dividend += hq; }) -
                              bumped([&](VecerAsianTerms &b)
                                     { b.dividend -= hq; })) /
                             (2.0 * hq);
            RiskReport risks;
            risks.labels = {"vol", "rate", "div"};
            risks.values = {*out.greeks.vega, *out.greeks.rho, div};
            risks.std_errors = {0.0, 0.0, 0.0};
            out.risks = risks;
        }
        return out;
    }

    void BSArithmeticAsianPdeEngine::visit(const AsianOption &opt)
    {
        if (opt.average_type != AsianAverageType::Arithmetic)
            throw UnsupportedInstrument("BSArithmeticAsianPdeEngine prices arithmetic Asians only");
        if (!opt.payoff || !opt.exercise || opt.exercise->dates().empty())
            throw InvalidInput("BSArithmeticAsianPdeEngine: payoff and exercise date required");
        const auto &m = require_model<ILocalVolModel>("BSArithmeticAsianPdeEngine");
        VecerAsianTerms t;
        t.spot = m.spot0();
        t.rate = m.rate_r();
        t.dividend = m.yield_q();
        t.vol = m.vol_sigma();
        t.maturity = opt.exercise->dates().front();
        t.strike = opt.payoff->strike();
        t.is_call = opt.payoff->type() == OptionType::Call;
        t.fixings = fixings_;
        PricingResult r = price_arithmetic_asian_vecer(t, settings_, compute_greeks_);
        r.npv *= opt.notional;
        for (auto *g : {&r.greeks.delta, &r.greeks.gamma, &r.greeks.vega, &r.greeks.rho, &r.greeks.theta})
            if (*g)
                **g *= opt.notional;
        if (r.risks)
            for (Real &v : r.risks->values)
                v *= opt.notional;
        res_ = r;
    }
} // namespace quantModeling
