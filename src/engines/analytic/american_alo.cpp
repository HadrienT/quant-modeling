#include "quantModeling/engines/analytic/american_alo.hpp"

#include "quantModeling/models/equity/local_vol_model.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

// Andersen, Lake and Offengenden (2016), Section 5 (references below are to
// that paper's equations). Notation: tau is the time to maturity, u in [0,
// tau] the integration variable, s = tau - u.

namespace quantModeling
{
    namespace
    {
        constexpr Real kPi = 3.14159265358979323846;
        constexpr Real kInvSqrt2Pi = 0.39894228040143267794;
        constexpr Real kInvSqrt2 = 0.70710678118654752440;

        Real Phi(Real x)
        {
            return 0.5 * std::erfc(-x * kInvSqrt2);
        }
        Real phi(Real x)
        {
            return kInvSqrt2Pi * std::exp(-0.5 * x * x);
        }

        /// A rule on (-1, 1), each node carried as 1 + y and 1 - y so that both
        /// ends keep their relative precision: y -> -1 is u -> tau (the kernel's
        /// end), y -> 1 is u -> 0 (where the boundary is least regular).
        struct Rule
        {
            std::vector<Real> opy, omy, w;
        };

        Rule gauss_legendre(int count)
        {
            if (count < 1)
                throw InvalidInput("ALO: Gauss-Legendre needs at least one node");
            Rule rule;
            rule.opy.resize(static_cast<std::size_t>(count));
            rule.omy.resize(static_cast<std::size_t>(count));
            rule.w.resize(static_cast<std::size_t>(count));
            const Real nn = static_cast<Real>(count);
            for (int i = 0; i < count; ++i)
            {
                // Newton on P_count from Tricomi's first guess; theta is kept so
                // that 1 -/+ y = 2 sin^2 / cos^2 (theta / 2) is exact.
                Real theta = kPi * (static_cast<Real>(i) + 0.75) / (nn + 0.5);
                Real dp = 0.0;
                for (int it = 0; it < 100; ++it)
                {
                    const Real y = std::cos(theta);
                    Real p0 = 1.0, p1 = y;
                    for (int k = 2; k <= count; ++k)
                    {
                        const Real kk = static_cast<Real>(k);
                        const Real p2 = ((2.0 * kk - 1.0) * y * p1 - (kk - 1.0) * p0) / kk;
                        p0 = p1;
                        p1 = p2;
                    }
                    // P'_n(y) = n (y P_n - P_{n-1}) / (y^2 - 1); in theta, dP/dtheta = -sin(theta) P'.
                    const Real st = std::sin(theta);
                    dp = nn * (y * p1 - p0) / (y * y - 1.0);
                    const Real step = p1 / (-st * dp);
                    theta -= step;
                    if (std::abs(step) < 1e-16)
                        break;
                }
                const Real y = std::cos(theta);
                Real p0 = 1.0, p1 = y;
                for (int k = 2; k <= count; ++k)
                {
                    const Real kk = static_cast<Real>(k);
                    const Real p2 = ((2.0 * kk - 1.0) * y * p1 - (kk - 1.0) * p0) / kk;
                    p0 = p1;
                    p1 = p2;
                }
                dp = nn * (y * p1 - p0) / (y * y - 1.0);
                const Real half_s = std::sin(0.5 * theta), half_c = std::cos(0.5 * theta);
                const auto idx = static_cast<std::size_t>(i);
                rule.omy[idx] = 2.0 * half_s * half_s;
                rule.opy[idx] = 2.0 * half_c * half_c;
                rule.w[idx] = 2.0 / ((1.0 - y * y) * dp * dp);
            }
            return rule;
        }

