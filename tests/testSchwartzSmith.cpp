// Schwartz-Smith (2000) closed forms, instruments and pricers (issue #525),
// against the independent oracle of WP 34 lot 12
// (tests/support/fx_commodity_oracle.hpp: equation (9), section 3.2, and
// Gibson-Schwartz / Schwartz 1997 model 2 through Table 1) on Schwartz-
// Smith's Table 2 parameter sets (`schwartz-smith-2000-short-term-
// variations-long`, re-read on the page image: mu*_xi 1.15 % and 1.61 %,
// lambda_chi 15.7 % and 1.4 %). The paper prints parameters, not prices.

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/schwartz_smith.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/instruments/commodity/forward.hpp"
#include "quantModeling/instruments/commodity/future.hpp"
#include "quantModeling/instruments/commodity/future_option.hpp"
#include "quantModeling/instruments/commodity/option.hpp"
#include "quantModeling/models/commodity/schwartz_smith.hpp"
#include "quantModeling/models/commodity/schwartz_smith_sim_model.hpp"
#include "quantModeling/pricers/adapters/commodity_schwartz_smith.hpp"
#include "quantModeling/pricers/pricer.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "support/fx_commodity_oracle.hpp"

#include <cmath>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>

namespace quantModeling
{
    namespace
    {
        namespace orc = test_support::fxc;

        // Table 2: {kappa, sigma_chi, lambda_chi, mu*_xi, sigma_xi, rho}.
        const orc::SchwartzSmith kSsFutures{1.49, 0.286, 0.157, 0.0115, 0.145, 0.300};
        const orc::SchwartzSmith kSsEnron{1.19, 0.158, 0.014, 0.0161, 0.115, 0.189};

        SchwartzSmithModel lib_model(const orc::SchwartzSmith &p, double s0, double r, double chi0)
        {
            return SchwartzSmithModel(s0, r, chi0, p.kappa, p.sigma_chi, p.mu_star, p.sigma_xi, p.rho, p.lambda_chi);
        }

        SchwartzSmithFutureOptionInput option_input(const orc::SchwartzSmith &p, double s0, double r, double chi0,
                                                    double K, double t, double T, bool call)
        {
            SchwartzSmithFutureOptionInput in{};
            in.spot = s0;
            in.rate = r;
            in.chi0 = chi0;
            in.kappa = p.kappa;
            in.sigma_chi = p.sigma_chi;
            in.mu_xi = p.mu_star;
            in.sigma_xi = p.sigma_xi;
            in.rho = p.rho;
            in.lambda_chi = p.lambda_chi;
            in.strike = K;
            in.expiry = t;
            in.futures_maturity = T;
            in.is_call = call;
            return in;
        }

        void record_margin(const std::string &id, double observed, double expected, double tolerance,
                           double std_error = 0.0)
        {
            const double error = std::abs(observed - expected);
            std::cout << "[margin] " << id << std::setprecision(12) << " observed=" << observed
                      << " expected=" << expected << " error=" << error << " tolerance=" << tolerance
                      << " used=" << std::setprecision(3) << error / tolerance;
            if (std_error > 0.0)
                std::cout << " mc_std_error=" << std_error << " z=" << (observed - expected) / std_error;
            std::cout << "\n";
            ::testing::Test::RecordProperty(id + ".error", std::to_string(error));
        }
    } // namespace

    TEST(SchwartzSmithClosedForms, FuturesAndOptionsMatchTheOracle)
    {
        double worst_f = 0.0, worst_v = 0.0;
        for (const orc::SchwartzSmith &p : {kSsFutures, kSsEnron})
            for (double chi0 : {-0.3, 0.0, 0.1})
            {
                const double s0 = 20.0, r = 0.05, xi0 = std::log(s0) - chi0;
                const SchwartzSmithModel m = lib_model(p, s0, r, chi0);
                for (double T : {0.05, 0.5, 1.0, 3.0, 10.0})
                {
                    const double fo = std::exp(p.log_futures(chi0, xi0, T));
                    worst_f = std::max(worst_f, std::abs(m.futures(T) / fo - 1.0));
                    EXPECT_NEAR(m.futures(T), fo, 1e-14 * fo) << T;
                    for (double t : {0.05, 0.25, 1.0, 3.0})
                    {
                        if (t > T)
                            continue;
                        EXPECT_NEAR(m.log_futures_variance(t, T), p.var_log_futures(t, T),
                                    1e-15 + 1e-14 * p.var_log_futures(t, T));
                        for (double mny : {0.8, 1.0, 1.25})
                            for (int phi : {+1, -1})
                            {
                                const double K = mny * fo;
                                const double vo = p.futures_option(chi0, xi0, r, t, T, K, phi);
                                const double v = m.futures_option(t, T, K, phi > 0);
                                worst_v = std::max(worst_v, std::abs(v - vo) / fo);
                                EXPECT_NEAR(v, vo, 1e-13 * fo) << t << " " << T << " " << mny << " " << phi;
                            }
                    }
                }
            }
        record_margin("ss_futures_vs_oracle_rel", worst_f, 0.0, 1e-14);
        record_margin("ss_option_vs_oracle_per_futures", worst_v, 0.0, 1e-13);
    }

