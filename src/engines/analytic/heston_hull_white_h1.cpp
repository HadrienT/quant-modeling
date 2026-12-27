#include "quantModeling/engines/analytic/heston_hull_white_h1.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <sstream>
#include <string>
#include <tuple>

namespace quantModeling
{

    namespace
    {
        using C = std::complex<Real>;

        /// 20-point Gauss-Legendre on [-1, 1], the positive half.
        constexpr std::array<double, 10> kGlX{
            0.0765265211334973, 0.2277858511416451, 0.3737060887154195, 0.5108670019508271,
            0.6360536807265150, 0.7463319064601508, 0.8391169718222188, 0.9122344282513259,
            0.9639719272779138, 0.9931285991850949};
        constexpr std::array<double, 10> kGlW{
            0.1527533871307258, 0.1491729864726037, 0.1420961093183820, 0.1316886384491766,
            0.1181945319615184, 0.1019301198172404, 0.0832767415767048, 0.0626720483341091,
            0.0406014298003869, 0.0176140071391521};

        /// Nodes and weights of int_0^T, panels [0, T/64], [T/64, T/16],
        /// [T/16, T/4], [T/4, T]: Heston's C(u, tau) turns within ~1 / |D| of
        /// tau = 0 at large u, so the panels shrink towards 0.
        void quadrature(Real T, std::vector<Real> &x, std::vector<Real> &w)
        {
            const std::array<Real, 5> edges{0.0, T / 64.0, T / 16.0, T / 4.0, T};
            x.clear();
            w.clear();
            for (std::size_t p = 0; p + 1 < edges.size(); ++p)
            {
                const Real m = 0.5 * (edges[p] + edges[p + 1]), h = 0.5 * (edges[p + 1] - edges[p]);
                for (std::size_t i = 0; i < kGlX.size(); ++i)
                    for (const Real s : {-1.0, 1.0})
                    {
                        x.push_back(m + s * h * kGlX[i]);
                        w.push_back(h * kGlW[i]);
                    }
            }
        }

