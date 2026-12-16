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

    CorrelationInterval spot_variance_correlation_interval(Real rho_spot_rate, Real rho_variance_rate)
    {
        const Real c = rho_spot_rate * rho_variance_rate;
        const Real h = std::sqrt(std::max(0.0, (1.0 - rho_spot_rate * rho_spot_rate) *
                                                   (1.0 - rho_variance_rate * rho_variance_rate)));
        return {c - h, c + h};
    }

} // namespace quantModeling
