#ifndef QM_ENGINES_MC_SWAPTION_LSM_HPP
#define QM_ENGINES_MC_SWAPTION_LSM_HPP

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/base.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/simulation_model.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <vector>

namespace quantModeling
{

    struct SwaptionLsmSettings
    {
        /// Paths of the pilot that fits the exercise rule, independent of the
        /// pricing's: at least 1000 per coefficient.
        int pilot_paths = 50000;
        /// Total degree of the polynomial in the regressors.
        int degree = 4;
    };

    /**
     * @brief European and Bermudan swaptions by Monte Carlo on any model that
     *        simulates zero-coupon bonds and a numeraire
     *        (blueprint/wp/39-rates-smile.md).
     *
     * At each exercise date the swap left is a combination of zero-coupon
     * bonds (swap_as_bonds) that the model gives on the path, so the engine
     * knows nothing of the model but df(T) and the numeraire.
     *
     * The exercise rule is Longstaff & Schwartz's (2001), fitted on a pilot
     * independent of the pricing paths: exercise where the swap is worth
     * more than zero and than the regression of what the later dates pay
     * on that worth. The price is therefore a lower bound. With one date
     * there is no rule to learn, and the price has no bias but the model's.
     *
     * Regressors: the swap's own value, a description of the state when one
     * variable drives the curve and the swap is monotone in it (almost: a
     * swap that starts long after the exercise date is not, far out); and,
     * for a model whose stochastic_vol() is true, its volatility.
     *
     * `settings`: mc_paths, mc_seed and the sampler, as simulate().
     * `exercise_times` as in BermudanSwaption, more than an hour apart
     * (TIMELINE_EPS) and from today; dates with no fixed coupon left are
     * dropped, as in the Hull-White lattice.
     */
    SimulationMCResult simulate_swaption(const InterestRateSwap &swap, const std::vector<Time> &exercise_times,
                                         const MultiCurve &curves, ISimulationModel<Real> &model,
                                         const PricingSettings &settings, const SwaptionLsmSettings &lsm = {},
                                         ThreadPool *pool = nullptr);

    /// Swaps (off the curves), European and Bermudan swaptions under the
    /// context's CheyetteModel or CheyetteSvModel (12 steps a year, weak
    /// order 2), on mc_threads threads. NPV and its standard error only.
    class CheyetteSwaptionEngine final : public EngineBase
    {
      public:
        using EngineBase::EngineBase;

        void visit(const InterestRateSwap &swap) override;
        void visit(const Swaption &swaption) override;
        void visit(const BermudanSwaption &bermudan) override;

      private:
        MultiCurve curves() const;
    };

} // namespace quantModeling

#endif // QM_ENGINES_MC_SWAPTION_LSM_HPP