        /// Tanh-sinh on about `count` nodes: t = k h, |t| <= 3.2, y = tanh(pi / 2 sinh t).
        Rule tanh_sinh(int count)
        {
            const int half = std::max(1, (count - 1) / 2);
            const Real h = 3.2 / static_cast<Real>(half);
            Rule rule;
            for (int k = -half; k <= half; ++k)
            {
                const Real t = static_cast<Real>(k) * h;
                const Real s = 0.5 * kPi * std::sinh(t);
                const Real ch = std::cosh(s);
                const Real w = h * 0.5 * kPi * std::cosh(t) / (ch * ch);
                if (!(w > 1e-300))
                    continue;
                rule.opy.push_back(2.0 / (1.0 + std::exp(-2.0 * s)));
                rule.omy.push_back(2.0 / (1.0 + std::exp(2.0 * s)));
                rule.w.push_back(w);
            }
            return rule;
        }

        Rule make_rule(AloQuadrature quadrature, int count)
        {
            return quadrature == AloQuadrature::GaussLegendre ? gauss_legendre(count) : tanh_sinh(count);
        }

        /// The perpetual put's boundary (eq. 32): K lambda / (lambda - 1), lambda
        /// the negative root of sigma^2 / 2 lambda (lambda - 1) + (r - q) lambda - r.
        Real perpetual_boundary(Real K, Real r, Real q, Real sigma)
        {
            const Real s2 = sigma * sigma;
            const Real b = r - q - 0.5 * s2;
            const Real lambda = (-b - std::sqrt(b * b + 2.0 * s2 * r)) / s2;
            return K * lambda / (lambda - 1.0);
        }

        /// Black-Scholes European put: value, delta, gamma.
        struct Euro
        {
            Real v, delta, gamma;
        };

        Euro european_put(Real S, Real K, Real tau, Real r, Real q, Real sigma)
        {
            const Real sd = sigma * std::sqrt(tau);
            const Real dp = (std::log(S / K) + (r - q) * tau) / sd + 0.5 * sd;
            const Real dm = dp - sd;
            const Real dq = std::exp(-q * tau), dr = std::exp(-r * tau);
            return {K * dr * Phi(-dm) - S * dq * Phi(-dp), -dq * Phi(-dp), dq * phi(dp) / (S * sd)};
        }
    } // namespace

    Real AloBoundary::H(Real sqrt_tau) const
    {
        const Real z = 2.0 * sqrt_tau / sqrt_tau_max - 1.0;
        const std::size_t n = a.size() - 1;
        Real b1 = 0.0, b2 = 0.0;
        for (std::size_t k = n; k >= 1; --k)
        {
            const Real b = a[k] + 2.0 * z * b1 - b2;
            b2 = b1;
            b1 = b;
        }
        return a[0] + z * b1 - b2;
    }

    Real AloBoundary::operator()(Real tau) const
    {
        if (!(tau > 0.0))
            return X;
        return X * std::exp(-std::sqrt(std::max(H(std::sqrt(tau)), 0.0)));
    }

    namespace
    {
        /// The collocation grid (50), (54): tau_i = x_i^2, x_i on the Chebyshev
        /// extrema of [0, sqrt(tau_max)].
        std::vector<Real> collocation_grid(int n, Real tau_max)
        {
            std::vector<Real> tau(static_cast<std::size_t>(n) + 1);
            for (std::size_t i = 0; i < tau.size(); ++i)
            {
                const Real x = 0.5 * std::sqrt(tau_max) * (1.0 - std::cos(kPi * static_cast<Real>(i) / n));
                tau[i] = x * x;
            }
            return tau;
        }

        /// The Chebyshev interpolant (51) of H = ln(B / X)^2 through the n + 1
        /// node values: a_k = (2 / n) sum''_j f(cos(j pi / n)) cos(j k pi / n),
        /// the nodes being z_i = -cos(i pi / n), so f(cos(j pi / n)) = H_{n - j}.
        void fit(AloBoundary &bd, const std::vector<Real> &B, const std::vector<Real> &cosines)
        {
            const std::size_t nodes = B.size(), n = nodes - 1;
            std::vector<Real> Hn(nodes);
            for (std::size_t i = 0; i < nodes; ++i)
            {
                const Real g = std::log(std::min(B[i], bd.X) / bd.X);
                Hn[i] = g * g;
            }
            bd.a.assign(nodes, 0.0);
            for (std::size_t k = 0; k < nodes; ++k)
            {
                Real sum = 0.0;
                for (std::size_t j = 0; j < nodes; ++j)
                {
                    const Real weight = (j == 0 || j == n) ? 0.5 : 1.0;
                    sum += weight * Hn[n - j] * cosines[(j * k) % (2 * n)];
                }
                bd.a[k] = 2.0 * sum / static_cast<Real>(n);
            }
            bd.a[0] *= 0.5;
            bd.a[n] *= 0.5;
        }

