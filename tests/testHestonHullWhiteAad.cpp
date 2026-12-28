#include <gtest/gtest.h>

#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/models/hybrid/heston_hull_white_aad_model.hpp"
#include "quantModeling/utils/dual.hpp"
#include "support/hhw_cases.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <random>
#include <string>
#include <vector>

// The adjoint risks of Heston-Hull-White on the pricing scheme (issue #749):
// the differentiable path is the pricing model's, its derivatives are its
// bumps', path by path away from a change of branch and in the mean, the
// score included, with every path in, and the tape gives what forward mode gives.

namespace quantModeling::dual
{
    /// Found by argument-dependent lookup from the model's to_double() calls.
    template <int N>
    double to_double(const Dual<N> &x)
    {
        return x.v;
    }
} // namespace quantModeling::dual

namespace quantModeling
{
    namespace
    {
        using namespace test_support::hhw;
        using scripting::ScriptModelSpec;

        /// spot, div, v0, kappa, theta, xi, rho, rate_vol, rho_spot_rate,
        /// rho_variance_rate, curve_parallel, mean_reversion.
        constexpr int kParams = 12;
        const char *const kNames[kParams] = {"spot", "div", "v0", "kappa", "theta", "xi", "rho", "rate_vol",
                                             "rho_spot_rate", "rho_variance_rate", "curve_parallel", "mean_reversion"};
        using D = dual::Dual<kParams>;

        ScriptModelSpec bumped(ScriptModelSpec s, int i, double h)
        {
            if (i == 10)
            {
                for (std::size_t j = 0; j < s.curve_times.size(); ++j)
                    s.curve_dfs[j] *= std::exp(-h * s.curve_times[j]);
                return s;
            }
            double *const field[] = {&s.spot, &s.dividend, &s.heston.v0, &s.heston.kappa, &s.heston.theta,
                                     &s.heston.xi, &s.heston.rho, &s.hw_sigma, &s.hw_rho, &s.hw_rho_variance,
                                     nullptr, &s.hw_mean_reversion};
            *field[i] += h;
            return s;
        }

        /// A bump small against the parameter: 1 % of the size below.
        double size_of(const ScriptModelSpec &s, int i)
        {
            const double size[] = {s.spot, 0.1, s.heston.v0, s.heston.kappa, s.heston.theta, s.heston.xi,
                                   0.1, s.hw_sigma, 0.1, 0.1, 0.1, 0.1};
            return size[i];
        }

        template <class T>
        std::unique_ptr<HestonHullWhiteAadModel<T>> aad_model(const ScriptModelSpec &s)
        {
            CurveFactors factors;
            factors.mean_reversion_risk = true;
            std::optional<DiscountCurve> carry;
            if (!s.carry_times.empty())
                carry.emplace(s.carry_times, s.carry_dfs, CurveExtrapolation::FlatZeroRate);
            const HestonParams &h = s.heston;
            return std::make_unique<HestonHullWhiteAadModel<T>>(
                s.spot, s.dividend, mc::HestonParamsT<double>{h.v0, h.kappa, h.theta, h.xi, h.rho},
                HullWhiteCurveModel(s.hw_mean_reversion, s.hw_sigma,
                                    DiscountCurve(s.curve_times, s.curve_dfs, CurveExtrapolation::FlatForward)),
                HestonHullWhiteCorrelations{h.rho, s.hw_rho, s.hw_rho_variance}, s.max_dt, factors, carry);
        }

        /// The forward-mode model: parameter i carries direction i.
        std::unique_ptr<HestonHullWhiteAadModel<D>> dual_model(const ScriptModelSpec &s)
        {
            auto m = aad_model<D>(s);
            for (int i = 0; i < kParams; ++i)
            {
                EXPECT_EQ(m->parameter_labels()[static_cast<std::size_t>(i)], kNames[i]);
                m->parameters()[static_cast<std::size_t>(i)]->d[i] = 1.0;
            }
            return m;
        }

