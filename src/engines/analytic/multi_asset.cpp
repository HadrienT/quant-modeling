#include "quantModeling/engines/analytic/multi_asset.hpp"

#include "quantModeling/utils/stats.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <utility>

namespace quantModeling::analytic
{
    namespace
    {
        constexpr Real kTwoPi = 6.283185307179586476925286766559;

        /// Undiscounted Black call on a lognormal of mean F, total stdev v,
        /// strike X of any sign (X <= 0: the forward minus the strike).
        Real black_call(Real F, Real X, Real v)
        {
            if (X <= 0.0)
                return F - X;
            if (v <= 0.0)
                return std::max(F - X, Real(0.0));
            const Real d1 = (std::log(F / X) + 0.5 * v * v) / v;
            return F * norm_cdf(d1) - X * norm_cdf(d1 - v);
        }

        /// Gauss-Legendre on [-1, 1], order n, by Newton on P_n.
        void gauss_legendre(int n, std::vector<Real> &x, std::vector<Real> &w)
        {
            x.assign(n, 0.0);
            w.assign(n, 0.0);
            for (int i = 0; i < n; ++i)
            {
                Real z = std::cos(M_PI * (i + 0.75) / (n + 0.5)), dp = 0.0;
                for (int it = 0; it < 100; ++it)
                {
                    Real p0 = 1.0, p1 = z;
                    for (int k = 2; k <= n; ++k)
                    {
                        const Real p2 = ((2.0 * k - 1.0) * z * p1 - (k - 1.0) * p0) / k;
                        p0 = p1;
                        p1 = p2;
                    }
                    dp = n * (z * p1 - p0) / (z * z - 1.0);
                    const Real dz = p1 / dp;
                    z -= dz;
                    if (std::abs(dz) < 1e-16)
                        break;
                }
                x[i] = z;
                w[i] = 2.0 / ((1.0 - z * z) * dp * dp);
            }
        }

        /// The negative half of the 6-, 12- and 20-point rules, as Genz's
        /// tables hold them.
        struct GenzRule
        {
            std::vector<Real> x, w;
        };
        const GenzRule &genz_rule(int order)
        {
            static const auto make = [](int n)
            {
                std::vector<Real> x, w;
                gauss_legendre(n, x, w);
                GenzRule r;
                for (int i = 0; i < n; ++i)
                    if (x[i] < 0.0)
                    {
                        r.x.push_back(x[i]);
                        r.w.push_back(w[i]);
                    }
                return r;
            };
            static const GenzRule r6 = make(6), r12 = make(12), r20 = make(20);
            return order == 6 ? r6 : (order == 12 ? r12 : r20);
        }

        /// Genz 2004's BVND: P(X > h, Y > k).
        Real bvnd(Real h, Real k, Real r)
        {
            const GenzRule &g = genz_rule(std::abs(r) < 0.3 ? 6 : (std::abs(r) < 0.75 ? 12 : 20));
            const std::size_t lg = g.x.size();
            Real hk = h * k, bvn = 0.0;
            if (std::abs(r) < 0.925)
            {
                const Real hs = 0.5 * (h * h + k * k), asr = std::asin(r);
                for (std::size_t i = 0; i < lg; ++i)
                    for (const int is : {-1, 1})
                    {
                        const Real sn = std::sin(0.5 * asr * (is * g.x[i] + 1.0));
                        bvn += g.w[i] * std::exp((sn * hk - hs) / (1.0 - sn * sn));
                    }
                return bvn * asr / (2.0 * kTwoPi) + norm_cdf(-h) * norm_cdf(-k);
            }
            if (r < 0.0)
            {
                k = -k;
                hk = -hk;
            }
            if (std::abs(r) < 1.0)
            {
                const Real as = (1.0 - r) * (1.0 + r);
                Real a = std::sqrt(as);
                const Real bs = (h - k) * (h - k);
                const Real c = (4.0 - hk) / 8.0, d = (12.0 - hk) / 16.0;
                bvn = a * std::exp(-0.5 * (bs / as + hk)) *
                      (1.0 - c * (bs - as) * (1.0 - d * bs / 5.0) / 3.0 + c * d * as * as / 5.0);
                if (hk > -160.0)
                {
                    const Real b = std::sqrt(bs);
                    bvn -= std::exp(-0.5 * hk) * std::sqrt(kTwoPi) * norm_cdf(-b / a) * b *
                           (1.0 - c * bs * (1.0 - d * bs / 5.0) / 3.0);
                }
                a *= 0.5;
                for (std::size_t i = 0; i < lg; ++i)
                    for (const int is : {-1, 1})
                    {
                        const Real xs = (a * (is * g.x[i] + 1.0)) * (a * (is * g.x[i] + 1.0));
                        const Real rs = std::sqrt(1.0 - xs);
                        bvn += a * g.w[i] *
                               (std::exp(-bs / (2.0 * xs) - hk / (1.0 + rs)) / rs -
                                std::exp(-0.5 * (bs / xs + hk)) * (1.0 + c * xs * (1.0 + d * xs)));
                    }
                bvn = -bvn / kTwoPi;
            }
            if (r > 0.0)
                return bvn + norm_cdf(-std::max(h, k));
            bvn = -bvn;
            if (k > h)
                bvn += norm_cdf(k) - norm_cdf(h);
            return bvn;
        }

