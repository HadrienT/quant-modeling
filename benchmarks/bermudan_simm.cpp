// SIMM on every path with a Bermudan, and on sensitivities to zero or to market
// rates (issue #154, S1 and S2; blueprint/wp/23-xva.md § #154 S1 and S2).
//
//   qm_bermudan_simm_bench [paths]
//
// Today's margin, the mean margin per path at 1, 3 and 5 years, beside the
// regression's (99 % over ten days), and the time of the simulation on one
// thread. A synthetic curve near 4 %: the order of the figures, not the site's.

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/hull_white_future_value.hpp"
#include "quantModeling/risk/initial_margin.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>

using namespace quantModeling;

int main(int argc, char **argv)
{
    const std::size_t count = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 5000;
    std::vector<Time> pillars;
    std::vector<Real> discounts;
    for (int k = 1; k <= 160; ++k)
    {
        const Time t = 0.25 * k;
        pillars.push_back(t);
        discounts.push_back(std::exp(-(0.035 + 0.006 * (1.0 - std::exp(-t / 5.0))) * t));
    }
    const HullWhiteCurveModel model(0.03, 0.01, DiscountCurve(pillars, discounts, CurveExtrapolation::FlatForward));
    const auto payer = [&](Time start, Time tenor, Real notional)
    {
        const Real par = value_swap(make_swap(start, tenor, 0.0, 2, 4), MultiCurve{model.discount(), model.projection()}).par_rate;
        return make_swap(start, tenor, par, 2, 4, notional, true);
    };
    const auto bermudan = [&](Time tenor)
    {
        BermudanSwaption b{payer(1.0, tenor, 1e7), {}};
        for (int k = 0; k < static_cast<int>(tenor); ++k)
            b.exercise_times.push_back(1.0 + k);
        return b;
    };
    struct Book
    {
        const char *name;
        std::function<void(HullWhiteExposureEngine &)> fill;
    };
    const std::vector<Book> books = {
        {"payer swap 10y", [&](auto &e)
         { e.add(payer(0.0, 10.0, 1e7)); }},
        {"payer swap 7y", [&](auto &e)
         { e.add(payer(0.0, 7.0, 1e7)); }},
        {"swaption 1y x 9y", [&](auto &e)
         { e.add(Swaption{payer(1.0, 9.0, 1e7), 1.0}); }},
        {"Bermudan 10y nc 1y", [&](auto &e)
         { e.add(bermudan(9.0)); }},
        {"sold Bermudan", [&](auto &e)
         { e.add(bermudan(9.0), -1.0); }},
        {"Bermudan less swap", [&](auto &e)
         { e.add(bermudan(9.0)); e.add(payer(1.0, 9.0, 1e7), -0.5); }},
        {"10y less 5y swap", [&](auto &e)
         { e.add(payer(0.0, 10.0, 1e7)); e.add(payer(0.0, 5.0, 1.8e7), -1.0); }}};
    const Time mpor = 10.0 / 250.0;
    std::printf("%zu paths\n%-20s %-10s %10s %10s %10s %10s %10s %10s %7s\n", count, "book", "margin", "today", "delta", "vega",
                "curvature", "1y", "3y", "s");
    for (const Book &book : books)
    {
        for (const char *kind : {"regression", "zero", "market"})
        {
            HullWhiteExposureEngine engine(model);
            book.fill(engine);
            ExposureSimulationSettings settings;
            settings.paths = count;
            settings.keep_cashflows = true;
            settings.grid.margin_period_of_risk = mpor;
            const bool simm = kind[0] != 'r';
            settings.simm = simm;
            settings.simm_rates = kind[0] == 'm' ? SimmRates::Market : SimmRates::Zero;
            const auto start = std::chrono::steady_clock::now();
            const ExposurePaths paths = engine.simulate(settings);
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const InitialMargin margin = simm ? simm_initial_margin(paths, mpor) : DynamicInitialMargin::fit(paths, mpor).margin(paths);
            const auto at = [&](Time t)
            {
                std::size_t r = 0;
                while (margin.times[r] < t - 1e-9)
                    ++r;
                return margin.expected[r];
            };
            std::printf("%-20s %-10s %10.0f %10.0f %10.0f %10.0f %10.0f %10.0f %7.2f\n", book.name, kind, margin.today,
                        paths.simm_today.delta, paths.simm_today.vega, paths.simm_today.curvature, at(1.0), at(3.0), seconds);
        }
    }
    return 0;
}
