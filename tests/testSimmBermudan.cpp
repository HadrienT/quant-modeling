#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/bermudan_sensitivities.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/risk/simm_market_rates.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <numeric>
#include <vector>

// Issue #154, S1 and S2 (blueprint/wp/23-xva.md): what a Bermudan is sensitive
// to on every path, and SIMM on sensitivities to market rates. The oracles are
// bumps of the curve or of the volatility and a revaluation by the lattice.

namespace quantModeling
{
    namespace
    {
        using Zero = std::function<Real(Time)>;
        using ByVertex = std::array<Real, simm::vertices>;

        Real base_zero(Time t)
        {
            return 0.035 + 0.004 * (1.0 - std::exp(-t / 5.0));
        }

        DiscountCurve curve(const Zero &zero)
        {
            std::vector<Time> times;
            std::vector<Real> dfs;
            for (int k = 1; k <= 160; ++k)
            {
                times.push_back(0.25 * k);
                dfs.push_back(std::exp(-zero(0.25 * k) * 0.25 * k));
            }
            return DiscountCurve(times, dfs, CurveExtrapolation::FlatForward);
        }

        /// The share of a move of the zero rate at vertex k that reaches t.
        Real hat(std::size_t k, Time t)
        {
            const auto &v = simm::parameter_set().rates.vertex_years;
            if ((k == 0 && t <= v[0]) || (k == simm::vertices - 1 && t >= v[k]))
                return 1.0;
            if (k > 0 && t > v[k - 1] && t <= v[k])
                return (t - v[k - 1]) / (v[k] - v[k - 1]);
            if (k + 1 < simm::vertices && t > v[k] && t < v[k + 1])
                return (v[k + 1] - t) / (v[k + 1] - v[k]);
            return 0.0;
        }

        struct Contract
        {
            const char *name;
            Real a = 0.03, sigma = 0.01;
            int tenor = 9, rights_a_year = 1;
            bool payer = true;
            Real off_the_money = 0.0;
        };

        const std::vector<Contract> &contracts()
        {
            static const std::vector<Contract> all = {
                {"payer"},
                {.name = "receiver", .payer = false},
                {.name = "out of the money", .off_the_money = 0.01},
                {.name = "in the money", .off_the_money = -0.01},
                {.name = "high vol, negative reversion", .a = -0.02, .sigma = 0.02},
                {.name = "20 years", .tenor = 19},
                {.name = "quarterly rights", .tenor = 4, .rights_a_year = 4}};
            return all;
        }

        BermudanSwaption bermudan(const Contract &c, Time start = 1.0)
        {
            const DiscountCurve d = curve(base_zero);
            const Time tenor = static_cast<Time>(c.tenor);
            const Real par = value_swap(make_swap(1.0, tenor, 0.0, 4, 4), MultiCurve{d, d}).par_rate;
            BermudanSwaption b{make_swap(start, tenor, par + c.off_the_money, 4, 4, 1e7, c.payer), {}};
            for (int k = 0; k < c.tenor * c.rights_a_year; ++k)
                b.exercise_times.push_back(start + static_cast<Real>(k) / static_cast<Real>(c.rights_a_year));
            return b;
        }

        Real lattice(const BermudanSwaption &b, const HullWhiteCurveModel &m)
        {
            return hull_white_bermudan_swaption(b, m);
        }

        struct Reported
        {
            Real value = 0.0;
            simm::Sensitivities s;
            std::vector<VolExposure> vols;
        };

        Reported today(const Instrument &instrument, const HullWhiteCurveModel &m)
        {
            std::vector<BondExposure> bonds;
            Reported out;
            EXPECT_TRUE(make_hull_white_future_value(instrument, m)->sensitivities_today(bonds, out.vols));
            for (const BondExposure &b : bonds)
            {
                out.value += b.amount;
                out.s.add_delta(b.maturity, -b.maturity * b.amount * 1e-4);
            }
            for (const VolExposure &v : out.vols)
                out.s.add_vega(v.expiry, v.vega_times_vol);
            return out;
        }

        Real largest(const ByVertex &v)
        {
            Real out = 0.0;
            for (const Real x : v)
                out = std::max(out, std::abs(x));
            return out;
        }