        /// Probabilists' Gauss-Hermite (weights sum to 1), by Golub-Welsch.
        struct HermiteRule
        {
            std::vector<Real> x, w;
        };
        HermiteRule gauss_hermite(int m)
        {
            Eigen::MatrixXd J = Eigen::MatrixXd::Zero(m, m);
            for (int k = 1; k < m; ++k)
                J(k, k - 1) = J(k - 1, k) = std::sqrt(static_cast<Real>(k));
            Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(J);
            HermiteRule r;
            r.x.resize(m);
            r.w.resize(m);
            for (int k = 0; k < m; ++k)
            {
                r.x[k] = es.eigenvalues()(k);
                r.w[k] = es.eigenvectors()(0, k) * es.eigenvectors()(0, k);
            }
            return r;
        }

        /// E[f(u)], u standard normal in sd.size() dimensions, f smooth with
        /// scale sd_j along u_j: tensor Gauss-Hermite, ceil(L sd_j) nodes per
        /// factor (Choi's allocation, in proportion to the factor's standard
        /// deviation), L raised by 1.25 until three levels in a row agree
        /// within `tolerance`.
        QuadraturePrice gaussian_tensor(const std::vector<Real> &sd,
                                        const std::function<Real(const Eigen::VectorXd &)> &f, Real tolerance)
        {
            const int d = static_cast<int>(sd.size());
            constexpr long kMaxEvaluations = 4'000'000;
            std::map<int, HermiteRule> rules;
            QuadraturePrice out;
            std::vector<int> previous;
            bool have = false;
            Real previous_change = std::numeric_limits<Real>::infinity();
            for (Real L = 4.0; L <= 256.0; L *= 1.25)
            {
                std::vector<int> m(d);
                long total = 1;
                for (int j = 0; j < d; ++j)
                {
                    // two nodes at least on a factor that moves: exact to
                    // cubic order, an error of O(sd^4) while L sd < 2
                    m[j] = sd[j] > 1e-14 ? std::max(2, static_cast<int>(std::ceil(L * sd[j]))) : 1;
                    total *= m[j];
                }
                if (have && m == previous)
                    continue;
                if (have && total > kMaxEvaluations)
                    break;
                for (const int mj : m)
                    if (!rules.count(mj))
                        rules.emplace(mj, gauss_hermite(mj));
                std::vector<int> idx(d, 0);
                Eigen::VectorXd u(d);
                Real sum = 0.0;
                for (;;)
                {
                    Real weight = 1.0;
                    for (int j = 0; j < d; ++j)
                    {
                        const HermiteRule &r = rules.at(m[j]);
                        u(j) = r.x[idx[j]];
                        weight *= r.w[idx[j]];
                    }
                    sum += weight * f(u);
                    int j = 0;
                    while (j < d && ++idx[j] == m[j])
                        idx[j++] = 0;
                    if (j == d)
                        break;
                }
                const bool all_single = std::all_of(m.begin(), m.end(), [](int x)
                                                    { return x == 1; });
                out.error_estimate = have ? std::abs(sum - out.value) : std::numeric_limits<Real>::infinity();
                out.value = sum;
                out.evaluations = total;
                if (all_single)
                {
                    out.error_estimate = 0.0; // no residual factor: exact
                    break;
                }
                // two agreements in a row: a level refines only the factors
                // whose node count moved, so one agreement can be luck
                if (have && out.error_estimate <= tolerance && previous_change <= tolerance)
                    break;
                previous_change = have ? out.error_estimate : std::numeric_limits<Real>::infinity();
                previous = m;
                have = true;
            }
            return out;
        }

