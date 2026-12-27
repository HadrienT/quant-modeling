#include "quantModeling/engines/analytic/cheyette_sv_swaption.hpp"

#include "quantModeling/engines/analytic/swap.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <map>
#include <numbers>

namespace quantModeling
{
    namespace
    {
        using Complex = std::complex<double>;

        /// (a + ib)(c + id) without the C99 rules for infinities.
        inline Complex mul(const Complex &u, const Complex &v)
        {
            return {u.real() * v.real() - u.imag() * v.imag(), u.real() * v.imag() + u.imag() * v.real()};
        }

        /// The swap rate S = N / A seen from t, both combinations of bonds,
        /// and its derivatives in the state.
        class SwapRate
        {
          public:
            SwapRate(InterestRateSwap swap, Time expiry, const CheyetteSvModel &model)
                : model_(&model)
            {
                // The swap is affine in its rate: its value at 0 is the
                // floating leg, what a rate of 1 takes away the annuity.
                swap.payer = true;
                const MultiCurve curves{model.discount(), model.projection()};
                std::map<Time, std::pair<Real, Real>> bonds;
                for (const Real k : {0.0, 1.0})
                {
                    swap.fixed_rate = k;
                    for (const BondCashflow &c : swap_as_bonds(swap, expiry, curves))
                    {
                        auto &[floating, annuity] = bonds[c.time];
                        annuity -= (k == 0.0 ? -1.0 : 1.0) * c.amount;
                        if (k == 0.0)
                            floating += c.amount;
                    }
                }
                for (const auto &[time, amounts] : bonds)
                    flows_.push_back({time, amounts.first, amounts.second});
            }

            struct Derivatives
            {
                Real A, S;
                Real log_A_x; ///< L0, eq. 2.9
                Real S_x, S_xx, S_xy;
            };

            Derivatives operator()(Time t, Real x, Real y) const
            {
                // d/dx P = -G P, d/dy P = -G^2 P / 2.
                Real N = 0, Nx = 0, Nxx = 0, Nxy = 0, A = 0, Ax = 0, Axx = 0, Axy = 0;
                const Real today = model_->discount().discount(t);
                for (const Flow &f : flows_)
                {
                    const Real G = model_->G(t, f.time);
                    const Real P = model_->discount().discount(f.time) / today * std::exp(-G * x - 0.5 * G * G * y);
                    const Real n = f.floating * P, a = f.annuity * P;
                    N += n;
                    Nx -= G * n;
                    Nxx += G * G * n;
                    Nxy += 0.5 * G * G * G * n;
                    A += a;
                    Ax -= G * a;
                    Axx += G * G * a;
                    Axy += 0.5 * G * G * G * a;
                }
                // Hence d/dy = -d2/dx2 / 2 on both.
                const Real S = N / A, Sx = (Nx - S * Ax) / A, Sy = -0.5 * (Nxx - S * Axx) / A;
                return {A, S, Ax / A, Sx, (Nxx - 2.0 * Sx * Ax - S * Axx) / A,
                        (Nxy - Sx * (-0.5 * Axx) - Sy * Ax - S * Axy) / A};
            }

          private:
            struct Flow
            {
                Time time;
                Real floating, annuity;
            };
            const CheyetteSvModel *model_;
            std::vector<Flow> flows_;
        };

        /// The coefficients of one time step, at its middle.
        struct Layer
        {
            Time dt;
            Real alpha, beta, nu2;
            Real L0;         ///< d ln A / dx at the expected state
            Real a0, ax, ay; ///< the loading there and its slopes (eq. 2.22)
            Real mean2;      ///< the square of sigma's mean (eq. 3.6)
        };

        struct Path
        {
            std::vector<Layer> layers; ///< from today to the expiry
            Real lowest, highest;      ///< of sigma's mean
        };