        std::vector<std::vector<EnteredBond>> entered(const BermudanSwaption &b, const HullWhiteCurveModel &m)
        {
            std::vector<std::vector<EnteredBond>> out;
            for (const Time e : b.exercise_times)
            {
                out.emplace_back();
                for (const BondCashflow &c : swap_as_bonds(b.swap, e, m))
                    out.back().push_back({c.time, m.G(e, c.time), c.amount * m.zcb(e, c.time, 0.0)});
            }
            return out;
        }
    } // namespace

    // ── S1: a Bermudan's sensitivities ───────────────────────────────────

    TEST(SimmBermudan, TheTermsAddUpToTheValueAtAnyDateAndState)
    {
        for (const Contract &c : contracts())
        {
            SCOPED_TRACE(c.name);
            const HullWhiteCurveModel m(c.a, c.sigma, curve(base_zero));
            const BermudanSwaption b = bermudan(c);
            const HullWhiteBermudanLattice reference(b, m, {.grid_points = 1601});
            const BermudanSensitivities source(m, b.exercise_times, entered(b, m));
            std::vector<Real> direct(source.size()), read(source.size());
            // The day before a right, on it, and far from any.
            for (const Time t : {0.0, 0.4, b.exercise_times[1] - 1.0 / 365.0, b.exercise_times[1], b.exercise_times.back() - 0.1})
            {
                const Real reach = 5.0 * std::sqrt(m.y(std::max(t, 0.1)));
                const BermudanSensitivities::Table table = source.table(t, -reach, reach);
                for (Real x = -reach; x <= reach; x += reach / 7.3)
                {
                    source.at(t, x, direct.data());
                    table.read(source, x, read.data());
                    const auto M = static_cast<std::ptrdiff_t>(source.maturities().size());
                    const Real value = reference.value(t, x);
                    EXPECT_NEAR(std::accumulate(direct.begin(), direct.begin() + M, 0.0), value,
                                2e-5 * (reference.today() + value))
                        << t << " " << x;
                    // Each number between the nodes, on the notional.
                    for (std::size_t f = 0; f < direct.size(); ++f)
                        ASSERT_NEAR(read[f], direct[f], 2e-5 * 1e7) << t << " " << x << " " << f;
                }
            }
            source.at(b.exercise_times.back(), 0.01, direct.data());
            for (const Real v : direct)
                EXPECT_EQ(v, 0.0);
        }
    }

    TEST(SimmBermudan, WithOneRightItIsTheEuropean)
    {
        const HullWhiteCurveModel m(0.03, 0.01, curve(base_zero));
        BermudanSwaption b = bermudan({"one right"});
        b.exercise_times = {1.0};
        const Reported one = today(b, m), european = today(Swaption{b.swap, 1.0}, m);
        for (std::size_t k = 0; k < simm::vertices; ++k)
            EXPECT_NEAR(one.s.delta[k], european.s.delta[k], 1e-9 * largest(european.s.delta)) << k;
        // The European's vega is Bachelier's at the implied volatility.
        ASSERT_EQ(one.vols.size(), 1u);
        EXPECT_NEAR(one.vols[0].vega_times_vol, european.vols[0].vega_times_vol, 0.02 * european.vols[0].vega_times_vol);
    }

    TEST(SimmBermudan, TheDeltasAreThoseOfABumpedCurve)
    {
        for (const Contract &c : contracts())
        {
            SCOPED_TRACE(c.name);
            const BermudanSwaption b = bermudan(c);
            const auto price = [&](std::size_t k, Real by)
            {
                return lattice(b, HullWhiteCurveModel(c.a, c.sigma, curve([&](Time t)
                                                                          { return base_zero(t) + by * hat(k, t); })));
            };
            const Reported reported = today(b, HullWhiteCurveModel(c.a, c.sigma, curve(base_zero)));
            ByVertex bumped{};
            for (std::size_t k = 0; k < simm::vertices; ++k)
                bumped[k] = 0.5 * (price(k, 1e-4) - price(k, -1e-4));
            for (std::size_t k = 0; k < simm::vertices; ++k)
                EXPECT_NEAR(reported.s.delta[k], bumped[k], 2e-3 * largest(bumped)) << "vertex " << k;
        }
    }