        /// Root of a monotone f on [lo, hi] where it changes sign: Newton,
        /// bisection-safeguarded. `fdf(z)` returns (f(z), f'(z)).
        template <class FDF>
        Real bracketed_root(const FDF &fdf, Real lo, Real hi, Real start = std::numeric_limits<Real>::quiet_NaN())
        {
            Real flo = fdf(lo).first;
            Real z = start > lo && start < hi ? start : 0.5 * (lo + hi);
            for (int it = 0; it < 200; ++it)
            {
                const auto [fz, slope] = fdf(z);
                if (fz == 0.0)
                    return z;
                if ((fz > 0.0) == (flo > 0.0))
                {
                    lo = z;
                    flo = fz;
                }
                else
                    hi = z;
                Real next = slope != 0.0 ? z - fz / slope : 0.5 * (lo + hi);
                if (!(next > lo && next < hi))
                    next = 0.5 * (lo + hi);
                if (std::abs(next - z) <= 1e-15 * std::max(Real(1.0), std::abs(z)) || hi - lo <= 1e-15)
                    return next;
                z = next;
            }
            return z;
        }

        struct Moments
        {
            int n;
            Eigen::VectorXd F;
            Eigen::MatrixXd Sigma; ///< covariance of the log-returns to T
        };

        Moments moments(const LognormalAssets &a)
        {
            const int n = static_cast<int>(a.forwards.size());
            if (n < 1 || static_cast<int>(a.vols.size()) != n ||
                static_cast<int>(a.correlation.size()) != n * n)
                throw InvalidInput("linear_option: forwards, vols and an n x n correlation");
            if (!(a.maturity > 0.0) || !(a.discount > 0.0))
                throw InvalidInput("linear_option: positive maturity and discount factor");
            Moments m{n, Eigen::VectorXd(n), Eigen::MatrixXd(n, n)};
            for (int i = 0; i < n; ++i)
            {
                if (!(a.forwards[i] > 0.0) || !(a.vols[i] >= 0.0))
                    throw InvalidInput("linear_option: positive forwards, non-negative vols");
                m.F(i) = a.forwards[i];
                for (int j = 0; j < n; ++j)
                {
                    const Real c = a.correlation[static_cast<std::size_t>(i * n + j)];
                    if (std::abs(c - a.correlation[static_cast<std::size_t>(j * n + i)]) > 1e-12 ||
                        (i == j && std::abs(c - 1.0) > 1e-12) || std::abs(c) > 1.0 + 1e-12)
                        throw InvalidInput("linear_option: a symmetric correlation with a unit diagonal");
                    m.Sigma(i, j) = a.vols[i] * a.vols[j] * c * a.maturity;
                }
            }
            Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(m.Sigma);
            if (es.eigenvalues().minCoeff() < -1e-10 * std::max(Real(1e-300), es.eigenvalues().maxCoeff()))
                throw InvalidInput("linear_option: the correlation is not positive semi-definite");
            return m;
        }

        /// Factors of a covariance P by decreasing variance: P = V V', and
        /// the standard deviation of each column.
        void principal_factors(const Eigen::MatrixXd &P, int count, Eigen::MatrixXd &V, std::vector<Real> &sd)
        {
            Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(P);
            const int n = static_cast<int>(P.rows());
            V.resize(n, count);
            sd.resize(count);
            for (int j = 0; j < count; ++j)
            {
                const int k = n - 1 - j; // eigenvalues ascend
                const Real lambda = std::max(Real(0.0), es.eigenvalues()(k));
                sd[j] = std::sqrt(lambda);
                V.col(j) = es.eigenvectors().col(k) * sd[j];
            }
        }

        /// h(z) = sum_i a_i e^{b_i z}.
        struct ExpSum
        {
            std::vector<Real> a, b;
            Real operator()(Real z) const
            {
                Real s = 0.0;
                for (std::size_t i = 0; i < a.size(); ++i)
                    s += a[i] * std::exp(b[i] * z);
                return s;
            }
            Real derivative(Real z) const
            {
                Real s = 0.0;
                for (std::size_t i = 0; i < a.size(); ++i)
                    s += a[i] * b[i] * std::exp(b[i] * z);
                return s;
            }
        };

