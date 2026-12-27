#include "quantModeling/engines/analytic/heston_hull_white_exact.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <sstream>
#include <utility>

namespace quantModeling
{

    namespace
    {
        using C = std::complex<Real>;

        /// The values of u solved together: one lane each, plain loops over
        /// the lanes, which the compiler vectorises.
        constexpr std::size_t kLanes = 8;

        /// kLanes complex numbers, real and imaginary parts apart.
        struct Lanes
        {
            std::array<Real, kLanes> re, im;
        };

        Lanes uniform(Real x)
        {
            Lanes r;
            r.re.fill(x);
            r.im.fill(0.0);
            return r;
        }

        /// z - a b
        inline void sub_mul(Lanes &z, const Lanes &a, const Lanes &b)
        {
            for (std::size_t l = 0; l < kLanes; ++l)
            {
                const Real re = a.re[l] * b.re[l] - a.im[l] * b.im[l];
                const Real im = a.re[l] * b.im[l] + a.im[l] * b.re[l];
                z.re[l] -= re;
                z.im[l] -= im;
            }
        }

        inline Lanes divide(const Lanes &a, const Lanes &b)
        {
            Lanes r;
            for (std::size_t l = 0; l < kLanes; ++l)
            {
                const Real n = 1.0 / (b.re[l] * b.re[l] + b.im[l] * b.im[l]);
                r.re[l] = (a.re[l] * b.re[l] + a.im[l] * b.im[l]) * n;
                r.im[l] = (a.im[l] * b.re[l] - a.re[l] * b.im[l]) * n;
            }
            return r;
        }

        /// Weights of the first and second derivatives on three nodes: the
        /// centred ones inside, at either end the one-sided second-order
        /// first derivative (on nodes 0-2 or M-2 - M) and no second derivative.
        struct Node
        {
            Real v, sqrt_v;
            std::array<Real, 3> d1, d2;
        };

        std::vector<Node> grid(std::size_t M, Real v_max)
        {
            std::vector<Node> g(M + 1);
            for (std::size_t j = 0; j <= M; ++j)
            {
                const Real x = static_cast<Real>(j) / static_cast<Real>(M);
                g[j].v = v_max * x * x * x * x;
                g[j].sqrt_v = std::sqrt(g[j].v);
            }
            for (std::size_t j = 1; j < M; ++j)
            {
                const Real hm = g[j].v - g[j - 1].v, hp = g[j + 1].v - g[j].v;
                g[j].d1 = {-hp / (hm * (hm + hp)), (hp - hm) / (hm * hp), hm / (hp * (hm + hp))};
                g[j].d2 = {2.0 / (hm * (hm + hp)), -2.0 / (hm * hp), 2.0 / (hp * (hm + hp))};
            }
            const Real h1 = g[1].v - g[0].v, h2 = g[2].v - g[1].v;
            g[0].d1 = {-(2.0 * h1 + h2) / (h1 * (h1 + h2)), (h1 + h2) / (h1 * h2), -h1 / (h2 * (h1 + h2))};
            g[0].d2 = {0.0, 0.0, 0.0};
            const Real g1 = g[M - 1].v - g[M - 2].v, g2 = g[M].v - g[M - 1].v;
            g[M].d1 = {g2 / (g1 * (g1 + g2)), -(g1 + g2) / (g1 * g2), (g1 + 2.0 * g2) / (g2 * (g1 + g2))};
            g[M].d2 = {0.0, 0.0, 0.0};
            return g;
        }