        /// BENCHOP-SLV problem 3's variance and rates (2 kappa theta / xi^2 =
        /// 0.04), and a fit of SPY's shape (0.25), with rates correlations.
        std::vector<Market> hard_markets()
        {
            return {{"BENCHOP-SLV 3", spec({0.04, 0.5, 0.04, 1.0, -0.9}, -0.5, 0.5, 1.0 / 24.0, 0.09)},
                    {"SPY's shape", spec({0.0165, 3.05, 0.0535, 1.132, -0.76}, 0.2, -0.2, 1.0 / 52.0, 0.01)}};
        }

        template <class T>
        Scenario<T> scenario(std::size_t dates)
        {
            return Scenario<T>(dates);
        }
    } // namespace

    TEST(HestonHullWhiteAad, ThePathIsThePricingModels)
    {
        std::vector<Market> all = markets();
        for (Market &m : hard_markets())
            all.push_back(m);
        for (const Market &market : all)
            for (const Product &p : products())
            {
                SCOPED_TRACE(market.name + ", " + p.name);
                const ScriptedProduct<Real> product(p.script, ValuationContext{kToday});
                auto price = scripting::make_script_model<Real>(market.spec);
                auto risk = aad_model<Real>(market.spec);
                price->init(product.timeline(), product.defline());
                risk->init(product.timeline(), product.defline());
                ASSERT_EQ(price->sim_dim(), risk->sim_dim());
                auto a = scenario<Real>(product.timeline().size()), b = a;
                std::mt19937_64 gen(3);
                std::normal_distribution<double> gauss;
                std::vector<double> z(price->sim_dim());
                double worst = 0.0;
                const auto gap = [&](double x, double y)
                { worst = std::max(worst, std::abs(x - y) / std::max(std::abs(y), 1e-6)); };
                for (int path = 0; path < 500; ++path)
                {
                    for (double &x : z)
                        x = gauss(gen);
                    price->generate_path(z, a);
                    risk->generate_path(z, b);
                    for (std::size_t e = 0; e < a.size(); ++e)
                    {
                        gap(b[e].spots[0], a[e].spots[0]);
                        gap(b[e].numeraire, a[e].numeraire);
                        if (product.defline()[e].inst_vol)
                            gap(b[e].inst_vol, a[e].inst_vol);
                        ASSERT_EQ(a[e].discounts.size(), b[e].discounts.size());
                        ASSERT_EQ(a[e].forwards.size(), b[e].forwards.size());
                        for (std::size_t k = 0; k < a[e].discounts.size(); ++k)
                            gap(b[e].discounts[k], a[e].discounts[k]);
                        for (std::size_t k = 0; k < a[e].forwards.size(); ++k)
                            gap(b[e].forwards[k], a[e].forwards[k]);
                    }
                }
                EXPECT_LT(worst, 1e-10);
            }
    }