        /// Every sign change of h on (lo, hi), ascending. e^{-b_0 z} h has
        /// the same roots and a derivative of one term fewer, whose roots
        /// (by recursion) cut (lo, hi) into intervals where h is monotone up
        /// to the positive factor: one bracketed root at most in each
        /// (Rolle; an m-term sum has at most m - 1 real roots).
        std::vector<Real> exp_sum_roots(ExpSum h, Real lo, Real hi)
        {
            // merge equal exponents, drop nil coefficients
            ExpSum m;
            for (std::size_t i = 0; i < h.a.size(); ++i)
            {
                bool merged = false;
                for (std::size_t j = 0; j < m.b.size(); ++j)
                    if (std::abs(m.b[j] - h.b[i]) <= 1e-14 * std::max(Real(1.0), std::abs(h.b[i])))
                    {
                        m.a[j] += h.a[i];
                        merged = true;
                        break;
                    }
                if (!merged)
                {
                    m.a.push_back(h.a[i]);
                    m.b.push_back(h.b[i]);
                }
            }
            ExpSum t;
            for (std::size_t i = 0; i < m.a.size(); ++i)
                if (m.a[i] != 0.0)
                {
                    t.a.push_back(m.a[i]);
                    t.b.push_back(m.b[i]);
                }
            if (t.a.size() < 2)
                return {};
            // g = e^{-b_0 z} h = a_0 + sum_{i>0} a_i e^{(b_i - b_0) z}; g' has
            // no constant term.
            ExpSum g, dg;
            for (std::size_t i = 0; i < t.a.size(); ++i)
            {
                g.a.push_back(t.a[i]);
                g.b.push_back(t.b[i] - t.b[0]);
                if (i > 0)
                {
                    dg.a.push_back(t.a[i] * (t.b[i] - t.b[0]));
                    dg.b.push_back(t.b[i] - t.b[0]);
                }
            }
            std::vector<Real> cuts{lo};
            for (const Real c : exp_sum_roots(dg, lo, hi))
                cuts.push_back(c);
            cuts.push_back(hi);
            std::vector<Real> roots;
            const auto fdf = [&](Real z)
            { return std::pair<Real, Real>(g(z), g.derivative(z)); };
            for (std::size_t k = 0; k + 1 < cuts.size(); ++k)
            {
                const Real fa = g(cuts[k]), fb = g(cuts[k + 1]);
                if ((fa < 0.0 && fb > 0.0) || (fa > 0.0 && fb < 0.0))
                    roots.push_back(bracketed_root(fdf, cuts[k], cuts[k + 1]));
            }
            return roots;
        }