        struct Problem
        {
            Real K, r, q, sigma;
        };

        /// The Jacobi-Newton iteration (41) of one fixed point system from the
        /// node values B (updated in place), until the boundary moves by less
        /// than `tolerance` (relative to X) or `max_iterations` have run, or,
        /// with `give_up_when_cycling`, it still cycles at the smallest step.
        /// Returns the last move.
        Real iterate(AloBoundary &bd, std::vector<Real> &B, AloSystem system, const Problem &pb,
                     const std::vector<Real> &tau, const Rule &rule, int max_iterations, Real tolerance,
                     bool give_up_when_cycling = false)
        {
            const Real K = pb.K, r = pb.r, q = pb.q, sigma = pb.sigma, X = bd.X;
            const std::size_t nodes = tau.size(), n = nodes - 1, l = rule.w.size();
            std::vector<Real> cosines(2 * n);
            for (std::size_t j = 0; j < cosines.size(); ++j)
                cosines[j] = std::cos(kPi * static_cast<Real>(j) / static_cast<Real>(n));

            // What does not change between iterations, per (node i, quadrature
            // node k): s = tau - u, sqrt(u) (the boundary's argument), sqrt(s),
            // the growth factors and the Jacobian du = tau (1 + y) / 2 dy.
            const std::size_t cells = n * l;
            std::vector<Real> s(cells), root_u(cells), root_s(cells), inv_sd(cells), eq(cells), er(cells), jac(cells);
            // T_k at each cell's interpolation argument, so that H there is a
            // dot product with the coefficients (the Clenshaw recurrence (53)
            // is a chain of dependent operations; this vectorises).
            std::vector<Real> cheb(cells * nodes);
            for (std::size_t i = 1; i < nodes; ++i)
                for (std::size_t k = 0; k < l; ++k)
                {
                    const std::size_t c = (i - 1) * l + k;
                    const Real opy = rule.opy[k];
                    const Real u = 0.25 * tau[i] * rule.omy[k] * (2.0 + opy); // tau (1 - y)(3 + y) / 4
                    s[c] = 0.25 * tau[i] * opy * opy;
                    root_u[c] = std::sqrt(u);
                    root_s[c] = 0.5 * std::sqrt(tau[i]) * opy;
                    inv_sd[c] = 1.0 / (sigma * root_s[c]);
                    eq[c] = std::exp(q * u);
                    er[c] = std::exp(r * u);
                    jac[c] = 0.5 * tau[i] * opy;
                    const Real z = 2.0 * root_u[c] / bd.sqrt_tau_max - 1.0;
                    Real *T = &cheb[c * nodes];
                    T[0] = 1.0;
                    T[1] = z;
                    for (std::size_t k2 = 2; k2 < nodes; ++k2)
                        T[k2] = 2.0 * z * T[k2 - 1] - T[k2 - 2];
                }

            const Real s2 = sigma * sigma;
            const Real drift = r - q + 0.5 * s2;
            const Real lnX = std::log(X);
            // eta of (41). A step that moves the boundary more than the one
            // before, twice in a row, halves it: the iteration of system A can
            // cycle when the drift dominates (Section 6.2), and so can short
            // maturities at high volatility.
            Real eta = 1.0, previous = std::numeric_limits<Real>::infinity(), change = previous;
            int rising = 0, falling = 0;
            bool converged = false;
            bd.system = system;
            std::vector<Real> lnBu(cells);
            std::vector<Real> g(B);
            for (int it = 1; it <= max_iterations; ++it)
            {
                fit(bd, B, cosines);
                for (std::size_t c = 0; c < cells; ++c)
                {
                    const Real *T = &cheb[c * nodes];
                    Real H = 0.0;
                    for (std::size_t k2 = 0; k2 < nodes; ++k2)
                        H += bd.a[k2] * T[k2];
                    lnBu[c] = lnX - std::sqrt(std::max(H, 0.0));
                }
                change = 0.0;
                for (std::size_t i = 1; i < nodes; ++i)
                {
                    const Real t = tau[i], b = B[i], sq = std::sqrt(t), lnb = std::log(b);
                    Real I1 = 0.0, I2 = 0.0, I3 = 0.0;
                    for (std::size_t k = 0; k < l; ++k)
                    {
                        const std::size_t c = (i - 1) * l + k;
                        if (!(s[c] > 0.0))
                            continue;
                        const Real dp = (lnb - lnBu[c] + drift * s[c]) * inv_sd[c];
                        const Real dm = dp - sigma * root_s[c];
                        const Real w = rule.w[k];
                        if (system == AloSystem::A)
                        {
                            I1 += w * eq[c] * jac[c] * Phi(dp); // K1 (44)
                            I2 += w * eq[c] * phi(dp);          // K2 (45), times sqrt(tau) / sigma below
                            I3 += w * er[c] * phi(dm);          // K3 (46), likewise
                        }
                        else
                        {
                            I1 += w * er[c] * jac[c] * Phi(dm); // integral of (23)
                            I2 += w * eq[c] * jac[c] * Phi(dp); // integral of (24)
                        }
                    }
                    const Real sd = sigma * sq;
                    const Real dp0 = (lnb - std::log(K) + drift * t) / sd;
                    const Real dm0 = dp0 - sd;
                    const Real Kstar = K * std::exp(-(r - q) * t);
                    Real N, D, Nd, Dd;
                    if (system == AloSystem::A)
                    {
                        // (21)-(22) and the derivatives (39)-(40) without their
                        // integral terms, the partial Jacobi-Newton step of
                        // Section 5.1. The full step (integrals kept) was tried
                        // and diverges: it moves B(tau) against a B(u) held
                        // still, where a move of the boundary moves both, so it
                        // overstates the sensitivity near u = tau.
                        N = phi(dm0) / sd + r * I3 * sq / sigma;
                        D = phi(dp0) / sd + Phi(dp0) + q * (I1 + I2 * sq / sigma);
                        Nd = -dm0 * phi(dm0) / (b * sd * sd);
                        Dd = -Kstar / b * dm0 * phi(dm0) / (b * sd * sd);
                    }
                    else
                    {
                        // (23)-(24) and their derivatives in B(tau), likewise.
                        N = Phi(dm0) + r * I1;
                        D = Phi(dp0) + q * I2;
                        Nd = phi(dm0) / (b * sd);
                        Dd = phi(dp0) / (b * sd);
                    }
                    const Real f = Kstar * N / D;
                    const Real fd = Kstar * (Nd / D - Dd * N / (D * D));
                    Real bn = b + eta * (b - f) / (fd - 1.0); // (41)
                    if (!(bn > 0.0) || !std::isfinite(bn))
                        bn = f; // the plain fixed point step when Newton's leaves (0, X]
                    bn = std::min(bn, X);
                    // Not std::max: it drops a NaN (max(0, NaN) is 0), and a
                    // NaN boundary then passed for converged (issue 612: at
                    // sigma <= 3e-4 system A's N / D is 0 / 0).
                    const Real move = std::abs(bn - b) / X;
                    if (!(move <= change))
                        change = move;
                    g[i] = bn;
                }
                B = g;
                bd.iterations = it;
                if (!std::isfinite(change))
                    break;
                // Converged when the last move, and the moves still to come at
                // the contraction rate just measured (rho / (1 - rho) times it),
                // are below the tolerance: a slow contraction (system B, Section
                // 6.1.3) takes small steps far from its root. Below 1e-14 the
                // moves are rounding.
                const Real rho = change / previous;
                if (change < 1e-14 || (change < tolerance && rho < 1.0 && change * rho < tolerance * (1.0 - rho)))
                {
                    converged = true;
                    break;
                }
                if (change >= previous)
                {
                    falling = 0;
                    if (++rising >= 2)
                    {
                        if (give_up_when_cycling && eta <= 1.0 / 16.0)
                            break; // still cycling at the smallest step
                        eta = std::max(0.5 * eta, 1.0 / 16.0);
                        rising = 0;
                    }
                }
                else
                {
                    rising = 0;
                    if (++falling >= 3)
                        eta = std::min(1.0, 2.0 * eta);
                }
                previous = change;
            }
            fit(bd, B, cosines);
            bd.converged = converged;
            return change;
        }