        /// The far end of the grid. v_t is c(t) times a noncentral
        /// chi-square of noncentrality n, c = xi^2 (1 - e^{-kappa t}) / (4
        /// kappa), n c = v_0 e^{-kappa t}: past (sqrt(n) + sqrt(2 m))^2 c its
        /// tail is below ~e^{-m}. The mean's larger end stands for n c, m = 8:
        /// at most e^{-8} = 3e-4 of the law is past the end, where h is
        /// carried linearly, not lost (convergence in v_max: WP 34 "§ #769").
        Real far_variance(const HestonParams &p, Real T)
        {
            const Real c = -p.xi * p.xi * std::expm1(-p.kappa * T) / (4.0 * p.kappa);
            const Real mean_end = p.theta + (p.v0 - p.theta) * std::exp(-p.kappa * T);
            const Real root = std::sqrt(std::max(p.v0, mean_end)) + std::sqrt(2.0 * 8.0 * c);
            return root * root;
        }

        /// Heston's C(u, tau), the coefficient of v_0.
        C heston_c(Real u, Real tau, const HestonParams &p)
        {
            const C i(0.0, 1.0);
            const C beta = p.kappa - i * p.rho * p.xi * u;
            const C dd = p.xi * p.xi * C(u * u, u);
            const C D = std::sqrt(beta * beta + dd);
            const C beta_minus_D = -dd / (beta + D); // no cancellation as xi -> 0
            const C G = beta_minus_D / (beta + D);
            const C e = std::exp(-D * tau);
            return beta_minus_D / (p.xi * p.xi) * (1.0 - e) / (1.0 - G * e);
        }

        /// Cubic Lagrange interpolation of f at v_0.
        Lanes at(const std::vector<Node> &g, const std::vector<Lanes> &f, Real v0)
        {
            const std::size_t M = g.size() - 1;
            std::size_t above = 0;
            while (above < M && g[above].v < v0)
                ++above;
            const std::size_t first = std::min(above < 2 ? 0 : above - 2, M - 3);
            Lanes out = uniform(0.0);
            for (std::size_t i = first; i < first + 4; ++i)
            {
                Real w = 1.0;
                for (std::size_t k = first; k < first + 4; ++k)
                    if (k != i)
                        w *= (v0 - g[k].v) / (g[i].v - g[k].v);
                for (std::size_t l = 0; l < kLanes; ++l)
                {
                    out.re[l] += w * f[i].re[l];
                    out.im[l] += w * f[i].im[l];
                }
            }
            return out;
        }