        /// Choi 2018, any signs: undiscounted call. Given the residual
        /// factors, the payoff in the first factor z is (sum c_i e^{v_i z}
        /// - K)^+, priced exactly between the crossings of K.
        QuadraturePrice choi_call(const Moments &m, const Eigen::VectorXd &w, Real K, Real tolerance)
        {
            const int n = m.n;
            const Eigen::VectorXd g = w.cwiseProduct(m.F);
            const Real gSg = g.dot(m.Sigma * g);
            // The first factor: the forward-weighted direction, or, when the
            // basket's linear part does not move (gSg = 0), the first asset
            // that does; none, and the basket is its forward.
            Eigen::VectorXd v;
            if (gSg > 1e-300)
                v = m.Sigma * g / std::sqrt(gSg);
            else
            {
                int k = 0;
                while (k < n && !(w(k) != 0.0 && m.Sigma(k, k) > 0.0))
                    ++k;
                if (k == n)
                    return {std::max(g.sum() - K, Real(0.0)), 0.0, 1};
                v = m.Sigma.col(k) / std::sqrt(m.Sigma(k, k));
            }
            Eigen::MatrixXd V;
            std::vector<Real> sd;
            principal_factors(m.Sigma - v * v.transpose(), n - 1, V, sd);
            Eigen::VectorXd half(n), ev(n);
            for (int i = 0; i < n; ++i)
            {
                half(i) = -0.5 * m.Sigma(i, i);
                ev(i) = std::exp(0.5 * v(i) * v(i));
            }
            constexpr Real zmax = 40.0; // beyond, the Gaussian weight is nil
            const bool convex = (w.array() >= 0.0).all();
            std::vector<Real> c(n); // scratch: the integration is sequential
            // the last node's minimum and crossings: warm starts for the next
            Real last_zm = 0.0, last_z1 = std::numeric_limits<Real>::quiet_NaN(), last_z2 = last_z1;
            const auto conditional = [&](const Eigen::VectorXd &u)
            {
                for (int i = 0; i < n; ++i)
                {
                    Real r = half(i);
                    for (int j = 0; j < n - 1; ++j)
                        r += V(i, j) * u(j);
                    c[i] = g(i) * std::exp(r);
                }
                // sum_i c_i v_i^p e^{v_i z}, p = 0, 1, 2
                const auto moments_at = [&](Real z, Real &b0, Real &b1, Real &b2)
                {
                    b0 = b1 = b2 = 0.0;
                    for (int i = 0; i < n; ++i)
                    {
                        const Real t = c[i] * std::exp(v(i) * z);
                        b0 += t;
                        b1 += t * v(i);
                        b2 += t * v(i) * v(i);
                    }
                };
                const auto B = [&](Real z)
                {
                    Real b0, b1, b2;
                    moments_at(z, b0, b1, b2);
                    return b0 - K;
                };
                Real roots[64];
                int count = 0;
                if (convex)
                {
                    // every c_i >= 0: B is convex, so its minimum on [-zmax,
                    // zmax], then at most one crossing on each side of it
                    const auto slope = [&](Real z)
                    {
                        Real b0, b1, b2;
                        moments_at(z, b0, b1, b2);
                        return std::pair<Real, Real>(b1, b2);
                    };
                    const Real s_lo = slope(-zmax).first, s_hi = slope(zmax).first;
                    const Real zm = s_lo >= 0.0   ? -zmax
                                    : s_hi <= 0.0 ? zmax
                                                  : bracketed_root(slope, -zmax, zmax, last_zm);
                    const bool down = zm > -zmax, up = zm < zmax; // B falls to zm, rises after
                    last_zm = zm;
                    const auto halley = [&](Real lo, Real hi, Real start)
                    {
                        // B is monotone on [lo, hi]: Halley, bracket-safeguarded
                        Real z = start > lo && start < hi ? start : 0.5 * (lo + hi);
                        for (int it = 0; it < 100; ++it)
                        {
                            Real b0, b1, b2;
                            moments_at(z, b0, b1, b2);
                            const Real f = b0 - K;
                            if (f == 0.0)
                                return z;
                            if ((f > 0.0) == (b1 > 0.0))
                                hi = z;
                            else
                                lo = z;
                            Real next = z - 2.0 * f * b1 / (2.0 * b1 * b1 - f * b2);
                            if (!(next > lo && next < hi))
                                next = 0.5 * (lo + hi);
                            if (std::abs(next - z) <= 1e-14 * std::max(Real(1.0), std::abs(z)))
                                return next;
                            z = next;
                        }
                        return z;
                    };
                    if (!(B(zm) < 0.0))
                    {
                        // B >= K everywhere: the forward of the conditional basket
                        Real value = -K;
                        for (int i = 0; i < n; ++i)
                            value += c[i] * ev(i);
                        return value;
                    }
                    // B > K below z1 and above z2, where they exist
                    Real value = 0.0;
                    if (down && B(-zmax) > 0.0)
                    {
                        const Real z1 = last_z1 = halley(-zmax, zm, last_z1);
                        value -= K * norm_cdf(z1);
                        for (int i = 0; i < n; ++i)
                            value += c[i] * ev(i) * norm_cdf(z1 - v(i));
                    }
                    if (up && B(zmax) > 0.0)
                    {
                        const Real z2 = last_z2 = halley(zm, zmax, last_z2);
                        value -= K * norm_cdf(-z2);
                        for (int i = 0; i < n; ++i)
                            value += c[i] * ev(i) * norm_cdf(v(i) - z2);
                    }
                    return value;
                }
                else
                {
                    ExpSum h;
                    for (int i = 0; i < n; ++i)
                    {
                        h.a.push_back(c[i]);
                        h.b.push_back(v(i));
                    }
                    h.a.push_back(-K);
                    h.b.push_back(0.0);
                    for (const Real r : exp_sum_roots(h, -zmax, zmax))
                        if (count < 64)
                            roots[count++] = r;
                }
                Real value = 0.0;
                Real lo = -std::numeric_limits<Real>::infinity();
                for (int k = 0; k <= count; ++k)
                {
                    const Real hi = k < count ? roots[k] : std::numeric_limits<Real>::infinity();
                    const Real mid = std::isinf(lo) ? (std::isinf(hi) ? 0.0 : hi - 1.0)
                                                    : (std::isinf(hi) ? lo + 1.0 : 0.5 * (lo + hi));
                    if (B(mid) > 0.0)
                    {
                        value -= K * (norm_cdf(hi) - norm_cdf(lo));
                        for (int i = 0; i < n; ++i)
                            value += c[i] * ev(i) * (norm_cdf(hi - v(i)) - norm_cdf(lo - v(i)));
                    }
                    lo = hi;
                }
                return value;
            };
            return gaussian_tensor(sd, conditional, tolerance);
        }
    } // namespace

