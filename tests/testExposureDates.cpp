#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/engines/xva/future_value.hpp"
#include "quantModeling/risk/collateral.hpp"
#include "quantModeling/risk/exposure_metrics.hpp"
#include "quantModeling/risk/xva.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

// The dates of the exposure grid and how the integrals over them are done
// (#886): the adjustments on the default grid against those on a fine one.

namespace quantModeling
{
    namespace
    {
        constexpr Time kTenDays = 10.0 / 250.0;
        constexpr Time kEps = 1e-9;

        bool on_grid(const std::vector<Time> &grid, Time t)
        {
            return std::any_of(grid.begin(), grid.end(), [t](Time g)
                               { return std::abs(g - t) < kEps; });
        }

        /// A trade worth nothing that puts dates on the grid.
        class DatesOnly final : public FutureValue
        {
          public:
            explicit DatesOnly(std::vector<Time> dates)
                : dates_(std::move(dates)) {}
            std::vector<Time> event_times() const override { return dates_; }
            Time maturity() const override { return dates_.back(); }
            Real value_today() const override { return 0.0; }
            void bind(const std::vector<Time> &) override {}
            Real value(std::size_t, const Real *) const override { return 0.0; }
            Real cashflow(std::size_t, const Real *) const override { return 0.0; }

          private:
            std::vector<Time> dates_;
        };

        /// The books of the xVA page, annual payments as there: one 10-year
        /// payer swap, or five swaps and a swaption that offset each other.
        void add_book(HullWhiteExposureEngine &engine, const HullWhiteCurveModel &m, bool balanced)
        {
            const MultiCurve curves{m.discount(), m.projection()};
            const auto swap = [&](Time start, Time tenor, bool payer, Real notional)
            {
                const Real par = value_swap(make_swap(start, tenor, 0.0, 1, 1), curves).par_rate;
                return make_swap(start, tenor, par, 1, 1, notional, payer);
            };
            engine.add(swap(0.0, 10.0, true, 100.0));
            if (!balanced)
                return;
            engine.add(swap(0.0, 10.0, false, 80.0));
            engine.add(swap(0.0, 5.0, true, 60.0));
            engine.add(swap(0.0, 7.0, false, 60.0));
            engine.add(swap(0.0, 2.0, false, 100.0));
            engine.add(Swaption{swap(2.0, 10.0, true, 50.0), 2.0});
        }

        struct Adjustments
        {
            Real cva = 0.0, dva = 0.0, fca = 0.0, fba = 0.0, epe = 0.0;
        };

        void add(Adjustments &sum, const Adjustments &one)
        {
            sum.cva += one.cva;
            sum.dva += one.dva;
            sum.fca += one.fca;
            sum.fba += one.fba;
            sum.epe += one.epe;
        }

        /// The adjustments read off some dates of a profile.
        Adjustments on_dates(const ExposureStatistics &s, const std::vector<Time> &dates)
        {
            ExposureProfile p;
            std::vector<Real> ee;
            for (const Time t : dates)
            {
                const auto it = std::lower_bound(s.times.begin(), s.times.end(), t - kEps);
                const std::size_t i = static_cast<std::size_t>(it - s.times.begin());
                EXPECT_TRUE(it != s.times.end() && std::abs(*it - t) < kEps) << t;
                p.times.push_back(s.times[i]);
                p.discounted_ee.push_back(s.discounted_ee[i]);
                p.discounted_ene.push_back(s.discounted_ene[i]);
            }
            const CreditCurve counterparty(0.02), own(0.012);
            return {cva_bilateral(p, counterparty, own, 0.6), dva(p, counterparty, own, 0.6),
                    fca(p, counterparty, own, 0.01), fba(p, counterparty, own, 0.005),
                    expected_positive_exposure(p.times, p.discounted_ee)};
        }
    } // namespace

    class DefaultGridWithACsa : public ::testing::TestWithParam<bool>
    {
    };

