#include "quantModeling/engines/analytic/heston_hull_white_h1.hpp"

#include <algorithm>
#include <array>
#include <cmath>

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
        return cos_prices([&phi](Real u)
                          { return phi(u); },
                          forward, strikes, discount_factor, is_call, settings);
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
        return cos_prices([&phi](Real u)
                          { return phi(u); },
                          forward, strikes, discount_factor, is_call, settings);
    }

    CorrelationInterval spot_variance_correlation_interval(Real rho_spot_rate, Real rho_variance_rate)
    {
        const Real c = rho_spot_rate * rho_variance_rate;
        const Real h = std::sqrt(std::max(0.0, (1.0 - rho_spot_rate * rho_spot_rate) *
                                                   (1.0 - rho_variance_rate * rho_variance_rate)));
        return {c - h, c + h};
    }

} // namespace quantModeling