        /// The first guess on the collocation nodes: the perpetual boundary
        /// (32) approached from X at the rate of the short-maturity asymptotics,
        /// B ~ X e^{-c sigma sqrt(tau)} (31). The leading terms of (31) were
        /// tried in its place: they are valid only for k tau << 1 and put the
        /// long-maturity nodes far from the root, where system A cycles.
        std::vector<Real> first_guess(const Problem &pb, Real X, const std::vector<Real> &tau)
        {
            const Real B_inf = std::min(perpetual_boundary(pb.K, pb.r, pb.q, pb.sigma), X);
            std::vector<Real> B(tau.size(), X);
            for (std::size_t i = 1; i < tau.size(); ++i)
                B[i] = B_inf + (X - B_inf) * std::exp(-pb.sigma * std::sqrt(tau[i]));
            return B;
        }
    } // namespace

    AloBoundary alo_put_boundary(Real K, Real r, Real q, Real sigma, Real tau_max, const AloSettings &st)
    {
        if (!(K > 0.0) || !(r > 0.0) || !(sigma > 0.0) || !(tau_max > 0.0))
            throw InvalidInput("ALO boundary: needs K > 0, r > 0, sigma > 0 and tau > 0");
        if (st.n < 2 || st.l < 1 || st.p < 1 || st.m < 1)
            throw InvalidInput("ALO boundary: needs n >= 2 and l, m, p >= 1");
        const Problem pb{K, r, q, sigma};
        AloBoundary bd;
        bd.X = r >= q ? K : K * r / q; // (30)
        bd.sqrt_tau_max = std::sqrt(tau_max);
        const std::vector<Real> tau = collocation_grid(st.n, tau_max);
        const Rule rule = make_rule(st.quadrature, st.l);

        // The first guess. A coarse solve read on the fine nodes was tried: it
        // can put the first nodes (tau_1 ~ 1e-5 tau_max at n = 32) in a far
        // basin, where the Jacobi step cycles; the asymptotic guess does not.
        const std::vector<Real> guess = first_guess(pb, bd.X, tau);
        std::vector<Real> B = guess;
        if (st.system == AloSystem::B)
            iterate(bd, B, AloSystem::B, pb, tau, rule, st.m, st.tolerance);
        else
        {
            const bool auto_mode = st.system == AloSystem::Auto;
            const Real change = iterate(bd, B, AloSystem::A, pb, tau, rule, st.m, st.tolerance, auto_mode);
            if (auto_mode && !bd.converged)
            {
                // System A did not settle (drift-dominated, Section 6.2): system
                // B from the same guess, with four times the iterations (its
                // contraction is slow there), and the one that moved least.
                AloBoundary alt = bd;
                std::vector<Real> B2 = guess;
                const Real change_b = iterate(alt, B2, AloSystem::B, pb, tau, rule, 4 * st.m, st.tolerance);
                const int spent = bd.iterations;
                if (alt.converged || !(change_b >= change))
                    bd = alt;
                bd.iterations += bd.system == AloSystem::B ? spent : alt.iterations;
            }
        }
        // Never a NaN boundary, and never a forced system's unconverged one,
        // as a price (issue 612: system A at sigma <= 3e-4 reached 0 / 0, and
        // forced at 1e-3 it stopped 13 % below the price). Auto keeps the
        // system that moved least when neither converged, as before.
        bool finite = true;
        for (const Real a : bd.a)
            finite = finite && std::isfinite(a);
        if (!finite || (st.system != AloSystem::Auto && !bd.converged))
            throw InvalidInput(std::string("ALO boundary: system ") + (bd.system == AloSystem::A ? "A" : "B") +
                               (finite ? " did not converge" : " gave a non-finite boundary") +
                               " at this volatility; AloSystem::Auto falls back on the other system");
        return bd;
    }

