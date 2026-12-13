#include "quantModeling/engines/analytic/discrete_barrier.hpp"

#include "quantModeling/engines/analytic/closed_form_greeks.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        // The layout of the quadrature, in deviations of one interval
        // sigma sqrt(T / m). Measured on Fusai, Abrahams & Sgarra (2006):
        // panels of four deviations with sixteen nodes reach rounding (5e-11
        // from Fusai's ten digits; panels of two give the same prices to
        // 1e-14, five times slower); the kernel is dropped beyond ten deviations
        // (phi(10) = 7.7e-23) and the grid stops ten total deviations, drift
        // and measure tilt beyond the spot.
        constexpr Real kPanelDeviations = 4.0;
        constexpr Real kKernelDeviations = 10.0;
        constexpr Real kDomainDeviations = 10.0;

        template <class T>
        T Phi(const T &x)
        {
            using jet::normal_cdf;
            return normal_cdf(x);
        }

        inline Real phi(Real x)
        {
            return std::exp(-0.5 * x * x) / std::sqrt(2.0 * std::numbers::pi);
        }

        /// P(u1 < Z < u2) for a standard normal Z, u1 <= u2, without the
        /// cancellation of Phi(u2) - Phi(u1) in the upper tail.
        template <class T>
        T between(const T &u1, const T &u2)
        {
            if (jet::value_of(u1) > 0.0)
                return Phi(T(-u1)) - Phi(T(-u2));
            return Phi(u2) - Phi(u1);
        }

        /// The contract in the coordinate y = +-ln(S_t / S_0) in which the
        /// barrier is below: alive while y > b on every date. sgn = +1 for a
        /// down barrier, -1 for an up one; the spot is S_0 e^{sgn y}.
        struct Contract
        {
            bool call;
            Real sgn;
            Real K, H, R; ///< strike, barrier, rebate paid at T when knocked out
            int m;
        };

        /// The value at a date t_{m-1} and position y of what pays at T:
        /// the payoff if y + Z stays above b, the rebate otherwise, Z the
        /// last interval's Gaussian N(mu, s^2), discounted by D. Closed form,
        /// for any number type (a Jet when m = 1, for the greeks).
        template <class T>
        T last_interval(const Contract &c, const T &y, const T &S, const T &b, const T &k, const T &mu, const T &s,
                        const T &D)
        {
            using std::exp;
            const Real phi_sign = c.call ? 1.0 : -1.0;
            const T mean = y + mu;
            const T tilt = mean + c.sgn * s * s; // the mean under the measure e^{sgn Y}
            const T growth = exp(c.sgn * mean + 0.5 * s * s);
            T itm(0.0);
            if (phi_sign * c.sgn > 0.0)
            {
                // In the money above k: the interval (max(b, k), inf).
                const T a = jet::value_of(k) > jet::value_of(b) ? k : b;
                itm = phi_sign * (S * growth * Phi(T((tilt - a) / s)) - c.K * Phi(T((mean - a) / s)));
            }
            else if (jet::value_of(k) > jet::value_of(b))
            {
                // In the money below k: the interval (b, k).
                itm = phi_sign * (S * growth * between(T((b - tilt) / s), T((k - tilt) / s)) -
                                  c.K * between(T((b - mean) / s), T((k - mean) / s)));
            }
            return D * (itm + c.R * Phi(T((b - mean) / s)));
        }

        /// The quadrature grid: panels of width w from lo (the barrier, unless
        /// it is out of reach), sixteen Gauss-Legendre nodes each, numbered
        /// (panel, node). It is never stored: at a small vol the drift spans
        /// millions of panels while the density of one date covers a few
        /// dozen (#589), so each date works on its own window of panels.
        struct Grid
        {
            Real lo, w;
            std::int64_t panels;
            std::array<Real, GaussLegendre16::kNodes> x, weight; ///< nodes on [-1, 1], increasing

            Real y(std::int64_t p, int a) const { return lo + (static_cast<Real>(p) + 0.5 + 0.5 * x[a]) * w; }
        };

        struct Parameters
        {
            Real S, sigma, r, q, T;
        };

        struct Value
        {
            Real v, dy, dyy; ///< the knock-out's value and its derivatives in y at the spot
        };

        /// The panels [first, last) where date k's density lives: around its
        /// mean k mu, ten total deviations, the measure tilt and the kernel's
        /// reach either side.
        struct Window
        {
            std::int64_t first = 0, last = 0;
            std::size_t size() const { return static_cast<std::size_t>(std::max<std::int64_t>(last - first, 0)); }
        };

        Window window_for(const Grid &g, Real centre, Real half_width)
        {
            Window win;
            win.first = std::max<std::int64_t>(0, static_cast<std::int64_t>(std::floor((centre - half_width - g.lo) / g.w)));
            win.last = std::min<std::int64_t>(g.panels,
                                              static_cast<std::int64_t>(std::ceil((centre + half_width - g.lo) / g.w)));
            return win;
        }

        /// The knock-out by the backward recursion, m >= 2, on a given grid.
        Value knock_out(const Contract &c, const Parameters &p, const Grid &g)
        {
            constexpr int kN = GaussLegendre16::kNodes;
            const int m = c.m;
            const Real dt = p.T / m, s = p.sigma * std::sqrt(dt);
            const Real mu = c.sgn * (p.r - p.q - 0.5 * p.sigma * p.sigma) * dt;
            const Real D = std::exp(-p.r * dt);
            const Real b = c.sgn * std::log(c.H / p.S), k = c.sgn * std::log(c.K / p.S);
            const Real half_width = p.sigma * p.sigma * p.T + kDomainDeviations * p.sigma * std::sqrt(p.T) +
                                    kKernelDeviations * s;

            // The kernel D w_j phi((y_j - y_i - mu) / s) / s from node (p, a)
            // to node (p + d, a'): the panels are equal, so it depends on a and
            // on t = (d - d_first) 16 + a' only. Row a keeps the t where
            // |y_j - y_i - mu| <= reach, a contiguous range.
            const Real reach = kKernelDeviations * s;
            const std::int64_t d_first = static_cast<std::int64_t>(std::floor((mu - reach) / g.w)) - 1;
            const std::int64_t d_last = static_cast<std::int64_t>(std::ceil((mu + reach) / g.w)) + 1;
            const std::size_t n_t = static_cast<std::size_t>(d_last - d_first + 1) * kN;
            std::vector<Real> kernel(kN * n_t, 0.0);
            std::array<std::size_t, kN> t_lo{}, t_hi{};
            // d_first w - mu once, the small rest per entry: at a small vol
            // d w and mu are many s each, and rounding them per entry would
            // move the nodes by different fractions of s.
            const Real shift = static_cast<Real>(d_first) * g.w - mu;
            for (int a = 0; a < kN; ++a)
            {
                t_lo[a] = n_t;
                t_hi[a] = 0;
                for (std::size_t t = 0; t < n_t; ++t)
                {
                    const std::int64_t d = d_first + static_cast<std::int64_t>(t / kN);
                    const int a2 = static_cast<int>(t % kN);
                    const Real gap = shift + (static_cast<Real>(d - d_first) + 0.5 * (g.x[a2] - g.x[a])) * g.w;
                    if (std::abs(gap) > reach)
                        continue;
                    kernel[a * n_t + t] = D * 0.5 * g.w * g.weight[a2] * phi(gap / s) / s;
                    t_lo[a] = std::min(t_lo[a], t);
                    t_hi[a] = t + 1;
                }
            }
            // D Phi((b - y - mu) / s), the probability of dying over the next
            // interval: zero to the last bit beyond 40 deviations.
            auto dies = [&](Real y)
            {
                const Real u = (b - y - mu) / s;
                return u < -40.0 ? 0.0 : D * Phi(u);
            };

            // The value on the last monitoring date before maturity.
            Window win = window_for(g, (m - 1) * mu, half_width);
            std::vector<Real> v(win.size() * kN), next;
            for (std::int64_t pp = win.first; pp < win.last; ++pp)
                for (int a = 0; a < kN; ++a)
                    v[static_cast<std::size_t>(pp - win.first) * kN + a] =
                        last_interval<Real>(c, g.y(pp, a), p.S, b, k, mu, s, D);

            // From date t_{k+1} back to t_k, k = m - 2 .. 1; the rebate of a
            // path that dies on t_{k+1} is worth R e^{-r (T - t_{k+1})}.
            for (int date = m - 2; date >= 1; --date)
            {
                const Real rebate = c.R * std::exp(-p.r * (m - date - 1) * dt);
                const Window here = window_for(g, date * mu, half_width);
                next.assign(here.size() * kN, 0.0);
                const std::int64_t n_v = static_cast<std::int64_t>(v.size());
                for (std::int64_t pp = here.first; pp < here.last; ++pp)
                {
                    // Node t of a row sits at index base + t of v.
                    const std::int64_t base = (pp + d_first - win.first) * kN;
                    for (int a = 0; a < kN; ++a)
                    {
                        const std::int64_t lo_t = std::max<std::int64_t>(static_cast<std::int64_t>(t_lo[a]), -base);
                        const std::int64_t hi_t = std::min<std::int64_t>(static_cast<std::int64_t>(t_hi[a]), n_v - base);
                        const Real *row = kernel.data() + a * n_t;
                        Real sum = 0.0;
                        for (std::int64_t t = lo_t; t < hi_t; ++t)
                            sum += row[t] * v[static_cast<std::size_t>(base + t)];
                        const Real y = g.y(pp, a);
                        next[static_cast<std::size_t>(pp - here.first) * kN + a] =
                            c.R == 0.0 ? sum : sum + rebate * dies(y);
                    }
                }
                v.swap(next);
                win = here;
            }

            // From the first date back to the spot, y = 0, with the
            // derivatives in y of the kernel and of the death probability.
            const Real rebate = c.R * std::exp(-p.r * (m - 1) * dt);
            const Real s2 = s * s;
            // z = y - mu measured from the panel that holds mu: from the grid's
            // origin each node would carry its own rounding of |y| eps, which
            // at a small vol is a fraction of s that the Gaussian weights do
            // not average out (#589). One shared offset only shifts them all.
            const std::int64_t p_mu = static_cast<std::int64_t>(std::floor((mu - g.lo) / g.w));
            const Real offset_mu = (mu - g.lo) - static_cast<Real>(p_mu) * g.w;
            Real v0 = 0.0, d1 = 0.0, d2 = 0.0;
            for (std::int64_t pp = win.first; pp < win.last; ++pp)
                for (int a = 0; a < kN; ++a)
                {
                    const Real z = (static_cast<Real>(pp - p_mu) + 0.5 + 0.5 * g.x[a]) * g.w - offset_mu;
                    const Real gw = 0.5 * g.w * g.weight[a] * phi(z / s) / s *
                                    v[static_cast<std::size_t>(pp - win.first) * kN + a];
                    v0 += gw;
                    d1 += gw * z / s2;
                    d2 += gw * (z * z / s2 - 1.0) / s2;
                }
            const Real u = (b - mu) / s;
            v0 += rebate * Phi(u);
            d1 -= rebate * phi(u) / s;
            d2 -= rebate * u * phi(u) / s2;
            return {D * v0, D * d1, D * d2};
        }

        /// The vanilla plus the rebate at T, with its greeks: what a
        /// knock-in and its knock-out add up to.
        closed_form::Number vanilla_plus_rebate(const BarrierClosedFormTerms &t, const closed_form::Inputs &in)
        {
            using std::exp, std::log, std::sqrt;
            const closed_form::Number sd = in.sigma * sqrt(in.T);
            const closed_form::Number d1 = (log(in.S / t.strike) + (in.r - in.q) * in.T) / sd + 0.5 * sd;
            const Real w = t.is_call ? 1.0 : -1.0;
            const closed_form::Number vanilla =
                w * (in.S * exp(-in.q * in.T) * Phi(closed_form::Number(w * d1)) -
                     t.strike * exp(-in.r * in.T) * Phi(closed_form::Number(w * (d1 - sd))));
            return vanilla + t.rebate * exp(-in.r * in.T);
        }

        /// The grid of a contract, laid out once for its price and the bumped
        /// parameters of its greeks, so that they all see the same nodes: from
        /// the barrier (or out of reach below) to past every date's mean, for
        /// the base and the bumped drifts, vols and maturities.
        Grid grid_for(const Contract &c, const Parameters &p)
        {
            static const GaussLegendre16 rule;
            const Real dt = p.T / c.m, s = p.sigma * std::sqrt(dt);
            const Real sigma_max = p.sigma + 2.0 * std::min(1e-3, 0.25 * p.sigma);
            const Real T_max = p.T * (1.0 + 2e-3);
            const Real drift = (std::abs(p.r - p.q) + 2e-3 + 0.5 * sigma_max * sigma_max) * T_max;
            const Real reach = drift + sigma_max * sigma_max * T_max + kDomainDeviations * sigma_max * std::sqrt(T_max) +
                               2.0 * kKernelDeviations * s;
            const Real b = c.sgn * std::log(c.H / p.S);
            Grid g;
            g.lo = std::max(b, -reach);
            g.w = kPanelDeviations * s;
            g.panels = std::max<std::int64_t>(1, static_cast<std::int64_t>(std::ceil((reach - g.lo) / g.w)));
            // The rule's nodes are in decreasing order: walk them backwards.
            for (int i = 0; i < GaussLegendre16::kNodes; ++i)
            {
                g.x[i] = rule.node[GaussLegendre16::kNodes - 1 - i];
                g.weight[i] = rule.weight[GaussLegendre16::kNodes - 1 - i];
            }
            return g;
        }
    } // namespace

    PricingResult discrete_barrier_quadrature(const BarrierClosedFormTerms &t, int m, bool compute_greeks)
    {
        if (m < 1 || m > discrete_barrier::kMaxDates)
            throw std::invalid_argument("discrete_barrier_quadrature: between 1 and " +
                                        std::to_string(discrete_barrier::kMaxDates) + " monitoring dates");
        const bool up = t.type == BarrierType::UpAndIn || t.type == BarrierType::UpAndOut;
        const bool knock_in = t.type == BarrierType::UpAndIn || t.type == BarrierType::DownAndIn;
        // A spot on the wrong side of the barrier: the continuous formula's
        // answer (the discounted rebate, or the vanilla), with its greeks.
        if (up ? t.spot >= t.barrier : t.spot <= t.barrier)
            return barrier_closed_form(t, 0);
        // sigma = 0 (#545): the path S e^{(r - q) t} is monotone and the last
        // date is the maturity, so the dates see the barrier exactly when the
        // continuous monitoring does: the continuous formula's limit.
        if (t.vol == 0.0 && t.strike > 0.0 && t.maturity > 0.0)
            return barrier_closed_form(t, 0);
        if (!(t.strike > 0.0 && t.maturity > 0.0 && t.vol > 0.0))
            throw std::invalid_argument("discrete_barrier_quadrature: needs positive strike, maturity and vol");

        const Contract c{t.is_call, up ? -1.0 : 1.0, t.strike, t.barrier, t.rebate, m};
        PricingResult out;

        if (m == 1)
        {
            // One date, at maturity: a closed form, differentiated exactly.
            using closed_form::Number;
            using std::exp, std::log, std::sqrt;
            const auto x = closed_form::seed(t.spot, t.vol, t.rate, t.dividend, t.maturity);
            const Number s = x.sigma * sqrt(x.T);
            const Number mu = c.sgn * (x.r - x.q - 0.5 * x.sigma * x.sigma) * x.T;
            const Number b = c.sgn * log(t.barrier / x.S), k = c.sgn * log(t.strike / x.S);
            Number v = last_interval<Number>(c, Number(0.0), x.S, b, k, mu, s, exp(-x.r * x.T));
            if (knock_in)
                v = vanilla_plus_rebate(t, x) - v;
            closed_form::fill(out, v, 1.0);
            if (!compute_greeks)
                out.greeks = {};
        }
        else
        {
            const Parameters p{t.spot, t.vol, t.rate, t.dividend, t.maturity};
            const Grid g = grid_for(c, p);
            const Value v = knock_out(c, p, g);
            out.npv = v.v;
            if (compute_greeks)
            {
                // The spot moves y by sgn dS / S, the barrier stays.
                out.greeks.delta = c.sgn * v.dy / t.spot;
                out.greeks.gamma = (v.dyy - c.sgn * v.dy) / (t.spot * t.spot);
                // Five-point differences on the same nodes: their error is
                // O(h^4), where a central difference at h = 1e-4 left 2e-7
                // on rho (its h^2 V'''/6).
                auto derivative = [&](Real Parameters::*field, Real h)
                {
                    auto at = [&](Real e)
                    {
                        Parameters q = p;
                        q.*field += e;
                        return knock_out(c, q, g).v;
                    };
                    return (8.0 * (at(h) - at(-h)) - (at(2.0 * h) - at(-2.0 * h))) / (12.0 * h);
                };
                out.greeks.vega = derivative(&Parameters::sigma, std::min(1e-3, 0.25 * t.vol));
                out.greeks.rho = derivative(&Parameters::r, 1e-3);
                out.greeks.theta = -derivative(&Parameters::T, 1e-3 * t.maturity);
            }
            if (knock_in)
            {
                PricingResult parity;
                closed_form::fill(parity,
                                  vanilla_plus_rebate(t, closed_form::seed(t.spot, t.vol, t.rate, t.dividend,
                                                                           t.maturity)),
                                  1.0);
                out.npv = parity.npv - out.npv;
                if (compute_greeks)
                {
                    out.greeks.delta = *parity.greeks.delta - *out.greeks.delta;
                    out.greeks.gamma = *parity.greeks.gamma - *out.greeks.gamma;
                    out.greeks.vega = *parity.greeks.vega - *out.greeks.vega;
                    out.greeks.rho = *parity.greeks.rho - *out.greeks.rho;
                    out.greeks.theta = *parity.greeks.theta - *out.greeks.theta;
                }
            }
        }
        out.diagnostics = "Discrete barrier on " + std::to_string(m) +
                          " dates: backward quadrature of the Black-Scholes transition density";
        return out;
    }

} // namespace quantModeling
