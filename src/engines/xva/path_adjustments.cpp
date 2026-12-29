#include "path_adjustments.hpp"

#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/initial_margin.hpp"
#include "quantModeling/risk/initial_margin_fit.hpp"
#include "quantModeling/risk/wrong_way_risk.hpp"
#include "quantModeling/utils/bucketed_regression.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace quantModeling::xva_adjoint
{
    namespace
    {
        /// The sums over the paths are taken by ranges of paths, in this many
        /// whatever the number of threads: the same bits either way.
        constexpr std::size_t kRanges = 32;
        constexpr std::size_t kTerms = static_cast<std::size_t>(kMarginFitTerms);

        /// run(range, first, last) over the ranges of [0, paths).
        template <class Run>
        void over_ranges(std::size_t paths, ThreadPool *pool, const Run &run)
        {
            run_in_chunks(pool, kRanges, 1,
                          [&](std::size_t begin, std::size_t end)
                          {
                              for (std::size_t c = begin; c < end; ++c)
                                  run(c, c * paths / kRanges, (c + 1) * paths / kRanges);
                          });
        }

        /// The sum of the ranges' arrays, in their order.
        std::vector<Real> total(const std::vector<std::vector<Real>> &ranges)
        {
            std::vector<Real> out(ranges.front().size(), 0.0);
            for (const std::vector<Real> &range : ranges)
                for (std::size_t j = 0; j < out.size(); ++j)
                    out[j] += range[j];
            return out;
        }

        AdjustmentSetup<Number> constants(const AdjustmentSetup<Real> &s)
        {
            const auto each = [](const std::vector<Real> &from)
            {
                std::vector<Number> to;
                for (const Real x : from)
                    to.emplace_back(x);
                return to;
            };
            AdjustmentSetup<Number> n;
            n.lgd_c = s.lgd_c;
            n.lgd_i = s.lgd_i;
            n.spread_b = s.spread_b;
            n.spread_l = s.spread_l;
            n.margin_spread = s.margin_spread;
            n.cost_of_capital = s.cost_of_capital;
            n.counterparty_b = s.counterparty_b;
            n.own_b = s.own_b;
            n.survival_c = each(s.survival_c);
            n.survival_i = each(s.survival_i);
            n.weights = {each(s.weights.cva), each(s.weights.dva), each(s.weights.unilateral), each(s.weights.alive)};
            n.value_today = s.value_today;
            n.spot_ratio = s.spot_ratio;
            n.capital_cost = s.capital_cost;
            return n;
        }

        void assign(const std::vector<Real> &from, std::vector<Number> &to)
        {
            to.clear();
            for (const Real x : from)
                to.emplace_back(x);
        }

        /// What solve_adjustments() keeps of the paths.
        struct Paths
        {
            ExposurePaths cube; ///< the netting set as one trade
            std::vector<Real> exposure;
        };

        /// A party whose hazard follows the value, once a(t) is solved.
        struct Party
        {
            std::vector<Real> a;
            std::vector<Real> survival; ///< [path × dates + date]
            /// [i × dates + j], j >= i: -d Σ_p g_j / d a_i.
            std::vector<Real> moves;
            Real b = 0.0;

            /// λ_i Δt_i of a path.
            Real hazard(std::size_t p, std::size_t i, std::size_t n) const
            {
                const Real q = survival[p * n + i];
                return q > 0.0 ? std::log(i == 0 ? 1.0 : survival[p * n + i - 1]) - std::log(q) : 0.0;
            }

            /// The multipliers y of -Σ_i y_i g_i from R_i = -d Σ_p f_p / d a_i:
            /// the later dates first, since a_i moves every g_j after it.
            std::vector<Real> multipliers(const Real *R, std::size_t n) const
            {
                std::vector<Real> y(n, 0.0);
                for (std::size_t i = n; i-- > 0;)
                {
                    Real left = R[i];
                    for (std::size_t j = i + 1; j < n; ++j)
                        left -= y[j] * moves[i * n + j];
                    // No default in the period: a_i moves nothing.
                    y[i] = moves[i * n + i] > 0.0 ? left / moves[i * n + i] : 0.0;
                }
                for (Real &v : y)
                    v = -v;
                return y;
            }
        };

        Party solve_party(const ExposurePaths &cube, const CreditCurve &curve, Real b, ThreadPool *pool)
        {
            PathwiseSurvival solved = wrong_way_survival(cube, {}, curve, b);
            Party out;
            out.a = std::move(solved.a);
            out.survival = std::move(solved.survival);
            out.b = b;
            const std::size_t n = cube.dates();
            std::vector<std::vector<Real>> ranges(kRanges);
            over_ranges(cube.paths, pool,
                        [&](std::size_t c, std::size_t first, std::size_t last)
                        {
                            std::vector<Real> &sum = ranges[c];
                            sum.assign(n * n, 0.0);
                            std::vector<Real> g(n), h(n);
                            for (std::size_t p = first; p < last; ++p)
                            {
                                for (std::size_t i = 0; i < n; ++i)
                                {
                                    const Real before = i == 0 ? 1.0 : out.survival[p * n + i - 1];
                                    g[i] = cube.discount_weight[p * n + i] *
                                           (out.survival[p * n + i] - period_survival(curve, cube.times, i) * before);
                                    h[i] = out.hazard(p, i, n);
                                }
                                for (std::size_t i = 0; i < n; ++i)
                                {
                                    sum[i * n + i] += cube.discount_weight[p * n + i] * out.survival[p * n + i] * h[i];
                                    for (std::size_t j = i + 1; j < n; ++j)
                                        sum[i * n + j] += g[j] * h[i];
                                }
                            }
                        });
            out.moves = total(ranges);
            return out;
        }

        /// The sums of one range of paths that the margin's multipliers are
        /// solved from.
        struct MarginLayout
        {
            std::size_t dates, buckets;
            /// Per output, ω its slope in the unscaled margin |μ| + q σ:
            /// Σ ω sign(μ) φ and Σ ω q φ ∂σ/∂σ² by term of the table, Σ ω q
            /// ∂σ/∂a by date, and that of today.
            std::size_t terms;
            std::size_t per_output() const { return 2 * terms + dates + 1; }
        };

        void check(const XvaRiskInputs &in)
        {
            const auto refuse = [](const char *why)
            { throw InvalidInput(std::string("xVA risks: ") + why); };
            if (in.initial_margin && !in.csa)
                refuse("initial margin needs a margin agreement (CSA)");
            if (in.initial_margin)
            {
                const DimSettings &margin = *in.initial_margin;
                // The edges of several buckets are order statistics of the
                // paths' values: they move with the inputs, and each one is a
                // jump of the margin that the adjoint does not see.
                if (resolved(margin.regression).buckets != 1)
                    refuse("the initial margin of a regression in several buckets is not differentiated; use one "
                           "bucket");
                const auto amount = [](Real x)
                { return std::isfinite(x) && x >= 0.0; };
                if (margin.im_today && !amount(*margin.im_today))
                    refuse("today's initial margin must be finite and >= 0");
                if (margin.im_today_posted &&
                    !(amount(*margin.im_today_posted) && margin.im_today && *margin.im_today > 0.0))
                    refuse("today's posted initial margin must be finite and >= 0, and needs a positive margin "
                           "received today");
            }
            if (!std::isfinite(in.initial_margin_spread))
                refuse("the initial margin spread must be finite");
            if (!(in.margin_smoothing >= 0.0) || !std::isfinite(in.margin_smoothing))
                refuse("the margin smoothing must be >= 0");
            if (!(in.cost_of_capital >= 0.0) || !std::isfinite(in.cost_of_capital))
                refuse("the cost of capital must be >= 0");
            if (!std::isfinite(in.wrong_way_b) || !std::isfinite(in.own_wrong_way_b))
                refuse("the wrong-way parameters must be finite");
            if (in.own_wrong_way_b != 0.0 && !in.wrong_way_everywhere)
                refuse("the bank's own wrong-way risk is read by every adjustment: it needs wrong_way_everywhere");
            if (!in.capital)
                return;
            if (in.capital->future_exposure != FutureExposure::ExpectedProfile)
                refuse("the sensitivities of an exposure at default taken path by path by regression are not "
                       "computed; use its expected profile");
            if (in.capital->method == ExposureMethod::InternalModel && in.wrong_way_everywhere &&
                (in.wrong_way_b != 0.0 || in.own_wrong_way_b != 0.0))
                refuse("the internal model's capital under wrong-way risk everywhere is not differentiated; use "
                       "SA-CCR, or wrong-way risk on the CVA and the DVA");
        }
    } // namespace

    PathAdjustments plan_adjustments(const XvaRiskInputs &in, const std::vector<Time> &times,
                                     const CollateralPlan &collateral, const std::vector<int> &on_path,
                                     const std::vector<Time> &expiries)
    {
        check(in);
        PathAdjustments a;
        a.dates = times.size();
        a.times = times;
        a.reporting = collateral.reporting;
        Time previous = 0.0;
        for (const int i : a.reporting)
        {
            const Time t = times[static_cast<std::size_t>(i)];
            a.steps.push_back(t - previous);
            previous = t;
        }
        a.steps = weights_of_dates(a.steps);
        a.counterparty_hazard = in.wrong_way_b != 0.0;
        a.own_hazard = in.own_wrong_way_b != 0.0;
        a.everywhere = in.wrong_way_everywhere;
        if (in.initial_margin)
        {
            a.margin = true;
            a.margin_smoothing = in.margin_smoothing;
            for (const int i : a.reporting)
            {
                a.lagged.push_back(collateral.lagged[static_cast<std::size_t>(i)]);
                if (a.lagged.back() == CollateralPlan::kToday)
                    a.from_today = i;
            }
            if (in.initial_margin->im_today)
            {
                a.anchored = true;
                a.anchor_received = *in.initial_margin->im_today;
                a.anchor_posted = in.initial_margin->im_today_posted.value_or(a.anchor_received);
            }
        }
        if (!in.capital)
            return a;
        a.capital = true;
        a.internal_model = in.capital->method == ExposureMethod::InternalModel;
        if (a.internal_model)
        {
            const auto [default_one, cva_one] = internal_model_rates(*in.capital, 1.0);
            a.default_rate_one = default_one;
            a.default_rate_slope = (internal_model_rates(*in.capital, 5.0).first - default_one) / 4.0;
            a.cva_rate_one = cva_one;
            return a;
        }
        if (in.capital->trades.size() != on_path.size())
            throw InvalidInput("xVA risks: the capital inputs must describe each trade");
        for (std::size_t k = 0; k < on_path.size(); ++k)
        {
            if (in.capital->trades[k].option.has_value() != (on_path[k] >= 0))
                throw InvalidInput("xVA risks: the SA-CCR delta of trade " + std::to_string(k) +
                                   " is not differentiated: of the options, only a European swaption of the "
                                   "one-currency engine is; use the internal model");
            // Its underlying is read up to the engine's own expiry.
            if (on_path[k] >= 0 && !(std::abs(in.capital->trades[k].option->exercise - expiries[k]) <= 1e-10))
                throw InvalidInput("xVA risks: the SA-CCR exercise date of trade " + std::to_string(k) +
                                   " is not the expiry of the option simulated");
            a.options += on_path[k] >= 0 ? 1 : 0;
        }
        std::vector<Time> reported;
        for (const int i : a.reporting)
            reported.push_back(times[static_cast<std::size_t>(i)]);
        std::vector<int> exercise_date;
        a.sa_ccr = sa_ccr_path_table(*in.capital, reported, on_path, exercise_date);

        // The notionals converted at the exchange rate: the add-ons are
        // proportional to them hedging set by hedging set, and the effective
        // maturity, which sets the capital per unit of exposure, weighs the
        // trades by them.
        const std::vector<sa_ccr::Trade> &trades = in.capital->trades;
        const std::vector<bool> &follows = in.capital_follows_spot;
        if (!follows.empty() && follows.size() != trades.size())
            throw InvalidInput("xVA risks: capital_follows_spot must have one entry per trade");
        for (std::size_t k = 0; k < trades.size(); ++k)
            if (trades[k].subclass == sa_ccr::SubClass::ForeignExchange && (follows.empty() || !follows[k]))
                throw InvalidInput("xVA risks: the SA-CCR notional of an exchange-rate trade follows the exchange "
                                   "rate; say so in capital_follows_spot (trade " +
                                   std::to_string(k) + ")");
        if (std::find(follows.begin(), follows.end(), true) == follows.end())
            return a;
        if (a.options > 0)
            throw InvalidInput("xVA risks: notionals that follow the exchange rate go with the two-factor engine, "
                               "without options under SA-CCR");
        // Central differences of closed formulas: linear for the add-ons, and
        // smooth for the rates, the error is of the order of kMove².
        constexpr Real kMove = 1e-4;
        const auto moved = [&](Real ratio)
        {
            CapitalInputs at = *in.capital;
            for (std::size_t k = 0; k < trades.size(); ++k)
                if (follows[k])
                    at.trades[k].notional *= ratio;
            return sa_ccr_path_table(at, reported, on_path, exercise_date);
        };
        const CapitalPathTable up = moved(1.0 + kMove), down = moved(1.0 - kMove);
        for (std::size_t r = 0; r < reported.size(); ++r)
        {
            const auto slope = [&](const std::vector<Real> &high, const std::vector<Real> &low)
            { return (high[r] - low[r]) / (2.0 * kMove); };
            a.spot_unmargined.push_back(slope(up.add_on_unmargined, down.add_on_unmargined));
            a.spot_margined.push_back(slope(up.add_on_margined, down.add_on_margined));
            a.spot_rate.push_back(slope(up.default_rate, down.default_rate) + slope(up.cva_rate, down.cva_rate));
        }
        return a;
    }

    void add_noise_of_solving(PathAdjustments &held, XvaRisks &result,
                              const std::function<void(std::size_t, std::size_t)> &solve,
                              const std::function<XvaRisks(std::size_t)> &adjoint)
    {
        if (!held.solved())
            return;
        constexpr std::size_t kMeasured = 512; // paths each group's move is measured on
        // Few groups: a regression on a small one is not the run's, and the
        // errors come out too wide.
        constexpr std::size_t kGroups = 8;
        const std::size_t groups = std::min(kGroups, result.batches);
        if (groups < 2)
            return;
        const std::size_t width = kXvaOutputs * result.factors.size(), measured = std::min(kMeasured, result.paths);
        const PathAdjustments all = held;
        const std::vector<Real> base = adjoint(measured).risks;
        std::vector<Real> rows(groups * width, 0.0), mean_move(width, 0.0);
        std::vector<std::size_t> paths(groups, 0);
        std::size_t first = 0;
        for (std::size_t g = 0; g < groups; ++g)
        {
            Real *row = rows.data() + g * width;
            for (std::size_t b = g * result.batches / groups; b < (g + 1) * result.batches / groups; ++b)
            {
                paths[g] += result.batch_paths[b];
                for (std::size_t j = 0; j < width; ++j)
                    row[j] += result.batch_risks[b * width + j] * static_cast<Real>(result.batch_paths[b]);
            }
            solve(first, paths[g]);
            first += paths[g];
            const std::vector<Real> moved = adjoint(measured).risks;
            for (std::size_t j = 0; j < width; ++j)
            {
                const Real move = moved[j] - base[j];
                row[j] = row[j] / static_cast<Real>(paths[g]) + move;
                mean_move[j] += move * static_cast<Real>(paths[g]) / static_cast<Real>(result.paths);
            }
        }
        held = all;
        for (std::size_t j = 0; j < width; ++j)
        {
            WelfordAccumulator acc;
            for (std::size_t g = 0; g < groups; ++g)
                acc.add(rows[g * width + j] -= mean_move[j]);
            result.errors[j] = acc.std_error();
        }
        result.batches = groups;
        result.batch_risks = std::move(rows);
        result.batch_paths = std::move(paths);
    }

    void solve_adjustments(PathAdjustments &a, const SolveInputs &in,
                           const std::function<AdjustmentSetup<Real>()> &setup,
                           const std::function<PathReader()> &reader, ThreadPool *pool)
    {
        if (!a.solved())
            return; // SA-CCR reads one path at a time
        const std::size_t N = in.paths, n = a.dates, m = a.reporting.size();
        // The value and the discount weight, the flows, the exposure; the
        // margin's own influence on each date; a survival per party, and the
        // copy it is solved in.
        const std::size_t numbers = N * (2 * n + (a.margin ? n + m : 0) + (a.internal_model ? m : 0) +
                                         (a.counterparty_hazard ? n : 0) + (a.own_hazard ? n : 0));
        if (numbers * sizeof(Real) > in.memory_limit)
            throw InvalidInput("xVA risks: solving the margin, the hazards or the capital on these paths needs " +
                               std::to_string((numbers * sizeof(Real)) >> 20) +
                               " MiB, which exceeds the memory limit; lower the number of paths");
        AdjustmentSetup<Real> s = setup();

        // ── Every path, in doubles ──────────────────────────────────────
        Paths all;
        ExposurePaths &cube = all.cube;
        cube.times = a.times;
        cube.paths = N;
        cube.discount.assign(n, 1.0); // read for errors alone
        cube.discount_weight.resize(N * n);
        cube.trade_values.assign(1, std::vector<Real>(N * n));
        cube.trade_values_today = {s.value_today};
        if (a.margin)
            cube.trade_cashflows.assign(1, std::vector<Real>(N * n));
        if (a.internal_model)
            all.exposure.resize(N * m);
        over_ranges(N, pool,
                    [&](std::size_t, std::size_t first, std::size_t last)
                    {
                        const PathReader read = reader();
                        PathRows<Real> row;
                        row.resize(a);
                        for (std::size_t p = first; p < last; ++p)
                        {
                            read(in.first_path + p, row);
                            const auto at = static_cast<std::ptrdiff_t>(p * n);
                            std::copy(row.value.begin(), row.value.end(), cube.trade_values[0].begin() + at);
                            std::copy(row.weight.begin(), row.weight.end(), cube.discount_weight.begin() + at);
                            if (a.margin)
                                std::copy(row.flow.begin(), row.flow.end(), cube.trade_cashflows[0].begin() + at);
                            if (a.internal_model)
                                std::copy(row.exposure.begin(), row.exposure.end(),
                                          all.exposure.begin() + static_cast<std::ptrdiff_t>(p * m));
                        }
                    });

        // ── What is solved on them ──────────────────────────────────────
        if (a.margin)
        {
            DimSettings settings = *in.risk.initial_margin;
            settings.im_today.reset();
            settings.im_today_posted.reset();
            a.regression =
                DynamicInitialMargin::fit(cube, in.risk.csa->margin_period_of_risk, {}, settings, pool).table();
            if (a.regression.date != a.reporting)
                throw InvalidInput("xVA risks: the margin's dates are not those of the collateral");
            a.margin_today = a.regression.today;
            if (a.anchored && !(a.margin_today > 0.0))
                throw InvalidInput("xVA risks: the model's margin today is zero, it cannot be scaled to the given "
                                   "amount");
            if (a.from_today >= 0)
            {
                Real squares = 0.0;
                for (std::size_t p = 0; p < N; ++p)
                {
                    Real move = cube.trade_values[0][p * n + static_cast<std::size_t>(a.from_today)] - s.value_today;
                    for (std::size_t j = 0; j <= static_cast<std::size_t>(a.from_today); ++j)
                        move += cube.trade_cashflows[0][p * n + j];
                    squares += move * move;
                }
                a.mean_square = squares / static_cast<Real>(N);
            }
        }
        Party counterparty, own;
        if (a.counterparty_hazard)
        {
            counterparty = solve_party(cube, in.risk.counterparty, in.risk.wrong_way_b, pool);
            a.counterparty_a = counterparty.a;
        }
        if (a.own_hazard)
        {
            own = solve_party(cube, in.risk.own, -in.risk.own_wrong_way_b, pool);
            a.own_a = own.a;
        }
        if (a.internal_model)
        {
            std::vector<std::vector<Real>> ranges(kRanges);
            over_ranges(N, pool,
                        [&](std::size_t c, std::size_t first, std::size_t last)
                        {
                            std::vector<Real> &sum = ranges[c];
                            sum.assign(m, 0.0);
                            PathRows<Real> row;
                            row.resize(a);
                            AdjustmentRows<Real> w;
                            for (std::size_t p = first; p < last; ++p)
                            {
                                const Real *value = cube.trade_values[0].data() + p * n;
                                std::copy(value, value + n, row.value.begin());
                                if (a.margin)
                                    path_margins(a, row, w);
                                for (std::size_t r = 0; r < m; ++r)
                                    sum[r] += cube.discount_weight[p * n + static_cast<std::size_t>(a.reporting[r])] *
                                              std::max(all.exposure[p * m + r] - (a.margin ? w.received[r] : 0.0), 0.0);
                            }
                        });
            a.expected_exposure = total(ranges);
            for (Real &e : a.expected_exposure)
                e /= static_cast<Real>(N);
            all.exposure = {};
            s = setup(); // with the cost of these exposures

            // How the KVA moves with each of them.
            aad::Tape tape;
            const TapeScope scope(&tape, 1);
            tape.rewind();
            std::vector<Number> exposure, bond;
            assign(a.expected_exposure, exposure);
            const AdjustmentSetup<Number> held = constants(s);
            for (const int i : a.reporting)
                bond.emplace_back(in.discount[static_cast<std::size_t>(i)]);
            Number cost = internal_model_cost(a, exposure, bond, held);
            cost.adjoint(0) = 1.0;
            Number::propagate_to_start_multi();
            a.on_exposure.clear();
            for (Number &e : exposure)
                a.on_exposure.push_back(e.adjoint(0));
        }
        if (!a.margin && !a.hazard())
            return;

        // ── The multipliers: how the adjustments move with each path's
        //    margins and survivals, summed against how these move with what
        //    was solved ────────────────────────────────────────────────────
        const InitialMarginTable &t = a.regression;
        const MarginLayout layout{m, t.edge.size(), t.beta.size()};
        const std::size_t on_margin = a.margin ? kXvaOutputs * layout.per_output() : 0;
        const std::size_t on_hazard = kXvaOutputs * n;
        // The outputs' sums, then Σ φφ' and Σ e φφ' of each bucket, then the
        // sums of the counterparty's hazard and of the bank's.
        const std::size_t gram = on_margin, hazards = gram + 2 * layout.buckets * kTerms * kTerms;
        std::vector<std::vector<Real>> ranges(kRanges);
        over_ranges(
            N, pool,
            [&](std::size_t c, std::size_t first, std::size_t last)
            {
                std::vector<Real> &sum = ranges[c];
                sum.assign(hazards + 2 * on_hazard, 0.0);
                const PathReader read = reader();
                PathRows<Real> row;
                row.resize(a);
                AdjustmentRows<Real> amounts;

                aad::Tape tape;
                const TapeScope scope(&tape);
                tape.rewind();
                const AdjustmentSetup<Number> held = constants(s);
                PathRows<Number> path;
                std::vector<Number> received, posted, q_c, q_i;
                DefaultWeights<Number> weights;
                std::array<Number, kXvaOutputs> out;
                tape.mark();
                for (std::size_t p = first; p < last; ++p)
                {
                    tape.rewind_to_mark();
                    read(in.first_path + p, row);
                    assign(row.weight, path.weight);
                    assign(row.exposure, path.exposure);
                    assign(row.underlying, path.underlying);
                    assign(row.exercised, path.exercised);
                    if (a.margin)
                    {
                        path_margins(a, row, amounts);
                        assign(amounts.received, received);
                        assign(amounts.posted, posted);
                    }
                    const auto survivals = [&](const Party &party, std::vector<Number> &q)
                    {
                        q.clear();
                        for (const int i : a.reporting)
                            q.emplace_back(party.survival[p * n + static_cast<std::size_t>(i)]);
                    };
                    if (a.counterparty_hazard)
                        survivals(counterparty, q_c);
                    if (a.own_hazard)
                        survivals(own, q_i);
                    if (a.hazard())
                        default_weights(a, a.counterparty_hazard ? q_c : held.survival_c,
                                        a.own_hazard ? q_i : held.survival_i, a.everywhere, weights);
                    combine(a, held, path, received, posted, a.hazard() ? weights : held.weights,
                            a.hazard() && a.everywhere ? weights : held.weights, out);
                    for (std::size_t o = 0; o < kXvaOutputs; ++o)
                        out[o].adjoint(o) = 1.0;
                    Number::propagate_to_mark_multi();

                    const auto add_hazard = [&](const Party &party, std::vector<Number> &q, Real *to)
                    {
                        for (std::size_t o = 0; o < kXvaOutputs; ++o)
                        {
                            Real carried = 0.0;
                            std::size_t r = m;
                            for (std::size_t i = n; i-- > 0;)
                            {
                                if (r > 0 && static_cast<std::size_t>(a.reporting[r - 1]) == i)
                                {
                                    --r;
                                    carried += q[r].adjoint(o) * q[r].value();
                                }
                                if (carried != 0.0)
                                    to[o * n + i] += carried * party.hazard(p, i, n);
                            }
                        }
                    };
                    if (a.counterparty_hazard)
                        add_hazard(counterparty, q_c, sum.data() + hazards);
                    if (a.own_hazard)
                        add_hazard(own, q_i, sum.data() + hazards + on_hazard);
                    for (std::size_t r = 0; a.margin && r < m; ++r)
                    {
                        // Σ over the two sides of slope × amount: for a unit
                        // scaling, the slope in the unscaled margin.
                        const Real rec = received[r].value(), post = posted[r].value();
                        const auto slope = [&](std::size_t o)
                        { return received[r].adjoint(o) * rec + posted[r].adjoint(o) * post; };
                        const auto today = [&](std::size_t o) -> Real &
                        { return sum[(o + 1) * layout.per_output() - 1]; };
                        const int lagged = a.lagged[r];
                        const Real on_today = a.mean_square > 0.0 ? 1.0 / (2.0 * a.mean_square) : 0.0;
                        if (lagged < 0)
                        {
                            for (std::size_t o = 0; !a.anchored && o < kXvaOutputs; ++o)
                                today(o) += slope(o) * on_today;
                            continue;
                        }
                        const std::size_t at = static_cast<std::size_t>(lagged);
                        const std::size_t date = static_cast<std::size_t>(a.reporting[r]);
                        const Real v = row.value[at];
                        const MarginFit fit = margin_fit(t, r, v, a.margin_smoothing);
                        Real e = row.value[date] - v - fit.drift.value;
                        for (std::size_t j = at + 1; j <= date; ++j)
                            e += row.flow[j];
                        std::array<Real, kTerms> phi{};
                        const bool has_drift = t.mean_buckets[r] > 0;
                        const int K = has_drift ? t.terms[fit.bucket] : 0;
                        const int from = has_drift ? t.term_first[fit.bucket] : 0;
                        const Real z = has_drift ? (v - t.center[fit.bucket]) / t.scale[fit.bucket] : 0.0;
                        for (int k = 0; k < K; ++k)
                        {
                            phi[static_cast<std::size_t>(k)] = 1.0;
                            for (int d = 0; d < t.power[static_cast<std::size_t>(from + k)]; ++d)
                                phi[static_cast<std::size_t>(k)] *= z;
                        }
                        Real *S = sum.data() + gram + 2 * fit.bucket * kTerms * kTerms;
                        for (int k = 0; k < K; ++k)
                            for (int l = 0; l < K; ++l)
                            {
                                const Real product =
                                    phi[static_cast<std::size_t>(k)] * phi[static_cast<std::size_t>(l)];
                                S[k * K + l] += product;
                                S[kTerms * kTerms + static_cast<std::size_t>(k * K + l)] += e * product;
                            }
                        const Real sign = fit.drift.value > 0.0 ? 1.0 : (fit.drift.value < 0.0 ? -1.0 : 0.0);
                        for (std::size_t o = 0; o < kXvaOutputs; ++o)
                        {
                            const Real on_amount = slope(o);
                            if (on_amount == 0.0)
                                continue;
                            Real *to = sum.data() + o * layout.per_output();
                            const Real on_raw = on_amount / fit.margin.value;
                            const Real on_sd = on_raw * t.quantile;
                            for (int k = 0; k < K; ++k)
                            {
                                const std::size_t term = static_cast<std::size_t>(from + k);
                                to[term] += on_raw * sign * phi[static_cast<std::size_t>(k)];
                                to[layout.terms + term] +=
                                    on_sd * fit.on_variance * phi[static_cast<std::size_t>(k)];
                            }
                            to[2 * layout.terms + r] += on_sd * fit.on_average;
                            if (a.anchored)
                                today(o) -= on_amount * on_today;
                        }
                    }
                }
            });
        const std::vector<Real> sums = total(ranges);

        for (std::size_t o = 0; o < kXvaOutputs; ++o)
        {
            PathAdjustments::Multipliers &y = a.multipliers[o];
            // Nothing stays of an earlier solve, on other paths.
            y = {};
            // Σ_p f_p / N does not move with what Σ_p g_p / N does: the
            // factor N is in both but for the averages.
            const auto unused = [](const std::vector<Real> &x)
            { return std::all_of(x.begin(), x.end(), [](Real v)
                                 { return v == 0.0; }); };
            if (a.counterparty_hazard)
                y.counterparty = counterparty.multipliers(sums.data() + hazards + o * n, n);
            if (a.own_hazard)
                y.own = own.multipliers(sums.data() + hazards + on_hazard + o * n, n);
            if (unused(y.counterparty))
                y.counterparty.clear();
            if (unused(y.own))
                y.own.clear();
            if (!a.margin)
                continue;
            const Real *from = sums.data() + o * layout.per_output();
            if (std::all_of(from, from + layout.per_output(), [](Real v)
                            { return v == 0.0; }))
                continue;
            y.mean.assign(layout.terms, 0.0);
            y.variance.assign(layout.terms, 0.0);
            y.average.assign(from + 2 * layout.terms, from + 2 * layout.terms + m);
            for (Real &v : y.average)
                v /= static_cast<Real>(N);
            y.today = from[layout.per_output() - 1] / static_cast<Real>(N);
            for (std::size_t r = 0; r < m; ++r)
                for (int b = t.mean_first[r]; b < t.mean_first[r] + t.mean_buckets[r]; ++b)
                {
                    const std::size_t bucket = static_cast<std::size_t>(b);
                    const std::size_t term = static_cast<std::size_t>(t.term_first[bucket]);
                    const Real *S = sums.data() + gram + 2 * bucket * kTerms * kTerms;
                    if (t.terms[bucket] > 0)
                        margin_noise_coefficients(t.terms[bucket], S, S + kTerms * kTerms, from + term,
                                                  from + layout.terms + term, y.mean.data() + term,
                                                  y.variance.data() + term);
                }
        }
    }

} // namespace quantModeling::xva_adjoint