    namespace
    {
        /// The American put with early exercise (r > 0): eq. (55) and its
        /// spot derivatives with the boundary held fixed.
        AloResult american_put(Real S, Real K, Real T, Real r, Real q, Real sigma, const AloSettings &st)
        {
            AloResult res;
            const AloBoundary bd = alo_put_boundary(K, r, q, sigma, T, st);
            res.system = bd.system;
            res.iterations = bd.iterations;
            res.boundary = bd(T);
            if (S <= res.boundary)
            {
                res.price = K - S;
                res.delta = -1.0;
                res.exercised = true;
                return res;
            }
            const Rule rule = make_rule(st.quadrature, st.p);
            const Real sq = std::sqrt(T);
            const Real drift = r - q + 0.5 * sigma * sigma;
            Real Ir = 0.0, Iq = 0.0, Jr = 0.0, Jq = 0.0, Lr = 0.0, Lq = 0.0;
            for (std::size_t k = 0; k < rule.w.size(); ++k)
            {
                const Real z = 0.5 * sq * rule.opy[k]; // z = sqrt(tau - u)
                const Real s = z * z;
                if (!(z > 0.0))
                    continue;
                const Real u = 0.25 * T * rule.omy[k] * (2.0 + rule.opy[k]);
                const Real dp = (std::log(S / bd(u)) + drift * s) / (sigma * z);
                const Real dm = dp - sigma * z;
                const Real w = rule.w[k] * 0.5 * sq; // dz = sqrt(tau) / 2 dy
                const Real ers = std::exp(-r * s), eqs = std::exp(-q * s);
                const Real pm = phi(dm), pp = phi(dp);
                Ir += w * z * ers * Phi(-dm);
                Iq += w * z * eqs * Phi(-dp);
                Jr += w * ers * pm;
                Jq += w * eqs * pp;
                Lr += w * ers * dm * pm / z;
                Lq += w * eqs * dp * pp / z;
            }
            const Euro e = european_put(S, K, T, r, q, sigma);
            res.price = e.v + 2.0 * r * K * Ir - 2.0 * q * S * Iq;
            res.delta = e.delta - 2.0 * r * K / (S * sigma) * Jr + 2.0 * q / sigma * Jq - 2.0 * q * Iq;
            res.gamma = e.gamma + 2.0 * r * K / (S * S * sigma) * Jr + 2.0 * r * K / (S * S * sigma * sigma) * Lr -
                        2.0 * q / (S * sigma * sigma) * Lq + 2.0 * q / (S * sigma) * Jq;
            return res;
        }
    } // namespace