        /// The expected state: the model's equations without their noise,
        /// under the annuity measure (Runge-Kutta 4), read at mid steps.
        Path expected_path(const SwapRate &rate, Time expiry, const CheyetteSvModel &model, int steps_per_year)
        {
            const CheyetteSvParams &p = model.params();
            Path path;
            Real x = 0.0, y = 0.0, m = p.sigma0;
            path.lowest = path.highest = m;
            Time s = 0.0;
            while (s < expiry)
            {
                const std::size_t b = model.bucket(s);
                const Time end = b < p.bucket_ends.size() ? std::min(expiry, p.bucket_ends[b]) : expiry;
                const Real alpha = p.alpha[b], beta = p.beta[b];
                const int n = std::max(4, static_cast<int>(std::ceil((end - s) * steps_per_year - 1e-9)));
                const Time dt = (end - s) / n, h = 0.5 * dt;
                const auto advance = [&](Time t)
                {
                    struct D
                    {
                        Real x, y, m;
                    };
                    const auto slope = [&](Time u, Real xu, Real yu, Real mu) -> D
                    {
                        const Real L = rate(u, xu, yu).log_A_x, v = alpha * alpha * mu * mu;
                        return {yu - p.mean_reversion * xu + v * L, v - 2.0 * p.mean_reversion * yu,
                                (p.kappa1 + p.kappa2 * mu) * (p.theta - mu) + alpha * beta * mu * mu * L};
                    };
                    const D k1 = slope(t, x, y, m);
                    const D k2 = slope(t + 0.5 * h, x + 0.5 * h * k1.x, y + 0.5 * h * k1.y, m + 0.5 * h * k1.m);
                    const D k3 = slope(t + 0.5 * h, x + 0.5 * h * k2.x, y + 0.5 * h * k2.y, m + 0.5 * h * k2.m);
                    const D k4 = slope(t + h, x + h * k3.x, y + h * k3.y, m + h * k3.m);
                    x += h / 6.0 * (k1.x + 2.0 * k2.x + 2.0 * k3.x + k4.x);
                    y += h / 6.0 * (k1.y + 2.0 * k2.y + 2.0 * k3.y + k4.y);
                    m += h / 6.0 * (k1.m + 2.0 * k2.m + 2.0 * k3.m + k4.m);
                };
                for (int k = 0; k < n; ++k)
                {
                    const Time t = s + k * dt;
                    advance(t);
                    const auto d = rate(t + h, x, y);
                    path.layers.push_back({dt, alpha, beta, beta * beta + p.epsilon[b] * p.epsilon[b], d.log_A_x,
                                           alpha * d.S_x, alpha * d.S_xx, alpha * d.S_xy, m * m});
                    advance(t + h);
                    path.lowest = std::min(path.lowest, m);
                    path.highest = std::max(path.highest, m);
                }
                s = end;
            }
            return path;
        }

        struct Transform
        {
            Complex frozen; ///< E[exp(z (S_T - S_0))] with the loading a0
            Complex slope;  ///< its first variation in the loading's slope
        };

        /// The equations in l = ln sigma, backwards from the expiry.
        class VolatilityEquations
        {
          public:
            VolatilityEquations(const Path &path, const CheyetteSvModel &model, Time expiry, int points, bool first_order)
                : layers_(path.layers), p_(model.params()), first_order_(first_order), n_(static_cast<std::size_t>(points))
            {
                Real nu2 = 0.0;
                for (const Layer &l : layers_)
                    nu2 = std::max(nu2, l.nu2);
                // ln sigma's spread, that of the linear mean reversion, held
                // above 1 % so that the grid has a width without noise.
                const Real k = 2.0 * (p_.kappa1 + p_.kappa2 * p_.theta);
                const Real horizon = k * expiry > 1e-8 ? (1.0 - std::exp(-k * expiry)) / k : expiry;
                const Real sd = std::max(0.01, std::sqrt(nu2 * horizon));
                // sigma0 is a node: the only value read at the end.
                const Real lo = std::log(path.lowest) - 6.0 * sd, hi = std::log(path.highest) + 6.0 * sd;
                h_ = (hi - lo) / static_cast<Real>(n_ - 1);
                start_ = static_cast<std::size_t>(std::lround((std::log(p_.sigma0) - lo) / h_));
                sigma_.resize(n_);
                for (std::size_t i = 0; i < n_; ++i)
                    sigma_[i] = p_.sigma0 * std::exp(h_ * (static_cast<Real>(i) - static_cast<Real>(start_)));
            }

