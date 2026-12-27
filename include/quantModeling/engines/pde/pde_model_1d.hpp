#ifndef ENGINE_PDE_PDE_MODEL_1D_HPP
#define ENGINE_PDE_PDE_MODEL_1D_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/operator_1d.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/models/volatility.hpp"

#include <stdexcept>
#include <utility>
#include <vector>

namespace quantModeling::pde
{
    /**
     * @brief What one adjoint sweep of a 1D PDE returns (issue #568): the
     *        sensitivities of the discrete price, on its frozen grid, to the
     *        model and the curve.
     *
     * The curve's are held as weighted sums, which is what a parallel shift
     * of the rate or of the dividend yield reads: DF(t) e^{-dr t}, and each
     * forward F(t) moved by d ln F(t)/d mu = ForwardCurve::carry_sensitivity(t)
     * per unit of carry mu = r - q. That is t, F(t) e^{(dr - dq) t}
     * (ForwardCurve::shifted), unless the curve holds cash dividends: their
     * amounts are then held fixed and the forwards rebuilt at the shifted
     * rate (ForwardCurve::shifted_fixed_cash, the desk's rho, #618).
     */
    struct PdeSensitivities1D
    {
        /// dV/dh for the volatility shifted to sigma(S, t) + h everywhere
        /// (the parallel vega, as shifted_vol moves it).
        Real vol_parallel = 0.0;
        /// dV/d sigma_loc[i * n_T + j] of a GridLocalVol, K-major like the
        /// surface (empty for any other volatility).
        std::vector<Real> vol_nodes;
        /// sum over the uses of the curve of (d ln F(t)/d mu) dV/d ln F(t).
        Real log_forward_time = 0.0;
        /// sum over the uses of the curve of t dV/d ln DF(t).
        Real log_discount_time = 0.0;

        /// A use of the forward F(t) of `curve`, whose adjoint is v.
        void add_log_forward(const ForwardCurve &curve, Time t, Real v)
        {
            log_forward_time += curve.carry_sensitivity(t) * v;
        }
        void add_log_discount(Time t, Real v) { log_discount_time += t * v; }

        /// dV/dr, the forward moving with the rate (ForwardCurve::shifted_fixed_cash(dr, 0)).
        Real rho() const { return log_forward_time - log_discount_time; }
        /// dV/dq (ForwardCurve::shifted_fixed_cash(0, dq)).
        Real dividend_rho() const { return -log_forward_time; }

        /// this += weight * other.
        void add(const PdeSensitivities1D &other, Real weight)
        {
            vol_parallel += weight * other.vol_parallel;
            if (vol_nodes.size() < other.vol_nodes.size())
                vol_nodes.resize(other.vol_nodes.size(), 0.0);
            for (std::size_t i = 0; i < other.vol_nodes.size(); ++i)
                vol_nodes[i] += weight * other.vol_nodes[i];
            log_forward_time += weight * other.log_forward_time;
            log_discount_time += weight * other.log_discount_time;
        }
    };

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

        /// Where the coefficients jump in time, each as the two times
        /// (left, right) whose values are its left and right limits: a
        /// local-vol grid's expiries (two columns 1e-9 apart, dupire_from_svi),
        /// the forward's jumps when the vol reads S = F(t) e^x. The time grid
        /// lands on each left time and a segment after it reads the right
        /// one: a step across a jump is only first order in time (#686).
        virtual std::vector<std::pair<Time, Time>> time_jumps() const { return {}; }

        /// A volatility no smaller than the model's over [0, horizon] near
        /// the forward: it sizes the domain (Kangro & Nicolaides 2000).
        virtual Real reference_vol(Time horizon) const = 0;

        /**
         * @brief The adjoint of coefficients(t, x, ...) (issue #568): adds
         *        to `sens` the model's share of dV given dV/da, dV/db, dV/dc
         *        on the nodes, and returns dV/dy for a uniform shift y of
         *        every node at fixed t (x -> x + y), which is dV/d ln F(t)
         *        through the coefficients when the model reads S = F(t) e^x.
         */
        virtual Real coefficients_adjoint(Time /*t*/, const std::vector<Real> & /*x*/,
                                          const Coefficients1D & /*coef_bar*/, PdeSensitivities1D & /*sens*/) const
        {
            throw std::logic_error("IPdeModel1D: this model has no adjoint");
        }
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
        std::vector<std::pair<Time, Time>> time_jumps() const override;
        /// a = sigma^2 / 2: sigma_bar = a_bar sigma, into the parallel vega
        /// and, on a GridLocalVol, into its nodes (the interpolation's own
        /// weights); the shift through d sigma / d ln S (the Hermite's slope
        /// on a grid, a central difference of 1e-6 in ln S otherwise).
        Real coefficients_adjoint(Time t, const std::vector<Real> &x, const Coefficients1D &coef_bar,
                                  PdeSensitivities1D &sens) const override;

      private:
        ForwardCurve curve_;
        const IVolatility &vol_;
        bool flat_;
        const GridLocalVol *grid_;
    };

} // namespace quantModeling::pde

#endif
