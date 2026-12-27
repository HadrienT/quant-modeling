#ifndef QM_ENGINES_XVA_NETTING_SET_REPORT_HPP
#define QM_ENGINES_XVA_NETTING_SET_REPORT_HPP

#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/risk/xva_report.hpp"

#include <optional>
#include <string>

namespace quantModeling
{

    /**
     * @file netting_set_report.hpp
     * @brief The xVA report of a netting set without its cube (#281 step 7,
     *        blueprint/wp/23-xva.md §20): xva_report() asked of
     *        HullWhiteExposureEngine::simulate_netting_set(), which reduces
     *        the paths on the device that drew them.
     *
     * xva_report() on the cube of the same paths is the reference: every
     * figure of the report agrees with it to 1e-9 relative.
     */

    /// Why a reduction cannot give the report asked for; empty when it can.
    std::string reduction_obstacle(const XvaInputs &in);

    /**
     * @brief The request whose reduction holds every figure of
     *        xva_report(cube, in).
     * @param option_underlying take the SA-CCR delta of each option at the
     *        path's own moneyness (ExposureSimulationSettings::option_underlying).
     *
     * Under initial margin (`in.initial_margin`) the request is a device's
     * alone: the margin is fitted there on the run's own paths, for the
     * netting set and for each trade's share, as the report fits it on the
     * cube's. It counts the trades' flows in the clean move whatever the CSA
     * makes of them, as on a cube that keeps them.
     * @throws InvalidInput when reduction_obstacle(in) is not empty, on an
     *         initial margin without a CSA, a loss given default or a spread
     *         xva_report() refuses.
     */
    NettingSetRequest netting_set_request(const XvaInputs &in, bool option_underlying = true);

    /// The report read off the reduction of netting_set_request(in).
    XvaReport xva_report(const NettingSetExposure &reduced, const XvaInputs &in);

    /// The outcome of reduced_xva_report().
    struct ReducedXvaReport
    {
        /// None when the cube is needed; `reason` then says why.
        std::optional<XvaReport> report;
        std::string reason;
        /// Quantity × value of each trade of the engine, and its error.
        std::vector<Real> trade_values_today, trade_values_today_error;
        /// Paths of the pilot of the trades valued by regression (0: none).
        std::size_t pilot_paths = 0;
        int gpus = 0;
        /// Under initial margin: the netting set's fitted model, for the
        /// historical scenarios (NettingSetRequest::margin_table), and the
        /// SIMM of today when the margin comes from it.
        InitialMarginTable margin_table;
        std::optional<simm::TwoSidedMargin> simm_today;
        std::string simm_version;
    };

    /**
     * @brief The report reduced on the device, or the reason the cube is
     *        needed: a request the reduction does not cover, a trade without
     *        a closed form, no usable device, not enough of its memory. Never
     *        falls back to the CPU by itself.
     *
     * `settings` as simulate() takes them for the cube of xva_report(): its
     * grid's margin period of risk is kept without a CSA too, so that the
     * uncollateralised report is on the collateralised one's grid.
     */
    ReducedXvaReport reduced_xva_report(HullWhiteExposureEngine &engine,
                                        const ExposureSimulationSettings &settings, const XvaInputs &in);

} // namespace quantModeling

#endif // QM_ENGINES_XVA_NETTING_SET_REPORT_HPP
