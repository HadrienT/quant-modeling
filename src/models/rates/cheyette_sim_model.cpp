#include "quantModeling/models/rates/cheyette_sim_model.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace quantModeling
{

    CheyetteSimModel::CheyetteSimModel(CheyetteModel model)
        : model_(std::move(model)) {}

    void CheyetteSimModel::init(const TimeLine &product_timeline, const std::vector<SampleDef> &defline)
    {
        refuse_step_monitors(defline, "CheyetteSimModel");
        timeline_ = canonical_timeline(product_timeline);
        if (timeline_.size() != defline.size())
            throw InvalidInput("CheyetteSimModel: one sample definition per distinct date");
        events_.clear();
        n_steps_ = 0;
        Time s = 0.0;
        for (std::size_t i = 0; i < timeline_.size(); ++i)
        {
            const Time t = timeline_[i];
            const SampleDef &def = defline[i];
            if (!def.forward_mats.empty())
                throw InvalidInput("CheyetteSimModel: no forward lookups (df() only)");
            if (def.inst_vol)
                throw InvalidInput("CheyetteSimModel: no vol() (the volatility is a constant)");
            Event e;
            if (t > TIMELINE_EPS)
            {
                e.step.push_back(model_.step(t - s));
                ++n_steps_;
                s = t;
            }
            e.discount = model_.discount().discount(t);
            // Just after t, the curve's forwards being constant between
            // pillars; never across 0, where a curve whose discount factor is
            // held flat before its first pillar jumps.
            constexpr Time h = 1e-5;
            const Time after = std::max(t, h);
            e.forward = std::log(model_.discount().discount(after) / model_.discount().discount(after + h)) / h;
            for (const Time T : def.discount_mats)
                e.bonds.push_back({model_.discount().discount(T) / e.discount, model_.G(t, T)});
            events_.push_back(std::move(e));
        }
    }

    BrownianLayout CheyetteSimModel::brownian_layout() const
    {
        BrownianLayout layout;
        for (std::size_t i = 0; i < events_.size(); ++i)
            if (!events_[i].step.empty())
                layout.times.push_back(timeline_[i]);
        layout.factors = layout.stride = 2;
        return layout;
    }

    void CheyetteSimModel::generate_path(std::span<const double> gaussians, Scenario<Real> &path) const
    {
        CheyetteModel::State state;
        std::size_t g = 0;
        for (std::size_t i = 0; i < events_.size(); ++i)
        {
            const Event &e = events_[i];
            if (!e.step.empty())
            {
                state = e.step.front()(state, gaussians[g], gaussians[g + 1]);
                g += 2;
            }
            Sample<Real> &smp = path[i];
            smp.spots.assign(1, e.forward + state.x);
            smp.numeraire = std::exp(state.integral) / e.discount;
            smp.discounts.resize(e.bonds.size());
            for (std::size_t k = 0; k < e.bonds.size(); ++k)
            {
                const Bond &b = e.bonds[k];
                smp.discounts[k] = b.ratio * std::exp(-b.G * state.x - 0.5 * b.G * b.G * state.y);
            }
        }
    }

    std::unique_ptr<ISimulationModel<Real>> CheyetteSimModel::clone() const
    {
        return std::make_unique<CheyetteSimModel>(*this);
    }

} // namespace quantModeling