        /// One solve on M cells and N steps for kLanes values of u: h(T, v_0)
        /// - 1, or ln h(T, v_0) with `logarithm`. Both are 0 at tau = 0.
        Lanes solve(const std::array<Real, kLanes> &u, const HestonParams &p, const HullWhiteRatesForEquity &r, Real T,
                    std::size_t M, std::size_t N, bool control, bool logarithm)
        {
            const std::vector<Node> g = grid(M, far_variance(p, T));
            std::vector<Lanes> h(M + 1, uniform(0.0)), cp(M + 1), dp(M + 1);
            const Real xi2 = p.xi * p.xi;

            Real tau0 = 0.0;
            for (std::size_t n = 0; n < N; ++n)
            {
                const Real x = static_cast<Real>(n + 1) / static_cast<Real>(N);
                const Real tau1 = T * x * x, tau = 0.5 * (tau0 + tau1), half = 0.5 * (tau1 - tau0);
                const Real s = -r.sigma * std::expm1(-r.mean_reversion * tau) / r.mean_reversion;
                tau0 = tau1;

                // Per u: C, and the coefficients of sqrt(v) and v in the potential.
                Lanes cc, pot_sqrt, pot_v;
                for (std::size_t l = 0; l < kLanes; ++l)
                {
                    const C iu(0.0, u[l]);
                    const C c = control ? heston_c(u[l], tau, p) : C(0.0);
                    const C q = iu * (iu - 1.0);
                    const C ps = s * (r.rho_variance * p.xi * (iu - 1.0) * c + r.rho_spot * q);
                    const C pv = control ? C(0.0) : 0.5 * q;
                    cc.re[l] = c.real(), cc.im[l] = c.imag();
                    pot_sqrt.re[l] = ps.real(), pot_sqrt.im[l] = ps.imag();
                    pot_v.re[l] = pv.real(), pot_v.im[l] = pv.imag();
                }

                // Row j of half x L (lo, di, up on the node's own three
                // nodes) into I - half L, and the known side. L 1, the
                // potential, is a source: the unknown is h - 1, or ln h.
                const auto row = [&](std::size_t j, std::size_t first, std::size_t self, std::array<Lanes, 3> &a,
                                     Lanes &rhs)
                {
                    const Node &nd = g[j];
                    const Real drift0 = p.kappa * (p.theta - nd.v) - r.rho_variance * p.xi * s * nd.sqrt_v;
                    const Real drift_u = p.xi * (p.rho * nd.v + r.rho_variance * s * nd.sqrt_v);
                    const Real diff = 0.5 * xi2 * nd.v;
                    Lanes mu;
                    for (std::size_t l = 0; l < kLanes; ++l)
                    {
                        mu.re[l] = half * (drift0 + xi2 * nd.v * cc.re[l]);
                        mu.im[l] = half * (u[l] * drift_u + xi2 * nd.v * cc.im[l]);
                    }
                    Lanes pot;
                    rhs = h[j];
                    for (std::size_t l = 0; l < kLanes; ++l)
                    {
                        pot.re[l] = half * (nd.sqrt_v * pot_sqrt.re[l] + nd.v * pot_v.re[l]);
                        pot.im[l] = half * (nd.sqrt_v * pot_sqrt.im[l] + nd.v * pot_v.im[l]);
                        rhs.re[l] += 2.0 * pot.re[l];
                        rhs.im[l] += 2.0 * pot.im[l];
                    }
                    if (logarithm)
                    {
                        // w_v^2 = 2 p w_v - p^2, p the slope at the step's start.
                        Lanes p_v = uniform(0.0);
                        for (std::size_t k = 0; k < 3; ++k)
                            for (std::size_t l = 0; l < kLanes; ++l)
                            {
                                p_v.re[l] += nd.d1[k] * h[first + k].re[l];
                                p_v.im[l] += nd.d1[k] * h[first + k].im[l];
                            }
                        for (std::size_t l = 0; l < kLanes; ++l)
                        {
                            const Real pr = p_v.re[l], pi = p_v.im[l];
                            mu.re[l] += 2.0 * half * diff * pr;
                            mu.im[l] += 2.0 * half * diff * pi;
                            rhs.re[l] -= 2.0 * half * diff * (pr * pr - pi * pi);
                            rhs.im[l] -= 4.0 * half * diff * pr * pi;
                        }
                    }
                    for (std::size_t k = 0; k < 3; ++k)
                    {
                        const Lanes &hk = h[first + k];
                        for (std::size_t l = 0; l < kLanes; ++l)
                        {
                            Real re = mu.re[l] * nd.d1[k] + half * diff * nd.d2[k], im = mu.im[l] * nd.d1[k];
                            if (k == self && !logarithm)
                            {
                                re += pot.re[l];
                                im += pot.im[l];
                            }
                            rhs.re[l] += re * hk.re[l] - im * hk.im[l];
                            rhs.im[l] += re * hk.im[l] + im * hk.re[l];
                            a[k].re[l] = (k == self ? 1.0 : 0.0) - re;
                            a[k].im[l] = -im;
                        }
                    }
                };

                // Row 0 reaches node 2 and row M node M - 2: row 1 and row
                // M - 1 eliminate them, which leaves a tridiagonal system.
                std::array<Lanes, 3> a, b;
                Lanes rhs, rhs_b;
                row(0, 0, 0, a, rhs);
                row(1, 0, 1, b, rhs_b);
                {
                    const Lanes f = divide(a[2], b[2]);
                    sub_mul(a[0], f, b[0]);
                    sub_mul(a[1], f, b[1]);
                    sub_mul(rhs, f, rhs_b);
                }
                cp[0] = divide(a[1], a[0]);
                dp[0] = divide(rhs, a[0]);
                for (std::size_t j = 1; j < M; ++j)
                {
                    if (j == 1)
                        a = b, rhs = rhs_b;
                    else
                        row(j, j - 1, 1, a, rhs);
                    if (j == M - 1)
                        b = a, rhs_b = rhs;
                    sub_mul(a[1], a[0], cp[j - 1]);
                    sub_mul(rhs, a[0], dp[j - 1]);
                    cp[j] = divide(a[2], a[1]);
                    dp[j] = divide(rhs, a[1]);
                }
                row(M, M - 2, 2, a, rhs);
                {
                    const Lanes f = divide(a[0], b[0]);
                    sub_mul(a[1], f, b[1]);
                    sub_mul(a[2], f, b[2]);
                    sub_mul(rhs, f, rhs_b);
                }
                sub_mul(a[2], a[1], cp[M - 1]);
                sub_mul(rhs, a[1], dp[M - 1]);
                h[M] = divide(rhs, a[2]);
                for (std::size_t j = M; j-- > 0;)
                {
                    h[j] = dp[j];
                    sub_mul(h[j], cp[j], h[j + 1]);
                }
            }

            return at(g, h, p.v0);
        }