    // On a path that no small bump moves to another branch, the derivative
    // is the bump's to the order of the bump: every term of the step, the
    // coupling table's own slopes included.
    TEST(HestonHullWhiteAad, APathsDerivativeIsItsBump)
    {
        // SPY's shape only: BENCHOP's exponential branch takes its score.
        std::vector<Market> all = {hard_markets()[1]};
        for (Market &m : markets())
            if (m.name == "small vol of vol" || m.name == "dividend and repo curve" || m.name == "no rates correlation")
                all.push_back(m);
        const ScriptedProduct<Real> product("2024-12-02\n    a = spot() + 100 * fwd(2025-12-01)\n2025-06-02\n"
                                            "    pays a + 100 * vol() + 100 * df(2027-06-01)\n",
                                            ValuationContext{kToday});
        for (const Market &market : all)
        {
            SCOPED_TRACE(market.name);
            auto model = dual_model(market.spec);
            ASSERT_FALSE(model->has_path_score());
            model->init(product.timeline(), product.defline());
            constexpr int kPaths = 400;
            std::vector<double> z(model->sim_dim() * kPaths);
            std::mt19937_64 gen(11);
            std::normal_distribution<double> gauss;
            for (double &x : z)
                x = gauss(gen);
            const auto value = [](const auto &path) // spots, numeraire, bond, forward and vol, all in
            {
                return path[1].spots[0] / path[1].numeraire + 100.0 * path[1].discounts[0] + path[0].forwards[0] +
                       10.0 * path[1].inst_vol;
            };
            const std::size_t n = model->sim_dim();
            for (int i = 0; i < kParams; ++i)
            {
                SCOPED_TRACE(kNames[i]);
                // The rates' moments given the Brownian increment are small
                // differences: a tiny bump of a reads their rounding.
                const double h = (i == 11 ? 1e-2 : 1e-5) * size_of(market.spec, i);
                auto up = aad_model<Real>(bumped(market.spec, i, h)), down = aad_model<Real>(bumped(market.spec, i, -h));
                up->init(product.timeline(), product.defline());
                down->init(product.timeline(), product.defline());
                auto pd = scenario<D>(2);
                auto pu = scenario<Real>(2), pw = pu;
                std::vector<double> error;
                double scale = 0.0;
                for (int path = 0; path < kPaths; ++path)
                {
                    const std::span<const double> draws(z.data() + static_cast<std::size_t>(path) * n, n);
                    model->generate_path(draws, pd);
                    up->generate_path(draws, pu);
                    down->generate_path(draws, pw);
                    const double ad = value(pd).d[i], bump = (value(pu) - value(pw)) / (2.0 * h);
                    error.push_back(std::abs(ad - bump));
                    scale += std::abs(ad) / kPaths;
                }
                std::sort(error.begin(), error.end());
                EXPECT_GT(scale, 0.0);
                EXPECT_LT(error[kPaths * 3 / 4] / scale, 1e-4);
            }
        }
    }