        /**
         * cos_prices for an affine approximation, or a refusal (issue 829).
         * cos_grid's number of terms and the floor at the intrinsic value both
         * assume a characteristic function; an approximation's transform need
         * not be one (h1hw_cos_prices' comment). A put's cosine coefficients
         * are at most 4 / ((b - a) u^2), so that terms of modulus m(u) move a
         * price by at most (4 / pi) int m / u^2 du, in units of strike x
         * discount factor. Of the terms cos_prices sums, with that bound and
         * tol = 1 bp of implied vol at the money:
         * - while the ones that have grown back above the smallest modulus met
         *   weigh less than tol, by their excess, the price is cos_prices' own;
         * - past tol the series stops at that smallest modulus, the turn, if
         *   what a decaying series would still have there is under tol. (It is
         *   cos_grid that went too far: it doubles the number of terms, and
         *   can step over the turn);
         * - otherwise the approximation defines no price to tol: refused.
         * Refused too: a series cut by the cap on its terms where the rest
         * may be worth more than tol (cos_truncation_error, issue 851), and a
         * put outside [intrinsic value, strike x discount factor] by more
         * than tol, where the floor would hide it.
         */
        std::vector<Real> affine_cos_prices(const char *name, const LogReturnCharacteristicFunction &phi_of,
                                            Real forward, const std::vector<Real> &strikes, Real ttm,
                                            Real discount_factor, const HestonParams &h,
                                            const HullWhiteRatesForEquity &r, bool is_call,
                                            const HestonCOSSettings &settings)
        {
            const auto refuse = [&](const std::string &what)
            {
                std::ostringstream m;
                m << name << ": no price, " << what << ". The approximation is not a distribution here: its stand-in for"
                  << " sqrt(v) does not vanish with v, so that (ln F, v) has no covariance matrix near v = 0 (T = " << ttm
                  << ", xi = " << h.xi << ", 2 kappa theta / xi^2 = " << 2.0 * h.kappa * h.theta / (h.xi * h.xi)
                  << ", rho_{S,r} - rho_{S,v} rho_{v,r} = " << r.rho_spot - h.rho * r.rho_variance
                  << ", sigma_r = " << r.sigma << "). The exact route (hhw_exact_cos_prices, hull_white_approximation ="
                  << " 'exact') prices the model itself.";
                throw HestonHullWhiteApproximationRefused(m.str());
            };
            const Real tol = one_bp_at_the_money(ttm);

            COSGrid grid = cos_grid(phi_of, settings);
            if (!std::isfinite(grid.half_width))
                refuse("the characteristic function overflows next to u = 0");
            std::vector<C> phi{phi_of(0.0)};
            phi.reserve(grid.n_terms);
            Real least = 1.0, growth = 0.0;
            std::size_t turn = 0;
            const Real scale = 4.0 / std::numbers::pi_v<Real> * grid.omega(1);
            for (std::size_t k = 1; k < grid.n_terms; ++k)
            {
                const Real u = grid.omega(k);
                phi.push_back(phi_of(u));
                const Real modulus = std::abs(phi.back());
                if (modulus < least)
                {
                    least = modulus;
                    turn = k;
                    continue;
                }
                growth += scale * (modulus - least) / (u * u);
                if (growth <= tol) // false for a NaN too
                    continue;
                const Real u_turn = grid.omega(turn);
                if (turn == 0 || !(4.0 / std::numbers::pi_v<Real> * least / u_turn <= tol))
                {
                    std::ostringstream what;
                    what << "|phi(u)| stops decaying at u = " << u_turn << ", where it is " << least
                         << ", and grows from there";
                    refuse(what.str());
                }
                grid.n_terms = turn + 1;
                phi.resize(grid.n_terms);
            }

            // Read at the turn: the terms after it are worth less than tol.
            const std::vector<C> decaying(phi.begin(), turn > 0 ? phi.begin() + static_cast<std::ptrdiff_t>(turn) + 1 : phi.end());
            if (const Real left = cos_truncation_error(grid, decaying); !(left <= tol))
            {
                std::ostringstream m;
                m << name << ": no price, the series has not converged after " << grid.n_terms
                  << " terms: the rest is worth up to " << left / tol << " bp of implied vol at the money (T = " << ttm
                  << ", v0 = " << h.v0 << ", kappa = " << h.kappa << ", theta = " << h.theta << ", xi = " << h.xi << ")";
                throw HestonHullWhiteApproximationRefused(m.str());
            }
            const std::vector<Real> puts = cos_unfloored_puts(grid, phi, forward, strikes, discount_factor);
            if (const std::size_t j = first_put_outside_its_bounds(puts, forward, strikes, ttm, discount_factor); j < puts.size())
            {
                std::ostringstream what;
                what << "the put of strike " << strikes[j] << " (forward " << forward << ") is worth " << puts[j]
                     << ", outside its no-arbitrage bounds";
                refuse(what.str());
            }
            return cos_prices_from_puts(puts, forward, strikes, discount_factor, is_call);
        }
    } // namespace

    H1HWCharacteristicFunction::H1HWCharacteristicFunction(const HestonParams &heston,
                                                           const HullWhiteRatesForEquity &rates, Real ttm)
        : heston_(heston), rates_(rates), ttm_(ttm)
    {
        if (!(ttm > 0.0))
            throw InvalidInput("H1-HW: the maturity must be > 0");
        if (!(rates.mean_reversion > 0.0) || !(rates.sigma >= 0.0))
            throw InvalidInput("H1-HW: the mean reversion must be > 0 and sigma_r >= 0");
        const Real a = rates.mean_reversion, T = ttm;
        const Real BT = -std::expm1(-a * T) / a;
        int_b2_ = (T - 2.0 * BT - std::expm1(-2.0 * a * T) / (2.0 * a)) / (a * a);

        std::vector<Real> x, w;
        quadrature(T, x, w);
        tau_ = x;
        w_b_phi_.resize(x.size());
        int_b_phi_ = 0.0;
        for (std::size_t j = 0; j < x.size(); ++j)
        {
            const Real B = -std::expm1(-a * x[j]) / a;
            const Real phi = heston_expected_sqrt_variance(heston.v0, heston.kappa, heston.theta, heston.xi, T - x[j]);
            w_b_phi_[j] = w[j] * B * phi;
            int_b_phi_ += w_b_phi_[j];
        }
    }