    Real bivariate_normal_cdf(Real a, Real b, Real rho)
    {
        if (!(rho >= -1.0 && rho <= 1.0))
            throw InvalidInput("bivariate_normal_cdf: rho in [-1, 1]");
        return bvnd(-a, -b, rho);
    }

    QuadraturePrice linear_option(const LognormalAssets &assets, const std::vector<Real> &weights, Real strike,
                                  bool call, Real relative_tolerance)
    {
        const Moments m = moments(assets);
        if (static_cast<int>(weights.size()) != m.n)
            throw InvalidInput("linear_option: one weight per asset");
        Eigen::VectorXd w(m.n);
        for (int i = 0; i < m.n; ++i)
            w(i) = weights[static_cast<std::size_t>(i)];
        const Real forward = w.dot(m.F) - strike; // E[sum w S - K]
        const Real scale = w.cwiseAbs().dot(m.F) + std::abs(strike);
        QuadraturePrice out = choi_call(m, w, strike, relative_tolerance * scale);
        if (!call) // (K - x)^+ = (x - K)^+ - (x - K)
            out.value -= forward;
        out.value *= assets.discount;
        out.error_estimate *= assets.discount;
        return out;
    }

    Real exchange_option(Real F1, Real F2, Real sigma1, Real sigma2, Real rho, Time T, Real df)
    {
        const Real var = std::max(Real(0.0), sigma1 * sigma1 + sigma2 * sigma2 - 2.0 * rho * sigma1 * sigma2) * T;
        return df * black_call(F1, F2, std::sqrt(var));
    }

    Real min_max_option(Real F1, Real F2, Real sigma1, Real sigma2, Real rho, Real K, Time T, Real df, bool call,
                        bool on_max)
    {
        if (!(std::abs(rho) < 1.0) || !(sigma1 > 0.0) || !(sigma2 > 0.0) || !(T > 0.0))
            throw InvalidInput("min_max_option: |rho| < 1, positive vols and maturity");
        // E[min] = F2 - E[(S2 - S1)^+], E[max] = F1 + E[(S2 - S1)^+].
        const Real swap21 = exchange_option(F2, F1, sigma2, sigma1, rho, T, 1.0);
        const Real level = on_max ? F1 + swap21 : F2 - swap21;
        Real c;
        if (K <= 0.0)
            c = level - K;
        else
        {
            const Real sT = std::sqrt(T);
            const Real sigma = std::sqrt(sigma1 * sigma1 + sigma2 * sigma2 - 2.0 * rho * sigma1 * sigma2);
            const Real d = (std::log(F1 / F2) + 0.5 * sigma * sigma * T) / (sigma * sT);
            const Real y1 = (std::log(F1 / K) + 0.5 * sigma1 * sigma1 * T) / (sigma1 * sT);
            const Real y2 = (std::log(F2 / K) + 0.5 * sigma2 * sigma2 * T) / (sigma2 * sT);
            const Real rho1 = (sigma1 - rho * sigma2) / sigma, rho2 = (sigma2 - rho * sigma1) / sigma;
            const auto M = bivariate_normal_cdf;
            if (on_max)
                c = F1 * M(y1, d, rho1) + F2 * M(y2, -d + sigma * sT, rho2) -
                    K * (1.0 - M(-y1 + sigma1 * sT, -y2 + sigma2 * sT, rho));
            else
                c = F1 * M(y1, -d, -rho1) + F2 * M(y2, d - sigma * sT, -rho2) -
                    K * M(y1 - sigma1 * sT, y2 - sigma2 * sT, rho);
        }
        // (K - m)^+ = (m - K)^+ - (m - K)
        return df * (call ? c : c - (level - K));
    }
} // namespace quantModeling::analytic
