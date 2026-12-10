#include <gtest/gtest.h>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/rates/vasicek.hpp"
#include "quantModeling/models/rates/vasicek_series.hpp"
#include "quantModeling/models/rates/vasicek_sim_model.hpp"

#include <cmath>
#include <span>
#include <vector>

// issue #37, "rate models in the timeline architecture": VasicekSimModel<T>
// is the first short-rate model wired for AAD this way. Hull-White with a
// constant theta is the same process (b = theta/a -- see
// models/rates/hull_white.hpp), so this one model covers both.

namespace quantModeling
{
    namespace
    {
        using aad::Number;
        using aad::Tape;

        struct TapeSwitch
        {
            Tape *saved = Number::tape;
            explicit TapeSwitch(Tape &t) { Number::tape = &t; }
            ~TapeSwitch() { Number::tape = saved; }
        };

        /// Pays 1 unit of numeraire at maturity, deflated: E^Q[1/N(T)] is
        /// exactly the zero-coupon bond price P(0,T) by definition of the
        /// numeraire -- the fundamental identity this whole model's exact
        /// joint (r, integral of r) simulation has to reproduce.
        template <class T>
        struct DiscountedUnitPayoffT final : ISimulatableProduct<T>
        {
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"price"};

            explicit DiscountedUnitPayoffT(Real maturity)
                : tl_{maturity}, dl_(1) {}
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override
            {
                return labels_;
            }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<T> &p, std::vector<T> &out) const override
            {
                out.assign(1, T(1.0) / p[0].numeraire);
            }
        };
    } // namespace

    TEST(VasicekSimModel, RejectsNonPositiveMeanReversion)
    {
        EXPECT_THROW((VasicekSimModel<Real>{0.03, 0.0, 0.04, 0.01}), InvalidInput);
    }

    TEST(VasicekSimModel, RejectsNonPositiveVol)
    {
        EXPECT_THROW((VasicekSimModel<Real>{0.03, 0.5, 0.04, 0.0}), InvalidInput);
    }

    // ── the cheapest, strongest check: no Monte-Carlo noise at all. The
    // T-typed A(tau)*exp(-B(tau)*r0) ported into VasicekSimModel must
    // reproduce VasicekModel's own closed-form ZCB price to machine
    // precision -- proves the formula was ported correctly before any
    // simulation even runs ─────────────────────────────────────────────────

    TEST(VasicekSimModel, ZcbPriceMatchesTheReferenceClosedFormExactly)
    {
        const Real r0 = 0.03, a = 0.5, b = 0.04, sigma = 0.01;
        VasicekModel reference(a, b, sigma, r0);
        VasicekSimModel<Real> model(r0, a, b, sigma);

        for (Real T : {0.25, 1.0, 5.0, 10.0})
            EXPECT_NEAR(model.zcb_price(T), reference.zcb_price(T), 1e-12);
    }

    // ── the identity the joint (r, integral of r) simulation must satisfy:
    // a unit payoff discounted by the *realized* numeraire averages to
    // exactly the zero-coupon bond price, for every maturity -- this is
    // what actually exercises the Cholesky-style joint draw, not just the
    // discount formula above ────────────────────────────────────────────────

    TEST(VasicekSimModel, DiscountedUnitPayoffMatchesZcbPrice)
    {
        const Real r0 = 0.03, a = 0.5, b = 0.04, sigma = 0.015;

        for (Real Tm : {0.5, 2.0, 7.0})
        {
            DiscountedUnitPayoffT<Real> product(Tm);
            VasicekSimModel<Real> model(r0, a, b, sigma);

            PricingSettings settings;
            settings.mc_paths = 100000;
            settings.mc_seed = 3;
            settings.mc_antithetic = true;
            const SimulationMCResult res = simulate<Real>(product, model, settings);

            const Real expected = model.zcb_price(Tm);
            EXPECT_NEAR(res.npv(), expected, 4.0 * res.std_error())
                << "maturity " << Tm;
        }
    }

    TEST(VasicekSeries, MatchTheirClosedFormsInLongDoubleAndHoLeeAtZero)
    {
        // Both sides of the |x| = 1 switch; long double keeps ~19 digits, so
        // the closed forms' cancellation at x = 1e-2 still leaves ~13.
        namespace vs = vasicek_series;
        for (const double x : {1e-2, 0.1, 0.5, 0.999, 1.001, 2.0, 5.0})
        {
            const long double X = x, u = -std::expm1(-X);
            const long double c1 = (u / X - 1.0L) / X;
            const long double c1_2 = (-std::expm1(-2.0L * X) / (2.0L * X) - 1.0L) / (2.0L * X);
            const long double g2 = (u - X + 0.5L * u * u) / (X * X * X);
            const long double k = (c1_2 - c1) / X;
            EXPECT_NEAR(vs::c1(x), static_cast<double>(c1), 1e-13 * std::abs(static_cast<double>(c1))) << x;
            EXPECT_NEAR(vs::g2(x), static_cast<double>(g2), 1e-12 * std::abs(static_cast<double>(g2))) << x;
            EXPECT_NEAR(vs::k(x), static_cast<double>(k), 1e-12 * std::abs(static_cast<double>(k))) << x;
        }
        EXPECT_DOUBLE_EQ(vs::c1(0.0), -0.5);
        EXPECT_DOUBLE_EQ(vs::g2(0.0), -1.0 / 3.0);
        EXPECT_DOUBLE_EQ(vs::k(0.0), 1.0 / 6.0);
        EXPECT_DOUBLE_EQ(vs::phi(0.0), 1.0);
    }

    // ── small mean reversion on daily steps (#516): the step's variance of
    // the integrated rate, sigma^2 (dt - 2B + h) / a^2 written directly, lost
    // digits as 1 / (a dt)^2 (1.5 % at a = 0.01, negative under the square
    // root near a = 1e-4); by series it keeps them down to Ho-Lee ─────────────

    TEST(VasicekSimModel, DailyStepsWithVanishingMeanReversionStayExact)
    {
        struct DailyUnitPayoff final : ISimulatableProduct<Real>
        {
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"price"};
            DailyUnitPayoff()
            {
                for (int d = 1; d <= 252; ++d)
                    tl_.push_back(d / 252.0);
                dl_.resize(tl_.size());
            }
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<Real> &p, std::vector<Real> &out) const override
            {
                out.assign(1, 1.0 / p.back().numeraire);
            }
        };
        const Real r0 = 0.03, b = 0.04, sigma = 0.2; // a large vol makes the convexity visible
        for (const Real a : {1e-2, 1e-4, 1e-6})
        {
            DailyUnitPayoff product;
            VasicekSimModel<Real> model(r0, a, b, sigma);
            PricingSettings settings;
            settings.mc_paths = 100000;
            settings.mc_seed = 5;
            settings.mc_antithetic = true;
            const SimulationMCResult res = simulate<Real>(product, model, settings);
            ASSERT_TRUE(std::isfinite(res.npv())) << "a=" << a;
            EXPECT_NEAR(res.npv(), model.zcb_price(1.0), 4.0 * res.std_error()) << "a=" << a;
        }
    }

    TEST(VasicekSimModel, CloneKeepsItsOwnParameterPointers)
    {
        VasicekSimModel<Real> model(0.03, 0.5, 0.04, 0.01);
        const auto clone = model.clone();

        ASSERT_EQ(model.parameters().size(), clone->parameters().size());
        for (std::size_t i = 0; i < model.parameters().size(); ++i)
            EXPECT_NE(model.parameters()[i], clone->parameters()[i])
                << "parameter " << i << " (" << model.parameter_labels()[i] << ")";
    }

    // ── sigma's adjoint matches a common-random-number bump on the same
    // path: no branch anywhere in this model (no clamp, no absorption), so
    // there is no discreteness to trip over ─────────────────────────────────

    TEST(VasicekSimModel, VolAdjointMatchesCommonRandomNumberBump)
    {
        const Real r0 = 0.03, a = 0.5, b = 0.04, base_sigma = 0.01, Tm = 2.0;
        const double h = 1e-5;

        DiscountedUnitPayoffT<Number> product(Tm);

        auto price_for = [&](double sigma)
        {
            Tape local_tape;
            TapeSwitch guard(local_tape);
            VasicekSimModel<Number> m{Number(r0), Number(a), Number(b), Number(sigma)};
            m.init(product.timeline(), product.defline());
            Scenario<Number> path;
            allocate_scenario(path, product.defline(), m.n_underlyings());
            std::vector<double> z(m.sim_dim(), 0.4);
            m.generate_path(std::span<const double>(z), path);
            std::vector<Number> payoffs(1);
            product.payoffs(path, payoffs);
            return payoffs[0].value();
        };

        const double bump = (price_for(base_sigma + h) - price_for(base_sigma - h)) / (2.0 * h);

        Tape tape;
        TapeSwitch guard(tape);
        Number sigma(base_sigma);
        VasicekSimModel<Number> model{Number(r0), Number(a), Number(b), sigma};
        model.init(product.timeline(), product.defline());
        Scenario<Number> path;
        allocate_scenario(path, product.defline(), model.n_underlyings());
        std::vector<double> z(model.sim_dim(), 0.4);
        model.generate_path(std::span<const double>(z), path);
        std::vector<Number> payoffs(1);
        product.payoffs(path, payoffs);
        payoffs[0].propagate_to_start();

        EXPECT_NEAR(sigma.adjoint(), bump, 1e-4);
    }

    // ── simulate_aad reports all four parameters; r0's risk matches the
    // closed form dP/dr0 = -B(T)*P(0,T), differentiated by hand ────────────

    TEST(VasicekSimModel, SimulateAadReportsAllFourParametersAndR0RiskMatchesClosedForm)
    {
        const Real r0 = 0.03, a = 0.5, b = 0.04, sigma = 0.01, Tm = 3.0;

        Tape tape;
        TapeSwitch guard(tape);

        DiscountedUnitPayoffT<Number> product(Tm);
        VasicekSimModel<Number> model{Number(r0), Number(a), Number(b), Number(sigma)};

        const AADSimulResults res = simulate_aad(product, model, 100000, 6);

        ASSERT_EQ(res.risk_labels.size(), 4u);
        EXPECT_EQ(res.risk_labels[0], "r0");
        EXPECT_EQ(res.risk_labels[1], "mean_reversion");
        EXPECT_EQ(res.risk_labels[2], "long_term_rate");
        EXPECT_EQ(res.risk_labels[3], "vol");

        const VasicekModel reference(a, b, sigma, r0);
        const Real B_T = reference.B(Tm);
        const Real expected_dP_dr0 = -B_T * reference.zcb_price(Tm);

        EXPECT_NEAR(res.risks[0], expected_dP_dr0, 4.0 * res.risk_std_errors[0]);
        for (double se : res.risk_std_errors)
            EXPECT_GT(se, 0.0);
    }

} // namespace quantModeling