        void check(const HestonParams &p, const HullWhiteRatesForEquity &r, Real ttm,
                   const HestonHullWhitePdeSettings &settings)
        {
            if (!(ttm > 0.0))
                throw InvalidInput("Heston-Hull-White: the maturity must be > 0");
            if (!(r.mean_reversion > 0.0) || !(r.sigma >= 0.0))
                throw InvalidInput("Heston-Hull-White: the mean reversion must be > 0 and sigma_r >= 0");
            if (!(p.kappa > 0.0) || !(p.theta > 0.0) || !(p.v0 >= 0.0))
                throw InvalidInput("Heston-Hull-White: kappa and theta must be > 0 and v0 >= 0");
            if (!(p.xi >= kHhwExactMinVolOfVol))
                throw InvalidInput("Heston-Hull-White: the PDE in v needs xi >= 0.05");
            if (settings.cells < 4 || settings.steps < 1)
                throw InvalidInput("Heston-Hull-White: at least 4 cells in v and 1 time step");
        }

        /// The factor left out of the PDE: Heston's function (with the
        /// control) times exp(iu (iu - 1) / 2 int_0^T s^2).
        C closed_form_factor(Real u, const HestonParams &p, const HullWhiteRatesForEquity &r, Real T, bool control)
        {
            const Real a = r.mean_reversion, BT = -std::expm1(-a * T) / a;
            const Real int_b2 = (T - 2.0 * BT - std::expm1(-2.0 * a * T) / (2.0 * a)) / (a * a);
            const C iu(0.0, u);
            const C bond = std::exp(0.5 * iu * (iu - 1.0) * r.sigma * r.sigma * int_b2);
            return control ? bond * heston_log_return_characteristic_function(u, T, p) : bond;
        }

        /// h(T, v_0) at every u, and what the extrapolation added to it: 0
        /// without extrapolation.
        struct Extrapolated
        {
            std::vector<C> value;
            std::vector<C> step;
        };

