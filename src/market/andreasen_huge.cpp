#include "quantModeling/market/andreasen_huge.hpp"

#include "quantModeling/market/calibration/levenberg_marquardt.hpp"
#include "quantModeling/market/dupire_from_svi.hpp"
#include "quantModeling/market/superbucket.hpp"
#include "quantModeling/utils/stats.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace quantModeling
{

    namespace
    {
        using Vec = std::vector<Real>;

        /// The x grid, a node on x = 0 (the payoff's kink).
        struct Lattice
        {
            Real lo = 0.0;
            Real dx = 0.0;
            std::size_t n = 0;
            Vec payoff; ///< (1 - e^x)^+

            Real x(std::size_t j) const { return lo + static_cast<Real>(j) * dx; }
        };

        Lattice make_lattice(const std::vector<std::vector<SVISliceQuote>> &quotes, const Vec &ttms,
                             const AndreasenHugeSettings &st)
        {
            Real sd = 0.0, k_lo = 0.0, k_hi = 0.0;
            for (std::size_t s = 0; s < quotes.size(); ++s)
            {
                Real iv0 = 0.0, nearest = std::numeric_limits<Real>::infinity();
                for (const SVISliceQuote &q : quotes[s])
                {
                    k_lo = std::min(k_lo, q.log_moneyness);
                    k_hi = std::max(k_hi, q.log_moneyness);
                    if (std::fabs(q.log_moneyness) < nearest)
                        nearest = std::fabs(q.log_moneyness), iv0 = q.market_iv;
                }
                sd = std::max(sd, iv0 * std::sqrt(ttms[s]));
            }
            const auto cells = [&](Real width)
            { return static_cast<std::size_t>(std::ceil(width / st.dx)); };
            const std::size_t down = cells(std::max({st.x_down, 5.0 * sd, 0.5 - k_lo}));
            const std::size_t up = cells(std::max({st.x_up, 4.0 * sd, 0.5 + k_hi}));
            Lattice g;
            g.dx = st.dx;
            g.lo = -static_cast<Real>(down) * st.dx;
            g.n = down + up + 1;
            g.payoff.resize(g.n);
            for (std::size_t j = 0; j < g.n; ++j)
                g.payoff[j] = j < down ? -std::expm1(g.x(j)) : 0.0;
            return g;
        }

        /// Weights of a linear reading of the levels at x: flat past the nodes.
        struct Reading
        {
            std::size_t i = 0;
            Real right = 0.0; ///< weight of node i + 1
        };

        Reading read_nodes(const Vec &nodes, Real x) noexcept
        {
            if (nodes.size() < 2 || x <= nodes.front())
                return {0, 0.0};
            if (x >= nodes.back())
                return {nodes.size() - 2, 1.0};
            const auto up = static_cast<std::size_t>(std::upper_bound(nodes.begin(), nodes.end(), x) - nodes.begin());
            return {up - 1, (x - nodes[up - 1]) / (nodes[up] - nodes[up - 1])};
        }

        Real level_at(const Vec &nodes, const Vec &levels, Real x) noexcept
        {
            const Reading r = read_nodes(nodes, x);
            return r.right == 0.0 ? levels[r.i] : (1.0 - r.right) * levels[r.i] + r.right * levels[r.i + 1];
        }

        /// One time step: (I - z G) c' = c + z_old G c, G c = c_xx - c_x,
        /// z = a theta^2 (implicit) and z_old = z (Crank-Nicolson) or 0.
        struct Step
        {
            Real a;
            bool explicit_half;
        };

        std::vector<Step> plan(Real dt, bool from_payoff, const AndreasenHugeSettings &st)
        {
            std::vector<Step> out;
            if (!from_payoff)
            {
                const Real h = dt / static_cast<Real>(st.next_steps);
                out.assign(st.next_steps, Step{0.25 * h, true});
                return out;
            }
            // Graded in t^2 off the payoff; the first four in two implicit
            // halves each, which damp the kink (Rannacher 1984).
            const Real n = static_cast<Real>(st.first_steps);
            for (std::size_t i = 0; i < st.first_steps; ++i)
            {
                const Real u = static_cast<Real>(i) / n, v = static_cast<Real>(i + 1) / n, h = (v * v - u * u) * dt;
                if (i < 4)
                    out.insert(out.end(), 2, Step{0.25 * h, false});
                else
                    out.push_back(Step{0.25 * h, true});
            }
            return out;
        }

        /// The forward equation over one interval, and its adjoint.
        class March
        {
          public:
            March(const Lattice &g, Vec nodes, Real dt, bool from_payoff, const AndreasenHugeSettings &st)
                : g_(g), nodes_(std::move(nodes)), plan_(plan(dt, from_payoff, st)), down_(1.0 / (g.dx * g.dx) + 0.5 / g.dx), up_(1.0 / (g.dx * g.dx) - 0.5 / g.dx), mid_(-2.0 / (g.dx * g.dx))
            {
                reading_.reserve(g.n);
                for (std::size_t j = 0; j < g.n; ++j)
                    reading_.push_back(read_nodes(nodes_, g.x(j)));
            }

            const Vec &nodes() const { return nodes_; }

            /// c at the end of the interval; with `path`, every state before a step.
            Vec run(const Vec &levels, Vec c, std::vector<Vec> *path = nullptr) const
            {
                const Vec var = variance(levels);
                Vec rhs(g_.n), cp(g_.n), inv(g_.n);
                Real a = -1.0;
                for (const Step &s : plan_)
                {
                    if (path)
                        path->push_back(c);
                    if (s.a != a)
                        factorise(var, a = s.a, cp, inv);
                    rhs = c;
                    if (s.explicit_half)
                        for (std::size_t j = 1; j + 1 < g_.n; ++j)
                            rhs[j] += a * var[j] * gen(c, j);
                    // forward sweep of the tridiagonal solve, then back
                    for (std::size_t j = 1; j + 1 < g_.n; ++j)
                        rhs[j] = (rhs[j] + a * var[j] * down_ * rhs[j - 1]) * inv[j];
                    c.back() = rhs.back();
                    for (std::size_t j = g_.n - 1; j-- > 1;)
                        c[j] = rhs[j] - cp[j] * c[j + 1];
                }
                return c;
            }

            /// d(c at the end) / d(level i), the starting state held: the
            /// run differentiated step by step, on the run's states.
            Vec tangent(const Vec &levels, std::size_t i, const std::vector<Vec> &path, const Vec &end) const
            {
                const Vec var = variance(levels);
                Vec dvar(g_.n), cp(g_.n), inv(g_.n), rhs(g_.n), d(g_.n, 0.0);
                for (std::size_t j = 0; j < g_.n; ++j)
                {
                    const Reading r = reading_[j];
                    const Real weight = r.i == i ? 1.0 - r.right : (r.i + 1 == i ? r.right : 0.0);
                    dvar[j] = 2.0 * std::sqrt(var[j]) * weight;
                }
                Real a = -1.0;
                for (std::size_t s = 0; s < plan_.size(); ++s)
                {
                    if (plan_[s].a != a)
                        factorise(var, a = plan_[s].a, cp, inv);
                    const Vec &before = path[s];
                    const Vec &after = s + 1 < path.size() ? path[s + 1] : end;
                    rhs = d;
                    for (std::size_t j = 1; j + 1 < g_.n; ++j)
                    {
                        rhs[j] += a * dvar[j] * gen(after, j);
                        if (plan_[s].explicit_half)
                            rhs[j] += a * (dvar[j] * gen(before, j) + var[j] * gen(d, j));
                    }
                    for (std::size_t j = 1; j + 1 < g_.n; ++j)
                        rhs[j] = (rhs[j] + a * var[j] * down_ * rhs[j - 1]) * inv[j];
                    for (std::size_t j = g_.n - 1; j-- > 1;)
                        d[j] = rhs[j] - cp[j] * d[j + 1];
                }
                return d;
            }

            /// Backwards: from dV/dc at the end (`bar`, replaced by dV/dc at
            /// the start) to dV/d(level), added to `levels_bar`. `path` and
            /// `end` are the run's.
            void adjoint(const Vec &levels, const std::vector<Vec> &path, const Vec &end, Vec &bar, Vec &levels_bar) const
            {
                const Vec var = variance(levels);
                Vec cp(g_.n), inv(g_.n), y(g_.n), var_bar(g_.n, 0.0);
                Real a = -1.0;
                for (std::size_t s = plan_.size(); s-- > 0;)
                {
                    if (plan_[s].a != a)
                        factorise(var, a = plan_[s].a, cp, inv);
                    const Vec &before = path[s];
                    const Vec &after = s + 1 < path.size() ? path[s + 1] : end;
                    // y = (I - z G)^-T bar, from the same factors: the solve is
                    // U^-1 L^-1, so its transpose runs up the upper factor first.
                    y = bar;
                    for (std::size_t j = 2; j < g_.n; ++j)
                        y[j] -= cp[j - 1] * y[j - 1];
                    for (std::size_t j = g_.n - 1; j-- > 1;)
                    {
                        const Real next = j + 2 < g_.n ? a * var[j + 1] * down_ * y[j + 1] : 0.0;
                        y[j] = (y[j] + next) * inv[j];
                    }
                    // the ends hold the payoff's value, whatever comes before
                    y.front() = y.back() = 0.0;
                    bar = y;
                    for (std::size_t j = 1; j + 1 < g_.n; ++j)
                    {
                        var_bar[j] += a * y[j] * gen(after, j);
                        if (!plan_[s].explicit_half)
                            continue;
                        var_bar[j] += a * y[j] * gen(before, j);
                        const Real z = a * var[j] * y[j];
                        bar[j - 1] += z * down_;
                        bar[j] += z * mid_;
                        bar[j + 1] += z * up_;
                    }
                }
                for (std::size_t j = 1; j + 1 < g_.n; ++j)
                {
                    const Reading r = reading_[j];
                    const Real v = 2.0 * std::sqrt(var[j]) * var_bar[j];
                    levels_bar[r.i] += (1.0 - r.right) * v;
                    if (r.right > 0.0)
                        levels_bar[r.i + 1] += r.right * v;
                }
            }

          private:
            Vec variance(const Vec &levels) const
            {
                Vec var(g_.n);
                for (std::size_t j = 0; j < g_.n; ++j)
                {
                    const Reading r = reading_[j];
                    const Real v = r.right == 0.0 ? levels[r.i] : (1.0 - r.right) * levels[r.i] + r.right * levels[r.i + 1];
                    var[j] = v * v;
                }
                return var;
            }
            Real gen(const Vec &c, std::size_t j) const { return down_ * c[j - 1] + mid_ * c[j] + up_ * c[j + 1]; }
            /// Thomas factors of I - a var G, the two end rows the identity.
            void factorise(const Vec &var, Real a, Vec &cp, Vec &inv) const
            {
                cp.front() = 0.0, inv.front() = 1.0;
                for (std::size_t j = 1; j + 1 < g_.n; ++j)
                {
                    const Real z = a * var[j];
                    inv[j] = 1.0 / (1.0 - z * mid_ + z * down_ * cp[j - 1]);
                    cp[j] = -z * up_ * inv[j];
                }
                cp.back() = 0.0, inv.back() = 1.0;
            }

            const Lattice &g_;
            Vec nodes_;
            std::vector<Step> plan_;
            Real down_, up_, mid_;
            std::vector<Reading> reading_;
        };

        /// A quote's vega, in units of the forward, below which it no longer
        /// weighs more: a vol point is then worth less than 1e-7 of the
        /// forward, under any tick, and the solve's own rounding divided by
        /// the vega would show in the residual.
        constexpr Real kVegaFloor = 1e-5;

        /// What a slice's fit reads of one quote.
        struct Target
        {
            std::size_t j = 0;         ///< first of the four lattice nodes around k
            std::array<Real, 4> w{};   ///< cubic Lagrange weights
            Real price = 0.0;          ///< Black, forward 1
            Real scale = 0.0;          ///< 100 sqrt(weight share) / vega: vol points
            Real residual_d_iv0 = 0.0; ///< d(residual)/d(iv) = this + residual x log_scale_d_iv
            Real log_scale_d_iv = 0.0;
            Real root_weight = 0.0;
        };

        std::vector<Target> targets_of(const std::vector<SVISliceQuote> &quotes, Real T, const Lattice &g)
        {
            Real total = 0.0;
            for (const SVISliceQuote &q : quotes)
                total += q.weight;
            if (!(total > 0.0))
                throw InvalidInput("calibrate_andreasen_huge: the quotes of an expiry carry no weight");
            std::vector<Target> out;
            for (const SVISliceQuote &q : quotes)
            {
                if (!(q.market_iv > 0.0))
                    throw InvalidInput("calibrate_andreasen_huge: a quoted implied vol is not positive");
                Target t;
                const Real k = q.log_moneyness, u = (k - g.lo) / g.dx;
                t.j = std::clamp<std::size_t>(static_cast<std::size_t>(std::max(u, Real(1.0))) - 1, 0, g.n - 4);
                const Real s = u - static_cast<Real>(t.j);
                t.w = {-(s - 1.0) * (s - 2.0) * (s - 3.0) / 6.0, s * (s - 2.0) * (s - 3.0) / 2.0,
                       -s * (s - 1.0) * (s - 3.0) / 2.0, s * (s - 1.0) * (s - 2.0) / 6.0};
                const Real sd = q.market_iv * std::sqrt(T), d1 = -k / sd + 0.5 * sd, d2 = d1 - sd;
                t.price = norm_cdf(d1) - std::exp(k) * norm_cdf(d2);
                const Real vega = norm_pdf(d1) * std::sqrt(T), floor = kVegaFloor;
                t.root_weight = std::sqrt(q.weight / total);
                t.scale = 100.0 * t.root_weight / std::max(vega, floor);
                t.residual_d_iv0 = -t.scale * vega;
                t.log_scale_d_iv = vega > floor ? -d1 * d2 / q.market_iv : 0.0;
                out.push_back(t);
            }
            return out;
        }

        Real read_price(const Target &t, const Vec &c)
        {
            return t.w[0] * c[t.j] + t.w[1] * c[t.j + 1] + t.w[2] * c[t.j + 2] + t.w[3] * c[t.j + 3];
        }

        Vec exp_of(const Vec &p)
        {
            Vec v(p.size());
            std::transform(p.begin(), p.end(), v.begin(), [](Real x)
                           { return std::exp(x); });
            return v;
        }

        /// Quantiles of the quoted strikes, one node per five quotes.
        Vec nodes_of(const std::vector<SVISliceQuote> &quotes, std::size_t max_nodes)
        {
            Vec k;
            for (const SVISliceQuote &q : quotes)
                k.push_back(q.log_moneyness);
            std::sort(k.begin(), k.end());
            const std::size_t n = std::min(max_nodes, std::max<std::size_t>(3, k.size() / 5));
            Vec nodes;
            for (std::size_t i = 0; i < n; ++i)
            {
                const Real u = static_cast<Real>(i) * static_cast<Real>(k.size() - 1) / static_cast<Real>(n - 1);
                const std::size_t j = std::min(static_cast<std::size_t>(u), k.size() - 2);
                const Real x = k[j] + (u - static_cast<Real>(j)) * (k[j + 1] - k[j]);
                if (nodes.empty() || x > nodes.back() + 1e-4)
                    nodes.push_back(x);
            }
            return nodes;
        }

        /// One expiry's least squares in the log levels, from the state c0.
        class SliceFit final : public calibration::ObjectiveFunction
        {
          public:
            SliceFit(const Lattice &g, const std::vector<SVISliceQuote> &quotes, Real T, Real dt, bool first, Vec nodes,
                     Vec c0, const AndreasenHugeSettings &st)
                : st_(st), march_(g, std::move(nodes), dt, first, st), targets_(targets_of(quotes, T, g)), c0_(std::move(c0))
            {
            }

            std::size_t num_params() const override { return march_.nodes().size(); }
            std::size_t num_residuals() const override { return targets_.size() + bends(); }
            Vec residuals(const Vec &p) const override
            {
                const Vec c = march_.run(exp_of(p), c0_);
                Vec r = quote_residuals(c);
                for (std::size_t i = 0; i < bends(); ++i)
                    r.push_back(st_.smoothing * (p[i] - 2.0 * p[i + 1] + p[i + 2]));
                return r;
            }
            Vec jacobian(const Vec &p) const override
            {
                const std::size_t n = num_params(), nq = targets_.size();
                Vec J(num_residuals() * n, 0.0);
                const Vec levels = exp_of(p);
                std::vector<Vec> path;
                const Vec end = march_.run(levels, c0_, &path);
                for (std::size_t m = 0; m < n; ++m)
                {
                    const Vec d = march_.tangent(levels, m, path, end);
                    for (std::size_t i = 0; i < nq; ++i)
                        J[i * n + m] = targets_[i].scale * levels[m] * read_price(targets_[i], d);
                }
                for (std::size_t i = 0; i < bends(); ++i)
                {
                    J[(nq + i) * n + i] = st_.smoothing;
                    J[(nq + i) * n + i + 1] = -2.0 * st_.smoothing;
                    J[(nq + i) * n + i + 2] = st_.smoothing;
                }
                return J;
            }
            Vec lower_bounds() const override { return Vec(num_params(), std::log(st_.min_vol)); }
            Vec upper_bounds() const override { return Vec(num_params(), std::log(st_.max_vol)); }

            const March &march() const { return march_; }
            const std::vector<Target> &targets() const { return targets_; }

            /// Half the objective's gradient, by the adjoint: in the log
            /// levels, the starting state and the quoted vols.
            struct Gradient
            {
                Vec p, c0, iv;
            };
            Gradient gradient(const Vec &p, const Vec &c0) const
            {
                const Vec levels = exp_of(p);
                std::vector<Vec> path;
                const Vec c = march_.run(levels, c0, &path);
                const Vec r = quote_residuals(c);
                Gradient g{Vec(p.size(), 0.0), Vec(c.size(), 0.0), Vec(r.size(), 0.0)};
                for (std::size_t i = 0; i < r.size(); ++i)
                {
                    const Target &t = targets_[i];
                    for (std::size_t m = 0; m < 4; ++m)
                        g.c0[t.j + m] += r[i] * t.scale * t.w[m];
                    g.iv[i] = r[i] * (t.residual_d_iv0 + r[i] * t.log_scale_d_iv);
                }
                march_.adjoint(levels, path, c, g.c0, g.p);
                for (std::size_t i = 0; i < p.size(); ++i)
                    g.p[i] *= levels[i];
                for (std::size_t i = 0; i < bends(); ++i)
                {
                    const Real b = st_.smoothing * st_.smoothing * (p[i] - 2.0 * p[i + 1] + p[i + 2]);
                    g.p[i] += b, g.p[i + 1] -= 2.0 * b, g.p[i + 2] += b;
                }
                return g;
            }

          private:
            std::size_t bends() const { return st_.smoothing > 0.0 && num_params() > 2 ? num_params() - 2 : 0; }
            Vec quote_residuals(const Vec &c) const
            {
                Vec r;
                r.reserve(num_residuals());
                for (const Target &t : targets_)
                    r.push_back(t.scale * (read_price(t, c) - t.price));
                return r;
            }

            AndreasenHugeSettings st_;
            March march_;
            std::vector<Target> targets_;
            Vec c0_;
        };

        Vec log_of(const Vec &v)
        {
            Vec p(v.size());
            std::transform(v.begin(), v.end(), p.begin(), [](Real x)
                           { return std::log(x); });
            return p;
        }

        void check_inputs(const std::vector<std::vector<SVISliceQuote>> &quotes, const Vec &ttms,
                          const AndreasenHugeSettings &st)
        {
            if (quotes.size() != ttms.size() || quotes.empty())
                throw InvalidInput("andreasen_huge: one quote list per maturity, at least one");
            if (!(st.dx > 0.0) || !(st.smoothing >= 0.0) || st.max_nodes < 3 || st.first_steps < 5 || st.next_steps < 1)
                throw InvalidInput("andreasen_huge: invalid settings");
            for (std::size_t s = 0; s < ttms.size(); ++s)
            {
                if (!(ttms[s] > (s ? ttms[s - 1] : 0.0)))
                    throw InvalidInput("andreasen_huge: maturities must be positive and increasing");
                if (quotes[s].size() < 3)
                    throw InvalidInput("andreasen_huge: an expiry needs at least three quotes");
            }
        }
    } // namespace

    Real AndreasenHugeSlice::local_vol(Real x) const noexcept
    {
        return level_at(nodes, levels, x);
    }

    AndreasenHugeSurface::AndreasenHugeSurface(std::vector<AndreasenHugeSlice> slices)
        : slices_(std::move(slices))
    {
        if (slices_.empty())
            throw InvalidInput("AndreasenHugeSurface: no slice");
        for (std::size_t s = 0; s < slices_.size(); ++s)
        {
            if (!(slices_[s].ttm > (s ? slices_[s - 1].ttm : 0.0)))
                throw InvalidInput("AndreasenHugeSurface: maturities must be positive and increasing");
            if (slices_[s].nodes.empty() || slices_[s].nodes.size() != slices_[s].levels.size())
                throw InvalidInput("AndreasenHugeSurface: one level per node, at least one");
        }
    }

    std::size_t AndreasenHugeSurface::slice_at(Real T) const noexcept
    {
        std::size_t s = 0;
        // the grid's columns sit on the expiries: T equal to one, up to
        // rounding, belongs to the interval it ends
        while (s + 1 < slices_.size() && T > slices_[s].ttm * (1.0 + 1e-12))
            ++s;
        return s;
    }

    std::vector<bool> andreasen_huge_expiries(const std::vector<std::vector<SVISliceQuote>> &quotes,
                                              const std::vector<Real> &ttms, const AndreasenHugeSettings &st)
    {
        std::vector<std::size_t> kept;
        std::size_t longest = ttms.size();
        for (std::size_t s = 0; s < ttms.size(); ++s)
        {
            if (ttms[s] < st.min_ttm || quotes[s].size() < std::max<std::size_t>(st.min_quotes, 3))
                continue;
            longest = s;
            if (kept.empty() || ttms[s] >= (1.0 + st.min_relative_gap) * ttms[kept.back()])
                kept.push_back(s);
        }
        if (!kept.empty() && kept.back() != longest)
        {
            if (kept.size() > 1)
                kept.pop_back();
            kept.push_back(longest);
        }
        std::vector<bool> out(ttms.size(), false);
        for (const std::size_t s : kept)
            out[s] = true;
        return out;
    }

    AndreasenHugeSurface calibrate_andreasen_huge(const std::vector<std::vector<SVISliceQuote>> &quotes,
                                                  const std::vector<Real> &ttms, const AndreasenHugeSettings &st)
    {
        check_inputs(quotes, ttms, st);
        const Lattice g = make_lattice(quotes, ttms, st);
        calibration::LevenbergMarquardtSettings lm;
        lm.gradient_tol = 1e-7;
        std::vector<AndreasenHugeSlice> slices;
        Vec c = g.payoff;
        for (std::size_t s = 0; s < ttms.size(); ++s)
        {
            AndreasenHugeSlice slice;
            slice.ttm = ttms[s];
            slice.nodes = nodes_of(quotes[s], st.max_nodes);
            const SliceFit fit(g, quotes[s], ttms[s], ttms[s] - (s ? ttms[s - 1] : 0.0), s == 0, slice.nodes, c, st);
            const auto atm = std::min_element(quotes[s].begin(), quotes[s].end(), [](const auto &a, const auto &b)
                                              { return std::fabs(a.log_moneyness) < std::fabs(b.log_moneyness); });
            const Real start = std::clamp(atm->market_iv, std::max(st.min_vol, Real(0.05)), st.max_vol);
            const calibration::CalibrationReport rep =
                calibration::levenberg_marquardt(fit, Vec(slice.nodes.size(), std::log(start)), lm);
            slice.levels = exp_of(rep.params);
            slice.iterations = rep.iterations;
            slice.converged = rep.converged;
            c = fit.march().run(slice.levels, std::move(c));
            Real ss = 0.0;
            for (const Target &t : fit.targets())
            {
                const Real r = 0.01 * t.scale * (read_price(t, c) - t.price);
                ss += r * r;
                if (t.root_weight > 0.0)
                    slice.worst_residual = std::max(slice.worst_residual, std::fabs(r) / t.root_weight);
            }
            slice.rmse = std::sqrt(ss);
            slices.push_back(std::move(slice));
        }
        return AndreasenHugeSurface(std::move(slices));
    }

    std::vector<Real> andreasen_huge_maturities(const AndreasenHugeSurface &surface, const ForwardCurve &forwards,
                                                std::size_t n_maturities)
    {
        std::vector<Real> ends;
        for (const AndreasenHugeSlice &s : surface.slices())
            ends.push_back(s.ttm);

        // Closer than this (the PDE's kJumpSegment), two columns are the two sides of one
        // jump: an expiry's 1e-9 T, a dividend's two pillars.
        constexpr Real kOneJump = 1e-5;
        std::vector<std::pair<Real, Real>> jumps;
        const std::vector<Time> &t = forwards.pillar_times();
        const std::vector<Real> &y = forwards.pillar_log_forwards();
        for (std::size_t i = 0; i + 1 < t.size(); ++i)
            if (t[i] > 0.0 && t[i + 1] <= ends.back() && t[i + 1] - t[i] < kOneJump && y[i + 1] != y[i])
                jumps.emplace_back(t[i], t[i + 1]);

        const auto columns = [&](std::size_t n)
        {
            std::vector<Real> out = local_vol_maturities(ends, n);
            for (auto [before, after] : jumps)
            {
                // The columns already around the dividend make one jump with
                // it: a dividend on an expiry has two columns, not four.
                const auto first = std::upper_bound(out.begin(), out.end(), before - kOneJump);
                const auto last = std::lower_bound(first, out.end(), after + kOneJump);
                if (first != last)
                    before = std::min(before, *first), after = std::max(after, *(last - 1));
                out.insert(out.erase(first, last), {before, after});
            }
            return out;
        };
        // The smallest grid with n_maturities columns, the dividends' included:
        // given the size of a grid it built, this function returns that grid,
        // which is what the superbucket asks of it.
        // A dividend adds two columns at most, hence where the search starts.
        const std::size_t least = 3 * ends.size(), added = 2 * jumps.size();
        std::size_t n = std::max(least, n_maturities - std::min(n_maturities, added));
        std::vector<Real> out = columns(n);
        while (out.size() < n_maturities && n < least + n_maturities)
            out = columns(++n);
        return out;
    }

    namespace
    {
        Real middle_forward(const AndreasenHugeSurface &surface, const ForwardCurve &forwards)
        {
            return forwards.forward(0.5 * (surface.slices().front().ttm + surface.slices().back().ttm));
        }
    } // namespace

    AndreasenHugeRange andreasen_huge_grid_range(const AndreasenHugeSurface &surface, const ForwardCurve &forwards,
                                                 const std::vector<Real> &T_grid)
    {
        const Real F_mid = middle_forward(surface, forwards);
        AndreasenHugeRange r{std::numeric_limits<Real>::infinity(), -std::numeric_limits<Real>::infinity()};
        for (const Real T : T_grid)
        {
            const AndreasenHugeSlice &s = surface.slices()[surface.slice_at(T)];
            const Real shift = std::log(forwards.forward(T) / F_mid);
            r.k_min = std::min(r.k_min, s.nodes.front() + shift);
            r.k_max = std::max(r.k_max, s.nodes.back() + shift);
        }
        return r;
    }

    GridLocalVol build_local_vol_grid(const AndreasenHugeSurface &surface, const ForwardCurve &forwards, Real k_min,
                                      Real k_max, std::size_t n_strikes, const std::vector<Real> &T_grid)
    {
        const Real F_mid = middle_forward(surface, forwards);
        const std::size_t nT = T_grid.size();
        std::vector<Real> K_grid(n_strikes), sigma(n_strikes * nT);
        for (std::size_t i = 0; i < n_strikes; ++i)
        {
            const Real u = n_strikes > 1 ? static_cast<Real>(i) / static_cast<Real>(n_strikes - 1) : 0.0;
            K_grid[i] = F_mid * std::exp(k_min + u * (k_max - k_min));
        }
        for (std::size_t j = 0; j < nT; ++j)
        {
            const Real F = forwards.forward(T_grid[j]);
            for (std::size_t i = 0; i < n_strikes; ++i)
                sigma[i * nT + j] = surface.local_vol(std::log(K_grid[i] / F), T_grid[j]);
        }
        return GridLocalVol(std::move(K_grid), T_grid, std::move(sigma));
    }

    std::vector<std::vector<Real>> andreasen_huge_levels_adjoint(const AndreasenHugeSurface &surface,
                                                                 const ForwardCurve &forwards, const GridLocalVol &grid,
                                                                 const std::vector<Real> &dV_dsigma_loc)
    {
        const std::vector<Real> &K = grid.K_grid(), &T = grid.T_grid();
        if (dV_dsigma_loc.size() != K.size() * T.size())
            throw InvalidInput("andreasen_huge_levels_adjoint: dV_dsigma_loc must have one entry per grid cell");
        std::vector<std::vector<Real>> bar;
        for (const AndreasenHugeSlice &s : surface.slices())
            bar.emplace_back(s.levels.size(), 0.0);
        for (std::size_t j = 0; j < T.size(); ++j)
        {
            const std::size_t s = surface.slice_at(T[j]);
            const Real F = forwards.forward(T[j]);
            for (std::size_t i = 0; i < K.size(); ++i)
            {
                const Reading r = read_nodes(surface.slices()[s].nodes, std::log(K[i] / F));
                const Real v = dV_dsigma_loc[i * T.size() + j];
                bar[s][r.i] += (1.0 - r.right) * v;
                if (r.right > 0.0)
                    bar[s][r.i + 1] += r.right * v;
            }
        }
        return bar;
    }

    std::vector<std::vector<Real>> andreasen_huge_quote_vegas(const std::vector<std::vector<SVISliceQuote>> &quotes,
                                                              const AndreasenHugeSurface &surface,
                                                              const std::vector<std::vector<Real>> &levels_bar,
                                                              const AndreasenHugeSettings &st)
    {
        const std::vector<AndreasenHugeSlice> &slices = surface.slices();
        const std::size_t ns = slices.size();
        Vec ttms;
        for (const AndreasenHugeSlice &s : slices)
            ttms.push_back(s.ttm);
        check_inputs(quotes, ttms, st);
        if (levels_bar.size() != ns)
            throw InvalidInput("andreasen_huge_quote_vegas: one list of level sensitivities per slice");
        const Lattice g = make_lattice(quotes, ttms, st);

        std::vector<SliceFit> fits;
        std::vector<Vec> start; // the state each interval starts from
        fits.reserve(ns);
        Vec c = g.payoff;
        for (std::size_t s = 0; s < ns; ++s)
        {
            if (levels_bar[s].size() != slices[s].levels.size())
                throw InvalidInput("andreasen_huge_quote_vegas: one sensitivity per level");
            fits.emplace_back(g, quotes[s], ttms[s], ttms[s] - (s ? ttms[s - 1] : 0.0), s == 0, slices[s].nodes, c, st);
            start.push_back(c);
            c = fits[s].march().run(slices[s].levels, std::move(c));
        }

        std::vector<Vec> out(ns);
        Vec state_bar(g.n, 0.0); // dV / d(state at the end of slice s)
        for (std::size_t s = ns; s-- > 0;)
        {
            const std::size_t n = slices[s].levels.size();
            const Vec p = log_of(slices[s].levels);
            // what the later expiries' fits see of this one: its end state
            Vec bar = levels_bar[s];
            if (s + 1 < ns)
            {
                std::vector<Vec> path;
                const Vec end = fits[s].march().run(slices[s].levels, start[s], &path);
                fits[s].march().adjoint(slices[s].levels, path, end, state_bar, bar);
            }
            for (std::size_t i = 0; i < n; ++i)
                bar[i] *= slices[s].levels[i]; // in the log level

            // the fit: p(iv, c0) solves gradient_p = 0, so dV goes back as
            // -lambda . d(gradient_p), H lambda = bar on the levels off their bounds
            std::vector<std::size_t> open;
            const Real lo = std::log(st.min_vol), hi = std::log(st.max_vol);
            for (std::size_t i = 0; i < n; ++i)
                if (p[i] > lo + 1e-9 && p[i] < hi - 1e-9)
                    open.push_back(i);
            constexpr Real h = 1e-4;
            const auto no = static_cast<Eigen::Index>(open.size());
            Vec lambda(n, 0.0);
            Real size = 0.0;
            if (no > 0)
            {
                Eigen::MatrixXd H(no, no);
                Eigen::VectorXd b(no);
                for (Eigen::Index a = 0; a < no; ++a)
                {
                    const std::size_t i = open[static_cast<std::size_t>(a)];
                    Vec up = p, dn = p;
                    up[i] += h, dn[i] -= h;
                    const Vec gu = fits[s].gradient(up, start[s]).p, gd = fits[s].gradient(dn, start[s]).p;
                    for (Eigen::Index m = 0; m < no; ++m)
                        H(m, a) = (gu[open[static_cast<std::size_t>(m)]] - gd[open[static_cast<std::size_t>(m)]]) / (2.0 * h);
                    b(a) = bar[i];
                }
                const Eigen::MatrixXd sym = 0.5 * (H + H.transpose());
                const Eigen::VectorXd l = sym.completeOrthogonalDecomposition().solve(b);
                for (Eigen::Index a = 0; a < no; ++a)
                {
                    lambda[open[static_cast<std::size_t>(a)]] = l(a);
                    size = std::max(size, std::fabs(l(a)));
                }
            }
            out[s].assign(quotes[s].size(), 0.0);
            if (size > 0.0)
            {
                // d/d(iv, c0) of lambda . gradient_p: the gradient in (iv, c0)
                // differenced along lambda
                Vec up = p, dn = p;
                for (std::size_t i = 0; i < n; ++i)
                    up[i] += h * lambda[i] / size, dn[i] -= h * lambda[i] / size;
                const SliceFit::Gradient gu = fits[s].gradient(up, start[s]), gd = fits[s].gradient(dn, start[s]);
                const Real scale = size / (2.0 * h);
                for (std::size_t i = 0; i < out[s].size(); ++i)
                    out[s][i] = -scale * (gu.iv[i] - gd.iv[i]);
                for (std::size_t j = 0; j < g.n; ++j)
                    state_bar[j] -= scale * (gu.c0[j] - gd.c0[j]);
            }
        }
        return out;
    }

    SuperbucketResult andreasen_huge_superbucket(const std::vector<std::vector<SVISliceQuote>> &quotes,
                                                 const AndreasenHugeSurface &surface,
                                                 const AndreasenHugeSettings &settings, Real spot, Real rate,
                                                 Real dividend, Real k_min, Real k_max, std::size_t n_strikes,
                                                 std::size_t n_maturities, const std::vector<Real> &dV_dsigma_loc,
                                                 const ForwardCurve *forwards)
    {
        const ForwardCurve fwd = forwards ? *forwards : ForwardCurve::flat(spot, rate, dividend);
        const GridLocalVol grid = build_local_vol_grid(surface, fwd, k_min, k_max, n_strikes,
                                                       andreasen_huge_maturities(surface, fwd, n_maturities));
        const std::vector<std::vector<Real>> vegas = andreasen_huge_quote_vegas(
            quotes, surface, andreasen_huge_levels_adjoint(surface, fwd, grid, dV_dsigma_loc), settings);
        SuperbucketResult out;
        for (std::size_t s = 0; s < quotes.size(); ++s)
        {
            const Real ttm = surface.slices()[s].ttm, F = fwd.forward(ttm);
            for (std::size_t i = 0; i < quotes[s].size(); ++i)
            {
                const SVISliceQuote &q = quotes[s][i];
                out.quotes.push_back({s, ttm, q.log_moneyness, F * std::exp(q.log_moneyness), q.market_iv, vegas[s][i]});
            }
        }
        return out;
    }

} // namespace quantModeling