    std::complex<Real> H1HWCharacteristicFunction::operator()(Real u) const
    {
        constexpr C i(0.0, 1.0);
        const C iu = i * u;
        const Real sr = rates_.sigma;
        C log_phi = 0.5 * iu * (iu - 1.0) * (sr * sr * int_b2_ + 2.0 * rates_.rho_spot * sr * int_b_phi_);
        if (rates_.rho_variance != 0.0 && sr > 0.0)
        {
            // Heston's C(u, tau), in heston.cpp's cancellation-free form.
            const HestonParams &p = heston_;
            const C beta = p.kappa - i * p.rho * p.xi * u;
            const C dd = p.xi * p.xi * C(u * u, u);
            const C D = std::sqrt(beta * beta + dd);
            const C beta_minus_D = -dd / (beta + D);
            const C G = beta_minus_D / (beta + D);
            C integral = 0.0;
            for (std::size_t j = 0; j < tau_.size(); ++j)
            {
                const C e = std::exp(-D * tau_[j]);
                integral += w_b_phi_[j] * (beta_minus_D / (p.xi * p.xi)) * (1.0 - e) / (1.0 - G * e);
            }
            log_phi += (iu - 1.0) * rates_.rho_variance * p.xi * sr * integral;
        }
        return heston_log_return_characteristic_function(u, ttm_, heston_) * std::exp(log_phi);
    }

    std::vector<Real> h1hw_cos_prices(Real forward, const std::vector<Real> &strikes, Real ttm,
                                      Real discount_factor, const HestonParams &heston,
                                      const HullWhiteRatesForEquity &rates, bool is_call,
                                      const HestonCOSSettings &settings)
    {
        const H1HWCharacteristicFunction phi(heston, rates, ttm);
        return affine_cos_prices("H1-HW", [&phi](Real u)
                                 { return phi(u); }, forward, strikes, ttm, discount_factor, heston, rates, is_call, settings);
    }

    std::pair<Real, Real> H1LinearHWCharacteristicFunction::sqrt_variance_regression(const HestonParams &h, Real t)
    {
        const Real v0 = std::max(h.v0, Real(0.0));
        const Real e = std::exp(-h.kappa * std::max(t, Real(0.0)));
        const Real mean_v = h.theta + (v0 - h.theta) * e;
        const Real one_m = -std::expm1(-h.kappa * std::max(t, Real(0.0)));
        const Real var_v = h.xi * h.xi / h.kappa * (v0 * e * one_m + 0.5 * h.theta * one_m * one_m);
        // At t = 0 (or before the variance has spread at all) the regression
        // is the tangent of sqrt at v_0.
        if (!(t > 0.0) || !(var_v > 1e-14 * mean_v * mean_v))
        {
            if (!(v0 > 0.0))
                return {0.0, 0.0};
            const Real r = std::sqrt(v0);
            return {0.5 * r, 0.5 / r};
        }
        const HestonSqrtVarianceMoments m = heston_sqrt_variance_moments(v0, h.kappa, h.theta, h.xi, t);
        const Real b = std::max(Real(0.0), (m.three_halves - m.sqrt_mean * mean_v) / var_v);
        return {m.sqrt_mean - b * mean_v, b};
    }

    namespace
    {
        /// The regression at t with b capped so that 1 + 2 rho_{S,r} s b >= 0
        /// (s = sigma_r B), a refitted to keep the mean of sqrt(v_t).
        std::pair<Real, Real> capped_regression(const HestonParams &h, Real t, Real rho_spot, Real s)
        {
            auto [a, b] = H1LinearHWCharacteristicFunction::sqrt_variance_regression(h, t);
            if (rho_spot < 0.0 && s > 0.0)
            {
                const Real cap = 1.0 / (2.0 * -rho_spot * s);
                if (b > cap)
                {
                    a += (b - cap) * (h.theta + (std::max(h.v0, Real(0.0)) - h.theta) * std::exp(-h.kappa * t));
                    b = cap;
                }
            }
            return {a, b};
        }

        /// e^z - 1, accurate as z -> 0: the real part expm1(x) cos y -
        /// 2 sin^2(y / 2) has no cancellation.
        C expm1_complex(C z)
        {
            const Real x = z.real(), y = z.imag(), sh = std::sin(0.5 * y);
            return {std::expm1(x) * std::cos(y) - 2.0 * sh * sh, std::exp(x) * std::sin(y)};
        }

        /// log(1 + w), principal branch, accurate for small w.
        C log1p_complex(C w)
        {
            const Real a = w.real(), b = w.imag();
            return {0.5 * std::log1p(a * (2.0 + a) + b * b), std::atan2(b, 1.0 + a)};
        }
    } // namespace