        Extrapolated correction(const std::vector<Real> &u, const HestonParams &heston,
                                const HullWhiteRatesForEquity &rates, Real ttm,
                                const HestonHullWhitePdeSettings &settings)
        {
            check(heston, rates, ttm, settings);
            Extrapolated out{std::vector<C>(u.size()), std::vector<C>(u.size(), C(0.0))};
            for (std::size_t first = 0; first < u.size(); first += kLanes)
            {
                const std::size_t n = std::min(kLanes, u.size() - first);
                std::array<Real, kLanes> block;
                for (std::size_t l = 0; l < kLanes; ++l)
                    block[l] = u[first + std::min(l, n - 1)];
                const auto solved = [&](std::size_t finer)
                {
                    return solve(block, heston, rates, ttm, finer * settings.cells, finer * settings.steps,
                                 settings.heston_control, settings.logarithm);
                };
                const Lanes coarse = solved(1), fine = settings.extrapolate ? solved(2) : coarse;
                for (std::size_t l = 0; l < n; ++l)
                {
                    // On h itself, or on ln h.
                    const C step((fine.re[l] - coarse.re[l]) / 3.0, (fine.im[l] - coarse.im[l]) / 3.0);
                    const C value(fine.re[l] + (fine.re[l] - coarse.re[l]) / 3.0, fine.im[l] + (fine.im[l] - coarse.im[l]) / 3.0);
                    out.value[first + l] = settings.logarithm ? std::exp(value) : 1.0 + value;
                    out.step[first + l] = settings.logarithm ? std::exp(value) - std::exp(value - step) : step;
                }
            }
            return out;
        }

        /// The same for phi.
        Extrapolated characteristic_function(const std::vector<Real> &u, const HestonParams &heston,
                                             const HullWhiteRatesForEquity &rates, Real ttm,
                                             const HestonHullWhitePdeSettings &settings)
        {
            Extrapolated phi = correction(u, heston, rates, ttm, settings);
            for (std::size_t i = 0; i < u.size(); ++i)
            {
                const C factor = closed_form_factor(u[i], heston, rates, ttm, settings.heston_control);
                phi.value[i] *= factor;
                phi.step[i] *= factor;
            }
            return phi;
        }

        /// The puts of one series, and the most that the extrapolation moves
        /// one of them, in bp of implied vol at the money: infinite where one
        /// is not finite. Then what the terms left out may be worth.
        struct Series
        {
            std::vector<Real> puts;
            Real moved_bp;
            Real left_bp;
        };

