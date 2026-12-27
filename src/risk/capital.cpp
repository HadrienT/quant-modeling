#include "quantModeling/risk/capital.hpp"

#include "quantModeling/risk/regulatory/irb.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-10;

        /// How long the trade's underlying still runs.
        Time remaining(const sa_ccr::Trade &trade)
        {
            return std::max(trade.maturity, trade.end);
        }

        struct DateCharges
        {
            Real add_on_unmargined = 0.0;
            Real add_on_margined = 0.0;
            /// Capital per unit of EAD.
            Real default_rate = 0.0;
            Real cva_rate = 0.0;
        };

        /// The add-ons of the trades left on one path (or on all of them).
        void add_add_ons(DateCharges &c, const CapitalInputs &in,
                         const std::vector<sa_ccr::Trade> &live)
        {
            c.add_on_unmargined = 0.0;
            c.add_on_margined = 0.0;
            if (live.empty())
                return;
            c.add_on_unmargined = sa_ccr::add_ons(live).aggregate();
            if (in.margin)
                c.add_on_margined = sa_ccr::add_ons(live, in.margin).aggregate();
        }

        DateCharges charges(const CapitalInputs &in, Time t)
        {
            std::vector<sa_ccr::Trade> live;
            for (const sa_ccr::Trade &trade : in.trades)
                if (const auto aged = aged_trade(trade, t))
                    live.push_back(*aged);
            DateCharges c;
            if (live.empty())
                return c;
            add_add_ons(c, in, live);
            const Time m = effective_maturity(in.trades, t);
            c.default_rate = irb::capital_requirement(std::max(in.pd, irb_pd_floor), in.lgd,
                                                      std::min(m, 5.0), in.large_financial);
            // One counterparty, one netting set: the reduced BA-CVA is linear
            // in the EAD.
            ba_cva::Counterparty counterparty;
            counterparty.sector = in.sector;
            counterparty.quality = in.quality;
            counterparty.netting_sets.push_back({1.0, m, false});
            c.cva_rate = ba_cva::capital_reduced({counterparty});
            return c;
        }

        void validate(const CapitalInputs &in)
        {
            if (!(in.pd >= 0.0 && in.pd < 1.0) || !(in.lgd >= 0.0 && in.lgd <= 1.0))
                throw InvalidInput("capital projection: need 0 <= PD < 1 and 0 <= LGD <= 1");
        }

        /// EAD on one path: the margin held lowers V - C and counts as NICA.
        Real path_ead(const CapitalInputs &in, Real value_minus_collateral, Real margin_held, const DateCharges &c)
        {
            if (!in.margin)
                return sa_ccr::exposure_at_default(value_minus_collateral - margin_held, c.add_on_unmargined);
            sa_ccr::MarginAgreement agreement = *in.margin;
            agreement.nica += margin_held;
            return sa_ccr::exposure_at_default(value_minus_collateral - margin_held, c.add_on_unmargined, agreement,
                                               c.add_on_margined);
        }

        CapitalProfile empty_profile(const std::vector<Time> &times)
        {
            const std::size_t n = times.size();
            CapitalProfile out;
            out.times = times;
            out.expected_ead.assign(n, 0.0);
            out.expected_ead_error.assign(n, 0.0);
            out.discounted_default_capital.assign(n, 0.0);
            out.discounted_cva_capital.assign(n, 0.0);
            out.discounted_capital.assign(n, 0.0);
            return out;
        }
    } // namespace

    InternalModelExposure internal_model_exposure(const std::vector<Time> &times,
                                                  const std::vector<Real> &ee,
                                                  const std::vector<Real> &discount, Time from,
                                                  Real current_exposure)
    {
        if (times.size() != ee.size() || times.size() != discount.size())
            throw InvalidInput("internal model exposure: times, exposures and discount factors "
                               "must have one value per date");
        if (!(from >= 0.0) || !(current_exposure >= 0.0))
            throw InvalidInput("internal model exposure: the date and the current exposure must "
                               "be >= 0");
        InternalModelExposure out;
        const std::size_t n = times.size();
        std::size_t first = 0;
        while (first < n && times[first] <= from + kTimeEps)
            ++first;
        if (first == n)
            return out;
        // The discount factor at `from`: that of the grid date it is, or 1
        // today.
        Real df_from = 1.0;
        if (first > 0 && std::abs(times[first - 1] - from) <= kTimeEps)
            df_from = discount[first - 1];
        else if (from > kTimeEps)
            throw InvalidInput("internal model exposure: `from` must be today or a date of the "
                               "profile");

        const Time horizon = std::min(1.0, times[n - 1] - from);
        Real effective = current_exposure;
        Real area = 0.0, first_year = 0.0, beyond = 0.0;
        Time previous = from;
        for (std::size_t k = first; k < n; ++k)
        {
            if (!(ee[k] >= 0.0))
                throw InvalidInput("internal model exposure: an expected exposure must be >= 0");
            const Real df = discount[k] / df_from;
            const Time upper = std::min(times[k], from + horizon);
            if (upper > previous)
            {
                // Within the first year: the running maximum. The step that
                // straddles the year is cut at it.
                effective = std::max(effective, ee[k]);
                area += effective * (upper - previous);
                first_year += effective * (upper - previous) * df;
            }
            if (times[k] > from + horizon + kTimeEps)
                beyond += ee[k] * (times[k] - std::max(previous, from + horizon)) * df;
            previous = times[k];
        }
        out.effective_epe = area / horizon;
        // No exposure in the first year: nothing to weigh a maturity with,
        // and no capital either way.
        out.effective_maturity = first_year > 0.0 ? std::max((first_year + beyond) / first_year, 1.0) : 1.0;
        return out;
    }

    std::optional<sa_ccr::Trade> aged_trade(const sa_ccr::Trade &trade, Time t)
    {
        if (!(t >= 0.0))
            throw InvalidInput("capital projection: the date must be >= 0");
        if (trade.maturity - t <= kTimeEps)
            return std::nullopt;
        sa_ccr::Trade aged = trade;
        aged.maturity = trade.maturity - t;
        aged.start = std::max(trade.start - t, 0.0);
        aged.end = std::max(trade.end - t, 0.0);
        if (aged.option)
        {
            aged.option->exercise = trade.option->exercise - t;
            if (aged.option->exercise <= kTimeEps)
            {
                // Past its last exercise date: the underlying, held in the
                // direction the option gave (a bought call or a sold put
                // rises with the risk factor).
                const bool call = trade.option->type == sa_ccr::OptionType::Call;
                const bool bought = trade.option->side == sa_ccr::OptionSide::Bought;
                aged.long_primary_risk_factor = call == bought;
                aged.option.reset();
            }
        }
        return aged;
    }

    std::optional<sa_ccr::Trade> aged_trade(const sa_ccr::Trade &trade, Time t,
                                            const OptionPathState &state)
    {
        if (!trade.option)
            return aged_trade(trade, t);
        if (!(t >= 0.0))
            throw InvalidInput("capital projection: the date must be >= 0");
        if (state.settled || trade.maturity - t <= kTimeEps)
            return std::nullopt;
        const sa_ccr::OptionTerms &o = *trade.option;
        const bool call = o.type == sa_ccr::OptionType::Call;
        const bool bought = o.side == sa_ccr::OptionSide::Bought;
        if (o.exercise - t <= kTimeEps)
        {
            // Past its last exercise date: exercised where it ended in the
            // money, gone where it did not.
            if (state.exercise_by_moneyness)
            {
                const Real p = state.underlying_at_exercise;
                const bool in_the_money = call ? p > o.strike : p < o.strike;
                if (!in_the_money)
                    return std::nullopt;
            }
            return aged_trade(trade, t);
        }
        std::optional<sa_ccr::Trade> aged = aged_trade(trade, t);
        if (!(state.underlying + o.shift > 0.0))
        {
            // ln((P + λ)/(K + λ)) -> -∞: Φ(d) -> 0 and Φ(-d) -> 1 (CRE52.40).
            if (call)
                return std::nullopt;
            aged->option.reset();
            aged->long_primary_risk_factor = !bought; // a bought put: delta -1
            return aged;
        }
        aged->option->underlying_price = state.underlying;
        return aged;
    }

    Time effective_maturity(const std::vector<sa_ccr::Trade> &trades, Time t)
    {
        Real weighted = 0.0, notional = 0.0;
        for (const sa_ccr::Trade &trade : trades)
        {
            const Time left = remaining(trade) - t;
            if (trade.maturity - t <= kTimeEps || left <= kTimeEps)
                continue;
            weighted += trade.notional * left;
            notional += trade.notional;
        }
        return notional > 0.0 ? std::max(weighted / notional, 1.0) : 0.0;
    }

    CapitalProfile projected_capital(const ExposurePaths &cube, const CapitalInputs &in,
                                     const InitialMargin *margin_received)
    {
        if (cube.trades() != 1 || cube.paths == 0 || cube.dates() == 0)
            throw InvalidInput("capital projection: needs the cube of one netting set (one trade)");
        if (cube.measure != ExposureMeasure::RiskNeutral)
            throw InvalidInput("capital projection: KVA is a price and needs a risk-neutral "
                               "simulation");
        validate(in);
        const std::size_t n = cube.dates(), N = cube.paths;
        if (margin_received != nullptr &&
            (margin_received->paths != N || margin_received->times != cube.times))
            throw InvalidInput("capital projection: the initial margin is not that of this cube");

        if (in.method == ExposureMethod::InternalModel)
        {
            // The expected exposure net of all the collateral, date by date:
            // the model's own EE, margining included (CRE53.22).
            std::vector<Real> ee(n, 0.0);
            for (std::size_t p = 0; p < N; ++p)
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Real held =
                        margin_received != nullptr ? margin_received->margin[p * n + i] : 0.0;
                    ee[i] += cube.discount_weight[p * n + i] *
                             std::max(cube.trade_values[0][p * n + i] - held, 0.0);
                }
            for (std::size_t i = 0; i < n; ++i)
                ee[i] /= static_cast<Real>(N) * cube.discount[i];

            // The same expected exposure on each batch of paths, for the
            // error of the EAD profile (a function of the whole profile).
            const std::size_t B = error_batches(N);
            std::vector<std::vector<Real>> batch_ee(B, std::vector<Real>(n, 0.0));
            if (B > 0)
            {
                const std::size_t size = N / B;
                for (std::size_t p = 0; p < N; ++p)
                {
                    std::vector<Real> &into = batch_ee[std::min(p / size, B - 1)];
                    for (std::size_t i = 0; i < n; ++i)
                    {
                        const Real held =
                            margin_received != nullptr ? margin_received->margin[p * n + i] : 0.0;
                        into[i] += cube.discount_weight[p * n + i] *
                                   std::max(cube.trade_values[0][p * n + i] - held, 0.0);
                    }
                }
                for (std::size_t b = 0; b < B; ++b)
                {
                    const std::size_t count = b + 1 < B ? size : N - b * size;
                    for (std::size_t i = 0; i < n; ++i)
                        batch_ee[b][i] /= static_cast<Real>(count) * cube.discount[i];
                }
            }

            return internal_model_capital(cube.times, cube.discount, ee, batch_ee,
                                          std::max(cube.trade_values_today[0] -
                                                       (margin_received != nullptr ? margin_received->today : 0.0),
                                                   0.0),
                                          in);
        }

        CapitalProfile out = empty_profile(cube.times);
        sa_ccr_capital_today(out, in, cube.trade_values_today[0],
                             margin_received != nullptr ? margin_received->today : 0.0);

        // The options whose add-on moves with the path's underlying (B5),
        // and for each the last grid date on or before its last exercise
        // date (n + 1 for none: today's price).
        const bool per_path = std::any_of(in.option_underlying.begin(), in.option_underlying.end(),
                                          [](const auto &u)
                                          { return u.has_value(); });
        std::vector<std::size_t> exercise_index(in.trades.size(), n + 1);
        if (per_path)
        {
            if (in.option_underlying.size() != in.trades.size())
                throw InvalidInput("capital projection: option_underlying needs one entry per trade");
            for (std::size_t k = 0; k < in.trades.size(); ++k)
            {
                const auto &u = in.option_underlying[k];
                if (!u)
                    continue;
                if (!in.trades[k].option)
                    throw InvalidInput("capital projection: an underlying path is given for a "
                                       "trade that is not an option");
                if (u->values.size() != N * n)
                    throw InvalidInput("capital projection: the underlying path of an option "
                                       "must have one value per path and date of the cube");
                if (!u->exercised_at.empty() && u->exercised_at.size() != N)
                    throw InvalidInput("capital projection: the exercise dates of an option must "
                                       "have one value per path of the cube");
                for (std::size_t i = 0; i < n; ++i)
                    if (cube.times[i] <= in.trades[k].option->exercise + kTimeEps)
                        exercise_index[k] = i;
            }
        }

        std::vector<sa_ccr::Trade> live;
        for (std::size_t i = 0; i < n; ++i)
        {
            const Time t = cube.times[i];
            DateCharges c = charges(in, t);
            Real sum = 0.0, sum2 = 0.0;
            for (std::size_t p = 0; p < N; ++p)
            {
                if (per_path)
                {
                    live.clear();
                    for (std::size_t k = 0; k < in.trades.size(); ++k)
                    {
                        const sa_ccr::Trade &trade = in.trades[k];
                        const auto &u = in.option_underlying[k];
                        std::optional<sa_ccr::Trade> aged;
                        if (!u)
                            aged = aged_trade(trade, t);
                        else
                        {
                            OptionPathState state;
                            state.underlying = u->values[p * n + i];
                            state.underlying_at_exercise = exercise_index[k] < n
                                                               ? u->values[p * n + exercise_index[k]]
                                                               : trade.option->underlying_price;
                            state.exercise_by_moneyness = u->exercise_by_moneyness;
                            state.settled = !u->exercised_at.empty() && u->exercised_at[p] <= t + kTimeEps;
                            aged = aged_trade(trade, t, state);
                        }
                        if (aged)
                            live.push_back(std::move(*aged));
                    }
                    add_add_ons(c, in, live);
                }
                const Real held = margin_received != nullptr ? margin_received->margin[p * n + i] : 0.0;
                const Real discounted =
                    cube.discount_weight[p * n + i] * path_ead(in, cube.trade_values[0][p * n + i], held, c);
                sum += discounted;
                sum2 += discounted * discounted;
            }
            const Real count = static_cast<Real>(N);
            const Real discounted_ead = sum / count;
            out.expected_ead[i] = discounted_ead / cube.discount[i];
            if (N > 1)
                out.expected_ead_error[i] =
                    std::sqrt(std::max(sum2 / count - discounted_ead * discounted_ead, 0.0) / (count - 1.0)) /
                    cube.discount[i];
            out.discounted_default_capital[i] = c.default_rate * discounted_ead;
            out.discounted_cva_capital[i] = c.cva_rate * discounted_ead;
            out.discounted_capital[i] =
                out.discounted_default_capital[i] + out.discounted_cva_capital[i];
        }
        return out;
    }

    CapitalProfile internal_model_capital(const std::vector<Time> &times, const std::vector<Real> &discount,
                                          const std::vector<Real> &ee,
                                          const std::vector<std::vector<Real>> &batch_ee, Real exposure_today,
                                          const CapitalInputs &in)
    {
        validate(in);
        // Capital per unit of EAD for an effective maturity: the default
        // charge caps it at five years, BA-CVA does not, and an internal
        // model's EAD is not discounted again (MAR50.15).
        const auto rates = [&in](Time m)
        {
            ba_cva::Counterparty counterparty;
            counterparty.sector = in.sector;
            counterparty.quality = in.quality;
            counterparty.netting_sets.push_back({1.0, m, true});
            return std::pair<Real, Real>{irb::capital_requirement(std::max(in.pd, irb_pd_floor), in.lgd,
                                                                  std::min(m, 5.0), in.large_financial),
                                         ba_cva::capital_reduced({counterparty})};
        };
        CapitalProfile out = empty_profile(times);
        const InternalModelExposure today = internal_model_exposure(times, ee, discount, 0.0, exposure_today);
        const auto [default_today, cva_today] = rates(today.effective_maturity);
        out.ead_today = today.ead();
        out.default_capital_today = default_today * out.ead_today;
        out.cva_capital_today = cva_today * out.ead_today;
        const std::size_t B = batch_ee.size();
        for (std::size_t i = 0; i < times.size(); ++i)
        {
            const InternalModelExposure at = internal_model_exposure(times, ee, discount, times[i], ee[i]);
            const auto [default_rate, cva_rate] = rates(at.effective_maturity);
            out.expected_ead[i] = at.ead();
            out.discounted_default_capital[i] = default_rate * at.ead() * discount[i];
            out.discounted_cva_capital[i] = cva_rate * at.ead() * discount[i];
            out.discounted_capital[i] = out.discounted_default_capital[i] + out.discounted_cva_capital[i];
            if (B > 0)
            {
                std::vector<Real> batches(B);
                for (std::size_t b = 0; b < B; ++b)
                    batches[b] =
                        internal_model_exposure(times, batch_ee[b], discount, times[i], batch_ee[b][i]).ead();
                out.expected_ead_error[i] = batch_error(batches);
            }
        }
        return out;
    }

    void sa_ccr_capital_today(CapitalProfile &out, const CapitalInputs &in, Real value_minus_collateral,
                              Real margin_held)
    {
        const DateCharges today = charges(in, 0.0);
        out.ead_today = path_ead(in, value_minus_collateral, margin_held, today);
        out.default_capital_today = today.default_rate * out.ead_today;
        out.cva_capital_today = today.cva_rate * out.ead_today;
    }

    CapitalPathTable sa_ccr_path_table(const CapitalInputs &in, const std::vector<Time> &times,
                                       const std::vector<int> &on_path, std::vector<int> &exercise_date)
    {
        validate(in);
        const std::size_t K = in.trades.size();
        if (on_path.size() != K)
            throw InvalidInput("capital projection: one entry per trade says whether the path gives its underlying");
        exercise_date.assign(K, -1);
        // The hedging sets of the interest rate trades (CRE52.57).
        std::map<std::pair<sa_ccr::HedgingSetKind, std::string>, int> sets;
        for (std::size_t k = 0; k < K; ++k)
        {
            const sa_ccr::Trade &trade = in.trades[k];
            const bool rates = trade.subclass == sa_ccr::SubClass::InterestRate;
            if (on_path[k] >= 0)
            {
                if (!trade.option)
                    throw InvalidInput("capital projection: an underlying path is given for a trade that is not "
                                       "an option");
                if (!rates)
                    throw InvalidInput("capital projection: on a path table the options read on the path are "
                                       "interest rate ones");
                for (std::size_t i = 0; i < times.size(); ++i)
                    if (times[i] <= trade.option->exercise + kTimeEps)
                        exercise_date[k] = static_cast<int>(i);
            }
            if (rates)
                sets.try_emplace({trade.kind, trade.hedging_set}, 0);
        }
        CapitalPathTable out;
        for (auto &[key, index] : sets)
        {
            index = static_cast<int>(out.set_factor.size());
            out.set_factor.push_back(sa_ccr::factor_scaling(key.first) *
                                     sa_ccr::supervisory_parameters(sa_ccr::SubClass::InterestRate).factor);
        }
        const std::size_t H = sets.size();
        out.rate_unmargined.assign(times.size() * H * 3, 0.0);
        out.rate_margined.assign(times.size() * H * 3, 0.0);
        out.margined = in.margin.has_value();
        if (in.margin)
            out.largest_uncalled = in.margin->threshold + in.margin->minimum_transfer_amount - in.margin->nica;
        const Real margined_factor =
            in.margin ? sa_ccr::maturity_factor_margined(in.margin->margin_period_of_risk) : 0.0;

        out.option_first.push_back(0);
        for (std::size_t i = 0; i < times.size(); ++i)
        {
            const Time t = times[i];
            const DateCharges c = charges(in, t); // checks the trades too
            out.default_rate.push_back(c.default_rate);
            out.cva_rate.push_back(c.cva_rate);
            const std::size_t first = out.options.size();
            std::vector<sa_ccr::Trade> other; // outside the rate class
            std::vector<sa_ccr::Trade> fixed; // every trade the path does not move
            for (std::size_t k = 0; k < K; ++k)
            {
                const sa_ccr::Trade &trade = in.trades[k];
                std::optional<sa_ccr::Trade> aged = aged_trade(trade, t);
                if (!aged)
                    continue;
                if (on_path[k] >= 0 && (aged->option || exercise_date[k] >= 0))
                {
                    const Real d = sa_ccr::adjusted_notional(*aged);
                    CapitalPathOption o{};
                    o.option = on_path[k];
                    o.set = sets.at({trade.kind, trade.hedging_set});
                    o.bucket = static_cast<int>(sa_ccr::rate_maturity_bucket(aged->end));
                    o.call = trade.option->type == sa_ccr::OptionType::Call ? 1 : 0;
                    o.shift = trade.option->shift;
                    o.strike = trade.option->strike;
                    o.sigma = sa_ccr::supervisory_parameters(trade.subclass).option_volatility;
                    Real sign = 0.0;
                    if (aged->option)
                    {
                        o.mode = CapitalPathOption::Live;
                        o.exercise = aged->option->exercise;
                        sign = trade.option->side == sa_ccr::OptionSide::Bought ? 1.0 : -1.0;
                    }
                    else
                    {
                        o.mode = CapitalPathOption::Exercised;
                        sign = aged->long_primary_risk_factor ? 1.0 : -1.0;
                    }
                    o.unmargined = sign * d * sa_ccr::maturity_factor_unmargined(aged->maturity);
                    o.margined = sign * d * margined_factor;
                    out.options.push_back(o);
                    continue;
                }
                if (on_path[k] >= 0)
                {
                    // Expired before the first date: today's price decided.
                    OptionPathState state;
                    state.underlying_at_exercise = trade.option->underlying_price;
                    aged = aged_trade(trade, t, state);
                    if (!aged)
                        continue;
                }
                fixed.push_back(*aged);
                if (trade.subclass != sa_ccr::SubClass::InterestRate)
                    other.push_back(*aged);
                else
                {
                    const std::size_t at =
                        (i * H + static_cast<std::size_t>(sets.at({trade.kind, trade.hedging_set}))) * 3 +
                        sa_ccr::rate_maturity_bucket(aged->end);
                    const Real d = sa_ccr::supervisory_delta(*aged) * sa_ccr::adjusted_notional(*aged);
                    out.rate_unmargined[at] += d * sa_ccr::maturity_factor_unmargined(aged->maturity);
                    out.rate_margined[at] += d * margined_factor;
                }
            }
            DateCharges constant;
            add_add_ons(constant, in, out.options.size() > first ? other : fixed);
            out.add_on_unmargined.push_back(constant.add_on_unmargined);
            out.add_on_margined.push_back(constant.add_on_margined);
            out.option_first.push_back(static_cast<int>(out.options.size()));
        }
        return out;
    }

} // namespace quantModeling
