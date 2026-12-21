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

    /// Why the report of `in` cannot be read off the reduction, in plain
    /// words; empty when it can. A netting set under a dynamic initial margin
    /// needs the cube: the report fits the margin on its own paths, and one
    /// more model for each trade's share.
    std::string reduction_obstacle(const XvaInputs &in);

    /**
     * @brief The request whose reduction holds every figure of
     *        xva_report(cube, in).
     * @param option_underlying take the SA-CCR delta of each option at the
     *        path's own moneyness (ExposureSimulationSettings::option_underlying).
     * @throws InvalidInput when reduction_obstacle(in) is not empty, or on a
     *         loss given default or a spread xva_report() refuses.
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