    TEST(SimmBermudan, TheVegasAddUpToTheSensitivityToTheWholeVolatility)
    {
        for (const Contract &c : contracts())
        {
            SCOPED_TRACE(c.name);
            const BermudanSwaption b = bermudan(c);
            const auto price = [&](Real scale)
            { return lattice(b, HullWhiteCurveModel(c.a, c.sigma * scale, curve(base_zero))); };
            const Real bumped = (price(1.005) - price(0.995)) / 0.01;
            Real sum = 0.0;
            for (const VolExposure &v : today(b, HullWhiteCurveModel(c.a, c.sigma, curve(base_zero))).vols)
                sum += v.vega_times_vol;
            EXPECT_NEAR(sum, bumped, 2e-3 * bumped);
        }
    }

    TEST(SimmBermudan, EachVegaIsThatOfTheSwaptionOnItsRight)
    {
        // Two rights, the volatility before and after the first moved apart, by
        // brute force: two sums over the state's two moves.
        const Real a = 0.05, sigma = 0.012;
        const HullWhiteCurveModel m(a, sigma, curve(base_zero));
        BermudanSwaption b{make_swap(1.0, 4.0, 0.038, 1, 1, 1e7, true), {1.0, 3.0}};
        const Real nu1 = m.y(1.0), nu2 = m.transition(1.0, 3.0, 3.0).variance;
        const auto first = swap_as_bonds(b.swap, 1.0, m), second = swap_as_bonds(b.swap, 3.0, m);
        const auto P0 = [&](Time T)
        { return m.discount().discount(T); };
        const auto price = [&](Real s1, Real s2)
        {
            const Real v1 = nu1 * s1 * s1, v2 = nu2 * s2 * s2;
            const int n = 1200;
            const Real h = 16.0 / n;
            const auto density = [](Real z)
            { return std::exp(-0.5 * z * z) / std::sqrt(2.0 * M_PI); };
            // On date 1, each bond in units of today's forward price.
            const auto at_1 = [&](Time T, Real z)
            {
                const Real G = m.G(1.0, T);
                return P0(T) / P0(1.0) * std::exp(-G * std::sqrt(v1) * z - 0.5 * G * G * v1);
            };
            Real value = 0.0;
            for (int i = 0; i < n; ++i)
            {
                const Real z1 = -8.0 + (i + 0.5) * h;
                Real swap = 0.0, held = 0.0;
                for (const BondCashflow &c : first)
                    swap += c.amount * at_1(c.time, z1);
                std::vector<Real> amount, slope;
                for (const BondCashflow &c : second)
                {
                    const Real G = m.G(3.0, c.time);
                    amount.push_back(c.amount * at_1(c.time, z1) * std::exp(-0.5 * G * G * v2));
                    slope.push_back(G * std::sqrt(v2));
                }
                for (int j = 0; j < n; ++j)
                {
                    const Real z2 = -8.0 + (j + 0.5) * h;
                    Real later = 0.0;
                    for (std::size_t q = 0; q < amount.size(); ++q)
                        later += amount[q] * std::exp(-slope[q] * z2);
                    held += std::max(later, 0.0) * density(z2) * h;
                }
                value += std::max(swap, held) * density(z1) * h;
            }
            return P0(1.0) * value;
        };
        const Real e = 0.01;
        const Real before = (price(1.0 + e, 1.0) - price(1.0 - e, 1.0)) / (2.0 * e);
        const Real after = (price(1.0, 1.0 + e) - price(1.0, 1.0 - e)) / (2.0 * e);
        const Reported reported = today(b, m);
        ASSERT_EQ(reported.vols.size(), 2u);
        const Real v1 = reported.vols[0].vega_times_vol, v2 = reported.vols[1].vega_times_vol;
        EXPECT_GT(v2, 0.0);
        // The share of the second swaption's variance built before date 1.
        const Real share = std::exp(-4.0 * a) * nu1 / (std::exp(-4.0 * a) * nu1 + nu2);
        EXPECT_NEAR(v1 + share * v2, before, 5e-3 * (before + after));
        EXPECT_NEAR((1.0 - share) * v2, after, 5e-3 * (before + after));
    }

