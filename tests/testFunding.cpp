#include <gtest/gtest.h>

#include "quantModeling/engines/xva/cross_currency_exposure_engine.hpp"
#include "quantModeling/engines/xva/netting_set_report.hpp"
#include "quantModeling/instruments/fx/forward.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/models/rates/cross_currency_hull_white.hpp"
#include "quantModeling/risk/funding.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// blueprint/wp/23-xva.md (#154 B7): funding on the collateral of the day, and
// the FVA of a desk that funds its FVA too. The oracles are Black's formula
// and a backward quadrature: neither reads the engine's paths.

namespace quantModeling
{
    namespace
    {
        constexpr Real kVolatility = 0.09;
        constexpr Time kMpor = 10.0 / 250.0;

        CrossCurrencyHullWhiteModel model(Real rates_volatility)
        {
            return CrossCurrencyHullWhiteModel(
                HullWhiteCurveModel(0.03, rates_volatility, DiscountCurve(0.04)),
                HullWhiteCurveModel(0.05, 0.8 * rates_volatility, DiscountCurve(0.025)), 1.10, kVolatility,
                {0.35, 0.25, -0.40});
        }

        ExposureSimulationSettings settings(std::size_t paths, bool collateral, std::uint64_t seed = 42)
        {
            ExposureSimulationSettings s;
            s.paths = paths;
            s.seed = seed;
            if (collateral)
                s.grid.margin_period_of_risk = kMpor;
            return s;
        }

        XvaInputs inputs(Real borrowing, Real lending, std::optional<Real> threshold = {})
        {
            XvaInputs in;
            in.counterparty = CreditCurve({1.0, 3.0}, {0.02, 0.05});
            in.own = CreditCurve(0.015);
            in.borrowing_spread = borrowing;
            in.lending_spread = lending;
            in.funding_detail = true;
            if (threshold)
            {
                in.csa = Csa{};
                in.csa->margin_period_of_risk = kMpor;
                in.csa->threshold_counterparty = in.csa->threshold_bank = *threshold;
            }
            return in;
        }

        Real black(Real forward, Real strike, Real deviation, bool call)
        {
            const Real d1 = std::log(forward / strike) / deviation + 0.5 * deviation, d2 = d1 - deviation;
            return call ? forward * norm_cdf(d1) - strike * norm_cdf(d2)
                        : strike * norm_cdf(-d2) - forward * norm_cdf(-d1);
        }

