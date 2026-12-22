#include "support/xva_book.hpp"

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/xva/exposure_engine.hpp"
#include "quantModeling/risk/xva.hpp"
#include "quantModeling/risk/xva_report.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

// Lot X3 of blueprint/wp/23-xva.md: CVA and DVA of a netting set from the
// simulated cube, with their Monte-Carlo errors and the share of each trade.

namespace quantModeling
{
    namespace
    {
        constexpr Time kTenDays = 10.0 / 250.0;

        HullWhiteCurveModel model()
        {
            return HullWhiteCurveModel(0.03, 0.01, DiscountCurve(0.03));
        }

        InterestRateSwap swap(const HullWhiteCurveModel &m, Time tenor, bool payer, Real notional)
        {
            const MultiCurve curves{m.discount(), m.projection()};
            const Real par = value_swap(make_swap(0.0, tenor, 0.0), curves).par_rate;
            return make_swap(0.0, tenor, par, 1, 4, notional, payer);
        }

        /// A payer 10Y of 100, a receiver 10Y of 60 that partly hedges it,
        /// and a payer 5Y of 50. `side` = -1 is the same book seen from the
        /// counterparty.
        ExposurePaths book(const HullWhiteCurveModel &m, std::size_t paths = 5000, Real side = 1.0,
                           std::uint64_t seed = 42, Time mpor = 0.0)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(swap(m, 10.0, true, 100.0), side);
            engine.add(swap(m, 10.0, false, 60.0), side);
            engine.add(swap(m, 5.0, true, 50.0), side);
            ExposureSimulationSettings settings;
            settings.paths = paths;
            settings.seed = seed;
            settings.grid.margin_period_of_risk = mpor;
            return engine.simulate(settings);
        }