        Series series(COSGrid grid, const H1LinearHWCharacteristicFunction &linear, Real forward,
                      const std::vector<Real> &strikes, Real ttm, Real discount_factor, const HestonParams &heston,
                      const HullWhiteRatesForEquity &rates, const HestonHullWhitePdeSettings &pde)
        {
            std::vector<C> phi(grid.n_terms, C(1.0));
            std::vector<C> step(grid.n_terms, C(0.0)); // the extrapolation's part of phi
            // `decaying`: the first terms, up to where |phi| stops falling.
            const auto puts = [&](std::size_t decaying)
            {
                const std::vector<C> read(phi.begin(), phi.begin() + static_cast<std::ptrdiff_t>(decaying));
                Series out{cos_unfloored_puts(grid, phi, forward, strikes, discount_factor), 0.0,
                           cos_truncation_error(grid, read) / one_bp_at_the_money(ttm)};
                // The series is linear in phi: this is the extrapolation's part
                // of the price.
                const std::vector<Real> moved = cos_unfloored_puts(grid, step, forward, strikes, discount_factor);
                for (std::size_t j = 0; j < strikes.size(); ++j)
                {
                    const Real bp = std::abs(moved[j]) / (one_bp_at_the_money(ttm) * discount_factor * strikes[j]);
                    if (!std::isfinite(bp) || !std::isfinite(out.puts[j]))
                        out.moved_bp = std::numeric_limits<Real>::infinity();
                    out.moved_bp = std::max(out.moved_bp, bp);
                }
                return out;
            };
            const Real tol = pde.cutoff_tolerance;
            const auto worth_nothing = [&](std::size_t last, Real modulus)
            { return 4.0 / std::numbers::pi_v<Real> * modulus / grid.omega(last) <= tol; };
            const auto cut = [&](std::size_t n)
            {
                grid.n_terms = n;
                phi.resize(n);
                step.resize(n);
            };
            std::size_t k = 1;                              // phi(0) = 1
            bool solved = heston.xi < kHhwExactMinVolOfVol; // the stand-in alone
            while (k < grid.n_terms && !solved)
            {
                const std::size_t n = std::min(kLanes, grid.n_terms - k);
                std::vector<Real> u(n);
                for (std::size_t l = 0; l < n; ++l)
                    u[l] = grid.omega(k + l);
                const auto [exact, moved] = characteristic_function(u, heston, rates, ttm, pde);
                std::copy(moved.begin(), moved.end(), step.begin() + static_cast<std::ptrdiff_t>(k));
                Real gap = 0.0, last = 1.0, modulus = 0.0;
                for (std::size_t l = 0; l < n; ++l)
                {
                    phi[k + l] = exact[l];
                    const C stand_in = linear(u[l]);
                    gap = std::max(gap, std::abs(exact[l] - stand_in));
                    modulus = std::max(modulus, std::abs(exact[l]));
                    last = std::abs(stand_in);
                }
                k += n;
                solved = 2.0 * gap / (std::numbers::pi_v<Real> * u.back()) <= pde.cutoff_tolerance && last <= std::exp(-2.0);
                // The stand-in is no approximation here, and the transform has
                // vanished: the series has converged. The PDE's next terms would
                // not only cost time: some grow, and the price is then refused.
                if (!solved && worth_nothing(k - 1, modulus))
                {
                    cut(k);
                    return puts(k);
                }
            }
            // The stand-in's tail, while what it regains above its smallest
            // modulus, the turn, is worth less than the tolerance (a put's cosine
            // coefficients are at most 4 / ((b - a) u^2)). A NaN has grown.
            const Real scale = 4.0 / std::numbers::pi_v<Real> * grid.omega(1);
            Real least = k > 1 ? std::abs(linear(grid.omega(k - 1))) : 1.0, growth = 0.0;
            std::size_t turn = k;
            bool grows = false;
            for (; k < grid.n_terms && !grows; ++k)
            {
                const Real u = grid.omega(k);
                phi[k] = linear(u);
                const Real modulus = std::abs(phi[k]);
                if (modulus < least)
                {
                    least = modulus;
                    turn = k;
                }
                else
                {
                    growth += scale * (modulus - least) / (u * u);
                    grows = !(growth <= tol);
                }
            }
            if (!grows) // the terms past the turn are worth less than tol
                return puts(std::min(turn + 1, grid.n_terms));

            // Past the turn the stand-in's transform is no longer one of a
            // distribution. The series stops there if it has converged; if not,
            // the PDE's terms, until they are worth nothing. Below its smallest
            // xi the PDE refuses. Converged, its terms are not used: on a coarse
            // grid they can grow in turn, at a small xi and a large u.
            bool finished = worth_nothing(turn, least);
            k = finished ? turn + 1 : turn;
            while (k < grid.n_terms && !finished)
            {
                const std::size_t n = std::min(kLanes, grid.n_terms - k);
                std::vector<Real> u(n);
                for (std::size_t l = 0; l < n; ++l)
                    u[l] = grid.omega(k + l);
                const auto [exact, moved] = characteristic_function(u, heston, rates, ttm, pde);
                std::copy(moved.begin(), moved.end(), step.begin() + static_cast<std::ptrdiff_t>(k));
                std::copy(exact.begin(), exact.end(), phi.begin() + static_cast<std::ptrdiff_t>(k));
                k += n;
                finished = worth_nothing(k - 1, std::abs(exact.back()));
            }
            cut(k);
            return puts(k);
        }

        /// What a series may move by in the extrapolation, bp of vol at the
        /// money: above the first it is solved again, above the second it is
        /// no price. Nor is it one where the cap on the terms leaves out more
        /// than the second (issue 851): no finer grid helps there.
        constexpr Real kRefineAboveBp = 0.1, kRefuseAboveBp = 0.3;
    } // namespace