    TEST(SchwartzSmithClosedForms, FuturesMatchGibsonSchwartzThroughTable1)
    {
        // Schwartz 1997 equations (18)-(20) for Gibson-Schwartz, written apart
        // in the oracle; the library's equation (9) on Table 1's parameters.
        const orc::GibsonSchwartz gs{1.876, 0.106, 0.198, 0.393, 0.527, 0.766, 0.06};
        const orc::SchwartzSmith ss = gs.as_schwartz_smith();
        for (double delta0 : {-0.1, 0.05, 0.3})
            for (double T : {0.1, 1.0, 3.0, 9.0})
            {
                const double S = 20.0, chi0 = (delta0 - gs.alpha) / gs.kappa;
                const double f_gs = gs.futures(S, delta0, T);
                EXPECT_NEAR(lib_model(ss, S, gs.r, chi0).futures(T), f_gs, 1e-12 * f_gs) << delta0 << " " << T;
            }
    }

    TEST(SchwartzSmithClosedForms, LambdaChiIsAShiftOfChi)
    {
        // chi' = chi + lambda / kappa has drift -kappa chi' and ln S = chi' +
        // (xi - lambda / kappa): the explicit premium equals the old route
        // through chi0, and lowers every futures price by
        // e^{-(1 - e^{-kappa T}) lambda / kappa}.
        for (const orc::SchwartzSmith &p : {kSsFutures, kSsEnron})
        {
            const double s0 = 20.0, r = 0.05, chi0 = 0.1;
            const SchwartzSmithModel with = lib_model(p, s0, r, chi0);
            const SchwartzSmithModel shifted(s0, r, chi0 + p.lambda_chi / p.kappa, p.kappa, p.sigma_chi, p.mu_star,
                                             p.sigma_xi, p.rho, 0.0);
            orc::SchwartzSmith p0 = p;
            p0.lambda_chi = 0.0;
            const SchwartzSmithModel without = lib_model(p0, s0, r, chi0);
            for (double T : {0.25, 1.0, 5.0})
            {
                EXPECT_NEAR(with.futures(T), shifted.futures(T), 1e-13 * with.futures(T));
                EXPECT_NEAR(with.futures(T) / without.futures(T),
                            std::exp(-(1 - std::exp(-p.kappa * T)) * p.lambda_chi / p.kappa), 1e-14);
                const double K = with.futures(T);
                EXPECT_NEAR(with.futures_option(0.5 * T, T, K, true), shifted.futures_option(0.5 * T, T, K, true), 1e-13 * K);
            }
        }
    }

    TEST(SchwartzSmithClosedForms, ParityAndTheBlack76Limit)
    {
        for (const orc::SchwartzSmith &p : {kSsFutures, kSsEnron})
        {
            const SchwartzSmithModel m = lib_model(p, 20.0, 0.05, 0.1);
            for (double t : {0.25, 2.0})
                for (double K : {15.0, 20.0, 26.0})
                {
                    const double T = t + 1.0, F = m.futures(T);
                    EXPECT_NEAR(m.futures_option(t, T, K, true) - m.futures_option(t, T, K, false),
                                std::exp(-0.05 * t) * (F - K), 1e-13 * F);
                }
            // Section 3.1: the futures vol tends to sigma_xi for distant
            // maturities: sigma_X^2(t, T) / t -> sigma_xi^2 as T - t grows.
            EXPECT_NEAR(m.log_futures_variance(1.0, 60.0), p.sigma_xi * p.sigma_xi, 1e-15);
        }
        // sigma_chi = 0: Black-76 with sigma_xi on F_{T,0}.
        const SchwartzSmithModel m(20.0, 0.05, 0.0, 1.49, 0.0, 0.0115, 0.145, 0.3, 0.0);
        const double t = 1.0, T = 2.0, K = 21.0, F = m.futures(T), s = 0.145 * std::sqrt(t);
        const double d1 = std::log(F / K) / s + 0.5 * s;
        const double b76 = std::exp(-0.05 * t) * (F * orc::ncdf(d1) - K * orc::ncdf(d1 - s));
        EXPECT_NEAR(m.futures_option(t, T, K, true), b76, 1e-14);
    }