            /// z = -phi in the paper's notation.
            Transform operator()(Complex z) const
            {
                const Complex zero{0.0, 0.0};
                std::vector<Complex> f(n_, Complex{1.0, 0.0}), gx(n_), gy(n_), g0(n_), source(n_), f1(n_), gx1(n_), gy1(n_), g01(n_);
                std::vector<Complex> lower(n_), diag(n_), upper(n_);
                for (auto layer = layers_.rbegin(); layer != layers_.rend(); ++layer)
                {
                    const Layer &l = *layer;
                    const Real half = 0.5 * l.dt;
                    // The operator of eq. 3.43. No flow through the ends.
                    for (std::size_t i = 0; i < n_; ++i)
                    {
                        const Real s = sigma_[i];
                        const Complex drift = (p_.kappa1 + p_.kappa2 * s) * (p_.theta - s) / s +
                                              l.alpha * l.beta * l.L0 * s - 0.5 * l.nu2 + z * (l.beta * l.a0 * s);
                        const Real d2 = 0.5 * l.nu2 / (h_ * h_);
                        const Complex d1 = drift / (2.0 * h_);
                        const Complex kill = 0.5 * l.a0 * l.a0 * s * s * mul(z, z);
                        lower[i] = i > 0 ? d2 - d1 : zero;
                        upper[i] = i + 1 < n_ ? d2 + d1 : zero;
                        diag[i] = -2.0 * d2 + kill;
                        if (i == 0)
                            diag[i] += d2 - d1;
                        if (i + 1 == n_)
                            diag[i] += d2 + d1;
                    }
                    // (1 - half (L - decay)) u1 = (1 + half (L - decay)) u + dt source
                    const auto solve = [&](const std::vector<Complex> &u, Real decay, const std::vector<Complex> *src,
                                           std::vector<Complex> &out)
                    {
                        thread_local std::vector<Complex> c;
                        c.resize(n_);
                        for (std::size_t i = 0; i < n_; ++i)
                        {
                            Complex r = u[i] + half * mul(diag[i] - decay, u[i]);
                            if (i > 0)
                                r += half * mul(lower[i], u[i - 1]);
                            if (i + 1 < n_)
                                r += half * mul(upper[i], u[i + 1]);
                            if (src)
                                r += l.dt * (*src)[i];
                            Complex pivot = 1.0 - half * (diag[i] - decay);
                            if (i > 0)
                            {
                                pivot += half * mul(lower[i], c[i - 1]);
                                r += half * mul(lower[i], out[i - 1]);
                            }
                            const Complex inverse = std::conj(pivot) / std::norm(pivot);
                            c[i] = mul(-half * upper[i], inverse);
                            out[i] = mul(r, inverse);
                        }
                        for (std::size_t i = n_ - 1; i-- > 0;)
                            out[i] -= mul(c[i], out[i + 1]);
                    };
                    const auto slope = [&](const std::vector<Complex> &u, const std::vector<Complex> &v, std::size_t i)
                    {
                        const std::size_t a = i > 0 ? i - 1 : i, b = i + 1 < n_ ? i + 1 : i;
                        return (u[b] + v[b] - u[a] - v[a]) / (4.0 * h_);
                    };
                    solve(f, 0.0, nullptr, f1);
                    if (first_order_)
                    {
                        std::vector<Complex> &q = f_source_buffer();
                        q.resize(n_);
                        for (std::size_t i = 0; i < n_; ++i)
                        {
                            const Real s = sigma_[i];
                            q[i] = mul(z, l.beta * s * slope(f, f1, i) + (l.a0 * s * s) * mul(z, 0.5 * (f[i] + f1[i])));
                            source[i] = l.ax * q[i];
                        }
                        const Real lambda = p_.mean_reversion;
                        solve(gx, lambda, &source, gx1); // eq. 3.45
                        for (std::size_t i = 0; i < n_; ++i)
                            source[i] = l.ay * q[i] + 0.5 * (gx[i] + gx1[i]);
                        solve(gy, 2.0 * lambda, &source, gy1); // eq. 3.46
                        for (std::size_t i = 0; i < n_; ++i)
                        {
                            const Real s = sigma_[i], ry = l.alpha * l.alpha * (s * s - l.mean2);
                            source[i] = mul(l.L0 * ry + z * (l.alpha * l.a0 * s * s), 0.5 * (gx[i] + gx1[i])) +
                                        0.5 * ry * (gy[i] + gy1[i]) + l.alpha * l.beta * s * slope(gx, gx1, i);
                        }
                        solve(g0, 0.0, &source, g01); // eq. 3.47
                        gx.swap(gx1);
                        gy.swap(gy1);
                        g0.swap(g01);
                    }
                    f.swap(f1);
                }
                return {f[start_], g0[start_]};
            }