    TEST(SimmBermudan, OnAPathItIsTheSimmOfWhatIsLeftOfTheTradeInThatScenario)
    {
        const HullWhiteCurveModel m(0.03, 0.01, curve(base_zero));
        const BermudanSwaption b = bermudan({"payer"});
        for (const bool cash : {false, true})
            for (const SimmRates rates : {SimmRates::Zero, SimmRates::Market})
            {
                SCOPED_TRACE(std::string(cash ? "cash" : "physical") + (rates == SimmRates::Market ? ", market" : ", zero"));
                HullWhiteExposureEngine engine(m);
                BermudanSwaption settled = b;
                settled.cash_settled = cash;
                engine.add(settled);
                ExposureSimulationSettings settings;
                settings.paths = 60;
                settings.simm = true;
                settings.simm_rates = rates;
                const ExposurePaths paths = engine.simulate(settings);
                const std::size_t n = paths.dates();
                // Between two rights, on a coupon date and a right's own date.
                const Time t = 4.0;
                const std::size_t i = static_cast<std::size_t>(
                    std::lower_bound(paths.times.begin(), paths.times.end(), t - 1e-9) - paths.times.begin());
                const Time horizon = paths.times.back();
                int option = 0, swap = 0, gone = 0;
                for (std::size_t p = 0; p < paths.paths; ++p)
                {
                    Real lo = -0.5, hi = 0.5;
                    for (int it = 0; it < 100; ++it)
                    {
                        const Real mid = 0.5 * (lo + hi);
                        (m.discount().discount(horizon) / m.zcb(t, horizon, mid) < paths.discount_weight[p * n + i] ? lo : hi) = mid;
                    }
                    const Real x = 0.5 * (lo + hi), value = paths.trade_values[0][p * n + i];
                    const HullWhiteCurveModel scenario(0.03, 0.01, curve([&](Time u)
                                                                         { return -std::log(m.zcb(t, t + u, x)) / u; }));
                    const Real left = value_swap(make_swap(0.0, 6.0, b.swap.fixed_rate, 4, 4, 1e7, true),
                                                 MultiCurve{scenario.discount(), scenario.discount()})
                                          .npv;
                    HullWhiteExposureEngine fresh(scenario);
                    if (value == 0.0)
                    {
                        ASSERT_TRUE(cash);
                        ASSERT_EQ(paths.simm[p * n + i], 0.0);
                        ++gone;
                        continue;
                    }
                    if (std::abs(value - left) < 1e-6 * 1e7 && !cash)
                    {
                        fresh.add(make_swap(0.0, 6.0, b.swap.fixed_rate, 4, 4, 1e7, true));
                        ++swap;
                    }
                    else if (option < 8)
                    {
                        BermudanSwaption rest{make_swap(0.0, 6.0, b.swap.fixed_rate, 4, 4, 1e7, true), {1.0, 2.0, 3.0, 4.0, 5.0}};
                        fresh.add(rest);
                        ++option;
                    }
                    else
                        continue;
                    ExposureSimulationSettings one = settings;
                    one.paths = 2;
                    const ExposurePaths direct = fresh.simulate(one);
                    EXPECT_NEAR(paths.simm[p * n + i], direct.simm_today.total(), 2e-3 * direct.simm_today.total()) << p;
                    EXPECT_NEAR(paths.simm_posted[p * n + i], direct.simm_today_posted.total(),
                                2e-3 * direct.simm_today.total())
                        << p;
                }
                EXPECT_GT(option, 5);
                EXPECT_GT(cash ? gone : swap, 5);
            }
    }

