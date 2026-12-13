#ifndef UTILS_JET_HPP
#define UTILS_JET_HPP

#include <cmath>

/**
 * @file jet.hpp
 * @brief Second-order forward-mode automatic differentiation (issue #550).
 *
 * A Jet<N> carries a value, its gradient and its Hessian with respect to N
 * chosen inputs. Every operation propagates all three by the chain rule:
 *
 *     f(x):    g = f' gx,                    H = f' Hx + f'' gx gx^T
 *     a * b:   g = b ga + a gb,              H = b Ha + a Hb + ga gb^T + gb ga^T
 *     a / b:   g = (ga - q gb) / b,          H = (Ha - q Hb - gb gq^T - gq gb^T) / b
 *
 * so one evaluation of a closed form templated on its number type gives the
 * price, every first-order greek and every second-order one, exactly. The
 * cost is O(N^2) per operation, nothing for a closed form of a hundred
 * operations; the analytic engines use it in place of derivatives written by
 * hand (engines/analytic/closed_form_greeks.hpp).
 *
 * Dual<N> (utils/dual.hpp) is the first-order type the GPU uses; this one is
 * host-only and adds the Hessian, which gamma needs. The value of a Jet is
 * computed by the same double operations as the plain formula, so a price
 * read from a Jet is the price the double code gives, to the bit.
 *
 * The Hessian is computed on its upper triangle and mirrored, so it is
 * symmetric to the bit.
 *
 * Comparisons look at the value only: control flow is not differentiated.
 */

namespace quantModeling
{
    namespace jet
    {

        template <int N>
        struct Jet
        {
            double v = 0.0;
            double g[N] = {};
            double h[N][N] = {};

            Jet() = default;
            Jet(double x) // NOLINT: implicit, a constant
                : v(x)
            {
            }

            /// The input number i: value x, gradient e_i, Hessian 0.
            static Jet variable(double x, int i)
            {
                Jet r(x);
                r.g[i] = 1.0;
                return r;
            }

            double value() const { return v; }
            double gradient(int i) const { return g[i]; }
            double hessian(int i, int j) const { return h[i][j]; }

            Jet &operator+=(const Jet &o)
            {
                v += o.v;
                for (int i = 0; i < N; ++i)
                {
                    g[i] += o.g[i];
                    for (int j = 0; j < N; ++j)
                        h[i][j] += o.h[i][j];
                }
                return *this;
            }
            Jet &operator-=(const Jet &o)
            {
                v -= o.v;
                for (int i = 0; i < N; ++i)
                {
                    g[i] -= o.g[i];
                    for (int j = 0; j < N; ++j)
                        h[i][j] -= o.h[i][j];
                }
                return *this;
            }
            Jet &operator*=(double c)
            {
                v *= c;
                for (int i = 0; i < N; ++i)
                {
                    g[i] *= c;
                    for (int j = 0; j < N; ++j)
                        h[i][j] *= c;
                }
                return *this;
            }
            Jet &operator/=(double c)
            {
                v /= c;
                for (int i = 0; i < N; ++i)
                {
                    g[i] /= c;
                    for (int j = 0; j < N; ++j)
                        h[i][j] /= c;
                }
                return *this;
            }
            Jet &operator*=(const Jet &o)
            {
                Jet r(v * o.v);
                for (int i = 0; i < N; ++i)
                {
                    r.g[i] = g[i] * o.v + v * o.g[i];
                    for (int j = i; j < N; ++j)
                        r.h[i][j] = r.h[j][i] = h[i][j] * o.v + v * o.h[i][j] + g[i] * o.g[j] + o.g[i] * g[j];
                }
                return *this = r;
            }
            Jet &operator/=(const Jet &o)
            {
                Jet r(v / o.v);
                for (int i = 0; i < N; ++i)
                    r.g[i] = (g[i] - r.v * o.g[i]) / o.v;
                for (int i = 0; i < N; ++i)
                    for (int j = i; j < N; ++j)
                        r.h[i][j] = r.h[j][i] = (h[i][j] - r.v * o.h[i][j] - o.g[i] * r.g[j] - r.g[i] * o.g[j]) / o.v;
                return *this = r;
            }
        };

        /// A value as a double, for code templated on its number type.
        inline double value_of(double x)
        {
            return x;
        }
        template <int N>
        double value_of(const Jet<N> &x)
        {
            return x.v;
        }

        namespace jet_detail
        {
            /// f(x) with f'(x) = d1 and f''(x) = d2: the chain rule to second order.
            template <int N>
            Jet<N> chain(const Jet<N> &x, double f, double d1, double d2)
            {
                Jet<N> r(f);
                for (int i = 0; i < N; ++i)
                {
                    r.g[i] = d1 * x.g[i];
                    for (int j = i; j < N; ++j)
                        r.h[i][j] = r.h[j][i] = d1 * x.h[i][j] + d2 * x.g[i] * x.g[j];
                }
                return r;
            }
        } // namespace jet_detail