          private:
            static std::vector<Complex> &f_source_buffer()
            {
                thread_local std::vector<Complex> q;
                return q;
            }

            const std::vector<Layer> &layers_;
            const CheyetteSvParams &p_;
            bool first_order_;
            std::size_t n_;
            Real h_ = 0.0;
            std::size_t start_ = 0;
            std::vector<Real> sigma_;
        };

        /// The same transform by the paper's polynomials in v = sigma - theta:
        /// E1, ln f = A0 + A1 v + A2 v^2 (its appendix B), and a variation of
        /// degree 6 (eq. 3.50 to 3.53), by Runge-Kutta 4.
        class PolynomialEquations
        {
          public:
            PolynomialEquations(const Path &path, const CheyetteSvModel &model, bool first_order)
                : layers_(path.layers), p_(model.params()), first_order_(first_order) {}

            Transform operator()(Complex z) const
            {
                State u{Polynomial(3), Polynomial(kDegree + 1), Polynomial(kDegree + 1), Polynomial(kDegree + 1)};
                for (auto layer = layers_.rbegin(); layer != layers_.rend(); ++layer)
                {
                    constexpr int substeps = 2;
                    const Real h = layer->dt / substeps;
                    for (int k = 0; k < substeps; ++k)
                    {
                        const State k1 = slope(u, *layer, z), k2 = slope(advance(u, 0.5 * h, k1), *layer, z);
                        const State k3 = slope(advance(u, 0.5 * h, k2), *layer, z), k4 = slope(advance(u, h, k3), *layer, z);
                        u = advance(advance(advance(advance(u, h / 6.0, k1), h / 3.0, k2), h / 3.0, k3), h / 6.0, k4);
                    }
                }
                const Real v = p_.sigma0 - p_.theta;
                const Complex frozen = std::exp(value(u.log_f, v));
                return {frozen, mul(frozen, value(u.p0, v))};
            }

          private:
            static constexpr std::size_t kDegree = 6;
            using Polynomial = std::vector<Complex>;
            struct State
            {
                Polynomial log_f, px, py, p0;
            };

