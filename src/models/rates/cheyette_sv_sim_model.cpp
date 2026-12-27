#include "quantModeling/models/rates/cheyette_sv_sim_model.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace quantModeling
{

    CheyetteSvSimModel::CheyetteSvSimModel(CheyetteSvModel model, int steps_per_year)
        : model_(std::move(model)), steps_per_year_(steps_per_year)
    {
        if (steps_per_year_ < 1)
            throw InvalidInput("CheyetteSvSimModel: at least one step per year");
    }

    bool CheyetteSvSimModel::set_refinement(int r)
    {
        if (r < 1)
            return false;
        refinement_ = r;
        return true;
    }

    void CheyetteSvSimModel::init(const TimeLine &product_timeline, const std::vector<SampleDef> &defline)
    {
        refuse_step_monitors(defline, "CheyetteSvSimModel");
        timeline_ = canonical_timeline(product_timeline);
        if (timeline_.size() != defline.size())
            throw InvalidInput("CheyetteSvSimModel: one sample definition per distinct date");
        events_.clear();
        step_ends_.clear();
        const std::vector<Time> &ends = model_.params().bucket_ends;
        Time s = 0.0;
        for (std::size_t i = 0; i < timeline_.size(); ++i)
        {
            const Time t = timeline_[i];
            const SampleDef &def = defline[i];
            if (!def.forward_mats.empty())
                throw InvalidInput("CheyetteSvSimModel: no forward lookups (df() only)");
            Event e;
            while (t > TIMELINE_EPS && t > s)
            {
                const std::size_t bucket = model_.bucket(s);
                const Time end = bucket < ends.size() ? std::min(t, ends[bucket]) : t;
                const int base = std::max(1, static_cast<int>(std::ceil((end - s) * steps_per_year_ - 1e-9)));
                const int count = base * refinement_;
                const Time dt = (end - s) / count;
                e.legs.push_back({CheyetteSvModel::Step(model_.params(), bucket, dt), count});
                for (int k = 1; k < count; ++k)
                    step_ends_.push_back(s + k * dt);
                step_ends_.push_back(end);
                s = end;
            }
            e.discount = model_.discount().discount(t);
            // As CheyetteSimModel: just after t, and never across 0.
            constexpr Time h = 1e-5;
            const Time after = std::max(t, h);
            e.forward = std::log(model_.discount().discount(after) / model_.discount().discount(after + h)) / h;
            e.alpha = model_.params().alpha[model_.bucket(t)];
            e.reads_vol = def.inst_vol;
            for (const Time T : def.discount_mats)
                e.bonds.push_back({model_.discount().discount(T) / e.discount, model_.G(t, T)});
            events_.push_back(std::move(e));
        }
    }

    BrownianLayout CheyetteSvSimModel::brownian_layout() const
    {
        BrownianLayout layout;
        layout.times = step_ends_;
        layout.factors = layout.stride = 3;
        return layout;
    }

    void CheyetteSvSimModel::generate_path(std::span<const double> gaussians, Scenario<Real> &path) const
    {
        CheyetteSvModel::State state = model_.initial_state();
        const double *z = gaussians.data();
        for (std::size_t i = 0; i < events_.size(); ++i)
        {
            const Event &e = events_[i];
            for (const Leg &leg : e.legs)
                for (int k = 0; k < leg.count; ++k, z += 3)
                    state = leg.step(state, z[0], z[1], z[2]);
            Sample<Real> &smp = path[i];
            smp.spots.assign(1, e.forward + state.x);
            smp.numeraire = std::exp(state.integral) / e.discount;
            if (e.reads_vol)
                smp.inst_vol = e.alpha * state.sigma;
            smp.discounts.resize(e.bonds.size());
            for (std::size_t k = 0; k < e.bonds.size(); ++k)
            {
                const Bond &b = e.bonds[k];
                smp.discounts[k] = b.ratio * std::exp(-b.G * state.x - 0.5 * b.G * b.G * state.y);
            }
        }
    }

    std::unique_ptr<ISimulationModel<Real>> CheyetteSvSimModel::clone() const
    {
        return std::make_unique<CheyetteSvSimModel>(*this);
    }

} // namespace quantModeling
