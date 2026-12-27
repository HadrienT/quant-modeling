#ifndef QM_MODELS_RATES_CHEYETTE_SIM_MODEL_HPP
#define QM_MODELS_RATES_CHEYETTE_SIM_MODEL_HPP

#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/models/rates/cheyette.hpp"
#include "quantModeling/models/simulation_model.hpp"

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{

    /**
     * @brief CheyetteModel on the simulation timeline
     *        (blueprint/wp/39-rates-smile.md).
     *
     * Paths of (x, y, int x) from one event date to the next by
     * CheyetteModel::Step, exact whatever the gap: two gaussians a step. The
     * numeraire is the bank account exp(int x) / P(0, t), a df(T) reads
     * P(t, T | x, y) and spot() the short rate f(0, t) + x (the forward just
     * after t, where the curve's jumps at a pillar).
     *
     * Prices only (T = Real), on the CPU.
     */
    class CheyetteSimModel final : public ISimulationModel<Real>
    {
      public:
        explicit CheyetteSimModel(CheyetteModel model);

        const CheyetteModel &model() const { return model_; }

        std::size_t n_underlyings() const override { return 1; }
        void init(const TimeLine &product_timeline, const std::vector<SampleDef> &defline) override;
        const TimeLine &sim_timeline() const override { return timeline_; }
        std::size_t sim_dim() const override { return 2 * n_steps_; }
        void generate_path(std::span<const double> gaussians, Scenario<Real> &path) const override;
        std::unique_ptr<ISimulationModel<Real>> clone() const override;
        bool exact_between_dates() const override { return true; }
        BrownianLayout brownian_layout() const override;
        const std::vector<Real *> &parameters() const override { return no_params_; }
        const std::vector<std::string> &parameter_labels() const override { return no_labels_; }

      private:
        /// P(t, T | x, y) = ratio * exp(-G x - G^2 y / 2).
        struct Bond
        {
            Real ratio;
            Real G;
        };
        struct Event
        {
            std::vector<CheyetteModel::Step> step; ///< the step into the date; empty at t = 0
            Real discount;                         ///< P(0, t)
            Real forward;                          ///< f(0, t)
            std::vector<Bond> bonds;
        };

        CheyetteModel model_;
        TimeLine timeline_;
        std::vector<Event> events_;
        std::size_t n_steps_ = 0;
        std::vector<Real *> no_params_;
        std::vector<std::string> no_labels_;
    };

} // namespace quantModeling

#endif // QM_MODELS_RATES_CHEYETTE_SIM_MODEL_HPP