    AloResult alo_american(bool is_call, Real S, Real K, Real T, Real r, Real q, Real sigma, const AloSettings &st)
    {
        if (!(S > 0.0) || !(K > 0.0) || !(T > 0.0) || !(sigma > 0.0))
            throw InvalidInput("ALO: needs spot, strike, maturity and volatility > 0");
        // McDonald-Schroder: the call is the put with spot and strike, rate and
        // yield swapped.
        const Real pS = is_call ? K : S, pK = is_call ? S : K;
        const Real pr = is_call ? q : r, pq = is_call ? r : q;

        AloResult put;
        if (pr > 0.0)
            put = american_put(pS, pK, T, pr, pq, sigma, st);
        else if (pq >= pr)
        {
            // r <= 0 <= ... : rK - qS < 0 wherever S < K, so the put is never
            // exercised early and is worth its European price.
            const Euro e = european_put(pS, pK, T, pr, pq, sigma);
            put.price = e.v;
            put.delta = e.delta;
            put.gamma = e.gamma;
            put.early_exercise = false;
        }
        else
            throw InvalidInput(is_call ? "ALO: an American call with r < q <= 0 has two exercise boundaries; "
                                         "not supported"
                                       : "ALO: an American put with q < r <= 0 has two exercise boundaries; "
                                         "not supported");

        AloResult res = put;
        if (is_call)
        {
            // Homogeneity of degree one, P(S, K) = S P_S + K P_K and S^2 P_SS =
            // K^2 P_KK, turns the put's spot derivatives into strike ones.
            res.delta = (put.price - pS * put.delta) / S;
            res.gamma = pS * pS * put.gamma / (S * S);
            if (put.early_exercise)
                res.boundary = pS * S / put.boundary; // the put boundary scales with its strike, S
        }
        if (!res.exercised)
            res.theta = r * res.price - (r - q) * S * res.delta - 0.5 * sigma * sigma * S * S * res.gamma;
        return res;
    }