    TEST_P(DefaultGridWithACsa, IsWithinHalfAPercentOfAFineOne)
    {
        // #886, the four cases of the issue: with quarterly dates and each
        // period worth its last date, the CVA was 24 to 29 % too large under
        // a CSA (the ten days after a payment stood for a quarter) and 3 %
        // too small without (the value after a payment stood for the quarter
        // before it).
        const HullWhiteCurveModel m(0.05, 0.0128, DiscountCurve(0.04));
        ThreadPool pool;
        pool.start(4);
        const bool collateral = GetParam();
        for (const bool balanced : {false, true})
        {
            ExposureGridSettings coarse;
            coarse.margin_period_of_risk = collateral ? kTenDays : 0.0;
            HullWhiteExposureEngine book(m);
            add_book(book, m, balanced);
            const std::vector<Time> grid = book.grid(coarse);
            // Under a CSA the dates that only serve as lagged ones do not
            // report an exposure.
            std::vector<Time> dates = grid;
            if (collateral)
            {
                dates.clear();
                for (const MarginPeriod &period : margin_periods(grid, kTenDays))
                    dates.push_back(grid[period.date]);
            }

            // Simulated on 50 dates a year and those of the default grid:
            // the difference is that of the dates, not of the paths. The
            // moves over ten days of distant dates are independent, so
            // under a CSA a few dates still carry a noise that many do
            // not: four runs there.
            std::vector<Time> all = grid;
            for (int k = 1; k <= static_cast<int>(std::lround(50.0 * grid.back())); ++k)
                all.push_back(k / 50.0);
            std::sort(all.begin(), all.end());
            HullWhiteExposureEngine fine(m);
            add_book(fine, m, balanced);
            fine.add(std::make_unique<DatesOnly>(all));
            ExposureSimulationSettings settings;
            settings.paths = 10000;
            settings.grid = coarse;
            Adjustments got, want;
            for (const std::uint64_t seed : collateral ? std::vector<std::uint64_t>{1, 2, 3, 4} : std::vector<std::uint64_t>{1})
            {
                settings.seed = seed;
                ExposurePaths paths = fine.simulate(settings, &pool);
                if (collateral)
                {
                    Csa csa;
                    csa.margin_period_of_risk = kTenDays;
                    paths = collateralise(paths, csa);
                }
                const ExposureStatistics s = exposure_statistics(paths);
                EXPECT_GT(s.times.size(), 4 * dates.size());
                add(got, on_dates(s, dates));
                add(want, on_dates(s, s.times));
            }
            const auto same = [&](Real a, Real b, const char *what)
            {
                EXPECT_NEAR(a, b, 0.005 * std::abs(b))
                    << what << (balanced ? ", balanced book" : ", one swap")
                    << (collateral ? ", ten-day CSA, " : ", no collateral, ") << dates.size() << " dates";
            };
            same(got.cva, want.cva, "CVA");
            same(got.dva, want.dva, "DVA");
            same(got.fca, want.fca, "FCA");
            same(got.fba, want.fba, "FBA");
            same(got.epe, want.epe, "EPE");
        }
    }

    INSTANTIATE_TEST_SUITE_P(ExposureDates, DefaultGridWithACsa, ::testing::Bool());

    TEST(ExposureDates, EveryJumpHasADateOnEitherSide)
    {
        const std::vector<Time> events = {3.0, 4.37, 10.0};
        const Time day = 1.0 / 365.0;
        const std::vector<Time> open = exposure_grid(10.0, events);
        ExposureGridSettings csa;
        csa.margin_period_of_risk = kTenDays;
        const std::vector<Time> margined = exposure_grid(10.0, events, csa);
        for (const Time e : {3.0, 4.37})
        {
            for (const std::vector<Time> &grid : {open, margined})
            {
                EXPECT_TRUE(std::binary_search(grid.begin(), grid.end(), e)) << e;
                EXPECT_TRUE(on_grid(grid, e - day)) << e;
            }
            // Under a CSA the exposure jumps back when the margin has caught up.
            EXPECT_TRUE(on_grid(margined, e + kTenDays - day)) << e;
            EXPECT_TRUE(on_grid(margined, e + kTenDays + 0.5 * day)) << e;
        }
        EXPECT_EQ(margined.back(), 10.0);
    }

    TEST(ExposureDates, TradesWithDailyEventsKeepTheirGrid)
    {
        std::vector<Time> daily;
        for (int k = 1; k <= 365; ++k)
            daily.push_back(k / 365.0);
        ExposureGridSettings csa;
        csa.margin_period_of_risk = kTenDays;
        const std::size_t open = exposure_grid(1.0, daily).size();
        // At most the weekly and monthly dates between the days.
        EXPECT_LE(open, 365u + 4u + 12u);
        // Under a CSA, each date's lagged one as before, and nothing more.
        EXPECT_LE(exposure_grid(1.0, daily, csa).size(), 2u * open);
    }

    TEST(ExposureDates, TheWeightsOfTheDatesAreThoseOfThePeriodMeans)
    {
        const std::vector<Real> of_periods = {0.3, 1.1, 0.2, 2.0}, x = {5.0, -1.0, 4.0, 0.5};
        const std::vector<Real> of_dates = weights_of_dates(of_periods);
        Real by_period = 0.0, by_date = 0.0;
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            by_period += of_periods[i] * period_mean(i, [&x](std::size_t k)
                                                     { return x[k]; });
            by_date += of_dates[i] * x[i];
        }
        EXPECT_NEAR(by_date, by_period, 1e-15);
        EXPECT_NEAR(by_date, 0.3 * 5.0 + 1.1 * 2.0 + 0.2 * 1.5 + 2.0 * 2.25, 1e-15);
        EXPECT_TRUE(weights_of_dates(std::vector<Real>{}).empty());
    }
} // namespace quantModeling
