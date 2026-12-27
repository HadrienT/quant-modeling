#include "quantModeling/engines/analytic/hull_white_swaption.hpp"

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-10;

        /// Exercise value at `t` of the bond portfolio, given x(t).
        Real bonds_value(const std::vector<BondCashflow> &cfs, Time t, Real x,
                         const HullWhiteCurveModel &model)
        {
            Real v = 0.0;
            for (const BondCashflow &c : cfs)
                v += c.amount * model.zcb(t, c.time, x);
            return v;
        }

        /// A function held on nodes, smooth between the breakpoints `kinks`
        /// (indices into xs, increasing, both ends included).
        struct Layer
        {
            std::vector<Real> xs, us;
            std::vector<std::size_t> kinks;
        };

        /// On each cell [xs[j], xs[j+1]], the coefficients in (x - xs[j]) of the
        /// cubic through the four nearest nodes that no kink separates from the
        /// cell (a lower degree where a piece has fewer nodes).
        std::vector<std::array<Real, 4>> cell_polynomials(const Layer &layer)
        {
            const std::vector<Real> &xs = layer.xs, &us = layer.us;
            std::vector<std::array<Real, 4>> cells(xs.size() - 1);
            for (std::size_t p = 0; p + 1 < layer.kinks.size(); ++p)
            {
                const std::size_t lo = layer.kinks[p], hi = layer.kinks[p + 1];
                const std::size_t count = std::min<std::size_t>(4, hi - lo + 1);
                for (std::size_t j = lo; j < hi; ++j)
                {
                    const std::size_t from = std::min(j > lo ? j - 1 : lo, hi + 1 - count);
                    // Newton's divided differences, then Horner around xs[j].
                    std::array<Real, 4> d{};
                    for (std::size_t k = 0; k < count; ++k)
                        d[k] = us[from + k];
                    for (std::size_t order = 1; order < count; ++order)
                        for (std::size_t k = count - 1; k >= order; --k)
                            d[k] = (d[k] - d[k - 1]) / (xs[from + k] - xs[from + k - order]);
                    std::array<Real, 4> c{};
                    c[0] = d[count - 1];
                    for (std::size_t k = count - 1; k-- > 0;)
                    {
                        const Real shift = xs[j] - xs[from + k];
                        for (std::size_t i = 3; i > 0; --i)
                            c[i] = c[i] * shift + c[i - 1];
                        c[0] = c[0] * shift + d[k];
                    }
                    cells[j] = c;
                }
            }
            return cells;
        }

        /// E[L(X)], X ~ N(m, s²), L the piecewise cubic of `cells` on the nodes
        /// xs, extended past both ends by the line through its end nodes --
        /// exact. `growth`: L grows at most like e^{growth x}.
        Real expect_piecewise_cubic(const std::vector<Real> &xs, const std::vector<Real> &us,
                                    const std::vector<std::array<Real, 4>> &cells, Real m, Real s,
                                    Real growth)
        {
            const std::size_t n = xs.size();
            // Only cells within ±10 sd of the mean, of the density or of its
            // product with the growth, carry weight; the tails beyond them go to
            // the extrapolated end segments.
            const Real lo_x = m - 10.0 * s, hi_x = m + (10.0 + std::max(growth, 0.0) * s) * s;
            std::size_t first = static_cast<std::size_t>(
                std::lower_bound(xs.begin(), xs.end(), lo_x) - xs.begin());
            std::size_t last = static_cast<std::size_t>(
                std::upper_bound(xs.begin(), xs.end(), hi_x) - xs.begin());
            first = first > 0 ? first - 1 : 0;
            last = std::min(last, n - 1);
            first = std::min(first, last);

            // ∫ (α + β x) dN(m, s²) over a tail of probability P whose end has
            // the density p: (α + β m) P ∓ β s p.
            const auto line = [&](std::size_t j)
            {
                const Real beta = (us[j + 1] - us[j]) / (xs[j + 1] - xs[j]);
                return std::pair{us[j] + beta * (m - xs[j]), beta * s};
            };
            // Q(z) = Φ(-|z|), the smaller tail: a deflated payer grows like
            // e^{G x}, which far to the right would multiply the 1e-16 that a
            // difference of two Φ near 1 leaves (30 years at 300 bp of vol).
            Real zl = (xs[first] - m) / s;
            Real Ql = norm_cdf(-std::abs(zl)), pl = norm_pdf(zl);
            const auto [left_mean, left_slope] = line(std::min(first, n - 2));
            Real total = left_mean * (zl > 0.0 ? 1.0 - Ql : Ql) - left_slope * pl;
            for (std::size_t j = first; j < last; ++j)
            {
                const Real zu = (xs[j + 1] - m) / s;
                const Real Qu = norm_cdf(-std::abs(zu)), pu = norm_pdf(zu);
                // ∫ z^k φ(z) dz over the cell, by parts.
                const Real M0 = zl >= 0.0 ? Ql - Qu : (zu <= 0.0 ? Qu - Ql : 1.0 - Ql - Qu), M1 = pl - pu;
                const Real M2 = M0 + zl * pl - zu * pu, M3 = 2.0 * M1 + zl * zl * pl - zu * zu * pu;
                // The cell's cubic around the mean, in z: x - xs[j] = s z + e.
                const std::array<Real, 4> &c = cells[j];
                const Real e = m - xs[j];
                total += (c[0] + e * (c[1] + e * (c[2] + e * c[3]))) * M0 +
                         s * ((c[1] + e * (2.0 * c[2] + 3.0 * e * c[3])) * M1 +
                              s * ((c[2] + 3.0 * e * c[3]) * M2 + s * c[3] * M3));
                zl = zu;
                Ql = Qu;
                pl = pu;
            }
            const auto [right_mean, right_slope] = line(std::max<std::size_t>(last, 1) - 1);
            return total + right_mean * (zl > 0.0 ? Ql : 1.0 - Ql) + right_slope * pl;
        }
    } // namespace

    std::vector<BondCashflow> swap_as_bonds(const InterestRateSwap &swap, Time exercise,
                                            const HullWhiteCurveModel &model)
    {
        const InterestRateSwap tail = swap.tail_from(exercise);
        const Real side = swap.payer ? 1.0 : -1.0;
        const Real N = swap.notional;
        const DiscountCurve &d = model.discount();
        const DiscountCurve &p = model.projection();
        std::vector<BondCashflow> cfs;
        for (const CouponPeriod &c : tail.fixed_leg)
            cfs.push_back({c.payment, -side * N * swap.fixed_rate * c.accrual});
        for (const CouponPeriod &c : tail.floating_leg)
        {
            if (std::abs(c.payment - c.end) > kTimeEps)
                throw InvalidInput("Hull-White swaption: floating coupons must pay on their period end");
            const Real beta = (p.discount(c.start) / p.discount(c.end)) / (d.discount(c.start) / d.discount(c.end));
            cfs.push_back({c.start, side * N * beta});
            cfs.push_back({c.end, -side * N * (1.0 - swap.spread * c.accrual)});
        }
        return cfs;
    }

    HullWhiteExerciseRegion hull_white_exercise_region(const Swaption &swaption,
                                                       const HullWhiteCurveModel &model)
    {
        const Time T = swaption.expiry;
        if (swaption.swap.start() < T - kTimeEps)
            throw InvalidInput("Hull-White swaption: the swap must start on or after the expiry");
        HullWhiteExerciseRegion region;
        region.expiry = T;
        region.bonds = swap_as_bonds(swaption.swap, T, model);
        const std::vector<BondCashflow> &cfs = region.bonds;
        if (cfs.empty())
            return region;

        const Real P0T = model.discount().discount(T);
        for (const BondCashflow &c : cfs)
        {
            region.forward_bond.push_back(model.discount().discount(c.time) / P0T);
            region.G.push_back(model.G(T, c.time));
        }
        if (!(T > kTimeEps))
        {
            // Expiring today: exercised or not, whatever x.
            if (bonds_value(cfs, 0.0, 0.0, model) > 0.0)
                region.intervals.push_back({-INFINITY, INFINITY});
            return region;
        }

        const Real sd = std::sqrt(model.y(T));
        const auto g = [&](Real x)
        { return bonds_value(cfs, T, x, model); };

        constexpr int n = 480;
        const Real lo = -12.0 * sd, hi = 12.0 * sd, h = (hi - lo) / n;
        Real x_prev = lo, g_prev = g(lo);
        Real region_start = g_prev > 0.0 ? -INFINITY : NAN;
        for (int i = 1; i <= n; ++i)
        {
            const Real x = lo + i * h, gx = g(x);
            if ((g_prev > 0.0) != (gx > 0.0))
            {
                Real a = x_prev, b = x;
                const bool rising = gx > 0.0;
                for (int it = 0; it < 200 && b - a > 1e-15 * (1.0 + std::abs(a)); ++it)
                {
                    const Real mid = 0.5 * (a + b);
                    if ((g(mid) > 0.0) == rising)
                        b = mid;
                    else
                        a = mid;
                }
                const Real root = 0.5 * (a + b);
                if (rising)
                    region_start = root;
                else
                    region.intervals.push_back({region_start, root});
            }
            x_prev = x;
            g_prev = gx;
        }
        if (g_prev > 0.0)
            region.intervals.push_back({region_start, INFINITY});
        return region;
    }

    Real hull_white_european_swaption(const HullWhiteExerciseRegion &region,
                                      const HullWhiteCurveModel &model, Time t, Real x)
    {
        const std::vector<BondCashflow> &cfs = region.bonds;
        if (cfs.empty())
            return 0.0;
        const Time T = region.expiry;
        if (t > T + kTimeEps)
            throw InvalidInput("Hull-White swaption: valuation date past the expiry");
        if (!(T - t > kTimeEps))
            return std::max(bonds_value(cfs, T, x, model), 0.0);

        // Under the T-forward measure x(T) | x(t) ~ N(m, v) -- N(0, y(T)) seen
        // from today -- and for each bond
        //   E[P(T, t_k) 1{x(T) in (l, u)}]
        //     = A_k e^{-G_k m + G_k² (v - y(T)) / 2}
        //       [Φ((u - m + G_k v)/sd) - Φ((l - m + G_k v)/sd)].
        const auto tr = model.transition(t, T, T);
        const Real m = tr.decay * x + tr.drift, v = tr.variance, sd = std::sqrt(v);
        const Real convexity = 0.5 * (v - model.y(T));
        Real value = 0.0;
        for (const auto &[l, u] : region.intervals)
        {
            for (std::size_t k = 0; k < cfs.size(); ++k)
            {
                const Real G = region.G[k];
                const Real Fu = std::isinf(u) ? 1.0 : norm_cdf((u - m + G * v) / sd);
                const Real Fl = std::isinf(l) ? 0.0 : norm_cdf((l - m + G * v) / sd);
                value += cfs[k].amount * region.forward_bond[k] *
                         std::exp(-G * m + G * G * convexity) * (Fu - Fl);
            }
        }
        // Deep out of the money the terms cancel down to rounding noise,
        // which may come out as -1e-18: an option is not worth less than zero.
        return std::max(model.zcb(t, T, x) * value, 0.0);
    }

    void hull_white_european_swaption_terms(const HullWhiteExerciseRegion &region,
                                            const HullWhiteCurveModel &model, Time t, Real x,
                                            std::vector<Real> &terms)
    {
        const std::vector<BondCashflow> &cfs = region.bonds;
        terms.assign(cfs.size(), 0.0);
        if (cfs.empty())
            return;
        const Time T = region.expiry;
        if (t > T + kTimeEps)
            throw InvalidInput("Hull-White swaption: valuation date past the expiry");
        if (!(T - t > kTimeEps))
        {
            // At the expiry: the swap's own bonds, when it is exercised.
            if (bonds_value(cfs, T, x, model) > 0.0)
                for (std::size_t k = 0; k < cfs.size(); ++k)
                    terms[k] = cfs[k].amount * model.zcb(T, cfs[k].time, x);
            return;
        }
        // The sum of hull_white_european_swaption, kept apart per bond.
        const auto tr = model.transition(t, T, T);
        const Real m = tr.decay * x + tr.drift, v = tr.variance, sd = std::sqrt(v);
        const Real convexity = 0.5 * (v - model.y(T));
        const Real discount = model.zcb(t, T, x);
        for (const auto &[l, u] : region.intervals)
            for (std::size_t k = 0; k < cfs.size(); ++k)
            {
                const Real G = region.G[k];
                const Real Fu = std::isinf(u) ? 1.0 : norm_cdf((u - m + G * v) / sd);
                const Real Fl = std::isinf(l) ? 0.0 : norm_cdf((l - m + G * v) / sd);
                terms[k] += discount * cfs[k].amount * region.forward_bond[k] *
                            std::exp(-G * m + G * G * convexity) * (Fu - Fl);
            }
    }

    Real hull_white_european_swaption(const Swaption &swaption, const HullWhiteCurveModel &model)
    {
        return hull_white_european_swaption(hull_white_exercise_region(swaption, model), model,
                                            0.0, 0.0);
    }

    HullWhiteBermudanLattice::HullWhiteBermudanLattice(const BermudanSwaption &bermudan,
                                                       const HullWhiteCurveModel &model,
                                                       const HullWhiteLatticeSettings &settings)
        : model_(model), maturity_(bermudan.swap.maturity())
    {
        const InterestRateSwap &swap = bermudan.swap;
        const Time TN = maturity_;
        std::vector<Time> ex;
        for (const Time t : bermudan.exercise_times)
        {
            if (!(t > 0.0))
                throw InvalidInput("Bermudan swaption: exercise times must be > 0");
            if (!ex.empty() && !(t > ex.back()))
                throw InvalidInput("Bermudan swaption: exercise times must be strictly increasing");
            if (!swap.tail_from(t).fixed_leg.empty())
                ex.push_back(t);
        }
        if (ex.empty())
            return;
        if (settings.grid_points < 3 || settings.grid_points % 2 == 0)
            throw InvalidInput("Bermudan swaption: grid_points must be odd and >= 3");

        std::vector<std::vector<BondCashflow>> exercise_bonds;
        for (const Time t : ex)
            exercise_bonds.push_back(swap_as_bonds(swap, t, model));

        // Grid around the terminal-measure mean of x at the last exercise,
        // wider where another date needs it. To the right: deflated by P(., T_N) the value
        // grows like e^{G x}, so its weight sits G var above x's mean (the
        // date's own forward measure).
        const auto last = model.transition(0.0, ex.back(), TN);
        Real lo = last.drift - settings.grid_std_devs * std::sqrt(last.variance);
        Real hi = last.drift + settings.grid_std_devs * std::sqrt(last.variance);
        for (const Time t : ex)
        {
            const auto law = model.transition(0.0, t, TN);
            // The mean -G y is lowest at a middle date, not at the last.
            lo = std::min(lo, law.drift - settings.grid_std_devs * std::sqrt(law.variance));
            hi = std::max(hi, law.drift + model.G(t, TN) * law.variance +
                                  settings.grid_std_devs * std::sqrt(law.variance));
        }
        // States asked for beyond those the pricing measure reaches: a wider
        // grid with as many points per unit of x.
        std::size_t points = static_cast<std::size_t>(settings.grid_points);
        if (!(settings.cover >= 0.0) || !std::isfinite(settings.cover))
            throw InvalidInput("Bermudan swaption: the states to cover must be finite and >= 0");
        if (settings.cover > 0.0)
        {
            const Real width = hi - lo;
            lo = std::min(lo, -settings.cover);
            hi = std::max(hi, settings.cover);
            const Real wanted = static_cast<Real>(points) * (hi - lo) / width;
            if (!(wanted <= 20000.0))
                throw InvalidInput("Bermudan swaption: the states to cover are too far from the pricing measure's");
            points = 2 * static_cast<std::size_t>(std::ceil(0.5 * wanted)) + 1;
        }
        // The bonds deflated by P(., T_N) move like e^{G x}: a cell where that
        // changes by more than a quarter is too wide for a cubic (0.1 % on 30
        // years at 500 bp of vol, nonsense at a = -10 %).
        const Real needed = (hi - lo) * std::abs(model.G(ex.front(), TN)) / 0.25;
        if (!(needed <= 4000.0))
            throw InvalidInput("Hull-White Bermudan: no reasonable lattice holds this mean reversion, volatility and "
                               "maturity");
        const std::size_t n = std::max(points,
                                       2 * static_cast<std::size_t>(std::ceil(needed / 2.0)) + 1);
        std::vector<Real> xs(n);
        for (std::size_t j = 0; j < n; ++j)
            xs[j] = lo + (hi - lo) * static_cast<Real>(j) / static_cast<Real>(n - 1);

        // Deflated exercise value max(swap, 0) / P(t, T_N) at date i on the grid.
        const auto deflated_exercise = [&](std::size_t i, Real x)
        {
            return bonds_value(exercise_bonds[i], ex[i], x, model) / model.zcb(ex[i], TN, x);
        };

        // Each date's value max(continuation, exercise) has a kink where the
        // two cross, which falls between nodes. The kinks are found on the true
        // functions and made nodes with their exact values, and no cell's
        // polynomial reads a node across one (#518, #883): the error is O(h^4)
        // once h is below the transitions' standard deviations.
        Layer layer; // the value at date i + 1
        std::vector<std::array<Real, 4>> cells;
        const auto build_layer = [&](std::size_t i, const auto &continuation)
        {
            std::vector<Real> diff(n), u(n);
            for (std::size_t j = 0; j < n; ++j)
            {
                const Real e = deflated_exercise(i, xs[j]), c = continuation(xs[j]);
                diff[j] = e - c;
                u[j] = std::max(e, c);
            }
            Layer next;
            std::vector<Real> &lx = next.xs, &lu = next.us;
            lx.reserve(n + 4);
            lu.reserve(n + 4);
            next.kinks.push_back(0);
            bool replaced = false; // node j gave its place to a kink next to it
            for (std::size_t j = 0; j < n; ++j)
            {
                if (!replaced)
                {
                    lx.push_back(xs[j]);
                    lu.push_back(u[j]);
                }
                replaced = false;
                if (j + 1 == n || (diff[j] > 0.0) == (diff[j + 1] > 0.0))
                    continue;
                Real a = xs[j], b = xs[j + 1];
                const bool rising = diff[j + 1] > 0.0;
                for (int it = 0; it < 200 && b - a > 1e-15 * (1.0 + std::abs(a)); ++it)
                {
                    const Real mid = 0.5 * (a + b);
                    if ((deflated_exercise(i, mid) - continuation(mid) > 0.0) == rising)
                        b = mid;
                    else
                        a = mid;
                }
                const Real root = 0.5 * (a + b), h = xs[j + 1] - xs[j];
                // A kink too close to a node for divided differences takes its
                // place.
                if (root - lx.back() < 1e-3 * h)
                {
                    lx.pop_back();
                    lu.pop_back();
                }
                replaced = xs[j + 1] - root < 1e-3 * h;
                lx.push_back(root);
                lu.push_back(std::max(deflated_exercise(i, root), continuation(root)));
                if (lx.size() - 1 > next.kinks.back())
                    next.kinks.push_back(lx.size() - 1);
            }
            if (lx.size() - 1 > next.kinks.back())
                next.kinks.push_back(lx.size() - 1);
            layer = std::move(next);
            cells = cell_polynomials(layer);
            dates_[i] = {ex[i], layer.xs, layer.us, cells};
        };
        dates_.resize(ex.size());

        build_layer(ex.size() - 1, [](Real)
                    { return Real(0.0); });
        for (std::size_t i = ex.size() - 1; i-- > 0;)
        {
            const auto tr = model.transition(ex[i], ex[i + 1], TN);
            const Real s = std::sqrt(tr.variance), growth = model.G(ex[i + 1], TN);
            const Layer above = layer;
            const std::vector<std::array<Real, 4>> above_cells = cells;
            build_layer(i, [&](Real x)
                        { return expect_piecewise_cubic(above.xs, above.us, above_cells, tr.decay * x + tr.drift, s, growth); });
        }
        const auto first = model.transition(0.0, ex.front(), TN);
        today_ = model.discount().discount(TN) *
                 expect_piecewise_cubic(layer.xs, layer.us, cells, first.drift, std::sqrt(first.variance), model.G(ex.front(), TN));
        // Far out of the money the interpolation can leave -1e-15, which an
        // option is not worth.
        today_ = std::max(today_, 0.0);
    }

    Real HullWhiteBermudanLattice::value(Time t, Real x) const
    {
        const auto next = std::find_if(dates_.begin(), dates_.end(), [t](const Date &d)
                                       { return d.time > t + kTimeEps; });
        if (next == dates_.end())
            return 0.0;
        const auto tr = model_.transition(t, next->time, maturity_);
        return std::max(model_.zcb(t, maturity_, x) *
                            expect_piecewise_cubic(next->xs, next->us, next->cells, tr.decay * x + tr.drift,
                                                   std::sqrt(tr.variance), model_.G(next->time, maturity_)),
                        0.0);
    }

    Real hull_white_bermudan_swaption(const BermudanSwaption &bermudan, const HullWhiteCurveModel &model,
                                      const HullWhiteLatticeSettings &settings)
    {
        return HullWhiteBermudanLattice(bermudan, model, settings).today();
    }

    void HullWhiteSwaptionEngine::visit(const InterestRateSwap &swap)
    {
        const auto &m = require_model<HullWhiteCurveModel>("HullWhiteSwaptionEngine");
        const SwapValuation v = value_swap(swap, MultiCurve{m.discount(), m.projection()});
        PricingResult out;
        out.npv = v.npv;
        out.diagnostics = "Multi-curve swap, par rate " + std::to_string(v.par_rate * 1e2) + "%";
        res_ = out;
    }

    void HullWhiteSwaptionEngine::visit(const Swaption &swaption)
    {
        const auto &m = require_model<HullWhiteCurveModel>("HullWhiteSwaptionEngine");
        PricingResult out;
        out.npv = hull_white_european_swaption(swaption, m);
        out.diagnostics = "Hull-White European swaption, closed form (Jamshidian region integration)";
        res_ = out;
    }

    void HullWhiteSwaptionEngine::visit(const BermudanSwaption &bermudan)
    {
        const auto &m = require_model<HullWhiteCurveModel>("HullWhiteSwaptionEngine");
        PricingResult out;
        out.npv = hull_white_bermudan_swaption(bermudan, m);
        out.diagnostics = "Hull-White Bermudan swaption, Gaussian lattice in x (terminal measure)";
        res_ = out;
    }

} // namespace quantModeling