            static Complex value(const Polynomial &a, Real v)
            {
                Complex r{};
                for (std::size_t i = a.size(); i-- > 0;)
                    r = r * v + a[i];
                return r;
            }
            static Polynomial product(const Polynomial &a, const Polynomial &b)
            {
                Polynomial r(a.size() + b.size() - 1);
                for (std::size_t i = 0; i < a.size(); ++i)
                    for (std::size_t j = 0; j < b.size(); ++j)
                        r[i + j] += mul(a[i], b[j]);
                return r;
            }
            /// a += c b.
            static void add(Polynomial &a, Complex c, const Polynomial &b)
            {
                a.resize(std::max(a.size(), b.size()));
                for (std::size_t i = 0; i < b.size(); ++i)
                    a[i] += mul(c, b[i]);
            }
            static Polynomial derivative(const Polynomial &a)
            {
                Polynomial r(std::max<std::size_t>(a.size(), 2) - 1);
                for (std::size_t i = 1; i < a.size(); ++i)
                    r[i - 1] = static_cast<Real>(i) * a[i];
                return r;
            }
            static State advance(State u, Real h, const State &k)
            {
                add(u.log_f, h, k.log_f);
                add(u.px, h, k.px);
                add(u.py, h, k.py);
                add(u.p0, h, k.p0);
                return u;
            }

            State slope(const State &u, const Layer &l, Complex z) const
            {
                const Real theta = p_.theta, m = l.alpha * l.beta * l.L0, lambda = p_.mean_reversion;
                const Polynomial s2{theta * theta, 2.0 * theta, 1.0}; // sigma^2
                // eq. 3.4 and 3.5
                const Polynomial drift{m * theta * theta, -(p_.kappa1 + p_.kappa2 * theta - 2.0 * m * theta), -(p_.kappa2 - m)};
                const Polynomial psi = derivative(u.log_f);
                const Polynomial s2_psi = product(s2, psi);
                State d;
                Polynomial second = derivative(psi);
                add(second, 1.0, product(psi, psi));
                d.log_f = product(drift, psi);
                add(d.log_f, 0.5 * l.nu2, product(s2, second));
                add(d.log_f, z * (l.beta * l.a0), s2_psi);
                add(d.log_f, 0.5 * l.a0 * l.a0 * z * z, s2);
                d.log_f.resize(3);
                d.px.resize(kDegree + 1);
                d.py.resize(kDegree + 1);
                d.p0.resize(kDegree + 1);
                if (!first_order_)
                    return d;
                // eq. 3.34 to 3.38
                Polynomial chi_v = drift;
                add(chi_v, l.nu2, s2_psi);
                add(chi_v, z * (l.beta * l.a0), s2);
                Polynomial ry = s2;
                ry[0] -= l.mean2;
                for (Complex &c : ry)
                    c *= l.alpha * l.alpha;
                Polynomial chi_x;
                add(chi_x, l.L0, ry);
                add(chi_x, l.alpha * l.beta, s2_psi);
                add(chi_x, z * (l.alpha * l.a0), s2);
                Polynomial q;
                add(q, z * z * l.a0, s2);
                add(q, z * l.beta, s2_psi);
                const auto generator = [&](const Polynomial &g)
                {
                    const Polynomial g1 = derivative(g);
                    Polynomial r = product(chi_v, g1);
                    add(r, 0.5 * l.nu2, product(s2, derivative(g1)));
                    return r;
                };
                d.px = generator(u.px);
                add(d.px, -lambda, u.px);
                add(d.px, l.ax, q);
                d.py = generator(u.py);
                add(d.py, -2.0 * lambda, u.py);
                add(d.py, 1.0, u.px);
                add(d.py, l.ay, q);
                d.p0 = generator(u.p0);
                add(d.p0, 1.0, product(chi_x, u.px));
                add(d.p0, 1.0, product(ry, u.py));
                add(d.p0, l.alpha * l.beta, product(s2, derivative(u.px)));
                d.px.resize(kDegree + 1);
                d.py.resize(kDegree + 1);
                d.p0.resize(kDegree + 1);
                return d;
            }

            const std::vector<Layer> &layers_;
            const CheyetteSvParams &p_;
            bool first_order_;
        };
    } // namespace