    Real alo_american_price(bool is_call, Real S, Real K, Real T, Real r, Real q, Real sigma,
                            const AloSettings &settings)
    {
        return alo_american(is_call, S, K, T, r, q, sigma, settings).price;
    }

    BSAmericanAloEngine::BSAmericanAloEngine(PricingContext ctx, AloSettings settings)
        : EngineBase(std::move(ctx)), settings_(settings)
    {
    }

    void BSAmericanAloEngine::visit(const VanillaOption &opt)
    {
        validate_single_maturity_vanilla(opt);
        if (opt.exercise->type() != ExerciseType::American)
            throw UnsupportedInstrument("BSAmericanAloEngine prices American exercise only; use the "
                                        "Black-Scholes analytic engine for a European option.");
        const auto &m = require_model<ILocalVolModel>("BSAmericanAloEngine");
        const bool call = opt.payoff->type() == OptionType::Call;
        const Real S = m.spot0(), K = opt.payoff->strike(), T = opt.exercise->dates().front();
        const Real r = m.rate_r(), q = m.yield_q(), sigma = m.vol_sigma();

        const AloResult a = alo_american(call, S, K, T, r, q, sigma, settings_);
        PricingResult out;
        out.npv = opt.notional * a.price;
        out.greeks.delta = opt.notional * a.delta;
        out.greeks.gamma = opt.notional * a.gamma;
        out.greeks.theta = opt.notional * a.theta;

        // Vega and rho: central differences of the converged price, the
        // boundary re-solved at each bump (the boundary depends on sigma and r,
        // so eq. 55 alone does not give them).
        const auto price = [&](Real rr, Real vol)
        { return alo_american_price(call, S, K, T, rr, q, vol, settings_); };
        const Real hv = std::min(1e-4, 0.5 * sigma);
        out.greeks.vega = opt.notional * (price(r, sigma + hv) - price(r, sigma - hv)) / (2.0 * hv);
        const Real hr = 1e-4;
        out.greeks.rho = opt.notional * (price(r + hr, sigma) - price(r - hr, sigma)) / (2.0 * hr);

        std::string how = a.early_exercise ? std::string("fixed point system ") +
                                                 (a.system == AloSystem::A ? "A" : "B") + ", " +
                                                 std::to_string(a.iterations) + " iterations"
                                           : std::string("no early exercise: European price");
        out.diagnostics = std::string("Andersen-Lake-Offengenden American ") + (call ? "call" : "put") + " (" + how +
                          "; l=" + std::to_string(settings_.l) + ", n=" + std::to_string(settings_.n) +
                          ", p=" + std::to_string(settings_.p) + ")";
        res_ = out;
    }
} // namespace quantModeling
