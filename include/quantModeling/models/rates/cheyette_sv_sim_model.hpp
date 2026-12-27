#ifndef QM_MODELS_RATES_CHEYETTE_SV_SIM_MODEL_HPP
#define QM_MODELS_RATES_CHEYETTE_SV_SIM_MODEL_HPP

#include "quantModeling/core/timegrid.hpp"
#include "quantModeling/models/rates/cheyette_sv.hpp"
#include "quantModeling/models/simulation_model.hpp"

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{

    /**
     * @brief CheyetteSvModel on the simulation timeline
     *        (blueprint/wp/39-rates-smile.md §5).
     *
     * Between two event dates, or an event date and a bucket's end, equal
     * steps of at most 1 / steps_per_year by CheyetteSvModel::Step: three
     * gaussians a step, a bias in the step's square. The numeraire, df(T) and
     * spot() are CheyetteSimModel's; vol() is the short rate's volatility
     * alpha sigma, that of the bucket that starts at a bucket's end.
     *
     * Prices only (T = Real), on the CPU.
     */
    class CheyetteSvSimModel final : public ISimulationModel<Real>
    {
      public:
        /// @throws InvalidInput unless steps_per_year >= 1.
        explicit CheyetteSvSimModel(CheyetteSvModel model, int steps_per_year = 12);

        const CheyetteSvModel &model() const { return model_; }

        std::size_t n_underlyings() const override { return 1; }
        void init(const TimeLine &product_timeline, const std::vector<SampleDef> &defline) override;
        const TimeLine &sim_timeline() const override { return timeline_; }
        std::size_t sim_dim() const override { return 3 * step_ends_.size(); }
        void generate_path(std::span<const double> gaussians, Scenario<Real> &path) const override;
        std::unique_ptr<ISimulationModel<Real>> clone() const override;
        bool set_refinement(int r) override;
        bool stochastic_vol() const override { return true; }
        BrownianLayout brownian_layout() const override;
        const std::vector<Real *> &parameters() const override { return no_params_; }
        const std::vector<std::string> &parameter_labels() const override { return no_labels_; }

      private:
        /// `count` equal steps.
        struct Leg
        {
            CheyetteSvModel::Step step;
            int count;
        };
        /// P(t, T | x, y) = ratio * exp(-G x - G^2 y / 2).
        struct Bond
        {
            Real ratio;
            Real G;
        };
        struct Event
        {
            std::vector<Leg> legs; ///< into the date
            Real discount;         ///< P(0, t)
            Real forward;          ///< f(0, t)
            Real alpha;
            bool reads_vol;
            std::vector<Bond> bonds;
        };

        CheyetteSvModel model_;
        int steps_per_year_;
        int refinement_ = 1;
        TimeLine timeline_;
        std::vector<Event> events_;
        std::vector<Time> step_ends_;
        std::vector<Real *> no_params_;
        std::vector<std::string> no_labels_;
    };

} // namespace quantModeling

#endif // QM_MODELS_RATES_CHEYETTE_SV_SIM_MODEL_HPP