        XvaInputs inputs()
        {
            XvaInputs in;
            in.counterparty = CreditCurve({2.0, 10.0}, {0.02, 0.035}); // a BBB-like curve
            in.own = CreditCurve(0.012);
            in.lgd_counterparty = 0.6;
            in.lgd_own = 0.55;
            return in;
        }
    } // namespace

    TEST(XvaReport, CvaAndDvaAreTheIntegralsOfTheExposureProfile)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m);
        const XvaInputs in = inputs();
        const XvaReport r = xva_report(paths, in);

        // The path-by-path estimate is the integral of the mean profile.
        const ExposureProfile profile = r.exposure.profile();
        EXPECT_NEAR(r.cva.value, cva_bilateral(profile, in.counterparty, in.own, in.lgd_counterparty), 1e-12);
        EXPECT_NEAR(r.dva.value, dva(profile, in.counterparty, in.own, in.lgd_own), 1e-12);
        EXPECT_LT(r.cva.value, 0.0);
        EXPECT_GT(r.dva.value, 0.0);
        EXPECT_GT(r.cva.error, 0.0);
        EXPECT_LT(r.cva.error, 0.1 * std::abs(r.cva.value));
        // First to default: the bank may default first, which removes scenarios.
        EXPECT_LT(r.cva_unilateral, r.cva.value);
    }

    TEST(XvaReport, CvaOfOneSideIsDvaOfTheOther)
    {
        // Same book, same paths, seen from each side (blueprint §7.4).
        const HullWhiteCurveModel m = model();
        const XvaInputs bank = inputs();
        XvaInputs counterparty = bank;
        std::swap(counterparty.counterparty, counterparty.own);
        std::swap(counterparty.lgd_counterparty, counterparty.lgd_own);

        const XvaReport b = xva_report(book(m), bank);
        const XvaReport c = xva_report(book(m, 5000, -1.0), counterparty);
        EXPECT_NEAR(b.cva.value, -c.dva.value, 1e-12);
        EXPECT_NEAR(b.dva.value, -c.cva.value, 1e-12);
        EXPECT_NEAR(b.cva.error, c.dva.error, 1e-12);
    }

    TEST(XvaReport, NoDefaultNoAdjustment)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 1000);
        XvaInputs in = inputs();
        in.counterparty = CreditCurve(0.0);
        const XvaReport no_counterparty_risk = xva_report(paths, in);
        EXPECT_DOUBLE_EQ(no_counterparty_risk.cva.value, 0.0);
        EXPECT_DOUBLE_EQ(no_counterparty_risk.cva_rule_of_thumb, 0.0);
        EXPECT_GT(no_counterparty_risk.dva.value, 0.0);

        in = inputs();
        in.own = CreditCurve(0.0);
        const XvaReport default_free_bank = xva_report(paths, in);
        EXPECT_DOUBLE_EQ(default_free_bank.dva.value, 0.0);
        EXPECT_NEAR(default_free_bank.cva.value, default_free_bank.cva_unilateral, 1e-13);
        // Linear in the loss given default.
        XvaInputs half = in;
        half.lgd_counterparty = 0.3;
        EXPECT_NEAR(xva_report(paths, half).cva.value, 0.5 * default_free_bank.cva.value, 1e-13);
    }

    TEST(XvaReport, MonteCarloErrorIsTheDispersionBetweenSeeds)
    {
        const HullWhiteCurveModel m = model();
        const XvaInputs in = inputs();
        const XvaReport a = xva_report(book(m, 4000, 1.0, 1), in);
        const XvaReport b = xva_report(book(m, 4000, 1.0, 2), in);
        EXPECT_NE(a.cva.value, b.cva.value);
        EXPECT_NEAR(a.cva.value, b.cva.value, 4.0 * std::hypot(a.cva.error, b.cva.error));
        EXPECT_NEAR(a.dva.value, b.dva.value, 4.0 * std::hypot(a.dva.error, b.dva.error));
        // Four times the paths, half the error.
        const XvaReport large = xva_report(book(m, 16000, 1.0, 1), in);
        EXPECT_NEAR(a.cva.error / large.cva.error, 2.0, 0.15);
    }

    TEST(XvaReport, SharesOfEachTrade)
    {
        const HullWhiteCurveModel m = model();
        const XvaReport r = xva_report(book(m), inputs());
        ASSERT_EQ(r.contributions.size(), 3u);

        // Marginal (Euler) shares add up to the CVA of the netting set.
        Real marginal = 0.0, standalone = 0.0;
        for (const TradeContribution &c : r.contributions)
        {
            marginal += c.marginal_cva;
            standalone += c.standalone_cva;
            EXPECT_LT(c.standalone_cva, 0.0);
        }
        EXPECT_NEAR(marginal, r.cva.value, 1e-12);
        // Netting: the set costs less than its trades taken one by one.
        EXPECT_GT(r.cva.value, standalone);

        // The 10Y payer and the 10Y receiver hedge each other: whichever is
        // added last reduces the CVA of what is already there, so both have
        // a positive incremental CVA although each has a cost on its own.
        // CVA({payer, receiver, 5Y}) > CVA({receiver, 5Y}) and > CVA({payer, 5Y}).
        EXPECT_GT(r.contributions[0].incremental_cva, 0.0);
        EXPECT_GT(r.contributions[1].incremental_cva, 0.0);
        // The 5Y payer adds to the net payer position: it costs.
        EXPECT_LT(r.contributions[2].incremental_cva, 0.0);
        // Marginal shares need not have the sign of the incremental ones, but
        // the hedge that is smaller than what it hedges has a positive share.
        EXPECT_GT(r.contributions[1].marginal_cva, 0.0);
        EXPECT_LT(r.contributions[0].marginal_cva, 0.0);
        // A trade's incremental cost never exceeds its stand-alone cost.
        for (const TradeContribution &c : r.contributions)
            EXPECT_GE(c.incremental_cva, c.standalone_cva - 1e-12);
    }

    TEST(XvaReport, SubsetOfTradesAndSingleTrade)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 2000);
        XvaInputs in = inputs();
        in.trades = {0};
        const XvaReport alone = xva_report(paths, in);
        ASSERT_EQ(alone.contributions.size(), 1u);
        // Alone, the three notions coincide.
        EXPECT_NEAR(alone.contributions[0].standalone_cva, alone.cva.value, 1e-12);
        EXPECT_NEAR(alone.contributions[0].incremental_cva, alone.cva.value, 1e-12);
        EXPECT_NEAR(alone.contributions[0].marginal_cva, alone.cva.value, 1e-12);
        // And it is the stand-alone figure reported inside the full set.
        in.trades = {};
        EXPECT_NEAR(xva_report(paths, in).contributions[0].standalone_cva, alone.cva.value, 1e-12);
    }

    TEST(XvaReport, RuleOfThumbGivesTheOrderOfMagnitude)
    {
        // CVA ≈ -spread × EPE × T (blueprint §7.2), unilateral, one swap.
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        engine.add(swap(m, 5.0, true, 100.0));
        ExposureSimulationSettings settings;
        settings.paths = 10000;
        XvaInputs in;
        in.counterparty = CreditCurve(0.02 / 0.6); // 200 bp at 40 % recovery
        const XvaReport r = xva_report(engine.simulate(settings), in);
        EXPECT_NEAR(r.cva_rule_of_thumb / r.cva.value, 1.0, 0.12);
        EXPECT_NEAR(r.cva.value, r.cva_unilateral, 1e-13); // default-free bank
    }

    TEST(XvaReport, CollateralShrinksTheAdjustments)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 5000, 1.0, 42, kTenDays);
        XvaInputs in = inputs();
        const XvaReport open = xva_report(paths, in);

        Csa csa;
        csa.margin_period_of_risk = kTenDays;
        in.csa = csa;
        const XvaReport collateralised = xva_report(paths, in);
        EXPECT_LT(std::abs(collateralised.cva.value), 0.5 * std::abs(open.cva.value));
        EXPECT_LT(collateralised.dva.value, 0.5 * open.dva.value);
        EXPECT_LT(collateralised.cva.value, 0.0); // small, not zero: the margin period of risk
        // No exact allocation under a CSA; the incremental CVA still exists.
        for (const TradeContribution &c : collateralised.contributions)
        {
            EXPECT_TRUE(std::isnan(c.marginal_cva));
            EXPECT_TRUE(std::isfinite(c.incremental_cva));
        }
        // A threshold lets exposure build up again.
        in.csa->threshold_counterparty = 2.0;
        EXPECT_LT(xva_report(paths, in).cva.value, collateralised.cva.value);
    }

    TEST(XvaReport, FundingAdjustments)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 2000);
        XvaInputs in = inputs();
        EXPECT_DOUBLE_EQ(xva_report(paths, in).fca, 0.0);
        in.borrowing_spread = 0.008;
        in.lending_spread = 0.003;
        const XvaReport r = xva_report(paths, in);
        EXPECT_LT(r.fca, 0.0);
        EXPECT_GT(r.fba, 0.0);
    }

    TEST(XvaReport, RefusesHistoricalScenariosAndBadInputs)
    {
        const HullWhiteCurveModel m = model();
        HullWhiteExposureEngine engine(m);
        engine.add(swap(m, 5.0, true, 100.0));
        ExposureSimulationSettings settings;
        settings.paths = 200;
        settings.historical = HistoricalRateDynamics{0.2, 0.03, 0.008};
        EXPECT_THROW(xva_report(engine.simulate(settings), inputs()), InvalidInput);

        const ExposurePaths paths = book(m, 200);
        XvaInputs in = inputs();
        in.lgd_counterparty = 1.4;
        EXPECT_THROW(xva_report(paths, in), InvalidInput);
        in = inputs();
        in.trades = {7};
        EXPECT_THROW(xva_report(paths, in), InvalidInput);
        // A CSA needs the lagged dates on the grid.
        in = inputs();
        in.csa = Csa{};
        EXPECT_THROW(xva_report(paths, in), InvalidInput);
    }

    // ── Lot X5: margin and capital ───────────────────────────────────────────

    namespace
    {
        /// The three swaps of book(), as SA-CCR describes them.
        std::vector<sa_ccr::Trade> book_trades()
        {
            const auto trade = [](Time tenor, bool payer, Real notional)
            {
                sa_ccr::Trade t;
                t.subclass = sa_ccr::SubClass::InterestRate;
                t.hedging_set = "USD";
                t.notional = notional;
                t.long_primary_risk_factor = payer;
                t.maturity = tenor;
                t.end = tenor;
                return t;
            };
            return {trade(10.0, true, 100.0), trade(10.0, false, 60.0), trade(5.0, true, 50.0)};
        }

        XvaInputs margined_inputs()
        {
            XvaInputs in = inputs();
            Csa csa;
            csa.margin_period_of_risk = kTenDays;
            in.csa = csa;
            in.borrowing_spread = 0.006;
            in.lending_spread = 0.002;
            in.initial_margin_spread = 0.006;
            return in;
        }
    } // namespace

    TEST(XvaReport, InitialMarginTurnsTheCvaIntoAnMva)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 10000, 1.0, 42, kTenDays);
        const XvaInputs variation_only = margined_inputs();
        XvaInputs with_margin = variation_only;
        with_margin.initial_margin = DimSettings{};

        const XvaReport vm = xva_report(paths, variation_only);
        const XvaReport im = xva_report(paths, with_margin);
        EXPECT_EQ(vm.mva, 0.0);
        EXPECT_EQ(vm.initial_margin_today, 0.0);
        EXPECT_GT(im.initial_margin_today, 0.0);
        ASSERT_EQ(im.expected_initial_margin.size(), im.exposure.times.size());

        // The margin covers 99 % of the ten-day move: what is left of the
        // counterparty risk is a fraction of what variation margin left...
        EXPECT_LT(im.cva.value, 0.0);
        EXPECT_GT(im.cva.value, 0.05 * vm.cva.value);
        EXPECT_LT(im.dva.value, 0.05 * vm.dva.value);
        // ...and its price is the funding of the margin posted, which here
        // costs more than the CVA it removes.
        EXPECT_LT(im.mva, 0.0);
        EXPECT_GT(-im.mva, im.cva.value - vm.cva.value);
        // Segregated margin funds nothing: FCA and FBA are unchanged.
        EXPECT_DOUBLE_EQ(im.fca, vm.fca);
        EXPECT_DOUBLE_EQ(im.fba, vm.fba);
        // Each trade still has its figures, under its own margin.
        for (const TradeContribution &c : im.contributions)
        {
            EXPECT_TRUE(std::isfinite(c.standalone_cva));
            EXPECT_TRUE(std::isfinite(c.incremental_cva));
            EXPECT_LE(c.standalone_cva, 0.0);
        }

        // The margin earns what it costs to fund: no MVA.
        with_margin.initial_margin_spread = 0.0;
        EXPECT_EQ(xva_report(paths, with_margin).mva, 0.0);
        // Anchored on an amount computed elsewhere, twice the model's: twice
        // the MVA.
        with_margin.initial_margin_spread = 0.006;
        with_margin.initial_margin->im_today = 2.0 * im.initial_margin_today;
        EXPECT_NEAR(xva_report(paths, with_margin).mva, 2.0 * im.mva, 1e-9 * std::abs(im.mva));

        // Initial margin without variation margin is not a set-up.
        XvaInputs open = inputs();
        open.initial_margin = DimSettings{};
        EXPECT_THROW(xva_report(book(m, 500), open), InvalidInput);
    }

    TEST(XvaReport, ColvaAndKva)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 5000, 1.0, 42, kTenDays);
        XvaInputs in = margined_inputs();
        EXPECT_EQ(xva_report(paths, in).colva, 0.0); // the CSA pays the discount rate
        EXPECT_EQ(xva_report(paths, in).kva, 0.0);   // no capital inputs
        EXPECT_FALSE(xva_report(paths, in).capital.has_value());

        // A CSA paying 20 bp under the discount rate. The book is at par
        // today and its expected value drifts: whichever side holds the
        // collateral on average earns or loses those 20 bp.
        in.collateral_spread = -0.002;
        const Real gain = xva_report(paths, in).colva;
        in.collateral_spread = 0.002;
        EXPECT_DOUBLE_EQ(xva_report(paths, in).colva, -gain);
        EXPECT_NE(gain, 0.0);
        // No CSA, no collateral.
        XvaInputs open = inputs();
        open.collateral_spread = 0.002;
        EXPECT_EQ(xva_report(book(m, 500), open).colva, 0.0);

        CapitalInputs capital;
        capital.trades = book_trades();
        capital.pd = 0.02;
        capital.sector = ba_cva::Sector::Financial;
        capital.quality = ba_cva::CreditQuality::InvestmentGrade;
        open.capital = capital;
        const XvaReport uncollateralised = xva_report(book(m, 5000), open);
        ASSERT_TRUE(uncollateralised.capital.has_value());
        EXPECT_LT(uncollateralised.kva, 0.0);
        EXPECT_GT(uncollateralised.capital->ead_today, 0.0);

        // Under the CSA: the margined SA-CCR, a fraction of the capital.
        in.capital = capital;
        in.capital->margin = sa_ccr::MarginAgreement{0.0, 0.0, 0.0, kTenDays};
        const XvaReport margined = xva_report(paths, in);
        EXPECT_LT(margined.kva, 0.0);
        EXPECT_GT(margined.kva, 0.6 * uncollateralised.kva);
        // With initial margin on top: less again.
        in.initial_margin = DimSettings{};
        EXPECT_GT(xva_report(paths, in).kva, margined.kva);
        // A higher return required on capital costs proportionally more.
        open.cost_of_capital = 0.15;
        EXPECT_NEAR(xva_report(book(m, 5000), open).kva, 1.5 * uncollateralised.kva,
                    1e-12 * std::abs(uncollateralised.kva));

        // The capital inputs must describe the netted trades.
        open.capital->trades.pop_back();
        EXPECT_THROW(xva_report(book(m, 500), open), InvalidInput);
        open = inputs();
        open.cost_of_capital = -0.1;
        EXPECT_THROW(xva_report(book(m, 500), open), InvalidInput);
    }

    // ── Lot X9: every adjustment with its Monte-Carlo error ──────────────────

    namespace
    {
        struct Dispersion
        {
            std::vector<Real> values;
            Real reported = 0.0;
            void add(Real value, Real error)
            {
                values.push_back(value);
                reported += error;
            }
            /// Standard deviation between the runs over the mean reported error.
            Real ratio() const
            {
                const Real count = static_cast<Real>(values.size());
                Real mean = 0.0, variance = 0.0;
                for (const Real v : values)
                    mean += v / count;
                for (const Real v : values)
                    variance += (v - mean) * (v - mean) / (count - 1.0);
                return std::sqrt(variance) / (reported / count);
            }
        };
    } // namespace

    TEST(XvaReport, TheErrorOfEachAdjustmentIsItsDispersionBetweenSeeds)
    {
        const HullWhiteCurveModel m = model();
        // Uncollateralised: funding both ways, capital by both methods.
        XvaInputs open = inputs();
        open.borrowing_spread = 0.008;
        open.lending_spread = 0.003;
        CapitalInputs capital;
        capital.trades = book_trades();
        capital.pd = 0.02;
        open.capital = capital;
        XvaInputs internal = open;
        internal.capital->method = ExposureMethod::InternalModel;
        // Under a CSA that pays 20 bp over the discount rate, with initial
        // margin.
        XvaInputs margined = margined_inputs();
        margined.collateral_spread = 0.002;
        margined.initial_margin = DimSettings{};
        margined.initial_margin_spread = 0.006;

        Dispersion fca, fba, fva, kva, kva_internal, epe, eepe, pfe, colva, mva;
        const std::size_t runs = 24;
        std::size_t peak = 0;
        for (std::uint64_t seed = 1; seed <= runs; ++seed)
        {
            const ExposurePaths paths = book(m, 2000, 1.0, seed);
            const XvaReport r = xva_report(paths, open);
            fca.add(r.fca, r.fca_error);
            fba.add(r.fba, r.fba_error);
            fva.add(r.fca + r.fba, r.fva_error);
            kva.add(r.kva, r.kva_error);
            epe.add(r.exposure.epe, r.exposure.epe_error);
            eepe.add(r.exposure.eepe, r.exposure.eepe_error);
            if (seed == 1)
                peak = static_cast<std::size_t>(
                    std::max_element(r.exposure.pfe.begin(), r.exposure.pfe.end()) -
                    r.exposure.pfe.begin());
            pfe.add(r.exposure.pfe[peak], r.exposure.pfe_error[peak]);
            const XvaReport i = xva_report(paths, internal);
            kva_internal.add(i.kva, i.kva_error);

            const XvaReport c = xva_report(book(m, 2000, 1.0, seed, kTenDays), margined);
            colva.add(c.colva, c.colva_error);
            mva.add(c.mva, c.mva_error);
        }
        // Measured over forty runs: every ratio between 0.91 and 1.06, the
        // MVA's 1.13. Twenty-four give a standard deviation to about 15 %; the batch
        // errors (EPE, Effective EPE, KVA) are themselves estimates.
        for (const Dispersion *d : {&fca, &fba, &fva, &colva})
        {
            EXPECT_GT(d->ratio(), 0.7);
            EXPECT_LT(d->ratio(), 1.4);
        }
        for (const Dispersion *d : {&kva, &kva_internal, &epe, &eepe, &pfe})
        {
            EXPECT_GT(d->ratio(), 0.6);
            EXPECT_LT(d->ratio(), 1.6);
        }
        // The MVA's error is conditional on the fitted margin model: between
        // seeds the regression moves too, and the dispersion is larger.
        EXPECT_GT(mva.ratio(), 0.7);
        EXPECT_LT(mva.ratio(), 1.8);
        // The error of the sum is not the sum of the errors: the cost and
        // the benefit come from opposite scenarios.
        EXPECT_LT(fva.reported, fca.reported + fba.reported);
    }

    // ── Item P1 of §20: the trades' shares and the profiles, with errors ─────

    TEST(XvaReport, TheSharesOfEachTradeAndTheProfilesCarryTheirErrorBetweenSeeds)
    {
        const HullWhiteCurveModel m = model();
        XvaInputs open = inputs();
        CapitalInputs capital;
        capital.trades = book_trades();
        capital.pd = 0.02;
        open.capital = capital;
        XvaInputs internal = open;
        internal.capital->method = ExposureMethod::InternalModel;
        XvaInputs margined = margined_inputs();
        margined.initial_margin = DimSettings{};

        // 3 trades x (stand-alone, incremental, marginal) without a CSA,
        // 3 x (stand-alone, incremental) under the CSA with initial margin.
        std::vector<Dispersion> open_shares(9), margined_shares(6);
        Dispersion unilateral, ead, ead_internal, margin, regression_mva;
        // The regression margin's profile at two, five and eight years.
        const std::array<Time, 3> margin_dates = {2.0, 5.0, 8.0};
        std::array<Dispersion, 3> regression_margin;
        const std::size_t runs = 24;
        for (std::uint64_t seed = 1; seed <= runs; ++seed)
        {
            const ExposurePaths paths = book(m, 2000, 1.0, seed);
            const XvaReport r = xva_report(paths, open);
            ASSERT_EQ(r.contributions.size(), 3u);
            for (std::size_t j = 0; j < 3; ++j)
            {
                const TradeContribution &c = r.contributions[j];
                open_shares[3 * j].add(c.standalone_cva, c.standalone_cva_error);
                open_shares[3 * j + 1].add(c.incremental_cva, c.incremental_cva_error);
                open_shares[3 * j + 2].add(c.marginal_cva, c.marginal_cva_error);
            }
            unilateral.add(r.cva_unilateral, r.cva_unilateral_error);
            // Two years in, where the 5Y payer still runs.
            const std::size_t at = static_cast<std::size_t>(
                std::lower_bound(r.capital->times.begin(), r.capital->times.end(), 2.0 - 1e-9) -
                r.capital->times.begin());
            ead.add(r.capital->expected_ead[at], r.capital->expected_ead_error[at]);
            const XvaReport i = xva_report(paths, internal);
            ead_internal.add(i.capital->expected_ead[at], i.capital->expected_ead_error[at]);

            const XvaReport c = xva_report(book(m, 2000, 1.0, seed, kTenDays), margined);
            for (std::size_t j = 0; j < 3; ++j)
            {
                margined_shares[2 * j].add(c.contributions[j].standalone_cva,
                                           c.contributions[j].standalone_cva_error);
                margined_shares[2 * j + 1].add(c.contributions[j].incremental_cva,
                                               c.contributions[j].incremental_cva_error);
                EXPECT_TRUE(std::isnan(c.contributions[j].marginal_cva_error));
            }
            ASSERT_EQ(c.expected_initial_margin_error.size(), c.expected_initial_margin.size());
            const auto date_of = [&c](Time t)
            {
                return static_cast<std::size_t>(
                    std::lower_bound(c.exposure.times.begin(), c.exposure.times.end(), t - 1e-9) -
                    c.exposure.times.begin());
            };
            const std::size_t date = date_of(2.0);
            for (std::size_t k = 0; k < margin_dates.size(); ++k)
            {
                const std::size_t at_k = date_of(margin_dates[k]);
                regression_margin[k].add(c.expected_initial_margin[at_k], c.expected_initial_margin_error[at_k]);
            }
            regression_mva.add(c.mva, c.mva_error);

            // SIMM on every path: the margin is a function of the path alone
            // (measured 1.02).
            HullWhiteExposureEngine engine(m);
            const Real par =
                value_swap(make_swap(0.0, 10.0, 0.0, 1, 1), MultiCurve{m.discount(), m.projection()})
                    .par_rate;
            engine.add(make_swap(0.0, 10.0, par, 1, 1, 100.0, true));
            engine.add(make_swap(0.0, 10.0, par, 1, 1, 40.0, false));
            ExposureSimulationSettings settings;
            settings.paths = 2000;
            settings.seed = seed;
            settings.keep_cashflows = true;
            settings.simm = true;
            settings.grid.margin_period_of_risk = kTenDays;
            XvaInputs per_path = margined;
            per_path.margin_model = XvaInputs::MarginModel::SimmPerPath;
            const XvaReport s = xva_report(engine.simulate(settings), per_path);
            margin.add(s.expected_initial_margin[date], s.expected_initial_margin_error[date]);
        }
        // With 24 runs the standard deviation between them is known to
        // about 1 / sqrt(2 x 23) = 15 %: three of those around 1 is
        // [0.56, 1.44]. Measured: 1.04 to 1.10 for the nine shares, 1.04 for
        // the unilateral CVA, 0.99 for the SA-CCR EAD at two years.
        for (const Dispersion &d : open_shares)
        {
            EXPECT_GT(d.ratio(), 0.56);
            EXPECT_LT(d.ratio(), 1.44);
        }
        EXPECT_GT(unilateral.ratio(), 0.56);
        EXPECT_LT(unilateral.ratio(), 1.44);
        EXPECT_GT(ead.ratio(), 0.56);
        EXPECT_LT(ead.ratio(), 1.44);
        // By batch means, the reported error is itself an estimate (32
        // batches), as for the KVA above: measured 0.97.
        EXPECT_GT(ead_internal.ratio(), 0.5);
        EXPECT_LT(ead_internal.ratio(), 1.6);
        // Under initial margin the errors are conditional on each subset's
        // margin model, fitted on the same paths (measured 0.73 to 0.96).
        for (const Dispersion &d : margined_shares)
        {
            EXPECT_GT(d.ratio(), 0.56);
            EXPECT_LT(d.ratio(), 1.44);
        }
        EXPECT_GT(margin.ratio(), 0.56);
        EXPECT_LT(margin.ratio(), 1.44);
        // The regression's margin profile and its MVA: the error holds the
        // regression's own noise, each path's influence on the fitted
        // coefficients (the delta method, #154 P1). Measured 0.86, 0.69 and
        // 1.15 at two, five and eight years, MVA 1.03 (on 96 seeds 0.94,
        // 0.94, 0.99 and 1.11); the dispersion of D IM alone gave 15.7, 2.1
        // and 2.1, its error conditional on the fitted model.
        for (const Dispersion &d : regression_margin)
        {
            EXPECT_GT(d.ratio(), 0.56);
            EXPECT_LT(d.ratio(), 1.44);
        }
        EXPECT_GT(regression_mva.ratio(), 0.56);
        EXPECT_LT(regression_mva.ratio(), 1.44);

        // The incremental CVA's error is that of the paired difference: for
        // the small 5Y payer, well below the netting set's own CVA error,
        // which two independent estimates could not go below.
        const XvaReport r = xva_report(book(m, 2000), open);
        EXPECT_LT(r.contributions[2].incremental_cva_error, 0.5 * r.cva.error);
    }

    TEST(XvaReport, NoSpreadNoErrorAndFourTimesThePathsHalveIt)
    {
        const HullWhiteCurveModel m = model();
        XvaInputs in = inputs();
        const XvaReport none = xva_report(book(m, 2000), in);
        EXPECT_EQ(none.fca_error, 0.0);
        EXPECT_EQ(none.fba_error, 0.0);
        EXPECT_EQ(none.colva_error, 0.0);
        EXPECT_EQ(none.mva_error, 0.0);
        EXPECT_EQ(none.kva_error, 0.0);
        in.borrowing_spread = in.lending_spread = 0.005;
        const XvaReport small = xva_report(book(m, 4000), in);
        const XvaReport large = xva_report(book(m, 16000), in);
        EXPECT_NEAR(small.fca_error / large.fca_error, 2.0, 0.15);
        EXPECT_NEAR(small.exposure.pfe_error[20] / large.exposure.pfe_error[20], 2.0, 0.5);
        // Too few paths for two batches: no batch error, and no crash.
        EXPECT_EQ(xva_report(book(m, 12), in).exposure.epe_error, 0.0);
    }

    // ── #824: whose margin each figure reads ─────────────────────────────────

    namespace
    {
        namespace xb = test_support::xva_book;

        /// The book of xva_book.hpp, or the counterparty's view of it, with
        /// SIMM on every path.
        ExposurePaths option_book(Real side)
        {
            static const HullWhiteCurveModel m = xb::model();
            HullWhiteExposureEngine engine(m);
            engine.add(xb::swap(m, 0.0, 10.0, true), side);
            engine.add(Swaption{xb::swap(m, 2.0, 5.0, true, 0.002), 2.0}, 2.0 * side);
            engine.add(Swaption{xb::swap(m, 3.0, 4.0, false, -0.001), 3.0}, -0.5 * side);
            ExposureSimulationSettings s;
            s.paths = 3000;
            s.seed = 824;
            s.keep_cashflows = true;
            s.simm = true;
            s.grid.margin_period_of_risk = kTenDays;
            return engine.simulate(s);
        }

        std::vector<sa_ccr::Trade> option_book_trades()
        {
            const HullWhiteCurveModel m = xb::model();
            return {xb::regulatory(m, xb::swap(m, 0.0, 10.0, true), 0.0, 1.0),
                    xb::regulatory(m, xb::swap(m, 2.0, 5.0, true, 0.002), 2.0, 2.0),
                    xb::regulatory(m, xb::swap(m, 3.0, 4.0, false, -0.001), 3.0, -0.5)};
        }

        XvaInputs option_book_inputs(XvaInputs::MarginModel model, Real wrong_way_b)
        {
            XvaInputs in = margined_inputs();
            in.collateral.cashflows = MarginPeriodCashflows::Withheld;
            in.collateral_spread = 0.003;
            in.initial_margin = DimSettings{};
            in.margin_model = model;
            in.wrong_way_b = wrong_way_b;
            in.capital = xb::capital(option_book_trades(), ExposureMethod::SaCcr);
            in.capital->margin = xb::agreement(*in.csa);
            in.cost_of_capital = 0.12;
            return in;
        }
    } // namespace

    TEST(XvaReport, EachFigureReadsItsOwnSideOfTheMargin)
    {
        // Take a fifth off one side and see what moves: CVA, EE, PFE, the trades'
        // shares and KVA read the margin received; DVA, ENE and MVA the
        // margin posted; FCA, FBA and ColVA neither.
        const ExposurePaths paths = option_book(1.0);
        ExposurePaths less_posted = paths, less_received = paths;
        for (Real &x : less_posted.simm_posted)
            x *= 0.8;
        less_posted.simm_today_posted.delta *= 0.8;
        less_posted.simm_today_posted.vega *= 0.8;
        less_posted.simm_today_posted.curvature *= 0.8;
        for (Real &x : less_received.simm)
            x *= 0.8;
        less_received.simm_today.delta *= 0.8;
        less_received.simm_today.vega *= 0.8;
        less_received.simm_today.curvature *= 0.8;
        for (const auto model : {XvaInputs::MarginModel::SimmPerPath, XvaInputs::MarginModel::RegressionOnSimm})
            for (const Real b : {0.0, 1e-6})
            {
                SCOPED_TRACE(b + 10.0 * static_cast<int>(model));
                const XvaInputs in = option_book_inputs(model, b);
                const XvaReport base = xva_report(paths, in);
                const XvaReport posted = xva_report(less_posted, in), received = xva_report(less_received, in);

                // The margin posted moved.
                EXPECT_NEAR(posted.mva, 0.8 * base.mva, 1e-9 * std::abs(base.mva));
                EXPECT_NEAR(posted.mva_error, 0.8 * base.mva_error, 1e-9 * base.mva_error);
                EXPECT_GT(posted.dva.value, 1.1 * base.dva.value);
                EXPECT_NEAR(posted.initial_margin_posted_today, 0.8 * base.initial_margin_posted_today, 1e-6);
                EXPECT_EQ(posted.initial_margin_today, base.initial_margin_today);
                EXPECT_EQ(posted.expected_initial_margin, base.expected_initial_margin);
                EXPECT_EQ(posted.cva.value, base.cva.value);
                EXPECT_EQ(posted.cva_independent.value, base.cva_independent.value);
                EXPECT_EQ(posted.cva_unilateral, base.cva_unilateral);
                EXPECT_EQ(posted.exposure.ee, base.exposure.ee);
                EXPECT_EQ(posted.exposure.pfe, base.exposure.pfe);
                EXPECT_EQ(posted.kva, base.kva);
                for (std::size_t j = 0; j < base.contributions.size(); ++j)
                {
                    EXPECT_EQ(posted.contributions[j].standalone_cva, base.contributions[j].standalone_cva);
                    EXPECT_EQ(posted.contributions[j].incremental_cva, base.contributions[j].incremental_cva);
                }

                // The margin received moved.
                EXPECT_LT(received.cva.value, 1.1 * base.cva.value);
                EXPECT_LT(received.kva, base.kva);
                EXPECT_NEAR(received.initial_margin_today, 0.8 * base.initial_margin_today, 1e-6);
                EXPECT_EQ(received.initial_margin_posted_today, base.initial_margin_posted_today);
                EXPECT_NEAR(received.mva, base.mva, 1e-12 * std::abs(base.mva));
                EXPECT_NEAR(received.dva.value, base.dva.value, 1e-9 * base.dva.value);
                for (std::size_t r = 0; r < base.exposure.ene.size(); ++r)
                    EXPECT_NEAR(received.exposure.ene[r], base.exposure.ene[r], 1e-6) << r;

                for (const XvaReport *other : {&posted, &received})
                {
                    EXPECT_EQ(other->fca, base.fca);
                    EXPECT_EQ(other->fba, base.fba);
                    EXPECT_EQ(other->colva, base.colva);
                }
            }
    }

    TEST(XvaReport, TheMarginPostedIsWhatTheCounterpartysReportReceives)
    {
        // The same trades from the other side of the table, the two credits
        // exchanged: our DVA is their CVA, our margin posted the one they
        // receive (Gregory, The xVA Challenge, on the symmetry of bilateral
        // CVA). With one figure for both sides this holds for swaps alone.
        const ExposurePaths ours = option_book(1.0), theirs = option_book(-1.0);
        for (const auto model : {XvaInputs::MarginModel::SimmPerPath, XvaInputs::MarginModel::RegressionOnSimm})
        {
            XvaInputs in = option_book_inputs(model, 0.0);
            in.capital.reset();
            XvaInputs mirrored = in;
            std::swap(mirrored.counterparty, mirrored.own);
            std::swap(mirrored.lgd_counterparty, mirrored.lgd_own);
            const XvaReport a = xva_report(ours, in), b = xva_report(theirs, mirrored);
            // Long options on balance: 884,880 received, 850,349 posted.
            EXPECT_GT(a.initial_margin_today, 1.03 * a.initial_margin_posted_today);
            EXPECT_NEAR(a.initial_margin_posted_today, b.initial_margin_today, 1e-9 * b.initial_margin_today);
            EXPECT_NEAR(a.initial_margin_today, b.initial_margin_posted_today, 1e-9 * a.initial_margin_today);
            for (std::size_t r = 0; r < a.exposure.times.size(); ++r)
            {
                EXPECT_NEAR(a.expected_initial_margin_posted[r], b.expected_initial_margin[r],
                            1e-9 * a.initial_margin_today);
                EXPECT_NEAR(a.expected_initial_margin_posted_error[r], b.expected_initial_margin_error[r],
                            1e-9 * a.initial_margin_today);
            }
            EXPECT_GT(a.dva.value, 0.0);
            EXPECT_NEAR(a.dva.value, -b.cva.value, 1e-6 * a.dva.value);
            EXPECT_NEAR(a.cva.value, -b.dva.value, 1e-6 * b.dva.value);
        }
        // The MVA is the funding of the margin posted, date by date.
        const XvaInputs in = option_book_inputs(XvaInputs::MarginModel::SimmPerPath, 0.0);
        const XvaReport r = xva_report(ours, in);
        const std::vector<Real> weights =
            running_cost_weights(r.exposure.times, in.counterparty, in.own, in.initial_margin_spread);
        Real cost = 0.0;
        for (std::size_t i = 0; i < weights.size(); ++i)
        {
            const auto at = std::lower_bound(ours.times.begin(), ours.times.end(), r.exposure.times[i] - 1e-12);
            const Real discount = ours.discount[static_cast<std::size_t>(at - ours.times.begin())];
            cost += weights[i] * discount * r.expected_initial_margin_posted[i];
        }
        EXPECT_NEAR(r.mva, cost, 1e-12 * std::abs(cost));
        // Swaps alone: one amount both ways, to the bit.
        const HullWhiteCurveModel m = xb::model();
        HullWhiteExposureEngine linear(m);
        linear.add(xb::swap(m, 0.0, 10.0, true));
        ExposureSimulationSettings s;
        s.paths = 500;
        s.simm = s.keep_cashflows = true;
        s.grid.margin_period_of_risk = kTenDays;
        XvaInputs swaps = in;
        swaps.capital.reset();
        const XvaReport one = xva_report(linear.simulate(s), swaps);
        EXPECT_EQ(one.initial_margin_posted_today, one.initial_margin_today);
        EXPECT_EQ(one.expected_initial_margin_posted, one.expected_initial_margin);
    }

    // ── Lot X5b: the margin from SIMM ────────────────────────────────────────

    TEST(XvaReport, TheInitialMarginCanBeSimmItselfOrARegressionStartedFromIt)
    {
        const HullWhiteCurveModel m = model();
        const auto simulate = [&](bool with_simm)
        {
            HullWhiteExposureEngine engine(m);
            const Real par =
                value_swap(make_swap(0.0, 10.0, 0.0, 1, 1), MultiCurve{m.discount(), m.projection()})
                    .par_rate;
            engine.add(make_swap(0.0, 10.0, par, 1, 1, 100.0, true));
            engine.add(make_swap(0.0, 10.0, par, 1, 1, 40.0, false));
            ExposureSimulationSettings settings;
            settings.paths = 5000;
            settings.keep_cashflows = true;
            settings.simm = with_simm;
            settings.grid.margin_period_of_risk = kTenDays;
            return engine.simulate(settings);
        };
        const ExposurePaths paths = simulate(true);
        XvaInputs in = margined_inputs();
        in.collateral.cashflows = MarginPeriodCashflows::Withheld;
        in.initial_margin = DimSettings{};

        const XvaReport regression = xva_report(paths, in);
        in.margin_model = XvaInputs::MarginModel::RegressionOnSimm;
        const XvaReport anchored = xva_report(paths, in);
        in.margin_model = XvaInputs::MarginModel::SimmPerPath;
        const XvaReport simm = xva_report(paths, in);

        // Both start from today's SIMM, which is not the model's own figure.
        EXPECT_DOUBLE_EQ(anchored.initial_margin_today, paths.simm_today.total());
        EXPECT_DOUBLE_EQ(simm.initial_margin_today, paths.simm_today.total());
        EXPECT_GT(paths.simm_today.total(), regression.initial_margin_today);
        // The anchored regression is the regression, scaled.
        const Real scale = paths.simm_today.total() / regression.initial_margin_today;
        EXPECT_NEAR(anchored.mva, scale * regression.mva, 1e-9 * std::abs(regression.mva));
        // SIMM per path and the regression started from it tell the same
        // story: the same margin today, a close cost of funding it.
        EXPECT_LT(simm.mva, 0.0);
        EXPECT_NEAR(simm.mva, anchored.mva, 0.15 * std::abs(anchored.mva));
        // A larger margin than the model's 99 %: even less exposure left.
        EXPECT_GT(simm.cva.value, regression.cva.value);
        EXPECT_LE(simm.cva.value, 0.0);
        // The shares of each trade are still computed.
        for (const TradeContribution &c : simm.contributions)
            EXPECT_TRUE(std::isfinite(c.incremental_cva));

        // SIMM is that of all the trades of a simulation that computed it.
        XvaInputs subset = in;
        subset.trades = {0};
        EXPECT_THROW(xva_report(paths, subset), InvalidInput);
        EXPECT_THROW(xva_report(simulate(false), in), InvalidInput);
    }

    // ── #154 B3: the risk measures under the historical measure ──────────────

    namespace
    {
        /// book() under the pricing measure and under historical dynamics of
        /// volatility `sigma`, on the same grid (the lagged dates kept).
        std::pair<ExposurePaths, ExposurePaths> both_measures(const HullWhiteCurveModel &m, Real sigma,
                                                              std::size_t paths = 10000)
        {
            HullWhiteExposureEngine engine(m);
            engine.add(swap(m, 10.0, true, 100.0));
            engine.add(swap(m, 10.0, false, 60.0));
            engine.add(swap(m, 5.0, true, 50.0));
            ExposureSimulationSettings settings;
            settings.paths = paths;
            settings.seed = 42;
            settings.keep_cashflows = true;
            settings.grid.margin_period_of_risk = kTenDays;
            ExposurePaths pricing = engine.simulate(settings);
            settings.seed = 7;
            settings.historical = HistoricalRateDynamics{0.03, 0.03, sigma};
            return {std::move(pricing), engine.simulate(settings)};
        }
    } // namespace

    TEST(XvaReport, HistoricalExposureWithoutInitialMarginIsTheCollateralisedCubes)
    {
        const HullWhiteCurveModel m = model();
        const auto [pricing, real_world] = both_measures(m, 0.01, 2000);
        XvaInputs in = margined_inputs();
        const ExposureStatistics expected =
            exposure_statistics(collateralise(real_world, *in.csa, {}, in.collateral), {}, in.pfe_confidence);
        const ExposureStatistics got = historical_exposure(pricing, real_world, in);
        ASSERT_EQ(got.times, expected.times);
        for (std::size_t i = 0; i < got.times.size(); ++i)
        {
            EXPECT_NEAR(got.ee[i], expected.ee[i], 1e-12 * (1.0 + expected.ee[i]));
            EXPECT_NEAR(got.pfe[i], expected.pfe[i], 1e-12 * (1.0 + expected.pfe[i]));
        }
        EXPECT_NEAR(got.eepe, expected.eepe, 1e-12 * (1.0 + expected.eepe));

        // Without a CSA: the netted values of the historical cube.
        in.csa.reset();
        const ExposureStatistics open = historical_exposure(pricing, real_world, in);
        const ExposureStatistics direct = exposure_statistics(real_world, {}, in.pfe_confidence);
        EXPECT_NEAR(open.eepe, direct.eepe, 1e-10 * direct.eepe);
    }

    TEST(XvaReport, InitialMarginShrinksTheHistoricalPfeAndCoversWhatItWasSizedFor)
    {
        const HullWhiteCurveModel m = model();
        XvaInputs vm = margined_inputs();
        XvaInputs im = vm;
        im.initial_margin = DimSettings{};

        const auto [pricing, real_world] = both_measures(m, 0.01);
        const ExposureStatistics variation = historical_exposure(pricing, real_world, vm);
        const ExposureStatistics margined = historical_exposure(pricing, real_world, im);
        ASSERT_EQ(margined.times, variation.times);
        // Path by path the margin received only lowers the exposure, so the
        // mean and every quantile do too, on the same scenarios.
        for (std::size_t i = 0; i < margined.times.size(); ++i)
        {
            EXPECT_LE(margined.ee[i], variation.ee[i] + 1e-12);
            EXPECT_LE(margined.pfe[i], variation.pfe[i] + 1e-12);
        }
        // Historical dynamics that are the pricing model's own (the same mean
        // reversion and volatility, a long-run rate at the flat 3 % curve):
        // the margin leaves of the historical scenarios what it leaves of
        // the pricing ones. About 5 % of the variation-margin EEPE is left,
        // all of it on the coupon dates, where the flows paid inside the
        // margin period are the model and no margin covers them (#154 B8);
        // elsewhere the 99 % margin of the ten-day move leaves a nil 95 %
        // PFE (Gregory, The xVA Challenge §9.4) under both measures.
        const XvaReport priced_vm = xva_report(pricing, vm), priced_im = xva_report(pricing, im);
        ASSERT_GT(variation.eepe, 0.0);
        const Real historical_left = margined.eepe / variation.eepe;
        const Real priced_left = priced_im.exposure.eepe / priced_vm.exposure.eepe;
        EXPECT_LT(historical_left, 0.1);
        EXPECT_NEAR(historical_left, priced_left, 0.15 * priced_left);
        ASSERT_EQ(priced_im.exposure.pfe.size(), margined.pfe.size());
        std::size_t covered = 0, nil = 0;
        for (std::size_t i = 0; i < margined.pfe.size(); ++i)
            if (priced_im.exposure.pfe[i] == 0.0)
            {
                ++covered;
                nil += margined.pfe[i] == 0.0;
            }
        EXPECT_GT(covered, margined.pfe.size() * 3 / 4);
        EXPECT_GE(nil, covered * 9 / 10);

        // Scenarios more volatile than the model the margin was fitted on:
        // the margin under-covers them and more exposure is left; with
        // twice the volatility the 95 % move exceeds the 99 % margin.
        const auto [pricing2, wild] = both_measures(m, 0.02);
        const ExposureStatistics stressed = historical_exposure(pricing2, wild, im);
        EXPECT_GT(stressed.eepe, 2.0 * margined.eepe);
        Real pfe_calm = 0.0, pfe_wild = 0.0;
        for (std::size_t i = 0; i < stressed.pfe.size(); ++i)
        {
            pfe_calm += margined.pfe[i];
            pfe_wild += stressed.pfe[i];
        }
        EXPECT_GT(pfe_wild, pfe_calm);
    }

    TEST(XvaReport, HistoricalExposureRefusesMismatchedCubes)
    {
        const HullWhiteCurveModel m = model();
        const auto [pricing, real_world] = both_measures(m, 0.01, 200);
        XvaInputs in = margined_inputs();
        in.initial_margin = DimSettings{};
        // The measures swapped.
        EXPECT_THROW(historical_exposure(real_world, pricing, in), InvalidInput);
        EXPECT_THROW(historical_exposure(pricing, pricing, in), InvalidInput);
        // Another grid.
        EXPECT_THROW(historical_exposure(book(m, 200, 1.0, 42, 2.0 * kTenDays), real_world, in), InvalidInput);
        // Initial margin without a CSA.
        in.csa.reset();
        EXPECT_THROW(historical_exposure(pricing, real_world, in), InvalidInput);
    }

    // ── Lot G2: the independent parts on worker threads ──────────────────────

    TEST(XvaReport, WorkerThreadsChangeTheTimeNotTheNumbers)
    {
        const HullWhiteCurveModel m = model();
        const ExposurePaths paths = book(m, 4000, 1.0, 42, kTenDays);
        XvaInputs in = margined_inputs();
        in.initial_margin = DimSettings{};
        CapitalInputs capital;
        capital.trades = book_trades();
        capital.pd = 0.02;
        capital.margin = sa_ccr::MarginAgreement{0.0, 0.0, 0.0, kTenDays};
        in.capital = capital;

        ThreadPool pool;
        pool.start(3);
        for (const Real b : {0.0, 0.02})
        {
            in.wrong_way_b = b;
            const XvaReport serial = xva_report(paths, in);
            const XvaReport parallel = xva_report(paths, in, &pool);
            EXPECT_EQ(serial.cva.value, parallel.cva.value);
            EXPECT_EQ(serial.kva, parallel.kva);
            EXPECT_EQ(serial.kva_error, parallel.kva_error);
            ASSERT_EQ(serial.contributions.size(), parallel.contributions.size());
            for (std::size_t j = 0; j < serial.contributions.size(); ++j)
            {
                EXPECT_EQ(serial.contributions[j].trade, parallel.contributions[j].trade);
                EXPECT_EQ(serial.contributions[j].standalone_cva,
                          parallel.contributions[j].standalone_cva);
                EXPECT_EQ(serial.contributions[j].incremental_cva,
                          parallel.contributions[j].incremental_cva);
                EXPECT_EQ(serial.contributions[j].standalone_cva_error,
                          parallel.contributions[j].standalone_cva_error);
                EXPECT_EQ(serial.contributions[j].incremental_cva_error,
                          parallel.contributions[j].incremental_cva_error);
            }
        }
        // The inputs are still checked with a pool.
        XvaInputs bad = inputs();
        bad.trades = {0, 7};
        EXPECT_THROW(xva_report(paths, bad, &pool), InvalidInput);
    }

} // namespace quantModeling