        /// The recursion for `quantity` N P(t, T) (F_t - K) less what a
        /// threshold H lets be called, F lognormal and the rates known, on a
        /// lattice of the Brownian motion of F.
        Real quadrature(const CrossCurrencyHullWhiteModel &m, const std::vector<Time> &times, Real K, Time T,
                        Real notional, Real H, const XvaInputs &in)
        {
            const Real h = 0.02;
            const auto side = static_cast<std::ptrdiff_t>(7.5 * std::sqrt(T) / h);
            const std::ptrdiff_t points = 2 * side + 1;
            const DiscountCurve &curve = m.domestic().discount();
            // later[j]: the costs after the date, discounted to today.
            std::vector<Real> later(static_cast<std::size_t>(points), 0.0);
            for (std::size_t k = times.size(); k-- > 0;)
            {
                const Time t = times[k], before = k == 0 ? 0.0 : times[k - 1];
                const Time ahead = k + 1 < times.size() ? times[k + 1] - t : 0.0;
                const Time length = (k == 0 ? 1.0 : 0.5) * (t - before) + 0.5 * ahead;
                const Real weight = curve.discount(t) * in.counterparty.survival(t) * in.own.survival(t);
                const Real bond = t > T - 1e-9 ? 0.0 : curve.discount(T) / curve.discount(t);
                for (std::ptrdiff_t j = 0; j < points; ++j)
                {
                    const Real x = h * static_cast<Real>(j - side);
                    const Real V = notional * bond *
                                   (m.forward_fx(T) * std::exp(kVolatility * x - 0.5 * kVolatility * kVolatility * t) - K);
                    const Real Z = std::clamp(V, -H, H) + later[static_cast<std::size_t>(j)] / weight;
                    const Real s = Z > 0.0 ? in.borrowing_spread : in.lending_spread;
                    later[static_cast<std::size_t>(j)] -= length * weight * s * Z / (1.0 + 0.5 * ahead * s);
                }
                // Back to the date before.
                const Real sd = std::sqrt(t - before);
                const auto width = static_cast<std::ptrdiff_t>(std::ceil(8.0 * sd / h));
                std::vector<Real> back(static_cast<std::size_t>(points), 0.0);
                for (std::ptrdiff_t j = 0; j < points; ++j)
                    for (std::ptrdiff_t d = -width; d <= width; ++d)
                        // Flat beyond the lattice, where nothing goes.
                        back[static_cast<std::size_t>(j)] +=
                            h / sd * norm_pdf(static_cast<Real>(d) * h / sd) *
                            later[static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(j + d, 0, points - 1))];
                later = std::move(back);
            }
            return later[static_cast<std::size_t>(side)];
        }
    } // namespace

    TEST(Funding, NoOtherFigureMovesAndWithoutACsaThereIsNoLag)
    {
        const CrossCurrencyHullWhiteModel m = model(0.01);
        CrossCurrencyExposureEngine engine(m);
        engine.add(FXForward(1.12, 3.0, 100.0));
        engine.add_domestic(make_swap(0.0, 3.0, 0.041, 1, 4, 100.0, false));
        for (const bool collateral : {false, true})
        {
            const ExposurePaths cube = engine.simulate(settings(500, collateral));
            const XvaInputs on = inputs(0.006, 0.004, collateral ? std::optional<Real>(2.0) : std::nullopt);
            XvaInputs off = on;
            off.funding_detail = false;
            const XvaReport a = xva_report(cube, off), b = xva_report(cube, on);
            EXPECT_FALSE(a.funding);
            EXPECT_EQ(a.cva.value, b.cva.value);
            EXPECT_EQ(a.fca, b.fca);
            EXPECT_EQ(a.fba, b.fba);
            EXPECT_EQ(a.fva_error, b.fva_error);
            if (!collateral)
            {
                EXPECT_EQ(b.funding->fca.value, b.fca);
                EXPECT_EQ(b.funding->fba.value, b.fba);
                EXPECT_EQ(b.funding->fca.error, b.fca_error);
                EXPECT_EQ(b.funding->fva.error, b.fva_error);
            }
            // The recursion is of the second order in the spreads.
            XvaInputs small = on;
            small.borrowing_spread *= 1e-6;
            small.lending_spread *= 1e-6;
            const FundingDetail f = *xva_report(cube, small).funding;
            EXPECT_NEAR(f.fva_recursive.value, f.fva.value, 1e-6 * f.fca.value * -1.0);
            EXPECT_NEAR(f.fva_recursive.error, f.fva.error, 1e-5 * f.fva.error);
        }
        EXPECT_NE(reduction_obstacle(inputs(0.0, 0.0)).find("recursive"), std::string::npos);
    }

    /// Calls answered on the day leave the threshold to fund, and nothing
    /// without one, where the margin period left ten days of moves.
    TEST(Funding, UnderACsaTheThresholdIsWhatIsLeftToFund)
    {
        const CrossCurrencyHullWhiteModel m = model(0.01);
        const Time T = 3.0;
        const Real K = 1.12, N = 100.0;
        CrossCurrencyExposureEngine engine(m);
        engine.add(FXForward(K, T, N));
        const ExposurePaths cube = engine.simulate(settings(20000, true));
        const XvaReport none = xva_report(cube, inputs(0.006, 0.004, 0.0));
        EXPECT_NEAR(none.funding->fca.value, 0.0, 1e-12);
        EXPECT_NEAR(none.funding->fva_recursive.value, 0.0, 1e-12);
        EXPECT_LT(none.fca, -1e-3);

        const CrossCurrencyHullWhiteModel still = model(1e-9);
        CrossCurrencyExposureEngine known_rates(still);
        known_rates.add(FXForward(K, T, N));
        const ExposurePaths paths = known_rates.simulate(settings(20000, true));
        const Real H = 4.0;
        const XvaInputs in = inputs(0.006, 0.004, H);
        const XvaReport r = xva_report(paths, in);
        const std::vector<Real> weight = running_cost_weights(paths.times, in.counterparty, in.own, 1.0);
        Real fca = 0.0, fba = 0.0;
        for (std::size_t i = 0; i < paths.times.size() && paths.times[i] < T - 1e-9; ++i)
        {
            // min(V^+, H): the difference of two options.
            const Time t = paths.times[i];
            const Real unit = N * still.domestic().discount().discount(T), sd = kVolatility * std::sqrt(t);
            const Real F = still.forward_fx(T), shift = H * still.domestic().discount().discount(t) / unit;
            fca += in.borrowing_spread * weight[i] * unit * (black(F, K, sd, true) - black(F, K + shift, sd, true));
            fba -= in.lending_spread * weight[i] * unit * (black(F, K, sd, false) - black(F, K - shift, sd, false));
        }
        EXPECT_NEAR(r.funding->fca.value, fca, 3.5 * r.funding->fca.error);
        EXPECT_NEAR(r.funding->fba.value, fba, 3.5 * r.funding->fba.error);
        EXPECT_GT(std::abs(r.fca - fca), 5.0 * r.fca_error); // the lagged one
    }

    TEST(Funding, TheRecursionOnAnFxForwardIsItsQuadrature)
    {
        const CrossCurrencyHullWhiteModel m = model(1e-9);
        const Time T = 5.0;
        const Real K = 1.15, N = 100.0;
        for (const Real quantity : {1.0, -1.0})
            for (const auto &[borrowing, lending, H] :
                 {std::tuple{0.08, 0.01, 1e9}, std::tuple{0.05, 0.05, 1e9}, std::tuple{0.08, 0.01, 6.0}})
            {
                const bool collateral = H < 1e8;
                CrossCurrencyExposureEngine engine(m);
                engine.add(FXForward(K, T, N), quantity);
                const ExposurePaths cube = engine.simulate(settings(20000, collateral, 7));
                const XvaInputs in = inputs(borrowing, lending, collateral ? std::optional<Real>(H) : std::nullopt);
                const FundingDetail f = *xva_report(cube, in).funding;
                const Real exact = quadrature(m, cube.times, K, T, quantity * N, H, in);
                EXPECT_NEAR(f.fva_recursive.value, exact, 3.5 * f.fva_recursive.error)
                    << quantity << " " << borrowing << " " << lending << " " << H;
                // The difference, on the same paths, is far better known than
                // the FVA: the recursion is seen, and is the quadrature's.
                XvaInputs first = in;
                first.borrowing_spread *= 1e-6;
                first.lending_spread *= 1e-6;
                const Real linear = 1e6 * quadrature(m, cube.times, K, T, quantity * N, H, first);
                const Real moved = f.fva_recursive.value - f.fva.value;
                EXPECT_NEAR(moved, exact - linear, 0.05 * std::abs(exact - linear) + 0.35 * f.fva.error);
                EXPECT_GT(std::abs(exact - linear), f.fva.error);
            }
    }

    TEST(Funding, TheErrorIsTheDispersionBetweenSeeds)
    {
        const CrossCurrencyHullWhiteModel m = model(0.01);
        CrossCurrencyExposureEngine engine(m);
        engine.add(FXForward(1.12, 3.0, 100.0));
        engine.add_domestic(make_swap(0.0, 3.0, 0.041, 1, 4, 100.0, true));
        for (const bool collateral : {false, true})
        {
            constexpr int kSeeds = 40;
            const XvaInputs in = inputs(0.05, 0.01, collateral ? std::optional<Real>(3.0) : std::nullopt);
            Real sum = 0.0, sum2 = 0.0, variance = 0.0;
            for (int k = 0; k < kSeeds; ++k)
            {
                const Estimate f =
                    xva_report(engine.simulate(settings(400, collateral, 300 + static_cast<std::uint64_t>(k))), in)
                        .funding->fva_recursive;
                sum += f.value;
                sum2 += f.value * f.value;
                variance += f.error * f.error / kSeeds;
            }
            const Real mean = sum / kSeeds;
            const Real dispersion = std::sqrt((sum2 / kSeeds - mean * mean) * kSeeds / (kSeeds - 1.0));
            EXPECT_NEAR(dispersion / std::sqrt(variance), 1.0, 0.4) << collateral;
        }
    }

    TEST(Funding, RefusesWhatIsNotANettingSet)
    {
        ExposurePaths cube;
        const CreditCurve safe(0.0);
        EXPECT_THROW(recursive_fva(cube, {}, safe, safe, {}), InvalidInput);
        cube.times = {1.0, 2.0};
        cube.discount = {1.0, 1.0};
        cube.paths = 1;
        cube.discount_weight = {1.0, 1.0};
        cube.trade_values_today = {1.0};
        cube.trade_values = {{1.0, 1.0}};
        EXPECT_THROW(recursive_fva(cube, {1.0}, safe, safe, {}), InvalidInput);
        EXPECT_THROW(recursive_fva(cube, {}, safe, safe, {-3.0, 0.0}), InvalidInput);
        cube.measure = ExposureMeasure::Historical;
        EXPECT_THROW(recursive_fva(cube, {}, safe, safe, {}), InvalidInput);
    }
} // namespace quantModeling
