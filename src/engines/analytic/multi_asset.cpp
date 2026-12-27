#include "quantModeling/engines/analytic/multi_asset.hpp"

#include "quantModeling/utils/gauss_kronrod.hpp"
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

        /// Bounds of the normal CDFs are taken within this. norm_cdf is 0 or 1
        /// to the last bit from 40 on, so nothing moves; past it the products
        /// of the bounds overflow, order b^8 in `bvnd`, and 0 x inf is NaN
        /// (#847). A price's bounds stay under 1e20.
        constexpr Real kLargestBound = 1e30;

        Real clamp_bound(Real b)
        {
            return std::clamp(b, -kLargestBound, kLargestBound);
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
        return bvnd(-clamp_bound(a), -clamp_bound(b), rho);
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

    namespace
    {
        /// Variance per unit time of ln(S1 / S2), s1^2 + s2^2 - 2 rho s1 s2,
        /// in the gaps that make it small: for near twins the textbook form is
        /// the rounding of s1^2.
        Real ratio_variance(Real s1, Real s2, Real rho)
        {
            return (s1 - s2) * (s1 - s2) + 2.0 * (1.0 - rho) * s1 * s2;
        }

        /// ln(a / b), a and b > 0, to its own relative precision near a = b.
        Real log_ratio(Real a, Real b)
        {
            return std::abs(a - b) < 0.5 * b ? std::log1p((a - b) / b) : std::log(a / b);
        }
    } // namespace

    Real exchange_option(Real F1, Real F2, Real sigma1, Real sigma2, Real rho, Time T, Real df)
    {
        return df * black_call(F1, F2, std::sqrt(std::max(Real(0.0), ratio_variance(sigma1, sigma2, rho)) * T));
    }

    Real min_max_option(Real F1, Real F2, Real sigma1, Real sigma2, Real rho, Real K, Time T, Real df, bool call,
                        bool on_max)
    {
        if (!(std::abs(rho) < 1.0) || !(sigma1 > 0.0) || !(sigma2 > 0.0) || !(T > 0.0))
            throw InvalidInput("min_max_option: |rho| < 1, positive vols and maturity");
        if (!std::isfinite(K))
            throw InvalidInput("min_max_option: a finite strike");
        // E[min] = F2 - E[(S2 - S1)^+], E[max] = F1 + E[(S2 - S1)^+].
        const Real swap21 = exchange_option(F2, F1, sigma2, sigma1, rho, T, 1.0);
        const Real level = on_max ? F1 + swap21 : F2 - swap21;
        Real c;
        if (K <= 0.0)
            c = level - K;
        else
        {
            const Real sT = std::sqrt(T);
            const Real sigma = std::sqrt(ratio_variance(sigma1, sigma2, rho));
            const Real d = (log_ratio(F1, F2) + 0.5 * sigma * sigma * T) / (sigma * sT);
            const Real y1 = (std::log(F1 / K) + 0.5 * sigma1 * sigma1 * T) / (sigma1 * sT);
            const Real y2 = (std::log(F2 / K) + 0.5 * sigma2 * sigma2 * T) / (sigma2 * sT);
            const Real rho1 = std::clamp(((sigma1 - sigma2) + (1.0 - rho) * sigma2) / sigma, Real(-1.0), Real(1.0));
            const Real rho2 = std::clamp(((sigma2 - sigma1) + (1.0 - rho) * sigma1) / sigma, Real(-1.0), Real(1.0));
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
    namespace
    {
        constexpr Real kInf = std::numeric_limits<Real>::infinity();

        /// An asset whose log-return has a standard deviation sd up to this is
        /// taken at its forward: below it, the rounding of the correlations
        /// (1.1e-16 / sd, relative to the forward) passes sd itself.
        constexpr Real kStillStdev = 1e-8;

        /// Of a trivariate CDF, on the summed estimates. At 1e-14 the largest
        /// error of 40,000 ordinary prices doubles; at 1e-15 some take 1.5
        /// times as long.
        constexpr Real kTolerance = 3e-15;

        /// Determinant of a 3 x 3 correlation. With c the largest of the three
        /// in size, (1 - a^2)(1 - c^2) - (b - ac)^2 with b - ac in gaps: right
        /// to a few 1e-16 of its first term, where the textbook sum is right to
        /// 1e-16 and turns 0 or negative for three correlations near +-1.
        Real correlation_determinant(Real a, Real b, Real c)
        {
            if (std::abs(a) > std::abs(c) && std::abs(a) >= std::abs(b))
                std::swap(a, c);
            else if (std::abs(b) > std::abs(c))
                std::swap(b, c);
            const Real s = c < 0.0 ? -1.0 : 1.0, e = 1.0 - std::abs(c);
            const Real b_ac = (b - s * a) + s * a * e;
            return (1.0 - a) * (1.0 + a) * e * (1.0 + std::abs(c)) - b_ac * b_ac;
        }

        /// Where the variance of the variable off the largest correlation,
        /// given the two others, is under this, `near_singular_cdf`. The
        /// largest error of the other path that hill climbing found, 22 million
        /// arguments a run: 1.0e-12 at 0.01, 8.4e-13 at 0.02, 2.9e-14 at 0.05,
        /// 1.9e-14 in four runs at 0.1. At 0.2 it is no better and ordinary
        /// matrices pay for the slower path.
        constexpr Real kNearSingular = 0.1;

        /// P(X1 < h1, X2 < h2, X3 < h3) from the singular matrix next to the
        /// given one, r23 the largest of the three in size. Right for any
        /// correlation, but 5 times slower on an ordinary one than
        /// `trivariate_quadrature`, which calls it where its own path ends near
        /// a singular matrix.
        ///
        /// The correlations as unit vectors: variables 1 and 3 at angles
        /// alpha = acos |r12| and gamma = acos |r23| of variable 2, the signs
        /// s1, s3 taken off with Y1 = s1 X1 and Y3 = s3 X3, and beta the angle
        /// of Y1 and Y3. With r13 the smallest of the three, max(alpha,
        /// gamma) <= beta <= alpha + gamma. At beta = alpha + gamma the three
        /// are in one plane, X2 is a combination of Y1 and Y3 with positive
        /// weights and one of the eight events {X1 <> h1, X2 <> h2, X3 <> h3}
        /// is empty: inclusion-exclusion then gives the CDF from bivariate
        /// ones. From there to the given beta, dP / dr13 = phi_2(h1, h3; r13)
        /// Phi(z) (Plackett 1954), z the score of h2 given X1 = h1, X3 = h3.
        ///
        /// The variable of integration is chi, pi less the dihedral angle at
        /// variable 2: cos beta = cos alpha cos gamma - sin alpha sin gamma
        /// cos chi, chi = 0 at the singular matrix. Nothing hides there. beta
        /// stays within a factor 2 and the density varies on chi's scale 1; z
        /// is z0 / chi + O(chi), |z0| any size, so it varies on the scale of
        /// chi itself and never faster: panels that shrink geometrically
        /// towards chi = 0 resolve it, wherever it changes sign. The term
        /// integrated is the one that goes to 0 with chi, Phi(z) or Phi(-z)
        /// (the bivariate P(X1 < h1, X3 < h3) is then in the closed form, at
        /// the given r13).
        ///
        /// Everything small is written in versines (1 - cos) and in gaps, so
        /// that three correlations within 1e-16 of +-1 keep their digits.
        ///
        /// No published source known: derived here for #819, and checked
        /// against an integral that does not use Plackett. To check
        /// `numerator` by hand, with ca = cos alpha, sa = sin alpha, va = 1 -
        /// ca, the same for gamma (g) and beta (b), cx = cos chi: given Y1 =
        /// y1 and Y3 = y3, X2 has
        ///   mean ((ca - cb cg) y1 + (cg - cb ca) y3) / sin^2 beta,
        ///   standard deviation sin alpha sin gamma sin chi / sin beta,
        /// and cb = ca cg - sa sg cx gives
        ///   ca - cb cg = sg (ca sg + sa cg cx), cg - cb ca by symmetry,
        ///   1 + cb - ca - cg = va vg - sa sg cx.
        /// The last one times vb is what multiplies h2 once y1 and y3 are
        /// written as h2 + g1 and h2 + g3.
        QuadraturePrice near_singular_cdf(Real h1, Real h2, Real h3, Real r12, Real r13, Real r23)
        {
            if (std::abs(r12) < std::abs(r13))
            { // r13 the smallest: variables 2 and 3 exchanged
                std::swap(h2, h3);
                std::swap(r12, r13);
            }
            const Real s1 = r12 < 0.0 ? -1.0 : 1.0, s3 = r23 < 0.0 ? -1.0 : 1.0;
            const Real y1 = s1 * h1, y3 = s3 * h3, g1 = y1 - h2, g3 = y3 - h2;
            const auto angle = [](Real r)
            { return 2.0 * std::asin(std::sqrt(0.5 * (1.0 - r))); };
            const Real ca = std::abs(r12), cg = std::abs(r23), va = 1.0 - ca, vg = 1.0 - cg;
            const Real sa = std::sqrt(va * (1.0 + ca)), sg = std::sqrt(vg * (1.0 + cg)), sag = sa * sg;
            const Real alpha = angle(ca), beta = angle(s1 * s3 * r13), gamma = angle(cg);
            const Real half_sum = std::sin(0.5 * (alpha + gamma)), v0 = 2.0 * half_sum * half_sum;
            // tan^2(chi / 2), by the half-angle formula of the spherical triangle
            const Real defect = 0.5 * (alpha + gamma - beta); // <= 0: singular up to rounding
            const Real chi = defect > 0.0 && sag > 0.0 ? 2.0 * std::atan(std::sqrt(
                                                                   std::sin(0.5 * (alpha + beta + gamma)) * std::sin(defect) /
                                                                   (std::sin(0.5 * (beta + gamma - alpha)) *
                                                                    std::sin(0.5 * (alpha + beta - gamma)))))
                                                       : 0.0;
            // z = numerator / (sin beta sin alpha sin gamma sin chi), here at
            // cos chi = cx, 1 - cos beta = vb
            const auto numerator = [&](Real cx, Real vb)
            {
                return h2 * vb * (va * vg - sag * cx) - sg * (ca * sg + sa * cg * cx) * g1 -
                       sa * (cg * sa + sg * ca * cx) * g3;
            };
            const Real n0 = numerator(1.0, v0);
            // h2 above X2's value at Y1 = y1, Y3 = y3 (|r| = 1 all three: n0 = 0)
            const bool above = n0 > 0.0 || (n0 == 0.0 && !(g1 > 0.0 && g3 > 0.0));
            const auto pair = bivariate_normal_cdf;
            Real base;
            if (above) // {Y1 < y1, Y3 < y3, X2 > h2} is empty
            {
                base = pair(h1, h3, r13);
                if (s3 < 0.0)
                    base += pair(h1, h2, r12) - norm_cdf(h1);
                if (s1 < 0.0)
                    base += pair(h2, h3, r23) - norm_cdf(h3);
                if (s1 < 0.0 && s3 < 0.0)
                    base += norm_cdf(-h2);
            }
            else // {Y1 > y1, Y3 > y3, X2 < h2} is
            {
                base = 0.0;
                if (s3 > 0.0)
                    base += pair(h1, h2, r12);
                if (s1 > 0.0)
                    base += pair(h2, h3, r23);
                if (s1 > 0.0 && s3 > 0.0)
                    base -= norm_cdf(h2);
            }
            if (!(chi > 0.0))
                return {std::clamp(base, Real(0.0), Real(1.0)), 0.0, 0};
            const Real weight = (above ? -s1 * s3 : s1 * s3) / kTwoPi;
            const auto f = [&](Real x)
            {
                const Real sh = std::sin(0.5 * x), sx = std::sin(x), lag = 2.0 * sh * sh;
                const Real vb = v0 - sag * lag, sb = std::sqrt(vb * (2.0 - vb));
                const Real k = (y1 - y3 + vb * y3) / sb, step = sag * sx / sb;
                const Real z = numerator(1.0 - lag, vb) / (sb * sag * sx);
                return weight * step * std::exp(-0.5 * (k * k + y3 * y3)) * norm_cdf(above ? -z : z);
            };
            // Panels shrinking by 4 towards chi = 0, until what is left is
            // under 1e-17 (f <= min(sin alpha, sin gamma) chi / 2 pi) or under
            // Phi(-40).
            const Real sb0 = std::sqrt(v0 * (2.0 - v0));
            const Real last = std::max(1e-8 / std::sqrt(std::min(sa, sg)), std::abs(n0) / (60.0 * sb0 * sag));
            std::array<Real, 20> edges;
            std::size_t n = edges.size();
            Real x = chi;
            edges[--n] = x;
            while (x > last && n > 1)
                edges[--n] = x *= 0.25;
            edges[--n] = 0.0;
            const QuadratureSum q = gauss_kronrod_adaptive(f, std::span<const Real>(edges).subspan(n), kTolerance, kTrivariateWorstError);
            return {std::clamp(base + q.value, Real(0.0), Real(1.0)), q.error_estimate, q.evaluations};
        }

        /// P(X1 < h1, X2 < h2, X3 < h3), finite bounds, a correlation that is
        /// positive semi-definite up to rounding.
        ///
        /// Plackett 1954 as Genz's TVTL (TVPACK, the code of Genz 2004): scale
        /// the angles of r12 and r13 by t in [0, 1], a = sin(t asin r12),
        /// b = sin(t asin r13), c = r23. At t = 0 variable 1 is independent;
        /// dP/da = phi_2(h1, h2; a) Phi(num / den) and dP/db likewise, with
        ///   num = h3 (1 - a^2) - (b - ac) h1 - (c - ab) h2,
        ///   den^2 = (1 - a^2) det, det = (1 - a^2)(1 - c^2) - (b - ac)^2.
        /// Over the angle the integrand is bounded, by (|asin r12| + |asin
        /// r13|) / 2 pi <= 1/2: phi_2's 1 / sqrt(1 - a^2) is gone.
        ///
        /// When c is near +-1, num and den are both of order sqrt(1 - c^2),
        /// but the terms of num are not: their rounding over den is noise in
        /// the integrand that no panel resolves (#819). So num and det are
        /// written, exactly, in the gaps that are themselves small, with
        /// s = sign c, e = 1 - |c|, gap = h3 - s h2 and delta = b - s a:
        ///   b - ac = delta + s a e,  a - bc = s (b e - delta),
        ///   num = gap (1 - a^2) - (b - ac) h1 + (s e + a delta) h2,
        /// and the other term's, h2 and h3 exchanged,
        ///   num = -s gap (1 - b^2) - (a - bc) h1 + s (e - b delta) h3.
        ///
        /// Where the variance of X1 given X2 and X3, det / (1 - c^2), goes to 0
        /// at t = 1, num / den can cross 0 in a layer next to t = 1 that no
        /// node sees: the value is wrong and the estimate 0. With gamma =
        /// acos c, U and V the sum and the difference of the two angles, that
        /// variance is (cos gamma + cos tU)(cos tV - cos gamma) / sin^2 gamma,
        /// two factors that decrease with t. So its value at t = 1 bounds the
        /// slope of num / den over the path, and one panel to start from is
        /// enough where it is over kNearSingular. Elsewhere,
        /// `near_singular_cdf`.
        QuadraturePrice trivariate_quadrature(Real h1, Real h2, Real h3, Real r12, Real r13, Real r23)
        {
            // The variable left alone at t = 0 is the one off the largest
            // correlation, so that the two scaled correlations are the smaller.
            if (std::abs(r12) > std::abs(r23) && std::abs(r12) >= std::abs(r13))
            { // largest r12: variable 3 first
                std::swap(h1, h3);
                std::swap(r12, r23); // (3, 2, 1): r32 = r23, r31 = r13, r21 = r12
            }
            else if (std::abs(r13) > std::abs(r23))
            { // largest r13: variable 2 first
                std::swap(h1, h2);
                std::swap(r13, r23); // (2, 1, 3): r21 = r12, r23 -> r13, r13 -> r23
            }
            const Real s = r23 < 0.0 ? -1.0 : 1.0, e = 1.0 - std::abs(r23), gap = h3 - s * h2;
            const Real c2 = e * (1.0 + std::abs(r23)); // 1 - c^2
            // var(X1 | X2, X3) = det / c2 at t = 1, the smallest on the path
            if (!(correlation_determinant(r12, r13, r23) > kNearSingular * c2))
                return near_singular_cdf(h1, h2, h3, r12, r13, r23);
            const Real base = norm_cdf(h1) * bivariate_normal_cdf(h2, h3, r23);
            if (r12 == 0.0 && r13 == 0.0)
                return {base, 0.0, 0};
            const Real u12 = std::asin(r12), u13 = std::asin(r13);
            const Real w12 = u12 / kTwoPi, w13 = u13 / kTwoPi;
            // half the sum and half the difference of the angles of b and s a
            const Real mean = 0.5 * (u13 + s * u12), half = 0.5 * (u13 - s * u12);
            const auto f = [&](Real t)
            {
                const Real sm = std::sin(t * mean), cm = std::cos(t * mean);
                const Real sh = std::sin(t * half), ch = std::cos(t * half);
                const Real a = s * (sm * ch - cm * sh), b = sm * ch + cm * sh, delta = 2.0 * cm * sh;
                const Real ca = cm * ch + sm * sh, cb = cm * ch - sm * sh; // the cosines
                const Real a2 = ca * ca, b2 = cb * cb;                     // 1 - a^2, 1 - b^2
                const Real b_ac = delta + s * a * e, a_bc = s * (b * e - delta);
                const Real det = a2 * c2 - b_ac * b_ac;
                Real v = 0.0;
                if (w12 != 0.0)
                    v += w12 * std::exp(-0.5 * ((h1 - a * h2) * (h1 - a * h2) / a2 + h2 * h2)) *
                         norm_cdf((gap * a2 - b_ac * h1 + (s * e + a * delta) * h2) / std::sqrt(a2 * det));
                if (w13 != 0.0)
                    v += w13 * std::exp(-0.5 * ((h1 - b * h3) * (h1 - b * h3) / b2 + h3 * h3)) *
                         norm_cdf((-s * gap * b2 - a_bc * h1 + s * (e - b * delta) * h3) / std::sqrt(b2 * det));
                return v;
            };
            static constexpr std::array<Real, 2> unit = {0.0, 1.0};
            const QuadratureSum q = gauss_kronrod_adaptive(f, unit, kTolerance, kTrivariateWorstError);
            return {std::clamp(base + q.value, Real(0.0), Real(1.0)), q.error_estimate, q.evaluations};
        }

        /// P(X_i < h_i), k <= 3 standard normals of correlation R (row-major
        /// k x k); +inf bounds drop their variable, a -inf one gives 0.
        QuadraturePrice normal_cdf_upto3(std::vector<Real> h, std::vector<Real> R)
        {
            std::size_t k = h.size();
            for (std::size_t i = 0; i < k;)
            {
                if (h[i] == -kInf)
                    return {};
                if (h[i] == kInf)
                {
                    std::vector<Real> h2, R2;
                    for (std::size_t a = 0; a < k; ++a)
                        if (a != i)
                        {
                            h2.push_back(h[a]);
                            for (std::size_t b = 0; b < k; ++b)
                                if (b != i)
                                    R2.push_back(R[a * k + b]);
                        }
                    h.swap(h2);
                    R.swap(R2);
                    --k;
                    i = 0;
                    continue;
                }
                ++i;
            }
            for (Real &r : R)
                r = std::clamp(r, Real(-1.0), Real(1.0));
            if (k == 0)
                return {1.0, 0.0, 0};
            if (k == 1)
                return {norm_cdf(h[0]), 0.0, 0};
            if (k == 2)
                return {bivariate_normal_cdf(h[0], h[1], R[1]), 0.0, 0};
            return trivariate_quadrature(clamp_bound(h[0]), clamp_bound(h[1]), clamp_bound(h[2]), R[1], R[2], R[5]);
        }
    } // namespace

    QuadraturePrice trivariate_normal_quadrature(Real h1, Real h2, Real h3, Real r12, Real r13, Real r23)
    {
        if (!(std::abs(r12) < 1.0 && std::abs(r13) < 1.0 && std::abs(r23) < 1.0) ||
            !(correlation_determinant(r12, r13, r23) > 0.0))
            throw InvalidInput("trivariate_normal_cdf: a positive definite correlation");
        if (std::isnan(h1) || std::isnan(h2) || std::isnan(h3))
            throw InvalidInput("trivariate_normal_cdf: bounds are not numbers");
        return normal_cdf_upto3({h1, h2, h3}, {1.0, r12, r13, r12, 1.0, r23, r13, r23, 1.0});
    }

    Real trivariate_normal_cdf(Real h1, Real h2, Real h3, Real r12, Real r13, Real r23)
    {
        return trivariate_normal_quadrature(h1, h2, h3, r12, r13, r23).value;
    }

    QuadraturePrice min_max_option_quadrature(const LognormalAssets &assets, Real K, bool call, bool on_max)
    {
        const std::size_t n = assets.forwards.size();
        if (n < 1 || n > 3 || assets.vols.size() != n || assets.correlation.size() != n * n)
            throw InvalidInput("min_max_option: 1 to 3 assets, their vols and an n x n correlation");
        if (!(assets.maturity > 0.0) || !(assets.discount > 0.0))
            throw InvalidInput("min_max_option: positive maturity and discount factor");
        if (!std::isfinite(K))
            throw InvalidInput("min_max_option: a finite strike");
        const Real T = assets.maturity, sT = std::sqrt(T);
        const auto &F = assets.forwards;
        const auto &s = assets.vols;
        const auto rho = [&](std::size_t i, std::size_t j)
        { return assets.correlation[i * n + j]; };
        for (std::size_t i = 0; i < n; ++i)
        {
            if (!(F[i] > 0.0) || !(s[i] >= 0.0))
                throw InvalidInput("min_max_option: positive forwards, non-negative vols");
            for (std::size_t j = 0; j < n; ++j)
                if (std::abs(rho(i, j) - rho(j, i)) > 1e-12 || (i == j && std::abs(rho(i, j) - 1.0) > 1e-12) ||
                    (i != j && !(std::abs(rho(i, j)) < 1.0)))
                    throw InvalidInput("min_max_option: a symmetric correlation, unit diagonal, |rho| < 1");
        }
        if (n == 3 && !(correlation_determinant(rho(0, 1), rho(0, 2), rho(1, 2)) > 0.0))
            throw InvalidInput("min_max_option: the correlation is not positive definite");
        // An asset that does not move is its forward F: a floor under the max,
        // a cap on the min, m' of the others. With x = (F - K)^+ (call) or
        // (K - F)^+ (put):
        //   (max(m', F) - K)^+ = x + (m' - max(F, K))^+,
        //   (K - min(m', F))^+ = x + (min(F, K) - m')^+,
        //   (min(m', F) - K)^+ = (m' - K)^+ - (m' - F)^+ if x > 0, else 0,
        //   (K - max(m', F))^+ = (K - m')^+ - (F - m')^+ if x > 0, else 0.
        for (std::size_t i = 0; i < n; ++i)
            if (s[i] * sT <= kStillStdev)
            {
                const Real x = std::max(call ? F[i] - K : K - F[i], Real(0.0));
                QuadraturePrice out{assets.discount * x, 0.0, 0};
                if (n == 1 || (call != on_max && x == 0.0))
                    return out;
                LognormalAssets others;
                others.maturity = T;
                others.discount = assets.discount;
                for (std::size_t j = 0; j < n; ++j)
                    if (j != i)
                    {
                        others.forwards.push_back(F[j]);
                        others.vols.push_back(s[j]);
                        for (std::size_t l = 0; l < n; ++l)
                            if (l != i)
                                others.correlation.push_back(rho(j, l));
                    }
                if (call == on_max)
                    out.value += min_max_option(others, call ? std::max(F[i], K) : std::min(F[i], K), call, on_max);
                else
                    out.value = min_max_option(others, K, call, on_max) - min_max_option(others, F[i], call, on_max);
                return out;
            }
        // vol of ln(S_i / S_j) per unit sqrt time
        const auto sig = [&](std::size_t i, std::size_t j)
        { return std::sqrt(ratio_variance(s[i], s[j], rho(i, j))); };
        // cov(ln S_i / S_j, ln S_i / S_l) per unit time, s_i^2 - rho_il s_i s_l
        // - rho_ij s_i s_j + rho_jl s_j s_l, in the gaps too.
        const auto covariance = [&](std::size_t i, std::size_t j, std::size_t l)
        {
            return (s[i] - s[j]) * (s[i] - s[l]) + (1.0 - rho(i, j)) * s[i] * s[j] +
                   (1.0 - rho(i, l)) * s[i] * s[l] - (1.0 - rho(j, l)) * s[j] * s[l];
        };
        // Johnson 1987: E[S_i 1{S_i the max (min), S_i > K}] = F_i P^i(...),
        // under the measure of numeraire S_i: ln S_i has its mean raised by
        // s_i^2 T and ln(S_i / S_j) by s_ij^2 T / 2. With K <= 0, the strike
        // condition drops (its bound +inf): the asset's part of E[m].
        QuadraturePrice out;
        const auto probability = [&out](std::vector<Real> h, std::vector<Real> R, Real notional)
        {
            const QuadraturePrice p = normal_cdf_upto3(std::move(h), std::move(R));
            out.error_estimate += notional * p.error_estimate;
            out.evaluations += p.evaluations;
            return p.value;
        };
        Real asset_legs = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            std::vector<std::size_t> o;
            for (std::size_t j = 0; j < n; ++j)
                if (j != i)
                    o.push_back(j);
            const std::size_t k = n;
            std::vector<Real> h(k), R(k * k, 0.0);
            h[0] = K > 0.0 ? (std::log(F[i] / K) + 0.5 * s[i] * s[i] * T) / (s[i] * sT) : kInf;
            for (std::size_t a = 0; a < o.size(); ++a)
            {
                const std::size_t j = o[a];
                const Real sij = sig(i, j);
                if (!(sij > 0.0))
                    throw InvalidInput("min_max_option: two assets of equal vol perfectly correlated");
                const Real d = (log_ratio(F[i], F[j]) + 0.5 * sij * sij * T) / (sij * sT);
                h[a + 1] = on_max ? d : -d;
                // corr(ln S_i, ln S_i / S_j), signed by the event's direction
                const Real c0 = ((s[i] - s[j]) + (1.0 - rho(i, j)) * s[j]) / sij;
                R[a + 1] = R[(a + 1) * k] = on_max ? c0 : -c0;
                for (std::size_t b = 0; b < o.size(); ++b)
                {
                    const std::size_t l = o[b];
                    const Real sil = sig(i, l);
                    R[(a + 1) * k + b + 1] = a == b ? 1.0 : covariance(i, j, l) / (sij * sil);
                }
            }
            R[0] = 1.0;
            asset_legs += F[i] * probability(std::move(h), std::move(R), F[i]);
        }
        Real level = 0.0; // E[m]
        Real c;
        if (K <= 0.0)
        {
            level = asset_legs;
            c = level - K;
        }
        else
        {
            std::vector<Real> h(n), R(n * n);
            for (std::size_t i = 0; i < n; ++i)
            {
                const Real d2 = (std::log(F[i] / K) - 0.5 * s[i] * s[i] * T) / (s[i] * sT);
                h[i] = on_max ? -d2 : d2;
                for (std::size_t j = 0; j < n; ++j)
                    R[i * n + j] = rho(i, j);
            }
            const Real p_all = probability(std::move(h), std::move(R), K); // P(all < K) (max) or P(all > K) (min)
            c = asset_legs - K * (on_max ? 1.0 - p_all : p_all);
            if (!call)
                level = min_max_option(assets, 0.0, true, on_max) / assets.discount;
        }
        // (K - m)^+ = (m - K)^+ - (m - K)
        out.value = assets.discount * (call ? c : c - (level - K));
        out.error_estimate *= assets.discount;
        return out;
    }

    Real min_max_option(const LognormalAssets &assets, Real K, bool call, bool on_max)
    {
        return min_max_option_quadrature(assets, K, call, on_max).value;
    }
} // namespace quantModeling::analytic