        // ── arithmetic ──────────────────────────────────────────────────────────
        template <int N>
        Jet<N> operator+(Jet<N> a, const Jet<N> &b)
        {
            return a += b;
        }
        template <int N>
        Jet<N> operator-(Jet<N> a, const Jet<N> &b)
        {
            return a -= b;
        }
        template <int N>
        Jet<N> operator*(Jet<N> a, const Jet<N> &b)
        {
            return a *= b;
        }
        template <int N>
        Jet<N> operator/(Jet<N> a, const Jet<N> &b)
        {
            return a /= b;
        }
        template <int N>
        Jet<N> operator+(Jet<N> a, double b)
        {
            a.v += b;
            return a;
        }
        template <int N>
        Jet<N> operator+(double a, Jet<N> b)
        {
            b.v += a;
            return b;
        }
        template <int N>
        Jet<N> operator-(Jet<N> a, double b)
        {
            a.v -= b;
            return a;
        }
        template <int N>
        Jet<N> operator-(const Jet<N> &a)
        {
            Jet<N> r = a;
            r *= -1.0;
            return r;
        }
        template <int N>
        Jet<N> operator-(double a, const Jet<N> &b)
        {
            Jet<N> r = -b;
            r.v = a - b.v;
            return r;
        }
        template <int N>
        Jet<N> operator*(Jet<N> a, double b)
        {
            return a *= b;
        }
        template <int N>
        Jet<N> operator*(double a, Jet<N> b)
        {
            return b *= a;
        }
        template <int N>
        Jet<N> operator/(Jet<N> a, double b)
        {
            return a /= b;
        }
        template <int N>
        Jet<N> operator/(double a, const Jet<N> &b)
        {
            return Jet<N>(a) / b;
        }

        // ── comparisons: on the value ───────────────────────────────────────────
#define QM_JET_COMPARISON(OP)                          \
    template <int N>                                   \
    bool operator OP(const Jet<N> &a, const Jet<N> &b) \
    {                                                  \
        return a.v OP b.v;                             \
    }                                                  \
    template <int N>                                   \
    bool operator OP(const Jet<N> &a, double b)        \
    {                                                  \
        return a.v OP b;                               \
    }                                                  \
    template <int N>                                   \
    bool operator OP(double a, const Jet<N> &b)        \
    {                                                  \
        return a OP b.v;                               \
    }
        QM_JET_COMPARISON(<)
        QM_JET_COMPARISON(<=)
        QM_JET_COMPARISON(>)
        QM_JET_COMPARISON(>=)
#undef QM_JET_COMPARISON

        // ── functions (found by argument-dependent lookup after `using std::…`) ─
        template <int N>
        Jet<N> exp(const Jet<N> &x)
        {
            const double e = std::exp(x.v);
            return jet_detail::chain(x, e, e, e);
        }
        template <int N>
        Jet<N> expm1(const Jet<N> &x)
        {
            const double e = std::exp(x.v);
            return jet_detail::chain(x, std::expm1(x.v), e, e);
        }
        template <int N>
        Jet<N> log(const Jet<N> &x)
        {
            const double inv = 1.0 / x.v;
            return jet_detail::chain(x, std::log(x.v), inv, -inv * inv);
        }
        template <int N>
        Jet<N> sqrt(const Jet<N> &x)
        {
            const double s = std::sqrt(x.v);
            return jet_detail::chain(x, s, 0.5 / s, -0.25 / (s * x.v));
        }

        /// b^e for a positive base: the derivatives of exp(e log b), the value
        /// std::pow's, as the double formula has it.
        template <int N>
        Jet<N> pow(const Jet<N> &b, const Jet<N> &e)
        {
            Jet<N> r = exp(e * log(b));
            r.v = std::pow(b.v, e.v);
            return r;
        }
        template <int N>
        Jet<N> pow(const Jet<N> &b, double e)
        {
            const double p = std::pow(b.v, e);
            return jet_detail::chain(b, p, e * p / b.v, e * (e - 1.0) * p / (b.v * b.v));
        }

        /// The standard normal density, as utils/stats.hpp's norm_pdf.
        inline double normal_pdf(double x)
        {
            return 0.39894228040143267793994605993438 * std::exp(-0.5 * x * x);
        }
        template <int N>
        Jet<N> normal_pdf(const Jet<N> &x)
        {
            const double p = normal_pdf(x.v);
            return jet_detail::chain(x, p, -x.v * p, (x.v * x.v - 1.0) * p);
        }

