#ifndef ENGINE_PDE_ASIAN_VECER_HPP
#define ENGINE_PDE_ASIAN_VECER_HPP

#include "quantModeling/core/results.hpp"
#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/equity/asian.hpp"
#include "quantModeling/instruments/equity/barrier.hpp"
#include "quantModeling/instruments/equity/digital.hpp"
#include "quantModeling/instruments/equity/future.hpp"
#include "quantModeling/instruments/equity/vanilla.hpp"
#include "quantModeling/instruments/rates/fixed_rate_bond.hpp"
#include "quantModeling/instruments/rates/zero_coupon_bond.hpp"

#include <cstddef>
#include <utility>
#include <vector>

/**
 * @file asian_vecer.hpp
 * @brief The arithmetic Asian under Black-Scholes by Vecer's one-dimensional
 *        PDE (issue #493): exact up to the discretisation, which Richardson
 *        extrapolation takes below 1e-8 relative.
 *
 * Vecer (2001, "A new PDE approach for pricing arithmetic average Asian
 * options", J. Comput. Finance 4(4); 2002, "Unified Asian pricing", Risk
 * 15(6)). A strategy holding
 *   Delta_t = sum_{t_i > t} w_i e^{-r (T - t_i)} e^{-q (t_i - t)}
 * shares, dividends reinvested, plus cash, replicates A - K at T. Measured in
 * the dividend-reinvested share S_t e^{q t}, its value Z_t follows
 *   dZ = sigma (Q(t) - Z) dW*,   Q(t) = sum_{t_i > t} w_i e^{-r (T - t_i)} e^{-q t_i},
 * so the option is worth S0 u(0, Z0), Z0 = Q(0) - e^{-rT} K / S0, where
 *   u_t + 1/2 sigma^2 (Q(t) - z)^2 u_zz = 0,   u(T, z) = z+ (call), z- (put).
 * The continuous average over [0, T] is the limit
 *   Q(t) = e^{-rT} / T int_t^T e^{(r - q) s} ds.
 *
 * One state variable whatever the number of fixings, so a daily average
 * costs what a continuous one does. Q is piecewise constant between
 * fixings: the time steps are aligned on them.
 *
 * Numerics: a grid in z concentrated around Z0 and the payoff's kink at 0
 * (both on nodes), from Q(0), where u is linear (z for a call, 0 for a put)
 * and the operator vanishes on it, down to where the distance to Q has grown
 * by e^{domain_stddevs sigma sqrt(T)}, where u is linear again; both ends
 * keep their terminal value. Crank-Nicolson with Rannacher's start
 * (engines/pde/core/time_stepping.hpp), then Richardson extrapolation on a
 * grid with twice the intervals and the steps, which is second order in
 * both. Delta and gamma come from the grid, theta from the PDE at t = 0;
 * vega, rho and the dividend rho from one adjoint sweep of each grid's
 * scheme (issue #568), its layout frozen and the nodes moving with Z0 as a
 * bump moves them, extrapolated as the price is. Central differences on the
 * same layout stay as the oracle (VecerAsianSettings::greeks_by_bumping).
 *
 * The Turnbull-Wakeman engine (engines/analytic/asian.hpp) stays as a
 * labelled approximation: it is up to 2.6 % high (Linetsky 2004, Table 3).
 */

namespace quantModeling
{
    /// The contract: an arithmetic Asian on equally weighted fixings.
    struct VecerAsianTerms
    {
        Real spot = 0.0;
        Real strike = 0.0;
        Real rate = 0.0;
        Real dividend = 0.0;
        Real vol = 0.0;
        Time maturity = 0.0;
        bool is_call = true;
        /// Fixing times in (0, maturity], equally weighted; empty: the
        /// continuous average over [0, maturity].
        std::vector<Time> fixings;
    };

    struct VecerAsianSettings
    {
        /// Cells of the coarser grid (the finer has twice as many).
        std::size_t space_intervals = 400;
        /// Time steps per year of the coarser grid; at least
        /// min_steps_per_interval between two fixings.
        Real steps_per_year = 400.0;
        std::size_t min_steps_per_interval = 4;
        /// The grid's lower end: the distance to Q grows by
        /// e^{domain_stddevs sigma sqrt(T)}.
        Real domain_stddevs = 7.0;
        /// The sinh map's width, as a fraction of Q(0) - Z0 (and at least
        /// that of sigma sqrt(T) Q(0)).
        Real concentration = 0.25;
        /// Richardson extrapolation on two grids (false: the finer alone).
        bool richardson = true;
        /// Vega, rho and theta by central differences repriced on the same
        /// layout (12 more solves) instead of the adjoint and the PDE: the
        /// test oracle.
        bool greeks_by_bumping = false;
        /// With the adjoint, also the risks "vol", "rate" and "div" (the
        /// dividend rho) in PricingResult::risks.
        bool risk_report = false;
    };

    /// The price of one unit, its greeks if asked (theta = -dV/dT per year,
    /// the fixings shifted with the maturity; rho moves the drift and the
    /// discount).
    PricingResult price_arithmetic_asian_vecer(const VecerAsianTerms &terms, const VecerAsianSettings &settings = {},
                                               bool compute_greeks = true);

    /// The fixing times of an Asian that fixes `count` times evenly over
    /// (0, maturity], the last at maturity.
    std::vector<Time> even_fixings(Time maturity, int count);

    /**
     * @brief The registry's PDE engine for arithmetic Asians under
     *        Black-Scholes (price_arithmetic_asian_vecer).
     */
    class BSArithmeticAsianPdeEngine final : public EngineBase
    {
      public:
        /// `fixings`: as VecerAsianTerms::fixings (empty: continuous).
        BSArithmeticAsianPdeEngine(const PricingContext &ctx, std::vector<Time> fixings, bool compute_greeks = true,
                                   VecerAsianSettings settings = {})
            : EngineBase(ctx), fixings_(std::move(fixings)), compute_greeks_(compute_greeks), settings_(settings)
        {
        }
        void visit(const AsianOption &) override;
        void visit(const VanillaOption &) override
        {
            throw UnsupportedInstrument("BSArithmeticAsianPdeEngine prices arithmetic Asians only");
        }
        void visit(const EquityFuture &) override
        {
            throw UnsupportedInstrument("BSArithmeticAsianPdeEngine prices arithmetic Asians only");
        }
        void visit(const ZeroCouponBond &) override
        {
            throw UnsupportedInstrument("BSArithmeticAsianPdeEngine prices arithmetic Asians only");
        }
        void visit(const FixedRateBond &) override
        {
            throw UnsupportedInstrument("BSArithmeticAsianPdeEngine prices arithmetic Asians only");
        }
        void visit(const BarrierOption &) override
        {
            throw UnsupportedInstrument("BSArithmeticAsianPdeEngine prices arithmetic Asians only");
        }
        void visit(const DigitalOption &) override
        {
            throw UnsupportedInstrument("BSArithmeticAsianPdeEngine prices arithmetic Asians only");
        }

      private:
        std::vector<Time> fixings_;
        bool compute_greeks_;
        VecerAsianSettings settings_;
    };
} // namespace quantModeling

#endif
