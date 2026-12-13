#ifndef QM_INSTRUMENTS_COMMODITY_FUTURE_OPTION_HPP
#define QM_INSTRUMENTS_COMMODITY_FUTURE_OPTION_HPP

#include "quantModeling/instruments/base.hpp"
#include "quantModeling/instruments/simulatable.hpp"

#include <string>
#include <vector>

namespace quantModeling
{

    /**
     * @brief European option expiring at `expiry` on the futures contract
     *        maturing at `futures_maturity` >= expiry: pays
     *        notional x (phi (F_{T,t} - K))^+ at t (Schwartz-Smith 2000
     *        section 3.2). expiry = futures_maturity is the option on the
     *        spot at T.
     */
    struct CommodityFutureOption final : Instrument
    {
        Real strike;
        Time expiry;           ///< t
        Time futures_maturity; ///< T >= t
        bool is_call = true;
        Real notional = 1.0;

        CommodityFutureOption(Real K, Time t, Time T, bool call, Real N = 1.0)
            : strike(K), expiry(t), futures_maturity(T), is_call(call), notional(N) {}

        void accept(IInstrumentVisitor &v) const override { v.visit(*this); }
    };

    /**
     * @brief The same payoff for the timeline simulation: one date, the
     *        expiry, at which it reads the futures price F(t, T) the model
     *        fills in Sample::forwards (SampleDef::forward_mats = {T}).
     */
    template <class T = Real>
    struct SimulatableCommodityFutureOption final : ISimulatableProduct<T>
    {
        explicit SimulatableCommodityFutureOption(const CommodityFutureOption &opt)
            : opt_(opt), timeline_{opt.expiry}, defline_(1)
        {
            defline_[0].forward_mats = {opt.futures_maturity};
        }

        const TimeLine &timeline() const override { return timeline_; }
        const std::vector<SampleDef> &defline() const override { return defline_; }
        const std::vector<std::string> &payoff_labels() const override { return labels_; }
        std::size_t n_underlyings() const override { return 1; }

        void payoffs(const Scenario<T> &path, std::vector<T> &out) const override
        {
            const T F = path[0].forwards[0];
            const T intrinsic = opt_.is_call ? F - opt_.strike : opt_.strike - F;
            out.assign(1, (intrinsic > T(0.0) ? intrinsic : T(0.0)) * opt_.notional / path[0].numeraire);
        }

      private:
        CommodityFutureOption opt_;
        TimeLine timeline_;
        std::vector<SampleDef> defline_;
        std::vector<std::string> labels_{"futures_option"};
    };

} // namespace quantModeling

#endif // QM_INSTRUMENTS_COMMODITY_FUTURE_OPTION_HPP