    std::vector<Real> cheyette_sv_swaptions(const InterestRateSwap &swap, Time expiry, const std::vector<Real> &strikes,
                                            const CheyetteSvModel &model, const CheyetteSvTransformSettings &settings)
    {
        if (!(expiry > 0.0) || !std::isfinite(expiry))
            throw InvalidInput("cheyette_sv_swaptions: the expiry must be > 0");
        if (swap.start() < expiry - 1e-10)
            throw InvalidInput("cheyette_sv_swaptions: the swap must start on or after the expiry");
        if (swap.fixed_leg.empty())
            throw InvalidInput("cheyette_sv_swaptions: the swap has no fixed leg");
        if (settings.steps_per_year < 1 || settings.vol_points < 11 || settings.frequencies < 8)
            throw InvalidInput("cheyette_sv_swaptions: at least 1 step a year, 11 volatilities and 8 frequencies");

        const SwapRate rate(swap, expiry, model);
        const auto today = rate(0.0, 0.0, 0.0);
        // At least 48 steps: the volatility's equations start from a constant,
        // which costs a short expiry relatively more.
        const int steps_per_year = std::max(settings.steps_per_year, static_cast<int>(std::ceil(std::min(48.0 / expiry, 1e6))));
        const Path path = expected_path(rate, expiry, model, steps_per_year);
        Real variance = 0.0; // the swap rate's, to scale the frequencies
        for (const Layer &l : path.layers)
            variance += l.dt * l.a0 * l.a0 * l.mean2;
        const Real sd = std::sqrt(variance);
        const bool first_order = settings.loading == CheyetteSvTransformSettings::Loading::FirstOrder;
        const bool on_grid = settings.volatility == CheyetteSvTransformSettings::Volatility::Grid;
        const VolatilityEquations on_the_grid(path, model, expiry, settings.vol_points, first_order);
        const PolynomialEquations by_polynomials(path, model, first_order);

        // E[(X - k)^+] = 1/(2 pi) int E[e^{zX}] e^{-zk} / z^2 du, z = c + iu
        // (Lewis 2000). Less the same for a Gaussian X of variance sd^2, whose
        // price is Bachelier's, the integrand has no pole left and the
        // contour goes to c = 0: there no term of the equations grows, however
        // broad the volatility. Midpoint rule: it converges exponentially.
        // Its error repeats the correction every 2 pi / du, 25 sd: a strike
        // further than 8 sd needs a finer rule.
        Real distance = 0.0;
        for (const Real k : strikes)
            distance = std::max(distance, std::abs(k - today.S));
        const Real finer = std::max(1.0, std::ceil(distance / (8.0 * sd)));
        if (!(finer <= 8.0))
            throw InvalidInput("cheyette_sv_swaptions: a strike is more than 64 standard deviations away");
        const Real du = 0.25 / (sd * finer);
        const int frequencies = settings.frequencies * static_cast<int>(finer);
        std::vector<Real> prices;
        for (const Real k : strikes)
            prices.push_back(bachelier_swaption(true, today.S, k, 1.0, sd, 1.0));
        for (int j = 0; j < frequencies; ++j)
        {
            const Real u = (j + 0.5) * du;
            const Transform m = on_grid ? on_the_grid({0.0, u}) : by_polynomials({0.0, u});
            const Complex weight = (m.frozen + m.slope - std::exp(-0.5 * u * u * variance)) * (-du / (std::numbers::pi * u * u));
            for (std::size_t i = 0; i < strikes.size(); ++i)
                prices[i] += mul(weight, std::polar(1.0, -u * (strikes[i] - today.S))).real();
        }
        for (std::size_t i = 0; i < strikes.size(); ++i)
        {
            if (!swap.payer)
                prices[i] -= today.S - strikes[i];
            prices[i] *= today.A;
            if (!std::isfinite(prices[i]))
                throw InvalidInput("cheyette_sv_swaptions: the transform is not finite");
        }
        return prices;
    }

} // namespace quantModeling