        /// The standard normal CDF, as utils/stats.hpp's norm_cdf (same value
        /// to the bit).
        inline double normal_cdf(double x)
        {
            return 0.5 * std::erfc(-x / std::sqrt(2.0));
        }
        template <int N>
        Jet<N> normal_cdf(const Jet<N> &x)
        {
            const double p = normal_pdf(x.v);
            return jet_detail::chain(x, normal_cdf(x.v), p, -x.v * p);
        }

        namespace jet_detail
        {
            /// g(z) = ln N(z) + z^2 / 2 = ln(erfcx(u) / 2), u = -z / sqrt 2,
            /// for z <= 0, with g' = lambda + z and g'' = 1 - lambda (lambda + z),
            /// lambda = phi(z) / N(z) the inverse Mills ratio (#589). Finite
            /// where N(z) underflows. erfcx(u) is e^{u^2} erfc(u) below u = 10,
            /// and beyond, sqrt(pi) erfcx(u) = 1 / (u + R(u)) with the continued
            /// fraction R(u) = (1/2) / (u + 1 / (u + (3/2) / (u + 2 / (u + ...)))),
            /// which also gives lambda + z = sqrt 2 R(u) without cancellation.
            struct LogMillsCdf
            {
                double g, dg, d2g;
            };
            inline LogMillsCdf log_mills_cdf(double z)
            {
                constexpr double kSqrt2 = 1.41421356237309504880168872420969808;
                constexpr double kSqrtPi = 1.77245385090551602729816748334114518;
                const double u = -z / kSqrt2;
                double g, lambda_plus_z, lambda;
                if (u < 10.0)
                {
                    const double ec = std::erfc(u);
                    g = std::log(0.5 * ec) + u * u;
                    const double s = 1.0 / (kSqrtPi * std::exp(u * u) * ec); // u + R(u)
                    lambda = kSqrt2 * s;
                    lambda_plus_z = kSqrt2 * (s - u);
                }
                else
                {
                    double r = 0.0;
                    for (int j = 60; j >= 1; --j)
                        r = (0.5 * j) / (u + r);
                    g = -std::log(2.0 * kSqrtPi * (u + r));
                    lambda = kSqrt2 * (u + r);
                    lambda_plus_z = kSqrt2 * r;
                }
                return {g, lambda_plus_z, 1.0 - lambda * lambda_plus_z};
            }
        } // namespace jet_detail

        /// ln N(z) + z^2 / 2 for z <= 0 (jet_detail::log_mills_cdf).
        inline double log_mills_cdf(double z)
        {
            return jet_detail::log_mills_cdf(z).g;
        }
        template <int N>
        Jet<N> log_mills_cdf(const Jet<N> &z)
        {
            const auto m = jet_detail::log_mills_cdf(z.v);
            return jet_detail::chain(z, m.g, m.dg, m.d2g);
        }

        namespace jet_detail
        {
            /// exprel(x) = (e^x - 1) / x and its first two derivatives. By the
            /// series sum x^k / (k + 1)! for |x| <= 1, where the closed forms
            /// cancel; by those closed forms beyond. 1 / 27! < 1e-28, so 26
            /// terms are exact in double on |x| <= 1.
            struct Exprel
            {
                double f, d1, d2;
            };
            inline Exprel exprel_with_derivatives(double x)
            {
                if (std::abs(x) <= 1.0)
                {
                    // c_k = 1 / (k + 1)!; f = sum c_k x^k, f' = sum k c_k x^{k-1},
                    // f'' = sum k (k - 1) c_k x^{k-2}. Horner from the top.
                    constexpr int K = 26;
                    double c[K + 1];
                    c[0] = 1.0;
                    for (int k = 1; k <= K; ++k)
                        c[k] = c[k - 1] / (k + 1);
                    double f = 0.0, d1 = 0.0, d2 = 0.0;
                    for (int k = K; k >= 0; --k)
                    {
                        f = f * x + c[k];
                        if (k >= 1)
                            d1 = d1 * x + k * c[k];
                        if (k >= 2)
                            d2 = d2 * x + k * (k - 1) * c[k];
                    }
                    return {f, d1, d2};
                }
                const double e = std::exp(x), em1 = std::expm1(x);
                return {em1 / x, (x * e - em1) / (x * x), (e * (x * x - 2.0 * x + 2.0) - 2.0) / (x * x * x)};
            }
        } // namespace jet_detail

        /// (e^x - 1) / x, 1 at x = 0, without the cancellation of the quotient
        /// near 0: the growth factor of an average, of an annuity.
        inline double exprel(double x)
        {
            return jet_detail::exprel_with_derivatives(x).f;
        }
        template <int N>
        Jet<N> exprel(const Jet<N> &x)
        {
            const auto e = jet_detail::exprel_with_derivatives(x.v);
            return jet_detail::chain(x, e.f, e.d1, e.d2);
        }

    } // namespace jet

    using jet::Jet;

} // namespace quantModeling

#endif // UTILS_JET_HPP