    TEST(SchwartzSmithPricers, EngineAndRegistryRoutes)
    {
        const orc::SchwartzSmith &p = kSsFutures;
        const double s0 = 20.0, r = 0.05, chi0 = 0.1;
        auto model = std::make_shared<SchwartzSmithModel>(lib_model(p, s0, r, chi0));
        const auto run = [&](const Instrument &inst)
        {
            PricingContext ctx{MarketView{}, PricingSettings{}, model};
            SchwartzSmithAnalyticEngine engine(ctx);
            return price(inst, engine);
        };
        const double T = 1.5, t = 0.75, K = 21.0;
        const double F = std::exp(p.log_futures(chi0, std::log(s0) - chi0, T));
        // Futures: undiscounted mark; forward: discounted.
        EXPECT_NEAR(run(CommodityFuture(T)).npv, F, 1e-14 * F);
        EXPECT_NEAR(run(CommodityFuture(T, K, 10.0)).npv, 10.0 * (F - K), 1e-13 * F);
        EXPECT_NEAR(run(CommodityForward(K, T, 2.0)).npv, 2.0 * (F - K) * std::exp(-r * T), 1e-13 * F);
        // Futures option and the spot option (t = T).
        const double want = p.futures_option(chi0, std::log(s0) - chi0, r, t, T, K, 1);
        EXPECT_NEAR(run(CommodityFutureOption(K, t, T, true, 3.0)).npv, 3.0 * want, 1e-13 * F);
        EXPECT_NEAR(run(CommodityOption(K, T, false)).npv, p.futures_option(chi0, std::log(s0) - chi0, r, T, T, K, -1),
                    1e-13 * F);
        EXPECT_THROW(run(CommodityFutureOption(K, 2.0, 1.0, true)), InvalidInput); // futures matures first

        // Registry.
        SchwartzSmithFutureInput fin{};
        static_cast<SchwartzSmithModelInput &>(fin) = option_input(p, s0, r, chi0, K, t, T, true);
        fin.maturity = T;
        const PricingResult fut = default_registry().price(
            PricingRequest{InstrumentKind::CommodityFuture, ModelKind::SchwartzSmith, EngineKind::Analytic, PricingInput{fin}});
        EXPECT_NEAR(fut.npv, F, 1e-14 * F);
        const PricingResult opt = default_registry().price(PricingRequest{InstrumentKind::CommodityFutureOption,
                                                                          ModelKind::SchwartzSmith, EngineKind::Analytic,
                                                                          PricingInput{option_input(p, s0, r, chi0, K, t, T, true)}});
        EXPECT_NEAR(opt.npv, want, 1e-13 * F);
    }

    TEST(SchwartzSmithPricers, MonteCarloMatchesTheClosedFormWithinThreeStandardErrors)
    {
        // Exact simulation of (chi, xi) to the expiry t, F_{T,t} in closed
        // form there: only the sampling error is left. Both Table 2 sets,
        // options expiring before and at the futures maturity.
        int seed = 3;
        for (const orc::SchwartzSmith &p : {kSsFutures, kSsEnron})
            for (auto [t, T] : {std::pair{0.5, 1.0}, std::pair{1.0, 3.0}, std::pair{2.0, 2.0}})
                for (double mny : {0.9, 1.0, 1.1})
                    for (bool call : {true, false})
                    {
                        const double s0 = 20.0, r = 0.05, chi0 = 0.1;
                        const double F = std::exp(p.log_futures(chi0, std::log(s0) - chi0, T));
                        SchwartzSmithFutureOptionInput in = option_input(p, s0, r, chi0, mny * F, t, T, call);
                        in.n_paths = 100000;
                        in.seed = seed++;
                        const PricingResult mc = default_registry().price(PricingRequest{
                            InstrumentKind::CommodityFutureOption, ModelKind::SchwartzSmith, EngineKind::MonteCarlo,
                            PricingInput{in}});
                        const double cf = p.futures_option(chi0, std::log(s0) - chi0, r, t, T, mny * F, call ? 1 : -1);
                        const std::string id = "ss_mc_k" + std::to_string(p.kappa) + "_t" + std::to_string(t) + "_T" +
                                               std::to_string(T) + "_m" + std::to_string(mny) + (call ? "_c" : "_p");
                        record_margin(id, mc.npv, cf, 3 * mc.mc_std_error, mc.mc_std_error);
                        ASSERT_GT(mc.mc_std_error, 0.0);
                        EXPECT_NEAR(mc.npv, cf, 3 * mc.mc_std_error) << id;
                    }
    }

    TEST(SchwartzSmithPricers, SimModelLambdaChiEqualsTheChiShiftPathByPath)
    {
        // The explicit premium and the chi0 shift give the same paths, so the
        // same Monte-Carlo prices to rounding, futures option included.
        const orc::SchwartzSmith &p = kSsFutures;
        const double s0 = 20.0, r = 0.05, chi0 = 0.1, t = 1.0, T = 2.0, K = 19.0;
        const CommodityFutureOption opt(K, t, T, true);
        SimulatableCommodityFutureOption<Real> product(opt);
        PricingSettings ps;
        ps.mc_paths = 20000;
        ps.mc_seed = 9;
        SchwartzSmithSimModel<Real> with(s0, r, chi0, p.kappa, p.sigma_chi, p.mu_star, p.sigma_xi, p.rho, p.lambda_chi);
        SchwartzSmithSimModel<Real> shifted(s0, r, chi0 + p.lambda_chi / p.kappa, p.kappa, p.sigma_chi, p.mu_star,
                                            p.sigma_xi, p.rho);
        const double a = simulate<Real>(product, with, ps).npv();
        const double b = simulate<Real>(product, shifted, ps).npv();
        EXPECT_NEAR(a, b, 1e-12 * a);
        EXPECT_EQ(with.parameter_labels().back(), "lambda_chi");
        EXPECT_EQ(with.parameters().size(), with.parameter_labels().size());
    }
} // namespace quantModeling
