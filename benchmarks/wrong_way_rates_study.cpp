// Issue #154 C2, blueprint/wp/23-xva.md: the CVA of a counterparty whose hazard
// follows the level of rates, exp(a(t) + c R(t)), next to one whose hazard
// follows the value of the trades, exp(a(t) + b V(t)) (Hull & White 2012).
//
//   build/qm_wrong_way_rates_study [paths=50000] [threads=4]
//
// Prints Markdown: the ratio of the CVA to the independent CVA by portfolio.
// A made-up market: flat 3 % curve, Hull-White a = 3 %, sigma = 1 %, a
// counterparty at a flat 2 % hazard, LGD 60 %, a bank that never defaults.

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/instruments/rates/swap.hpp"
#include "quantModeling/risk/xva_report.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace
{
    using namespace quantModeling;

    constexpr Real kNotional = 10e6;
    constexpr Time kTenDays = 10.0 / 250.0, kTenor = 5.0;

    using Book = std::vector<std::pair<Time, bool>>; // tenor, payer

    ExposurePaths simulate(const HullWhiteCurveModel &m, const Book &book, std::size_t paths, Time mpor,
                           ThreadPool *pool)
    {
        HullWhiteExposureEngine engine(m);
        for (const auto &[tenor, payer] : book)
        {
            const Real par =
                value_swap(make_swap(0.0, tenor, 0.0, 1, 4), MultiCurve{m.discount(), m.projection()}).par_rate;
            engine.add(make_swap(0.0, tenor, par, 1, 4, kNotional, payer));
        }
        ExposureSimulationSettings s;
        s.paths = paths;
        s.keep_cashflows = true;
        s.grid.margin_period_of_risk = mpor;
        s.rate_level_tenor = kTenor;
        return engine.simulate(s, pool);
    }

    XvaInputs inputs(Real b, Real c, bool csa)
    {
        XvaInputs in;
        in.counterparty = CreditCurve(0.02);
        in.own = CreditCurve(0.0);
        in.lgd_counterparty = 0.6;
        in.wrong_way_b = b / kNotional;
        in.wrong_way_rates = c;
        if (csa)
        {
            in.csa = Csa{};
            in.csa->margin_period_of_risk = kTenDays;
        }
        return in;
    }
} // namespace

int main(int argc, char **argv)
{
    const std::size_t paths = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 50000;
    const int threads = argc > 2 ? std::atoi(argv[2]) : 4;
    ThreadPool pool;
    pool.start(static_cast<std::size_t>(std::max(threads - 1, 0)));
    const HullWhiteCurveModel m(0.03, 0.01, DiscountCurve(0.03));
    const std::vector<std::pair<std::string, Book>> books = {
        {"10Y payer", {{10.0, true}}},
        {"10Y receiver", {{10.0, false}}},
        {"payer 10Y, receiver 5Y", {{10.0, true}, {5.0, false}}}};
    const std::vector<std::pair<Real, Real>> cases = {{0, -100}, {0, -50}, {0, 50}, {0, 100}, {-10, 0}, {10, 0}};

    std::printf("%zu paths, notional 10 M a trade\n\n| Book | independent CVA", paths);
    for (const auto &[b, c] : cases)
        std::printf(b == 0.0 ? " | c = %g" : " | b = %g / 10 M", b == 0.0 ? c : b);
    std::printf(" |\n|---|---");
    for (std::size_t k = 0; k < cases.size(); ++k)
        std::printf("|---");
    std::printf("|\n");
    Real worst = 0.0;
    for (const bool csa : {false, true})
        for (const auto &[name, book] : books)
        {
            const ExposurePaths cube = simulate(m, book, paths, csa ? kTenDays : 0.0, &pool);
            const Estimate base = xva_report(cube, inputs(0.0, 0.0, csa), &pool).cva_independent;
            std::printf("| %s%s | %.0f ± %.0f", name.c_str(), csa ? ", ten-day CSA" : "", base.value, base.error);
            for (const auto &[b, c] : cases)
            {
                const Estimate cva = xva_report(cube, inputs(b, c, csa), &pool).cva;
                worst = std::max(worst, cva.error / std::abs(cva.value));
                std::printf(" | %.2f", cva.value / base.value);
            }
            std::printf(" |\n");
            std::fflush(stdout);
        }
    std::printf("\nLargest standard error of a CVA: %.1f %% of it.\n", 100.0 * worst);
    return 0;
}
