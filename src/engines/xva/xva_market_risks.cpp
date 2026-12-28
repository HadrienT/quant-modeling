#include "quantModeling/engines/xva/xva_market_risks.hpp"

#include "quantModeling/engines/analytic/cds.hpp"
#include "quantModeling/instruments/credit/cds.hpp"
#include "quantModeling/market/credit_bootstrap.hpp"
#include "quantModeling/market/multi_curve_bootstrap.hpp"
#include "quantModeling/utils/accumulators.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-9;
        constexpr int kCdsFrequency = 4;
        /// The label of σ_S once folded: the mark that its risk is to the
        /// market volatility.
        constexpr const char *kMarketVolatilityLabel = "market volatility of the spot";
        constexpr std::size_t kRegulatoryCva = static_cast<std::size_t>(XvaOutput::CvaUnilateral);

        /// Whether the periods of a spot's volatility end at the expiries.
        bool same_expiries(const SpotVolatility &volatility, const std::vector<SpotVolatilityQuote> &quotes)
        {
            for (std::size_t k = 0; k < quotes.size(); ++k)
                if (std::abs(volatility.ends()[k] - quotes[k].expiry) > kTimeEps)
                    return false;
            return true;
        }

        std::string years(Time t)
        {
            char buffer[32];
            if (std::abs(t - std::round(t)) < 1e-9)
                std::snprintf(buffer, sizeof buffer, "%.0fY", t);
            else if (t < 1.0 && std::abs(12.0 * t - std::round(12.0 * t)) < 1e-9)
                std::snprintf(buffer, sizeof buffer, "%.0fM", 12.0 * t);
            else
                std::snprintf(buffer, sizeof buffer, "%.2fY", t);
            return buffer;
        }

        std::vector<Real> zero_rates(const DiscountCurve &curve)
        {
            std::vector<Real> z;
            for (std::size_t k = 0; k < curve.pillar_times().size(); ++k)
                z.push_back(-std::log(curve.pillar_discount_factors()[k]) / curve.pillar_times()[k]);
            return z;
        }

        DiscountCurve bootstrap(const std::vector<std::pair<Time, Real>> &rates)
        {
            std::vector<ParRateQuote> quotes;
            for (const auto &[tenor, rate] : rates)
                quotes.push_back(make_ois_quote(tenor, rate));
            return bootstrap_curve({}, quotes);
        }

        DiscountCurve from_zero_rates(const std::vector<Time> &times, const std::vector<Real> &zero,
                                      CurveExtrapolation extrapolation)
        {
            std::vector<Real> dfs;
            for (std::size_t k = 0; k < times.size(); ++k)
                dfs.push_back(std::exp(-zero[k] * times[k]));
            return DiscountCurve(times, dfs, extrapolation);
        }

        /// The par spread of a CDS of each tenor on a hazard curve, and the
        /// derivative of the hazard rates to each spread: dh[j][k] = dh_j/ds_k.
        struct SpreadMap
        {
            std::vector<Real> spreads;
            std::vector<std::vector<Real>> dh;
            /// dh_dzero[j][k] = dh_j/dz_k at fixed spreads: a credit default
            /// swap is discounted on the curve, so the hazard rates that
            /// reprice the same spreads move with it.
            std::vector<std::vector<Real>> dh_dzero;
        };

        SpreadMap spread_map(const CreditCurve &credit, const std::vector<Time> &tenors,
                             const DiscountCurve &discount, Real recovery)
        {
            if (credit.times().size() != tenors.size() || credit.hazards().size() != tenors.size())
                throw InvalidInput("xVA market risks: the hazard curve needs one period per spread tenor");
            for (std::size_t k = 0; k < tenors.size(); ++k)
                if (std::abs(credit.times()[k] - tenors[k]) > kTimeEps)
                    throw InvalidInput("xVA market risks: the hazard curve's periods must end at the "
                                       "spread tenors");
            SpreadMap map;
            for (const Time t : tenors)
                map.spreads.push_back(
                    cds_legs(make_cds(t, 0.0, kCdsFrequency), discount, credit, recovery).par_spread());
            const auto hazards_on = [&](const std::vector<Real> &spreads, const DiscountCurve &c)
            {
                std::vector<CdsQuote> quotes;
                for (std::size_t k = 0; k < tenors.size(); ++k)
                    quotes.push_back({tenors[k], spreads[k]});
                return bootstrap_credit_curve(quotes, c, recovery, kCdsFrequency).hazards();
            };
            const auto hazards = [&](const std::vector<Real> &spreads)
            { return hazards_on(spreads, discount); };
            map.dh.assign(tenors.size(), std::vector<Real>(tenors.size(), 0.0));
            for (std::size_t k = 0; k < tenors.size(); ++k)
            {
                // The bootstrap bisects each hazard to 1e-14: a bump of 1e-6
                // of the spread (8e-9) left ~1e-6 of relative noise in dh,
                // visible on a small FBA. 1e-3 of the spread keeps the
                // central difference's O(h^2) term below 1e-9 relative.
                const Real h = 1e-3 * std::max(map.spreads[k], 1e-4);
                std::vector<Real> up = map.spreads, down = map.spreads;
                up[k] += h;
                down[k] -= h;
                const std::vector<Real> high = hazards(up), low = hazards(down);
                for (std::size_t j = 0; j < tenors.size(); ++j)
                    map.dh[j][k] = (high[j] - low[j]) / (2.0 * h);
            }
            const std::vector<Time> &pillars = discount.pillar_times();
            const std::vector<Real> zero = zero_rates(discount);
            map.dh_dzero.assign(tenors.size(), std::vector<Real>(pillars.size(), 0.0));
            for (std::size_t k = 0; k < pillars.size(); ++k)
            {
                constexpr Real h = 1e-5;
                std::vector<Real> up = zero, down = zero;
                up[k] += h;
                down[k] -= h;
                const std::vector<Real> high =
                    hazards_on(map.spreads, from_zero_rates(pillars, up, discount.extrapolation()));
                const std::vector<Real> low =
                    hazards_on(map.spreads, from_zero_rates(pillars, down, discount.extrapolation()));
                for (std::size_t j = 0; j < tenors.size(); ++j)
                    map.dh_dzero[j][k] = (high[j] - low[j]) / (2.0 * h);
            }
            return map;
        }

        // ── One currency's rate model, from its inputs to its quotes ────────

        /// Which factors of a run are a currency's curve and Hull-White model.
        struct RateFactors
        {
            XvaRiskFactor zero, mean_reversion, sigma;
        };

        /// How one currency's curve and model move with their quotes, and
        /// where its inputs sit among the factors of the run.
        struct RateSide
        {
            std::vector<std::size_t> zero_at;
            std::size_t a_at = 0, sigma_at = 0;
            /// dz[k][i] = d zero_k / d quote_i.
            std::vector<std::vector<Real>> dz;
            HullWhiteCalibrationSensitivity calibration;
        };

        RateSide rate_side(const XvaRisks &risks, const HullWhiteCurveModel &model,
                           const XvaMarketQuotes &quotes, const RateFactors &which)
        {
            const std::size_t P = risks.factors.size();
            if (quotes.swaption_vols.empty())
                throw InvalidInput("xVA market risks: need the swaption volatilities the model was "
                                   "calibrated to");
            const DiscountCurve &curve = model.discount();
            const std::vector<Time> &pillars = curve.pillar_times();
            const std::size_t K = pillars.size();

            RateSide side;
            side.a_at = side.sigma_at = P;
            for (std::size_t j = 0; j < P; ++j)
            {
                // A share's yield is a "foreign" curve too: not this currency's.
                if (j < risks.assets.size() && risks.assets[j][0] != 0)
                    continue;
                if (risks.factors[j] == which.zero)
                    side.zero_at.push_back(j);
                else if (risks.factors[j] == which.mean_reversion)
                    side.a_at = j;
                else if (risks.factors[j] == which.sigma)
                    side.sigma_at = j;
            }
            if (side.zero_at.size() != K || K == 0 || side.a_at == P || side.sigma_at == P)
                throw InvalidInput("xVA market risks: these risks are not those of this model's curve");

            // The curve: dz/dq, by bumping the bootstrap.
            const std::size_t Q = quotes.swap_rates.size();
            const DiscountCurve rebuilt = bootstrap(quotes.swap_rates);
            if (rebuilt.pillar_times().size() != K)
                throw InvalidInput("xVA market risks: the model's curve is not the bootstrap of these "
                                   "swap rates");
            const std::vector<Real> zero = zero_rates(curve), zero_rebuilt = zero_rates(rebuilt);
            for (std::size_t k = 0; k < K; ++k)
                if (std::abs(rebuilt.pillar_times()[k] - pillars[k]) > kTimeEps ||
                    std::abs(zero_rebuilt[k] - zero[k]) > 1e-9)
                    throw InvalidInput("xVA market risks: the model's curve is not the bootstrap of these "
                                       "swap rates");
            side.dz.assign(K, std::vector<Real>(Q, 0.0));
            for (std::size_t i = 0; i < Q; ++i)
            {
                constexpr Real h = 1e-6;
                auto up = quotes.swap_rates, down = quotes.swap_rates;
                up[i].second += h;
                down[i].second -= h;
                const std::vector<Real> high = zero_rates(bootstrap(up)), low = zero_rates(bootstrap(down));
                for (std::size_t k = 0; k < K; ++k)
                    side.dz[k][i] = (high[k] - low[k]) / (2.0 * h);
            }

            // The calibration: implicit function theorem at the optimum.
            side.calibration =
                hull_white_calibration_sensitivity(model, quotes.swaption_vols, quotes.fixed_frequency,
                                                   quotes.float_frequency, quotes.fixed_mean_reversion.has_value());
            return side;
        }

        /// The linear map, quote by quote: a row of weights on the factors.
        struct Row
        {
            XvaQuoteRisk *target;
            std::vector<Real> weights;
        };

        /// Hazard rates that follow the curve, at fixed credit spreads.
        struct Followers
        {
            const std::vector<std::size_t> *at;
            SpreadMap map;
        };

        /// The rows of a currency's swap rates and swaption vols, their
        /// labels starting with `prefix`.
        void add_rate_rows(std::vector<Row> &rows, XvaMarketRisks &out, std::size_t P, const RateSide &side,
                           const XvaMarketQuotes &quotes, const std::string &prefix,
                           const std::vector<Followers> &followers)
        {
            const std::size_t Q = quotes.swap_rates.size(), K = side.zero_at.size();
            out.swap_rates.resize(Q);
            for (std::size_t i = 0; i < Q; ++i)
            {
                XvaQuoteRisk &q = out.swap_rates[i];
                q.tenor = quotes.swap_rates[i].first;
                q.level = quotes.swap_rates[i].second;
                q.label = prefix + "swap rate " + years(q.tenor);
                std::vector<Real> w(P, 0.0);
                for (std::size_t k = 0; k < K; ++k)
                {
                    // The zero rate moves, and the calibration follows it.
                    const Real dz = side.dz[k][i];
                    w[side.zero_at[k]] += dz;
                    w[side.a_at] += side.calibration.to_zero_rates[k][0] * dz;
                    w[side.sigma_at] += side.calibration.to_zero_rates[k][1] * dz;
                    for (const Followers &f : followers)
                        for (std::size_t j = 0; j < f.at->size() && j < f.map.dh_dzero.size(); ++j)
                            w[(*f.at)[j]] += f.map.dh_dzero[j][k] * dz;
                }
                out.calibration_to_swap_rates.push_back({w[side.a_at], w[side.sigma_at]});
                rows.push_back({&q, std::move(w)});
            }
            const std::size_t n = quotes.swaption_vols.size();
            out.swaption_vols.resize(n);
            for (std::size_t j = 0; j < n; ++j)
            {
                XvaQuoteRisk &q = out.swaption_vols[j];
                q.expiry = quotes.swaption_vols[j].expiry;
                q.tenor = quotes.swaption_vols[j].tenor;
                q.level = quotes.swaption_vols[j].normal_vol;
                q.label = prefix + "swaption vol " + years(q.expiry) + " into " + years(q.tenor);
                std::vector<Real> w(P, 0.0);
                w[side.a_at] = side.calibration.to_vols[j][0];
                w[side.sigma_at] = side.calibration.to_vols[j][1];
                rows.push_back({&q, std::move(w)});
            }
            out.calibration = side.calibration.to_vols;
        }

        /// Applied batch by batch: the mean over the paths, and the
        /// dispersion of the batches for the error.
        void apply_rows(const std::vector<Row> &rows, const XvaRisks &risks)
        {
            const std::size_t P = risks.factors.size();
            const std::size_t batches = risks.batches;
            for (const Row &row : rows)
                for (std::size_t o = 0; o < kXvaOutputs; ++o)
                {
                    WelfordAccumulator acc;
                    Real sum = 0.0;
                    for (std::size_t b = 0; b < batches; ++b)
                    {
                        const Real *batch = risks.batch_risks.data() + (b * kXvaOutputs + o) * P;
                        Real x = 0.0;
                        for (std::size_t j = 0; j < P; ++j)
                            if (row.weights[j] != 0.0)
                                x += row.weights[j] * batch[j];
                        acc.add(x);
                        sum += x * static_cast<Real>(risks.batch_paths[b]);
                    }
                    row.target->risk[o] = {sum / static_cast<Real>(risks.paths), acc.std_error()};
                }
        }
    } // namespace

    XvaMarketRisks xva_market_risks(const XvaRisks &risks, const HullWhiteCurveModel &model,
                                    const CreditCurve &counterparty, const CreditCurve &own,
                                    const XvaMarketQuotes &quotes)
    {
        const std::size_t P = risks.factors.size();
        const DiscountCurve &curve = model.discount();
        const RateSide side = rate_side(
            risks, model, quotes, {XvaRiskFactor::ZeroRate, XvaRiskFactor::MeanReversion, XvaRiskFactor::Sigma});
        std::vector<std::size_t> hazard_c_at, hazard_i_at;
        for (std::size_t j = 0; j < P; ++j)
            if (risks.factors[j] == XvaRiskFactor::CounterpartyHazard)
                hazard_c_at.push_back(j);
            else if (risks.factors[j] == XvaRiskFactor::OwnHazard)
                hazard_i_at.push_back(j);

        XvaMarketRisks out;
        std::vector<Row> rows;
        // Credit spreads are quotes: at fixed spreads the hazard rates follow
        // the curve.
        std::vector<Followers> followers;
        if (!quotes.counterparty_spread_tenors.empty())
            followers.push_back(
                {&hazard_c_at, spread_map(counterparty, quotes.counterparty_spread_tenors, curve, quotes.recovery)});
        if (!quotes.own_spread_tenors.empty())
            followers.push_back({&hazard_i_at, spread_map(own, quotes.own_spread_tenors, curve, quotes.recovery)});
        add_rate_rows(rows, out, P, side, quotes, "", followers);

        const auto credit_rows = [&](const CreditCurve &credit, const std::vector<Time> &tenors,
                                     const std::vector<std::size_t> &at, std::vector<XvaQuoteRisk> &target,
                                     const char *who)
        {
            if (tenors.empty())
            {
                // No quotes given: the hazard rates as they are.
                target.resize(at.size());
                for (std::size_t j = 0; j < at.size(); ++j)
                {
                    target[j].label = risks.labels[at[j]];
                    target[j].tenor = risks.tenors[at[j]];
                    target[j].level = risks.levels[at[j]];
                    std::vector<Real> w(P, 0.0);
                    w[at[j]] = 1.0;
                    rows.push_back({&target[j], std::move(w)});
                }
                return;
            }
            if (at.size() != tenors.size())
                throw InvalidInput("xVA market risks: the hazard curve needs one period per spread tenor");
            const SpreadMap map = spread_map(credit, tenors, curve, quotes.recovery);
            target.resize(tenors.size());
            for (std::size_t k = 0; k < tenors.size(); ++k)
            {
                target[k].label = std::string(who) + " credit spread " + years(tenors[k]);
                target[k].tenor = tenors[k];
                target[k].level = map.spreads[k];
                std::vector<Real> w(P, 0.0);
                for (std::size_t j = 0; j < tenors.size(); ++j)
                    w[at[j]] = map.dh[j][k];
                rows.push_back({&target[k], std::move(w)});
            }
        };
        credit_rows(counterparty, quotes.counterparty_spread_tenors, hazard_c_at, out.counterparty_spreads,
                    "counterparty");
        credit_rows(own, quotes.own_spread_tenors, hazard_i_at, out.own_spreads, "own");
        out.counterparty_in_spreads = !quotes.counterparty_spread_tenors.empty();

        // Inputs the desk quotes as they are.
        const auto is_direct = [](XvaRiskFactor factor)
        {
            switch (factor)
            {
                case XvaRiskFactor::CounterpartyLgd:
                case XvaRiskFactor::OwnLgd:
                case XvaRiskFactor::BorrowingSpread:
                case XvaRiskFactor::LendingSpread:
                case XvaRiskFactor::InitialMarginSpread:
                case XvaRiskFactor::CostOfCapital:
                case XvaRiskFactor::WrongWayB:
                case XvaRiskFactor::OwnWrongWayB:
                    return true;
                default:
                    return false;
            }
        };
        for (std::size_t j = 0; j < P; ++j)
            if (is_direct(risks.factors[j]))
                out.others.emplace_back();
        std::size_t other = 0;
        for (std::size_t j = 0; j < P; ++j)
            if (is_direct(risks.factors[j]))
            {
                XvaQuoteRisk &q = out.others[other++];
                q.label = risks.labels[j];
                q.level = risks.levels[j];
                std::vector<Real> w(P, 0.0);
                w[j] = 1.0;
                rows.push_back({&q, std::move(w)});
            }

        apply_rows(rows, risks);
        return out;
    }

    XvaMarketRisks xva_foreign_market_risks(const XvaRisks &risks, const CrossCurrencyHullWhiteModel &model,
                                            const XvaMarketQuotes &quotes)
    {
        const HullWhiteCurveModel &foreign = model.foreign();
        const RateSide side = rate_side(risks, foreign, quotes,
                                        {XvaRiskFactor::ForeignZeroRate, XvaRiskFactor::ForeignMeanReversion,
                                         XvaRiskFactor::ForeignSigma});
        // The derivatives of the calibration are taken at its optimum: they
        // mean nothing for a model fitted to something else.
        const HullWhiteCalibration fit =
            calibrate_hull_white(foreign.discount(), foreign.discount(), quotes.swaption_vols,
                                 quotes.fixed_frequency, quotes.float_frequency, quotes.fixed_mean_reversion);
        if (std::abs(fit.mean_reversion - foreign.mean_reversion()) > 1e-6 ||
            std::abs(fit.sigma - foreign.sigma()) > 1e-6 * foreign.sigma())
            throw InvalidInput("xVA market risks: the foreign rate model is not the calibration to these "
                               "swaption volatilities");
        XvaMarketRisks out;
        std::vector<Row> rows;
        add_rate_rows(rows, out, risks.factors.size(), side, quotes, "foreign ", {});
        apply_rows(rows, risks);
        return out;
    }

    void fold_spot_volatility_calibration(XvaRisks &risks, const CrossCurrencyHullWhiteModel &model,
                                          Time expiry, Real market_volatility, std::size_t asset)
    {
        fold_spot_volatility_calibration(risks, model, {{expiry, market_volatility}}, asset);
    }

    void fold_spot_volatility_calibration(XvaRisks &risks, const CrossCurrencyHullWhiteModel &model,
                                          const std::vector<SpotVolatilityQuote> &quotes, std::size_t asset)
    {
        const std::size_t P = risks.factors.size(), M = quotes.size();
        const auto is = [&](std::size_t j, XvaRiskFactor factor)
        {
            // The rate's own inputs belong to every asset.
            const bool of_the_rate = factor == XvaRiskFactor::MeanReversion || factor == XvaRiskFactor::Sigma;
            return risks.factors[j] == factor &&
                   (of_the_rate || (j < risks.assets.size() ? risks.assets[j][0] : 0) == asset);
        };
        const auto at = [&](XvaRiskFactor factor)
        {
            for (std::size_t j = 0; j < P; ++j)
                if (is(j, factor))
                    return j;
            throw InvalidInput("xVA market risks: these are not the risks of a two-factor run");
        };
        // One factor per period, side by side.
        const std::size_t spot_vol = at(XvaRiskFactor::SpotVolatility);
        std::size_t periods = 0;
        while (spot_vol + periods < P && is(spot_vol + periods, XvaRiskFactor::SpotVolatility))
            ++periods;
        const SpotVolatility &fitted = model.spot_volatility();
        if (periods != M || fitted.values().size() != M || (M > 1 && !same_expiries(fitted, quotes)))
            throw InvalidInput("xVA market risks: the spot volatility needs one market volatility per period, "
                               "at its end");

        // σ_S, period by period, as a function of what it was calibrated with.
        struct Inputs
        {
            Real a_d, sigma_d, a_f, sigma_f, rho_df, rho_ds, rho_fs;
            std::vector<SpotVolatilityQuote> vols;
        };
        const Inputs base{model.domestic().mean_reversion(),
                          model.domestic().sigma(),
                          model.foreign().mean_reversion(),
                          model.foreign().sigma(),
                          model.correlations().domestic_foreign,
                          model.correlations().domestic_fx,
                          model.correlations().foreign_fx,
                          quotes};
        const auto spot_volatility = [](const Inputs &x)
        {
            // The curves play no part in a volatility.
            return calibrated_spot_volatility(HullWhiteCurveModel(x.a_d, x.sigma_d, DiscountCurve(0.0)),
                                              HullWhiteCurveModel(x.a_f, x.sigma_f, DiscountCurve(0.0)),
                                              {x.rho_df, x.rho_ds, x.rho_fs}, x.vols)
                .values();
        };
        const std::vector<Real> calibrated = spot_volatility(base);
        for (std::size_t k = 0; k < M; ++k)
            if (std::abs(calibrated[k] - fitted.values()[k]) > 1e-9 * fitted.values()[k])
                throw InvalidInput("xVA market risks: the model's spot volatility is not the calibration to "
                                   "this market volatility");
        // dσ_S of each period, by central differences. A short period
        // magnifies what moves it: the bump is smaller with several.
        const auto slope = [&](auto &&bump, Real h)
        {
            Inputs up = base, down = base;
            bump(up) += h;
            bump(down) -= h;
            const std::vector<Real> high = spot_volatility(up), low = spot_volatility(down);
            std::vector<Real> out(M);
            for (std::size_t k = 0; k < M; ++k)
                out[k] = (high[k] - low[k]) / (2.0 * h);
            return out;
        };
        const auto field = [](Real Inputs::*member)
        { return [member](Inputs &x) -> Real &
          { return x.*member; }; };
        const Real relative = M == 1 ? 1e-3 : 1e-5, absolute = M == 1 ? 1e-5 : 1e-6;
        // (factor, dσ_S / d factor). A rate that stands for a known yield
        // (make_asset_model) does not move: its own inputs are left alone.
        std::vector<std::pair<std::size_t, std::vector<Real>>> chain{
            {at(XvaRiskFactor::MeanReversion), slope(field(&Inputs::a_d), absolute)},
            {at(XvaRiskFactor::Sigma), slope(field(&Inputs::sigma_d), relative * base.sigma_d)},
            {at(XvaRiskFactor::CorrelationDomesticSpot), slope(field(&Inputs::rho_ds), absolute)}};
        if (base.sigma_f > 10.0 * kDeterministicRateVolatility)
        {
            chain.emplace_back(at(XvaRiskFactor::ForeignMeanReversion), slope(field(&Inputs::a_f), absolute));
            chain.emplace_back(at(XvaRiskFactor::ForeignSigma),
                               slope(field(&Inputs::sigma_f), relative * base.sigma_f));
            chain.emplace_back(at(XvaRiskFactor::CorrelationDomesticForeign),
                               slope(field(&Inputs::rho_df), absolute));
            chain.emplace_back(at(XvaRiskFactor::CorrelationForeignSpot), slope(field(&Inputs::rho_fs), absolute));
        }
        // A quote moves its own period and the ones after it.
        std::vector<std::vector<Real>> to_market;
        for (std::size_t m = 0; m < M; ++m)
            to_market.push_back(slope([m](Inputs &x) -> Real &
                                      { return x.vols[m].volatility; },
                                      relative *quotes[m].volatility));

        std::vector<Real> to_spot_vol(M);
        for (std::size_t b = 0; b < risks.batches; ++b)
            for (std::size_t o = 0; o < kXvaOutputs; ++o)
            {
                Real *row = risks.batch_risks.data() + (b * kXvaOutputs + o) * P;
                std::copy_n(row + spot_vol, M, to_spot_vol.begin());
                for (const auto &[factor, derivative] : chain)
                    for (std::size_t k = 0; k < M; ++k)
                        row[factor] += to_spot_vol[k] * derivative[k];
                for (std::size_t m = 0; m < M; ++m)
                {
                    row[spot_vol + m] = to_spot_vol[m] * to_market[m][m];
                    for (std::size_t k = m + 1; k < M; ++k)
                        row[spot_vol + m] += to_spot_vol[k] * to_market[m][k];
                }
            }
        // The means and the errors, again, from the batches.
        for (std::size_t o = 0; o < kXvaOutputs; ++o)
            for (std::size_t j = 0; j < P; ++j)
            {
                WelfordAccumulator acc;
                Real sum = 0.0;
                for (std::size_t b = 0; b < risks.batches; ++b)
                {
                    const Real x = risks.batch_risks[(b * kXvaOutputs + o) * P + j];
                    acc.add(x);
                    sum += x * static_cast<Real>(risks.batch_paths[b]);
                }
                risks.risks[o * P + j] = sum / static_cast<Real>(risks.paths);
                risks.errors[o * P + j] = acc.std_error();
            }
        for (std::size_t m = 0; m < M; ++m)
        {
            risks.labels[spot_vol + m] = kMarketVolatilityLabel;
            risks.levels[spot_vol + m] = quotes[m].volatility;
        }
    }

    XvaQuoteRisk factor_risk(const XvaRisks &risks, std::size_t factor)
    {
        if (factor >= risks.factors.size())
            throw InvalidInput("xVA market risks: no such factor");
        XvaQuoteRisk q;
        q.label = risks.labels[factor];
        q.tenor = risks.tenors[factor];
        q.level = risks.levels[factor];
        for (std::size_t o = 0; o < kXvaOutputs; ++o)
            q.risk[o] = risks.risk(static_cast<XvaOutput>(o), factor);
        return q;
    }

    namespace
    {
        /// The regulatory CVA's risks to quotes at any tenors, spread over the
        /// five prescribed ones.
        std::array<Real, 5> over_tenors(const std::vector<XvaQuoteRisk> &quotes, const std::array<Time, 5> &to)
        {
            std::vector<Time> tenors;
            std::vector<Real> values;
            for (const XvaQuoteRisk &q : quotes)
            {
                tenors.push_back(q.tenor);
                values.push_back(q.risk[kRegulatoryCva].value);
            }
            return sa_cva::to_tenors(to, tenors.data(), values.data(), tenors.size());
        }

        /// All volatilities up by the same relative amount: Σ vol dCVA/dvol.
        Real relative_vega(const std::vector<XvaQuoteRisk> &vols)
        {
            Real vega = 0.0;
            for (const XvaQuoteRisk &q : vols)
                vega += q.level * q.risk[kRegulatoryCva].value;
            return vega;
        }

        /// The regulatory CVA's change for a relative shift of each spot, and
        /// of all its market volatilities at once (MAR50.62, 50.73), in the
        /// order of the run: (delta, vega).
        std::vector<std::pair<Real, Real>> relative_spot_risks(const XvaRisks &risks)
        {
            std::vector<std::pair<Real, Real>> out;
            for (std::size_t j = 0; j < risks.factors.size(); ++j)
            {
                const bool spot = risks.factors[j] == XvaRiskFactor::Spot;
                if (!spot && risks.factors[j] != XvaRiskFactor::SpotVolatility)
                    continue;
                if (!spot && risks.labels[j] != kMarketVolatilityLabel)
                    throw InvalidInput("SA-CVA: the risk to the spot's volatility must be to its market "
                                       "volatility; call fold_spot_volatility_calibration() first");
                const std::size_t asset = risks.assets.at(j)[0];
                if (asset >= out.size())
                    out.resize(asset + 1);
                (spot ? out[asset].first : out[asset].second) +=
                    risks.levels[j] * risks.risk(XvaOutput::CvaUnilateral, j).value;
            }
            if (out.empty())
                throw InvalidInput("SA-CVA: these are not the risks of a run with a second factor");
            return out;
        }
    } // namespace

    sa_cva::Sensitivities sa_cva_sensitivities(const XvaMarketRisks &risks, ba_cva::Sector sector,
                                               ba_cva::CreditQuality quality)
    {
        if (!risks.counterparty_in_spreads)
            throw InvalidInput("SA-CVA: the counterparty's risks must be to its credit spreads; give "
                               "the spread tenors to xva_market_risks()");
        sa_cva::Sensitivities s;
        s.sector = sector;
        s.quality = quality;
        s.interest_rate_delta = over_tenors(risks.swap_rates, sa_cva::interest_rate_tenors);
        s.credit_spread_delta = over_tenors(risks.counterparty_spreads, sa_cva::credit_spread_tenors);
        s.interest_rate_vega = relative_vega(risks.swaption_vols);
        return s;
    }

    sa_cva::InterestRateSensitivity sa_cva_foreign_rate_sensitivity(const XvaMarketRisks &foreign,
                                                                    std::string currency)
    {
        return {std::move(currency), over_tenors(foreign.swap_rates, sa_cva::interest_rate_tenors),
                relative_vega(foreign.swaption_vols)};
    }

    sa_cva::FxSensitivity sa_cva_fx_sensitivity(const XvaRisks &risks, std::string currency)
    {
        const auto spots = relative_spot_risks(risks);
        if (spots.size() != 1 && !risks.currency_and_shares)
            throw InvalidInput("SA-CVA: a run with several assets has no exchange rate");
        sa_cva::FxSensitivity fx;
        fx.currency = std::move(currency);
        fx.delta = spots.front().first;
        fx.vega = spots.front().second;
        return fx;
    }

    std::vector<sa_cva::EquitySensitivity> sa_cva_equity_sensitivities(const XvaRisks &risks,
                                                                       const std::vector<int> &buckets)
    {
        auto spots = relative_spot_risks(risks);
        if (risks.currency_and_shares)
            spots.erase(spots.begin()); // the exchange rate
        if (buckets.size() != spots.size())
            throw InvalidInput("SA-CVA: give one equity bucket per asset");
        std::vector<sa_cva::EquitySensitivity> out(spots.size());
        for (std::size_t k = 0; k < spots.size(); ++k)
        {
            out[k].bucket = buckets[k];
            out[k].delta = spots[k].first;
            out[k].vega = spots[k].second;
        }
        return out;
    }

} // namespace quantModeling