    // In the mean, the paths that a bump moves across QE's switch or its atom
    // included: within the noise of the paired differences. BENCHOP's
    // exponential branch is differentiated by its law (the score), SPY's by
    // its path.
    TEST(HestonHullWhiteAad, RisksAreTheBumpsOfThePriceOnTheSameDraws)
    {
        const ScriptedProduct<Real> product("2024-12-02\n    a = spot()\n2025-06-02\n    pays a + spot()\n",
                                            ValuationContext{kToday});
        constexpr int kPayoffs = 3;
        const auto payoffs = [](const auto &path, auto *out)
        {
            using T = std::decay_t<decltype(out[0])>;
            const auto positive = [](const T &x)
            { return x > 0.0 ? x : T(0.0); };
            const T df = 1.0 / path[1].numeraire;
            out[0] = positive(T(100.0 - path[1].spots[0])) * df;
            out[1] = positive(T(path[1].spots[0] - 110.0)) * df;
            out[2] = positive(T(0.5 * (path[0].spots[0] + path[1].spots[0]) - 100.0)) * df;
        };
        for (const Market &market : hard_markets())
        {
            auto model = dual_model(market.spec);
            model->init(product.timeline(), product.defline());
            EXPECT_EQ(model->has_path_score(), market.name == "BENCHOP-SLV 3");
            std::vector<std::unique_ptr<ISimulationModel<Real>>> up, down;
            std::vector<double> h;
            for (int i = 0; i < kParams; ++i)
            {
                h.push_back((i == 0 ? 1e-3 : 1e-2) * size_of(market.spec, i));
                for (auto *side : {&up, &down})
                {
                    side->push_back(scripting::make_script_model<Real>(
                        bumped(market.spec, i, side == &up ? h.back() : -h.back())));
                    side->back()->init(product.timeline(), product.defline());
                }
            }
            constexpr int kPaths = 60000;
            std::mt19937_64 gen(17);
            std::normal_distribution<double> gauss;
            std::vector<double> z(model->sim_dim());
            auto pd = scenario<D>(2);
            auto pr = scenario<Real>(2);
            double sum[kPayoffs][kParams][3] = {};
            for (int path = 0; path < kPaths; ++path)
            {
                for (double &x : z)
                    x = gauss(gen);
                model->generate_path(z, pd);
                D ad[kPayoffs];
                payoffs(pd, ad);
                double score[kParams] = {};
                if (model->has_path_score())
                    model->add_path_score(score);
                for (int i = 0; i < kParams; ++i)
                {
                    double u[kPayoffs], d[kPayoffs];
                    up[static_cast<std::size_t>(i)]->generate_path(z, pr);
                    payoffs(pr, u);
                    down[static_cast<std::size_t>(i)]->generate_path(z, pr);
                    payoffs(pr, d);
                    for (int k = 0; k < kPayoffs; ++k)
                    {
                        const double bump = (u[k] - d[k]) / (2.0 * h[static_cast<std::size_t>(i)]);
                        const double gap = ad[k].d[i] + ad[k].v * score[i] - bump;
                        sum[k][i][0] += bump, sum[k][i][1] += gap, sum[k][i][2] += gap * gap;
                    }
                }
            }
            double worst = 0.0;
            for (int k = 0; k < kPayoffs; ++k)
                for (int i = 0; i < kParams; ++i)
                {
                    const double gap = sum[k][i][1] / kPaths;
                    const double se = std::sqrt(std::max(sum[k][i][2] / kPaths - gap * gap, 0.0) / kPaths);
                    if (i != 11) // the mean reversion's gap is the bump's h^2, its noise 1e-10
                        worst = std::max(worst, std::abs(gap) / se);
                    // 72 comparisons in all: 3.5 standard errors
                    EXPECT_LT(std::abs(gap), 3.5 * se + 1e-6 * std::abs(sum[k][i][0] / kPaths)) << market.name << ", payoff " << k << ", " << kNames[i] << ": bump "
                                                                                                << sum[k][i][0] / kPaths << ", gap " << gap << " +- " << se;
                }
            std::cout << "[hhw aad] " << market.name << ": worst gap to a bump " << worst << " paired standard errors\n";
        }
    }

    // Two implementations of the chain rule on one path: the tape's adjoint
    // and forward mode.
    TEST(HestonHullWhiteAad, TheTapeIsForwardModePathByPath)
    {
        const ScriptedProduct<Real> product("2024-12-02\n    a = spot()\n2025-06-02\n"
                                            "    pays a + spot() * df(2026-06-01) + fwd(2025-12-01) + vol()\n",
                                            ValuationContext{kToday});
        const auto value = [](const auto &path)
        {
            using T = std::decay_t<decltype(path[0].numeraire)>;
            return T(path[0].spots[0] + path[1].spots[0] * path[1].discounts[0] / path[1].numeraire +
                     path[1].forwards[0] + path[1].inst_vol);
        };
        aad::Tape &tape = *aad::Number::tape;
        for (const Market &market : hard_markets())
        {
            SCOPED_TRACE(market.name);
            auto forward = dual_model(market.spec);
            forward->init(product.timeline(), product.defline());
            std::mt19937_64 gen(29);
            std::normal_distribution<double> gauss;
            std::vector<double> z(forward->sim_dim());
            auto pd = scenario<D>(2);
            for (int path = 0; path < 50; ++path)
            {
                for (double &x : z)
                    x = gauss(gen);
                forward->generate_path(z, pd);
                const D expected = value(pd);
                tape.clear();
                {
                    auto adjoint = aad_model<aad::Number>(market.spec);
                    adjoint->put_parameters_on_tape();
                    adjoint->init(product.timeline(), product.defline());
                    auto pa = scenario<aad::Number>(2);
                    adjoint->generate_path(z, pa);
                    aad::Number result = value(pa);
                    result.propagate_to_start();
                    EXPECT_NEAR(result.value(), expected.v, 1e-10 * std::abs(expected.v));
                    double on_tape[kParams] = {}, direct[kParams] = {};
                    adjoint->add_path_score(on_tape);
                    forward->add_path_score(direct);
                    for (int i = 0; i < kParams; ++i)
                        EXPECT_EQ(on_tape[i], direct[i]) << kNames[i];
                    for (int i = 0; i < kParams; ++i)
                        EXPECT_NEAR(adjoint->parameters()[static_cast<std::size_t>(i)]->adjoint(), expected.d[i],
                                    1e-9 * (1.0 + std::abs(expected.d[i])))
                            << kNames[i] << ", path " << path;
                }
                tape.clear();
            }
        }
    }

