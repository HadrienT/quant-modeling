#ifndef ENGINE_PDE_PDE_MODEL_1D_HPP
#define ENGINE_PDE_PDE_MODEL_1D_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/volatility.hpp"

#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief What a 1D PDE engine needs of a model (blueprint/wp/33-pde.md
     *        §4.1): the generator of the forward value on x = ln(S/F(t)).
     *
     * The engine solves for U(t, x) = V(t, S) / P(t, T), the value in units
     * of the zero-coupon bond to the maturity T, so that
     *   U_t + a (U_xx - U_x) + b U_x + c U = 0,   V(0, S0) = DF(T) U(0, 0)
     * (core/operator_1d.hpp).
     * The curve carries the rate and the carry: they enter only through
     * S = F(t) e^x and DF(T), never as a coefficient.
     */
    class IPdeModel1D
    {
      public:
        virtual ~IPdeModel1D() = default;

        virtual const ForwardCurve &forward_curve() const = 0;

        /// a, b, c at calendar time t on the nodes x (already sized).
        virtual void coefficients(Time t, const std::vector<Real> &x, std::vector<Real> &a,
                                  std::vector<Real> &b, std::vector<Real> &c) const = 0;

        /// Whether the coefficients do not depend on t (built once).
        virtual bool time_homogeneous() const = 0;

        /// A volatility no smaller than the model's over [0, horizon] near
        /// the forward: it sizes the domain (Kangro & Nicolaides 2000).
        virtual Real reference_vol(Time horizon) const = 0;
    };

    /**
     * @brief A local-volatility diffusion, dS/S = (r - q) dt + sigma(S, t) dW,
     *        on a forward curve: Black-Scholes when sigma is flat, Dupire
     *        otherwise. On x = ln(S/F(t)): a = sigma^2/2, b = 0, c = 0.
     *
     * The volatility is held by reference: it must outlive this object.
     */
    class LocalVolPdeModel1D final : public IPdeModel1D
    {
      public:
        LocalVolPdeModel1D(ForwardCurve curve, const IVolatility &vol);

        const ForwardCurve &forward_curve() const override { return curve_; }
        void coefficients(Time t, const std::vector<Real> &x, std::vector<Real> &a,
                          std::vector<Real> &b, std::vector<Real> &c) const override;
        bool time_homogeneous() const override { return flat_; }
        Real reference_vol(Time horizon) const override;

      private:
        ForwardCurve curve_;
        const IVolatility &vol_;
        bool flat_;
    };

} // namespace quantModeling::pde

#endif