    H1LinearHWCharacteristicFunction::H1LinearHWCharacteristicFunction(const HestonParams &heston,
                                                                       const HullWhiteRatesForEquity &rates, Real ttm,
                                                                       std::size_t intervals, bool extrapolate)
        : heston_(heston), rates_(rates), ttm_(ttm)
    {
        if (!(ttm > 0.0))
            throw InvalidInput("H1-HW linear: the maturity must be > 0");
        if (!(rates.mean_reversion > 0.0) || !(rates.sigma >= 0.0))
            throw InvalidInput("H1-HW linear: the mean reversion must be > 0 and sigma_r >= 0");
        if (intervals < 2)
            throw InvalidInput("H1-HW linear: at least 2 intervals");
        const Real a = rates.mean_reversion, T = ttm, sr = rates.sigma;
        const auto B = [a](Real tau)
        { return -std::expm1(-a * tau) / a; };
        const Real BT = B(T);
        const Real int_b2 = (T - 2.0 * BT - std::expm1(-2.0 * a * T) / (2.0 * a)) / (a * a);

        std::vector<Real> x, w;
        quadrature(T, x, w);
        Real int_b_a = 0.0;
        for (std::size_t j = 0; j < x.size(); ++j)
            int_b_a += w[j] * B(x[j]) * capped_regression(heston, T - x[j], rates.rho_spot, sr * B(x[j])).first;
        int_smooth_ = sr * sr * int_b2 + 2.0 * rates.rho_spot * sr * int_b_a;
        coarse_ = mesh(intervals);
        if (extrapolate)
            fine_ = mesh(2 * intervals);
    }

    H1LinearHWCharacteristicFunction::Mesh H1LinearHWCharacteristicFunction::mesh(std::size_t intervals) const
    {
        const Real a = rates_.mean_reversion, T = ttm_;
        constexpr Real two_pi = 6.283185307179586476925;
        const auto node = [&](std::size_t k)
        {
            const Real s = static_cast<Real>(k) / static_cast<Real>(intervals);
            return k == intervals ? T : T * (s - std::sin(two_pi * s) / two_pi);
        };
        Mesh m;
        m.h.resize(intervals);
        m.s.resize(intervals);
        m.a.resize(intervals);
        m.b.resize(intervals);
        for (std::size_t k = 0; k < intervals; ++k)
        {
            const Real t0 = node(k), t1 = node(k + 1), mid = 0.5 * (t0 + t1);
            m.h[k] = t1 - t0;
            m.s[k] = rates_.sigma * (-std::expm1(-a * mid) / a);
            std::tie(m.a[k], m.b[k]) = capped_regression(heston_, T - mid, rates_.rho_spot, m.s[k]);
        }
        return m;
    }

    std::complex<Real> H1LinearHWCharacteristicFunction::log_phi(Real u, const Mesh &m) const
    {
        constexpr C i(0.0, 1.0);
        const C iu = i * u;
        const C q = 0.5 * iu * (iu - 1.0);
        const HestonParams &p = heston_;
        const Real g = 0.5 * p.xi * p.xi, rsr = rates_.rho_spot, rvr = rates_.rho_variance;
        C A = 0.0, Cv = 0.0;
        for (std::size_t k = 0; k < m.h.size(); ++k)
        {
            const Real s = m.s[k], b = m.b[k], h = m.h[k];
            // dC/dtau = alpha + beta C + g C^2 on this interval.
            const C alpha = q * (1.0 + 2.0 * rsr * s * b);
            const C beta = -p.kappa - rvr * p.xi * s * b + iu * p.xi * (p.rho + rvr * s * b);
            C D = std::sqrt(beta * beta - 4.0 * alpha * g);
            if (D.real() < 0.0)
                D = -D;
            // The two roots of g C^2 + beta C + alpha, each in the form with no
            // cancellation: r1 = (-beta - D) / (2 g) = 2 alpha / (-beta + D),
            // r2 = (-beta + D) / (2 g) = 2 alpha / (-beta - D).
            const C pl = -beta + D, mi = -beta - D;
            const C r1 = std::abs(pl) >= std::abs(mi) ? 2.0 * alpha / pl : mi / (2.0 * g);
            const C r2 = std::abs(mi) >= std::abs(pl) ? 2.0 * alpha / mi : pl / (2.0 * g);
            // u = C - r solves du/dtau = g u^2 + L u, L = -D about r1 (the
            // attracting root, stable at any u) or +D about r2 (Bernoulli):
            //   u(h) = u0 e^{L h} / (1 + w),  int_0^h u = -log(1 + w) / g,
            //   w = -u0 g (e^{L h} - 1) / L.
            // About the root nearer C, so that u0 carries no cancellation:
            // r2 where the variance's drift pushes away from 0 near u = 0
            // (rho_{v,r} s b > kappa gives -beta a negative real part), while
            // e^{D h} stays moderate.
            const bool about_r2 = std::abs(Cv - r2) < std::abs(Cv - r1) && D.real() * h < 5.0;
            const C r = about_r2 ? r2 : r1, L = about_r2 ? D : -D;
            const C u0 = Cv - r;
            const C em1 = expm1_complex(L * h);
            const C w = -u0 * g * (std::abs(L * h) < 1e-8 ? C(h) * (1.0 + 0.5 * L * h) : em1 / L);
            const C int_c = r * h - log1p_complex(w) / g;
            Cv = r + u0 * (1.0 + em1) / (1.0 + w);
            A += (p.kappa * p.theta + (iu - 1.0) * rvr * p.xi * s * m.a[k]) * int_c;
        }
        return A + Cv * std::max(p.v0, Real(0.0));
    }

