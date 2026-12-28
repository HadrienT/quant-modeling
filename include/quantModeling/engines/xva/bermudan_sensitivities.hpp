#ifndef QM_ENGINES_XVA_BERMUDAN_SENSITIVITIES_HPP
#define QM_ENGINES_XVA_BERMUDAN_SENSITIVITIES_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/models/rates/hull_white_curve.hpp"

#include <cstddef>
#include <utility>
#include <vector>

namespace quantModeling
{
    /// A zero-coupon bond of the swap an exercise enters into, on the exercise
    /// date e: amount * exp(-G x), G = G(e, maturity).
    struct EnteredBond
    {
        Time maturity;
        Real G;
        Real amount;
    };

    /**
     * @brief What a Hull-White Bermudan not yet exercised is sensitive to, at
     *        any date and state: the inputs of SIMM (FutureValue::sensitivities;
     *        blueprint/wp/23-xva.md § #154 S1).
     *
     * **The curve.** The value at t is a sum over the bonds of the swaps the
     * rights enter into,
     *
     *   V(t, x) = Σ_k Σ_j c_kj P(t, T_j) Q^{T_j}(exercised on the k-th right | x),
     *
     * and each term is the sensitivity of V to the relative move of P(t, T_j):
     * the boundary of an optimal rule can be held fixed at first order, both
     * sides of it being worth the same. It is the decomposition of the European
     * swaption (hull_white_european_swaption_terms) over several dates. The
     * terms go back from right to right by the state's exact Gaussian
     * transition.
     *
     * **The volatility.** For the variance ν of the state between two dates
     * t < e, all held fixed otherwise, P(e, T) = P(t, T) / P(t, e) exp(-G z -
     * ½ G² ν) with z ~ N(0, ν) under the e-forward measure; so 1 % of relative
     * move of the volatility over (t, e] moves V by 1 % of
     *
     *   P(t, e) E^e[Σ_j A_j(e) (-G_j z - G_j² ν)],
     *
     * A_j(e) the terms above on date e. That gives one sensitivity per interval
     * between rights. SIMM wants them by option expiry: they are taken to the
     * volatilities of the European swaptions on the same rights, which are what
     * a Bermudan's model is calibrated on. The relative move of the m-th one's
     * is the mean of the intervals' before its expiry, weighted by their shares
     * of its variance; the system is triangular, and the sum of the vegas is
     * the sensitivity to a relative move of the whole volatility.
     */
    class BermudanSensitivities
    {
      public:
        /// @param rights  exercise dates, > 0 and increasing.
        /// @param entered per right, the bonds of the swap entered.
        /// @param cover   the states asked for: |x| <= cover, besides those the
        ///                pricing measure reaches from today.
        /// The model is held by reference.
        BermudanSensitivities(const HullWhiteCurveModel &model, std::vector<Time> rights,
                              const std::vector<std::vector<EnteredBond>> &entered, Real cover = 0.0);

        const std::vector<Time> &maturities() const { return maturities_; }
        const std::vector<Time> &rights() const { return rights_; }
        /// maturities(), then rights().
        std::size_t size() const { return maturities_.size() + rights_.size(); }

        /// At t given x(t), not exercised at t or before: the amount of each
        /// bond (BondExposure::amount), then the vega of each right
        /// (VolExposure::vega_times_vol). Zeros from the last right on.
        void at(Time t, Real x, Real *out) const;

        /// at() on nodes of the state at one date, for as many paths as one
        /// wants; outside [from, to] it is at() itself.
        class Table
        {
          public:
            Table() = default;
            bool empty() const { return edges_.empty(); }
            void read(const BermudanSensitivities &source, Real x, Real *out) const;

          private:
            friend class BermudanSensitivities;
            void add(Real x, Real weight, std::size_t first, Real *out) const;
            Time t_ = 0.0;
            std::size_t functions_ = 0;
            std::vector<Real> edges_;
            /// 6 nodes per cell and the last edge, `functions_` numbers each.
            std::vector<Real> values_;
        };
        Table table(Time t, Real from, Real to) const;

      private:
        /// at() with the vegas by interval between rights instead of by
        /// right, from the k-th right's date.
        void step(std::size_t k, Time t, Real x, Real *out) const;
        void to_expiries(Time t, std::size_t next, Real *vegas) const;
        std::size_t next_right(Time t) const;
        /// `raw`: the vegas by interval.
        Table tabulate(Time t, std::size_t next, Real from, Real to, bool raw) const;

        const HullWhiteCurveModel &model_;
        std::vector<Time> rights_, maturities_;
        /// Per right, amount by maturity (index, G, amount).
        struct Entered
        {
            std::size_t index;
            Real G, amount;
        };
        std::vector<std::vector<Entered>> entered_;
        /// Per right, where it is exercised; the outer bounds may be infinite.
        std::vector<std::vector<std::pair<Real, Real>>> exercised_;
        /// Per right but the last, what is held when it is not exercised.
        std::vector<Table> held_;
        std::vector<std::vector<Real>> boundary_;
        /// Per right, G(its date, maturity) of each maturity after it.
        std::vector<std::vector<Real>> G_;
    };

} // namespace quantModeling

#endif // QM_ENGINES_XVA_BERMUDAN_SENSITIVITIES_HPP