    // The score is weighed by the payoff less its mean: a note repaying 100
    // less a put has the put's risks, opposite, and nearly its errors, not
    // those of its level.
    TEST(HestonHullWhiteAad, ANotesRisksHaveItsPutsErrors)
    {
        ScriptModelSpec s = hard_markets()[0].spec;  // the score's market
        s.curve_dfs.assign(s.curve_dfs.size(), 1.0); // no rates risk of the 100 beside the put's
        s.hw_sigma = 1e-6;
        const auto risks = [&](const std::string &pays)
        {
            ScriptedProduct<aad::Number> product("2025-06-02\n    pays " + pays + "\n", ValuationContext{kToday});
            auto model = scripting::make_script_model<aad::Number>(s);
            return simulate_aad(product, *model, 16384, 5, first_aad_payoff, RngKind::Philox, SamplerKind::Sobol);
        };
        const AADSimulResults put = risks("max(100 - spot(), 0)"), note = risks("100 - max(100 - spot(), 0)");
        for (std::size_t i = 2; i < 6; ++i) // v0, kappa, theta, xi
        {
            EXPECT_LT(note.risk_std_errors[i], 2.0 * put.risk_std_errors[i]) << put.risk_labels[i];
            EXPECT_LT(std::abs(note.risks[i] + put.risks[i]),
                      3.5 * std::hypot(note.risk_std_errors[i], put.risk_std_errors[i]))
                << put.risk_labels[i];
        }
    }

    TEST(HestonHullWhiteAad, TheEnginesPriceIsThePriceRuns)
    {
        const std::string script = "2024-12-02\n    s = spot()\n2025-06-02\n"
                                   "    pays max((s + spot()) / 2 - 100, 0) * df(2026-06-01)\n";
        ScriptModelSpec s = hard_markets()[1].spec;
        s.curve_factor_mean_reversion = {0.0}; // the mean reversion's risk too
        s.curve_factor_sigma = {0.0};
        s.curve_factor_labels = {"curve_parallel"};
        s.curve_factor_basis.assign(s.curve_times.size(), 1.0);
        constexpr std::size_t kPaths = 4096;

        ScriptedProduct<aad::Number> on_tape(script, ValuationContext{kToday});
        auto tape_model = scripting::make_script_model<aad::Number>(s);
        const AADSimulResults tape =
            simulate_aad(on_tape, *tape_model, kPaths, 5, first_aad_payoff, RngKind::Philox, SamplerKind::PseudoRandom);

        ScriptedProduct<Real> plain(script, ValuationContext{kToday});
        auto price_model = scripting::make_script_model<Real>(s);
        PricingSettings settings;
        settings.mc_paths = static_cast<int>(kPaths);
        settings.mc_seed = 5;
        settings.mc_rng = RngKind::Philox;
        settings.mc_sampler = SamplerKind::PseudoRandom;
        settings.mc_antithetic = false;
        const SimulationMCResult price = simulate_script(plain, *price_model, settings);
        EXPECT_NEAR(tape.price, price.npv(), 1e-10 * price.npv());

        ASSERT_EQ(tape.risks.size(), static_cast<std::size_t>(kParams));
        for (int i = 0; i < kParams; ++i)
            EXPECT_EQ(tape.risk_labels[static_cast<std::size_t>(i)], kNames[i]);
    }
} // namespace quantModeling
