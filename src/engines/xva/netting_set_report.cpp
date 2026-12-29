#include "quantModeling/engines/xva/netting_set_report.hpp"

#include "quantModeling/gpu/device.hpp"

#include <cmath>
#include <utility>

namespace quantModeling
{
    std::string reduction_obstacle(const XvaInputs &in)
    {
        if (in.collateral_choice)
            return "the cheapest-to-deliver collateral draws the spreads of the collaterals next to every path";
        if (in.capital && in.capital->future_exposure == FutureExposure::PathByPath)
            return "the exposure at default of each path is fitted on the values of every path";
        if (in.funding_detail)
            return "the funding of the collateral called on the day, and the recursive FVA, are read off the values "
                   "of every path";
        if (in.leverage)
            return "the leverage exposure is computed on the values of every path less the collateral called on "
                   "the day";
        if (in.wrong_way_rates != 0.0)
            return "a hazard that follows the level of rates is solved on the rates of every path, which the "
                   "reduction does not keep";
        if (in.wrong_way_everywhere || in.own_wrong_way_b != 0.0)
            return "wrong-way risk in every adjustment weighs each path by its own survival, which the reduction "
                   "does for the CVA and the DVA alone";
        return {};
    }

    NettingSetRequest netting_set_request(const XvaInputs &in, bool option_underlying)
    {
        if (const std::string why = reduction_obstacle(in); !why.empty())
            throw InvalidInput("xVA report on a reduction: " + why);
        if (in.initial_margin && !in.csa)
            throw InvalidInput("xVA report: initial margin needs a collateral agreement");
        if (!(in.lgd_counterparty >= 0.0 && in.lgd_counterparty <= 1.0) ||
            !(in.lgd_own >= 0.0 && in.lgd_own <= 1.0))
            throw InvalidInput("xVA report: loss given default must be in [0, 1]");
        if (!std::isfinite(in.initial_margin_spread) || !std::isfinite(in.collateral_spread) || !(in.cost_of_capital >= 0.0))
            throw InvalidInput("xVA report: spreads must be finite and the cost of capital >= 0");

        NettingSetRequest out;
        out.trades = in.trades;
        out.csa = in.csa;
        out.collateral = in.collateral;
        out.pfe_confidence = in.pfe_confidence;
        out.quantile_levels = in.quantile_levels;
        out.contributions = true;
        // CVA and DVA: -LGD times the first-to-default probabilities.
        out.weights = [in](const std::vector<Time> &times, std::vector<Real> &on_positive,
                           std::vector<Real> &on_negative)
        {
            on_positive = first_to_default_weights(times, in.counterparty, in.own);
            on_negative = first_to_default_weights(times, in.own, in.counterparty);
            for (Real &w : on_positive)
                w *= -in.lgd_counterparty;
            for (Real &w : on_negative)
                w *= -in.lgd_own;
        };
        // The unilateral CVA: the bank never defaults.
        out.unilateral_weights = [in](const std::vector<Time> &times, std::vector<Real> &on_positive)
        {
            on_positive = first_to_default_weights(times, in.counterparty, CreditCurve(0.0));
            for (Real &w : on_positive)
                w *= -in.lgd_counterparty;
        };
        out.running_weights = [in](const std::vector<Time> &times, std::vector<Real> &funding_positive,
                                   std::vector<Real> &funding_negative, std::vector<Real> &collateral)
        {
            funding_positive = running_cost_weights(times, in.counterparty, in.own, in.borrowing_spread);
            funding_negative = running_cost_weights(times, in.counterparty, in.own, in.lending_spread);
            if (in.csa)
                collateral = running_cost_weights(times, in.counterparty, in.own, in.collateral_spread);
        };
        if (in.initial_margin)
        {
            NettingSetMargin margin;
            margin.settings = *in.initial_margin;
            margin.anchored_on_simm = in.margin_model != XvaInputs::MarginModel::Regression;
            margin.simm_per_path = in.margin_model == XvaInputs::MarginModel::SimmPerPath;
            out.margin_fit = margin;
            out.margin_weights = [in](const std::vector<Time> &times, std::vector<Real> &on_margin)
            { on_margin = running_cost_weights(times, in.counterparty, in.own, in.initial_margin_spread); };
        }
        if (in.wrong_way_b != 0.0)
        {
            NettingSetWrongWay ww;
            ww.b = in.wrong_way_b;
            ww.counterparty = in.counterparty;
            ww.hazard_noise_in_errors = in.hazard_noise_in_errors;
            // -LGD_C S_I(t_{r-1}) and -LGD_I (S_I(t_{r-1}) - S_I(t_r)).
            ww.weights = [in](const std::vector<Time> &times, std::vector<Real> &on_positive,
                              std::vector<Real> &on_negative)
            {
                on_positive.clear();
                on_negative.clear();
                Time previous = 0.0;
                for (const Time t : times)
                {
                    const Real before = in.own.survival(previous);
                    on_positive.push_back(-in.lgd_counterparty * before);
                    on_negative.push_back(-in.lgd_own * (before - in.own.survival(t)));
                    previous = t;
                }
            };
            out.wrong_way = std::move(ww);
        }
        if (in.capital)
        {
            NettingSetCapital capital;
            capital.inputs = *in.capital;
            capital.inputs.option_underlying.clear();
            capital.option_underlying = option_underlying;
            capital.weights = [in](const std::vector<Time> &times, std::vector<Real> &on_capital)
            { on_capital = running_cost_weights(times, in.counterparty, in.own, in.cost_of_capital); };
            out.capital = std::move(capital);
        }
        return out;
    }