    TEST(SimmBermudan, TheMarginPostedOnABookIsTheMarginReceivedOnTheOppositeBook)
    {
        const HullWhiteCurveModel m(0.03, 0.01, curve(base_zero));
        const auto run = [&](Real side, ThreadPool *pool)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(bermudan({"payer"}), side);
            engine.add(bermudan({"payer"}).swap, -0.5 * side);
            ExposureSimulationSettings settings;
            settings.paths = 600;
            settings.simm = true;
            return engine.simulate(settings, pool);
        };
        ThreadPool pool;
        pool.start(3);
        const ExposurePaths ours = run(1.0, nullptr), theirs = run(-1.0, &pool);
        EXPECT_GT(ours.simm_today.total(), ours.simm_today_posted.total());
        for (std::size_t c = 0; c < ours.simm.size(); ++c)
            ASSERT_NEAR(ours.simm_posted[c], theirs.simm[c], 1e-12 * ours.simm_today.total());
        // The same bits whatever the threads.
        EXPECT_EQ(run(1.0, &pool).simm, ours.simm);
    }

    TEST(SimmBermudan, ANewRunOnOtherScenariosRebuildsWhatItReads)
    {
        const HullWhiteCurveModel m(0.03, 0.01, curve(base_zero));
        HullWhiteExposureEngine engine(m);
        engine.add(bermudan({"payer"}));
        ExposureSimulationSettings settings;
        settings.paths = 200;
        settings.simm = true;
        const std::vector<Real> pricing = engine.simulate(settings).simm;
        settings.historical = HistoricalRateDynamics{0.3, 0.01, 0.02};
        const ExposurePaths historical = engine.simulate(settings);
        EXPECT_TRUE(std::all_of(historical.simm.begin(), historical.simm.end(), [](Real v)
                                { return std::isfinite(v) && v >= 0.0; }));
        settings.historical.reset();
        EXPECT_EQ(engine.simulate(settings).simm, pricing);
    }

    TEST(SimmBermudan, TheTermsFollowTheValueWhereOnlyTheScenariosGo)
    {
        // States the pricing measure does not reach by the first right, soon,
        // where the later ones are still worth much.
        const HullWhiteCurveModel m(0.03, 0.01, curve(base_zero));
        BermudanSwaption b = bermudan({"payer"}, 0.25);
        b.exercise_times = {0.25, 5.0, 8.0};
        const auto trade = make_hull_white_future_value(b, m);
        std::vector<Time> grid = trade->event_times();
        grid.push_back(0.2);
        std::sort(grid.begin(), grid.end());
        grid.erase(std::unique(grid.begin(), grid.end(), [](Time s, Time t)
                               { return t - s < 1e-9; }),
                   grid.end());
        trade->bind(grid);
        StateRange range;
        for (const Time t : grid)
        {
            range.from.push_back(-0.18 * std::sqrt(t));
            range.to.push_back(0.18 * std::sqrt(t));
        }
        trade->tabulate(range);
        trade->prepare_sensitivities();
        int options = 0;
        // Never worth exercising, then anywhere in one step.
        for (Real x = -0.17; x <= 0.17; x += 0.01)
            for (std::size_t i = 0; i < grid.size(); ++i)
            {
                std::vector<Real> state(grid.size(), -0.05);
                state[i] = x * std::sqrt(grid[i]);
                std::vector<BondExposure> bonds;
                std::vector<VolExposure> vols;
                ASSERT_TRUE(trade->sensitivities_in(trade->path_regime(state.data(), i + 1), i, state.data(), bonds, vols));
                Real sum = 0.0;
                for (const BondExposure &e : bonds)
                    sum += e.amount;
                options += !vols.empty();
                // 2e-6 of the notional.
                EXPECT_NEAR(sum, trade->value(i, state.data()), 20.0) << x << " " << grid[i];
            }
        EXPECT_GT(options, 100);
    }

    // ── S2: sensitivities to market rates ────────────────────────────────

    namespace
    {
        ByVertex market_rates(const Zero &zero)
        {
            const simm::MarginTable table = simm::margin_table();
            const auto P = [&](Time t)
            { return std::exp(-zero(t) * t); };
            ByVertex out{};
            for (std::size_t k = 0; k < simm::vertices; ++k)
            {
                const Time T = table.vertex_years[k];
                if (k < simm::cash_rates)
                {
                    out[k] = (1.0 / P(T) - 1.0) / T;
                    continue;
                }
                Real annuity = 0.0;
                for (int i = 1; i <= static_cast<int>(std::lround(T)); ++i)
                    annuity += P(i);
                out[k] = (1.0 - P(T)) / annuity;
            }
            return out;
        }

        std::array<Real, simm::market_rate_points> discounts(const Zero &zero)
        {
            const simm::MarginTable table = simm::margin_table();
            std::array<Real, simm::market_rate_points> out{};
            for (std::size_t j = 0; j < out.size(); ++j)
            {
                const Time t = simm::market_rate_tenor(table, j);
                out[j] = std::exp(-zero(t) * t);
            }
            return out;
        }
    } // namespace

    TEST(SimmMarketRates, TheyAreTheMovesOfACurveRebuiltFromBumpedQuotes)
    {
        for (const Zero &zero : {Zero(base_zero), Zero([](Time t)
                                                       { return 0.05 - 0.03 * std::exp(-t / 3.0) - 0.0007 * t; }),
                                 Zero([](Time)
                                      { return -0.005; })})
        {
            // Cash flows at any date.
            const std::vector<std::pair<Time, Real>> flows = {{0.05, 3e6}, {0.4, -2e6}, {1.3, 5e6}, {4.0, -7e6}, {7.5, 1e6}, {12.0, 4e6}, {24.0, -3e6}, {33.0, 2e6}};
            const auto value = [&](const ByVertex &moves)
            {
                Real v = 0.0;
                for (const auto &[t, amount] : flows)
                {
                    Real z = zero(t);
                    for (std::size_t k = 0; k < simm::vertices; ++k)
                        z += moves[k] * hat(k, t);
                    v += amount * std::exp(-z * t);
                }
                return v;
            };
            simm::Sensitivities s;
            for (const auto &[t, amount] : flows)
                s.add_delta(t, -t * amount * std::exp(-zero(t) * t) * 1e-4);
            simm::to_market_rates(simm::margin_table(), discounts(zero).data(), s.delta.data());

            const ByVertex quotes = market_rates(zero);
            Real scale = 0.0;
            for (const Real d : s.delta)
                scale = std::max(scale, std::abs(d));
            for (std::size_t m = 0; m < simm::vertices; ++m)
            {
                // The zero rates at the vertices that give every quote back but
                // the m-th, moved by h; solved one after the other.
                const auto rebuilt = [&](Real h)
                {
                    ByVertex moves{};
                    for (std::size_t k = 0; k < simm::vertices; ++k)
                    {
                        Real lo = -0.05, hi = 0.05;
                        for (int it = 0; it < 60; ++it)
                        {
                            moves[k] = 0.5 * (lo + hi);
                            const Real quote = market_rates([&](Time t)
                                                            {
                                                                Real z = zero(t);
                                                                for (std::size_t l = 0; l <= k; ++l)
                                                                    z += moves[l] * hat(l, t);
                                                                return z; })[k];
                            (quote < quotes[k] + (k == m ? h : 0.0) ? lo : hi) = moves[k];
                        }
                    }
                    return value(moves);
                };
                EXPECT_NEAR(s.delta[m], 0.5 * (rebuilt(1e-4) - rebuilt(-1e-4)), 1e-4 * scale) << "vertex " << m;
            }
        }
    }

    TEST(SimmMarketRates, AParSwapIsSensitiveToItsOwnRateAlone)
    {
        const HullWhiteCurveModel m(0.03, 0.01, curve(base_zero));
        const SwapValuation at_zero = value_swap(make_swap(0.0, 10.0, 0.0, 1, 1), MultiCurve{m.discount(), m.discount()});
        const InterestRateSwap swap = make_swap(0.0, 10.0, at_zero.par_rate, 1, 1, 1e7, true);
        Reported reported = today(swap, m);
        const Real to_zero = std::abs(reported.s.delta[7]);
        EXPECT_GT(to_zero, 1.0);
        simm::to_market_rates(simm::margin_table(), discounts(base_zero).data(), reported.s.delta.data());
        Real annuity = 0.0;
        for (int i = 1; i <= 10; ++i)
            annuity += m.discount().discount(i);
        for (std::size_t k = 0; k < simm::vertices; ++k)
            EXPECT_NEAR(reported.s.delta[k], k == 8 ? annuity * 1e7 * 1e-4 : 0.0, 1e-4 * annuity * 1e3) << k;

        // Through the engine, one risk factor: delta = weight x PV01.
        HullWhiteExposureEngine engine(m);
        engine.add(swap);
        ExposureSimulationSettings settings;
        settings.paths = 10;
        settings.simm = true;
        const Real zero_margin = engine.simulate(settings).simm_today.total();
        settings.simm_rates = SimmRates::Market;
        const Real margin = engine.simulate(settings).simm_today.total();
        EXPECT_NEAR(margin, simm::margin_table().risk_weight[8] * annuity * 1e3, 1e-3 * margin);
        EXPECT_NE(margin, zero_margin);
    }

} // namespace quantModeling