    Real H1LinearHWCharacteristicFunction::vol_error_estimate() const
    {
        const HestonParams &h = heston_;
        const Real T = ttm_, k = h.kappa, v0 = std::max(h.v0, Real(0.0));
        const Real rsr = rates_.rho_spot, rvr = std::abs(rates_.rho_variance);
        const auto mean_v = [&](Real t)
        { return h.theta + (v0 - h.theta) * std::exp(-k * t); };

        // Gauss-Legendre panels graded towards both ends: s turns next to
        // tau = 0, the moments of v next to t = 0, within 1 / kappa.
        constexpr std::array<Real, 13> edges{0.0, 1.0 / 1024, 1.0 / 256, 1.0 / 64, 1.0 / 16, 1.0 / 4, 1.0 / 2,
                                             3.0 / 4, 15.0 / 16, 63.0 / 64, 255.0 / 256, 1023.0 / 1024, 1.0};
        Real variance = 0.0, dropped = 0.0, dropped_drift = 0.0;
        for (std::size_t p = 0; p + 1 < edges.size(); ++p)
            for (std::size_t i = 0; i < kGlX.size(); ++i)
                for (const Real side : {-1.0, 1.0})
                {
                    const Real half = 0.5 * T * (edges[p + 1] - edges[p]);
                    const Real t = 0.5 * T * (edges[p] + edges[p + 1]) + side * half * kGlX[i], w = half * kGlW[i];
                    const Real s = -rates_.sigma * std::expm1(-rates_.mean_reversion * (T - t)) / rates_.mean_reversion;
                    const Real one_m = -std::expm1(-k * t), m = mean_v(t);
                    const Real var_v = h.xi * h.xi / k * (v0 * std::exp(-k * t) * one_m + 0.5 * h.theta * one_m * one_m);
                    const HestonSqrtVarianceMoments q = heston_sqrt_variance_moments(v0, k, h.theta, h.xi, t);
                    const Real b = capped_regression(h, t, rsr, s).second;
                    const Real residual_variance = (m - q.sqrt_mean * q.sqrt_mean) -
                                                   2.0 * b * (q.three_halves - q.sqrt_mean * m) + b * b * var_v;
                    const Real e = std::sqrt(std::max(residual_variance, Real(0.0)));
                    variance += w * (m + 2.0 * rsr * s * q.sqrt_mean + s * s);
                    dropped += w * 2.0 * std::abs(rsr) * s * e;
                    dropped_drift += w * rvr * h.xi * s * e * -std::expm1(-k * (T - t)) / k;
                }
        if (!(variance > 0.0))
            return std::numeric_limits<Real>::infinity();

        // The same variance as the meshes integrate it.
        const auto on_the_mesh = [&](const Mesh &mesh)
        {
            Real sum = 0.0, tau = 0.0;
            for (std::size_t j = 0; j < mesh.h.size(); ++j)
            {
                tau += mesh.h[j];
                const Real int_v = h.theta * mesh.h[j] -
                                   (v0 - h.theta) * std::exp(-k * (T - tau)) * std::expm1(-k * mesh.h[j]) / k;
                sum += (1.0 + 2.0 * rsr * mesh.s[j] * mesh.b[j]) * int_v;
            }
            return sum;
        };
        const Real coarse = on_the_mesh(coarse_), fine = fine_.h.empty() ? coarse : on_the_mesh(fine_);
        const Real mesh_error = std::abs(int_smooth_ + fine + (fine - coarse) / 3.0 - variance);
        const Real root = std::sqrt(variance);
        return (dropped + dropped_drift * (1.0 + 1.0 / root) + mesh_error) / (2.0 * root * std::sqrt(T));
    }