    XvaReport xva_report(const NettingSetExposure &reduced, const XvaInputs &in)
    {
        if (const std::string why = reduction_obstacle(in); !why.empty())
            throw InvalidInput("xVA report on a reduction: " + why);
        XvaReport report;
        report.exposure = reduced.statistics;
        report.cva_independent = reduced.weighted_positive;
        report.dva_independent = reduced.weighted_negative;
        const bool wrong_way = in.wrong_way_b != 0.0;
        report.cva = wrong_way ? reduced.wrong_way_positive : report.cva_independent;
        report.dva = wrong_way ? reduced.wrong_way_negative : report.dva_independent;
        report.cva_unilateral = reduced.weighted_unilateral.value;
        report.cva_unilateral_error = reduced.weighted_unilateral.error;
        report.fca = reduced.funding_positive.value;
        report.fca_error = reduced.funding_positive.error;
        report.fba = reduced.funding_negative.value;
        report.fba_error = reduced.funding_negative.error;
        report.fva_error = reduced.funding.error;
        report.colva = reduced.weighted_collateral.value;
        report.colva_error = reduced.weighted_collateral.error;
        if (in.initial_margin)
        {
            report.initial_margin_today = reduced.initial_margin_today;
            report.initial_margin_posted_today = reduced.initial_margin_posted_today;
            report.expected_initial_margin = reduced.expected_initial_margin;
            report.expected_initial_margin_error = reduced.expected_initial_margin_error;
            report.expected_initial_margin_posted = reduced.expected_initial_margin_posted;
            report.expected_initial_margin_posted_error = reduced.expected_initial_margin_posted_error;
            report.mva = reduced.weighted_margin.value;
            report.mva_error = reduced.weighted_margin.error;
        }
        report.kva = reduced.weighted_capital.value;
        report.kva_error = reduced.weighted_capital.error;
        report.capital = reduced.capital;
        report.cva_rule_of_thumb = cva_rule_of_thumb(reduced.statistics, in);
        report.contributions = reduced.contributions;
        return report;
    }

    ReducedXvaReport reduced_xva_report(HullWhiteExposureEngine &engine,
                                        const ExposureSimulationSettings &settings, const XvaInputs &in)
    {
        ReducedXvaReport out;
        out.reason = reduction_obstacle(in);
        if (!out.reason.empty())
            return out;
        NettingSetRequest request = netting_set_request(in, settings.option_underlying);
        request.device_only = true;
        // The request says which margin comes from SIMM; `settings`, which
        // version of it.
        ExposureSimulationSettings run = settings;
        run.simm = false;
        try
        {
            const NettingSetExposure reduced = engine.simulate_netting_set(run, request);
            out.report = xva_report(reduced, in);
            out.trade_values_today = reduced.trade_values_today;
            out.trade_values_today_error = reduced.trade_values_today_error;
            out.pilot_paths = reduced.pilot_paths;
            out.gpus = reduced.gpus;
            out.margin_table = reduced.margin_table;
            out.simm_today = reduced.simm_today;
            out.simm_version = reduced.simm_version;
        }
        catch (const gpu::GpuUnavailable &e)
        {
            out.reason = e.what();
        }
        return out;
    }
} // namespace quantModeling