    std::vector<C> hhw_exact_correction(const std::vector<Real> &u, const HestonParams &heston,
                                        const HullWhiteRatesForEquity &rates, Real ttm,
                                        const HestonHullWhitePdeSettings &settings)
    {
        return correction(u, heston, rates, ttm, settings).value;
    }

    std::vector<C> hhw_exact_characteristic_function(const std::vector<Real> &u, const HestonParams &heston,
                                                     const HullWhiteRatesForEquity &rates, Real ttm,
                                                     const HestonHullWhitePdeSettings &settings)
    {
        return characteristic_function(u, heston, rates, ttm, settings).value;
    }

    std::vector<Real> hhw_exact_cos_prices(Real forward, const std::vector<Real> &strikes, Real ttm,
                                           Real discount_factor, const HestonParams &heston,
                                           const HullWhiteRatesForEquity &rates, bool is_call,
                                           const HestonCOSSettings &settings, const HestonHullWhitePdeSettings &pde)
    {
        std::vector<Real> puts =
            hhw_exact_unfloored_puts(forward, strikes, ttm, discount_factor, heston, rates, settings, pde);
        if (first_put_outside_its_bounds(puts, forward, strikes, ttm, discount_factor) < puts.size())
        {
            std::ostringstream m;
            m << "Heston-Hull-White, exact route: no price, "
              << (heston.xi < kHhwExactMinVolOfVol
                      ? "the vol of vol is below 0.05, where the PDE in v is not solved, and the linear approximation used "
                        "instead is not accurate enough or its series has not converged"
                      : "the PDE in v or the series has not converged")
              << " (T = " << ttm
              << ", v0 = " << heston.v0 << ", kappa = " << heston.kappa << ", theta = " << heston.theta
              << ", xi = " << heston.xi << ", sigma_r = " << rates.sigma << ", rho_{S,r} = " << rates.rho_spot << ")";
            throw InvalidInput(m.str());
        }
        return cos_prices_from_puts(std::move(puts), forward, strikes, discount_factor, is_call);
    }

    std::vector<Real> hhw_exact_unfloored_puts(Real forward, const std::vector<Real> &strikes, Real ttm,
                                               Real discount_factor, const HestonParams &heston,
                                               const HullWhiteRatesForEquity &rates, const HestonCOSSettings &settings,
                                               const HestonHullWhitePdeSettings &pde)
    {
        const H1LinearHWCharacteristicFunction linear(heston, rates, ttm);
        // Below the PDE's smallest xi the stand-in is all there is (issue 854).
        if (heston.xi < kHhwExactMinVolOfVol && !(1e4 * linear.vol_error_estimate() <= kRefuseAboveBp))
            return std::vector<Real>(strikes.size(), std::numeric_limits<Real>::quiet_NaN());
        const COSGrid grid = cos_grid([&linear](Real u)
                                      { return linear(u); }, settings);
        const auto one_series = [&](const HestonHullWhitePdeSettings &q)
        { return series(grid, linear, forward, strikes, ttm, discount_factor, heston, rates, q); };
        Series best = one_series(pde);
        if (pde.refine && pde.extrapolate && heston.xi >= kHhwExactMinVolOfVol)
        {
            HestonHullWhitePdeSettings q = pde;
            for (const auto &[logarithm, finer] : {std::pair{true, 1}, {true, 2}, {true, 4}, {false, 4}})
            {
                if (best.moved_bp <= kRefineAboveBp)
                    break;
                q.logarithm = logarithm;
                q.cells = pde.cells * finer;
                q.steps = pde.steps * finer;
                Series other = one_series(q);
                if (other.moved_bp < best.moved_bp)
                    best = std::move(other);
            }
        }
        if (!(best.moved_bp <= kRefuseAboveBp && best.left_bp <= kRefuseAboveBp))
            best.puts.assign(strikes.size(), std::numeric_limits<Real>::quiet_NaN());
        return best.puts;
    }

} // namespace quantModeling