    std::complex<Real> H1LinearHWCharacteristicFunction::operator()(Real u) const
    {
        const C smooth = 0.5 * C(0.0, u) * (C(0.0, u) - 1.0) * int_smooth_;
        const C coarse = log_phi(u, coarse_);
        if (fine_.h.empty())
            return std::exp(smooth + coarse);
        const C fine = log_phi(u, fine_);
        return std::exp(smooth + fine + (fine - coarse) / 3.0);
    }

    std::vector<Real> h1linear_hw_cos_prices(Real forward, const std::vector<Real> &strikes, Real ttm,
                                             Real discount_factor, const HestonParams &heston,
                                             const HullWhiteRatesForEquity &rates, bool is_call,
                                             const HestonCOSSettings &settings)
    {
        const H1LinearHWCharacteristicFunction phi(heston, rates, ttm);
        return affine_cos_prices("H1-HW linear", [&phi](Real u)
                                 { return phi(u); }, forward, strikes, ttm, discount_factor, heston, rates, is_call, settings);
    }

    Real H2HWCharacteristicFunction::sqrt_variance_variance_rate(const HestonParams &h, Real t)
    {
        // d/dt (E[v] - E[sqrt(v)]^2) = kappa (theta - E[v]) - 2 E[sqrt(v)] d/dt E[sqrt(v)];
        // at t = 0 Ito's lemma on sqrt(v) gives xi^2 / 4 directly. The
        // derivative of E[sqrt(v)] by a central difference of relative step
        // 1e-3: truncation ~1e-7 relative, rounding ~1e-13 / t.
        if (!(t > 0.0))
            return 0.25 * h.xi * h.xi;
        const auto m = [&h](Real s)
        { return heston_expected_sqrt_variance(h.v0, h.kappa, h.theta, h.xi, s); };
        const Real dt = 1e-3 * t;
        const Real dphi = (m(t + dt) - m(t - dt)) / (2.0 * dt);
        const Real ev = h.theta + (h.v0 - h.theta) * std::exp(-h.kappa * t);
        return h.kappa * (h.theta - ev) - 2.0 * m(t) * dphi;
    }

    H2HWCharacteristicFunction::H2HWCharacteristicFunction(const HestonParams &heston,
                                                           const HullWhiteRatesForEquity &rates, Real ttm,
                                                           std::size_t intervals)
        : heston_(heston), rates_(rates), ttm_(ttm)
    {
        if (!(ttm > 0.0))
            throw InvalidInput("H2-HW: the maturity must be > 0");
        if (!(rates.mean_reversion > 0.0) || !(rates.sigma >= 0.0))
            throw InvalidInput("H2-HW: the mean reversion must be > 0 and sigma_r >= 0");
        if (intervals < 4 || intervals % 2 != 0)
            throw InvalidInput("H2-HW: an even number of mesh intervals, at least 4");
        const Real a = rates.mean_reversion, T = ttm;
        const Real BT = -std::expm1(-a * T) / a;
        int_b2_ = (T - 2.0 * BT - std::expm1(-2.0 * a * T) / (2.0 * a)) / (a * a);

        constexpr Real two_pi = 6.283185307179586476925;
        const std::size_t n = intervals;
        tau_.resize(n + 1);
        b_.resize(n + 1);
        phi_.resize(n + 1);
        psi_.resize(n + 1);
        for (std::size_t k = 0; k <= n; ++k)
        {
            const Real s = static_cast<Real>(k) / static_cast<Real>(n);
            const Real tau = k == n ? T : T * (s - std::sin(two_pi * s) / two_pi);
            const Real t = std::max(Real(0.0), T - tau);
            tau_[k] = tau;
            b_[k] = -std::expm1(-a * tau) / a;
            phi_[k] = heston_expected_sqrt_variance(heston.v0, heston.kappa, heston.theta, heston.xi, t);
            psi_[k] = std::sqrt(std::max(Real(0.0), sqrt_variance_variance_rate(heston, t)));
        }
    }

    std::complex<Real> H2HWCharacteristicFunction::operator()(Real u) const
    {
        constexpr C i(0.0, 1.0);
        const C iu = i * u;
        const Real sr = rates_.sigma, rsr = rates_.rho_spot, rvr = rates_.rho_variance;
        C log_phi = 0.5 * iu * (iu - 1.0) * sr * sr * int_b2_;
        if ((rsr != 0.0 || rvr != 0.0) && sr > 0.0)
        {
            const HestonParams &p = heston_;
            const C beta = p.kappa - i * p.rho * p.xi * u;
            const C dd = p.xi * p.xi * C(u * u, u);
            const C D = std::sqrt(beta * beta + dd);
            const C beta_minus_D = -dd / (beta + D);
            const C G = beta_minus_D / (beta + D);
            const C c_scale = beta_minus_D / (p.xi * p.xi);
            const C src_s = rsr * iu * (iu - 1.0), src_v = rvr * p.xi * (iu - 1.0);

            // Node k: Heston's C, the source s of dE/dtau, its rate p (dE/dtau = s + p E).
            const auto node = [&](std::size_t k, C &s, C &rate)
            {
                const C e = std::exp(-D * tau_[k]);
                const C Ck = c_scale * (1.0 - e) / (1.0 - G * e);
                s = sr * b_[k] * (src_s + src_v * Ck);
                rate = psi_[k] * (p.rho * iu + p.xi * Ck);
            };
            const auto integrand = [&](std::size_t k, C s, C rate, C E)
            {
                return phi_[k] * (s + rate * E) + 0.5 * psi_[k] * psi_[k] * E * E +
                       rvr * sr * b_[k] * psi_[k] * iu * E;
            };
            // The exponential trapezoid on the mesh and on every other node
            // of it, combined by Richardson extrapolation: the rule's error
            // is a series in h^2 on a smoothly graded mesh, so (4 A_fine -
            // A_coarse) / 3 is fourth order.
            C s0, p0;
            node(0, s0, p0);
            C E = 0.0, A = 0.0, f0 = integrand(0, s0, p0, E);
            C Ec = 0.0, Ac = 0.0, fc0 = f0, sc0 = s0, pc0 = p0;
            for (std::size_t k = 0; k + 1 < tau_.size(); ++k)
            {
                C s1, p1;
                node(k + 1, s1, p1);
                const Real h = tau_[k + 1] - tau_[k];
                E = std::exp(0.5 * h * (p0 + p1)) * (E + 0.5 * h * s0) + 0.5 * h * s1;
                const C f1 = integrand(k + 1, s1, p1, E);
                A += 0.5 * h * (f0 + f1);
                s0 = s1;
                p0 = p1;
                f0 = f1;
                if (k % 2 == 1) // a coarse step, nodes k - 1 to k + 1
                {
                    const Real H = tau_[k + 1] - tau_[k - 1];
                    Ec = std::exp(0.5 * H * (pc0 + p1)) * (Ec + 0.5 * H * sc0) + 0.5 * H * s1;
                    const C fc1 = integrand(k + 1, s1, p1, Ec);
                    Ac += 0.5 * H * (fc0 + fc1);
                    sc0 = s1;
                    pc0 = p1;
                    fc0 = fc1;
                }
            }
            A = (4.0 * A - Ac) / 3.0;
            log_phi += A;
        }
        return heston_log_return_characteristic_function(u, ttm_, heston_) * std::exp(log_phi);
    }

    std::vector<Real> h2hw_cos_prices(Real forward, const std::vector<Real> &strikes, Real ttm,
                                      Real discount_factor, const HestonParams &heston,
                                      const HullWhiteRatesForEquity &rates, bool is_call,
                                      const HestonCOSSettings &settings)
    {
        const H2HWCharacteristicFunction phi(heston, rates, ttm);
        return affine_cos_prices("H2-HW", [&phi](Real u)
                                 { return phi(u); }, forward, strikes, ttm, discount_factor, heston, rates, is_call, settings);
    }

    CorrelationInterval spot_variance_correlation_interval(Real rho_spot_rate, Real rho_variance_rate)
    {
        const Real c = rho_spot_rate * rho_variance_rate;
        const Real h = std::sqrt(std::max(0.0, (1.0 - rho_spot_rate * rho_spot_rate) *
                                                   (1.0 - rho_variance_rate * rho_variance_rate)));
        return {c - h, c + h};
    }

} // namespace quantModeling
