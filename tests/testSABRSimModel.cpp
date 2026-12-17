#include <gtest/gtest.h>

#include "quantModeling/aad/number.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/models/equity/cev_transition.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/equity/sabr_sim_model.hpp"
#include "quantModeling/utils/special_functions.hpp"

#include <cmath>
#include <iostream>
#include <random>
#include <span>
#include <vector>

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

        template <class T>
        struct EuroCallT final : ISimulatableProduct<T>
        {
            Real K;
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"price"};

            EuroCallT(Real k, Real maturity)
                : K(k), tl_{maturity}, dl_(1) {}
            const TimeLine &timeline() const override { return tl_; }
            const std::vector<SampleDef> &defline() const override { return dl_; }
            const std::vector<std::string> &payoff_labels() const override
            {
                return labels_;
            }
            std::size_t n_underlyings() const override { return 1; }
            void payoffs(const Scenario<T> &p, std::vector<T> &out) const override
            {
                using std::max;
                out.assign(1, max(p[0].spots[0] - K, 0.0) / p[0].numeraire);
            }
        };

        template <class T>
        struct DeflatedSpotT final : ISimulatableProduct<T>
        {
            TimeLine tl_;
            std::vector<SampleDef> dl_;
            std::vector<std::string> labels_{"price"};

            explicit DeflatedSpotT(Real maturity)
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
                out.assign(1, p[0].spots[0] / p[0].numeraire);
            }
        };
    } // namespace

    // ── construction validates its inputs ───────────────────────────────────

    TEST(SABRSimModel, RejectsNonPositiveForward)
    {
        EXPECT_THROW((SABRSimModel<Real>{0.0, 0.03, 0.25, 0.6, -0.3, 0.5}),
                     InvalidInput);
    }

    TEST(SABRSimModel, RejectsNonPositiveAlpha)
    {
        EXPECT_THROW((SABRSimModel<Real>{100.0, 0.03, 0.0, 0.6, -0.3, 0.5}),
                     InvalidInput);
    }

    TEST(SABRSimModel, RejectsBetaOutOfRange)
    {
        EXPECT_THROW((SABRSimModel<Real>{100.0, 0.03, 0.25, 1.5, -0.3, 0.5}),
                     InvalidInput);
    }

    TEST(SABRSimModel, RejectsRhoOutOfRange)
    {
        EXPECT_THROW((SABRSimModel<Real>{100.0, 0.03, 0.25, 0.6, -1.5, 0.5}),
                     InvalidInput);
    }

    TEST(SABRSimModel, RejectsNegativeNu)
    {
        EXPECT_THROW((SABRSimModel<Real>{100.0, 0.03, 0.25, 0.6, -0.3, -0.5}),
                     InvalidInput);
    }

    // ── cross-check against Hagan's own closed-form implied vol + Black-76,
    // the pre-existing, independently-tested oracle (models/equity/sabr.hpp,
    // already cross-validated against an arbitrage-free PDE solver in
    // testSABRPDE.cpp). Moderate, realistic parameters and an ATM strike --
    // where Hagan's asymptotic formula is most accurate -- keep the formula's
    // own approximation error inside the tolerance below (the 0.3 band is
    // Hagan's, #500; the simulation itself is within its noise of the exact
    // price, testSABRLiterature.cpp) ─────────────────────────────────────

    TEST(SABRSimModel, AtmPriceMatchesHaganBlack76)
    {
        const Real F0 = 100, K = 100, r = 0.03, Tm = 1.0;
        const SABRParams p{/*alpha=*/0.25, /*beta=*/0.6, /*rho=*/-0.3, /*nu=*/0.5};

        EuroCallT<Real> product(K, Tm);
        SABRSimModel<Real> model(F0, r, p.alpha, p.beta, p.rho, p.nu);

        PricingSettings settings;
        settings.mc_paths = 200000;
        settings.mc_seed = 5;
        settings.mc_antithetic = true;
        const SimulationMCResult res = simulate<Real>(product, model, settings);

        const Real vol = sabr_implied_vol(F0, K, Tm, p);
        const Real df = std::exp(-r * Tm);
        const Real expected = black76_call_price(F0, K, Tm, vol, df);

        EXPECT_NEAR(res.npv(), expected, 4.0 * res.std_error() + 0.3);
    }

    // ── the general oracle: F is driftless by construction -- the SDE has
    // no r/q term at all, unlike a spot process, since r here only builds
    // the numeraire convention (see this model's own class doc). So
    // E^Q[F_T/numeraire(T)] = F0*exp(-r*T), not F0 -- exactly the same
    // "dividend leakage" identity already hit for Kou/Bates (issue #37),
    // except here it is r itself playing q's role, since F carries no
    // drift to compensate for the numeraire's own growth. Holds regardless
    // of alpha/beta/rho/nu, the identity the absorbed CEV transition at F=0
    // has to preserve ───────────────────────────────────────────────────

    TEST(SABRSimModel, DiscountedForwardIsAMartingale)
    {
        const Real F0 = 100, r = 0.03, Tm = 1.0;
        DeflatedSpotT<Real> product(Tm);
        SABRSimModel<Real> model(F0, r, 0.3, 0.4, -0.5, 0.6);

        PricingSettings settings;
        settings.mc_paths = 300000;
        settings.mc_seed = 9;
        settings.mc_antithetic = true;
        const SimulationMCResult res = simulate<Real>(product, model, settings);

        const Real expected = F0 * std::exp(-r * Tm);
        EXPECT_NEAR(res.npv(), expected, 4.0 * res.std_error());
    }

    // ── the shift's crossings of 0 (issues #690, #718): the absorbed mass at
    // every observed date, and the forward's mean (a martingale absorbed at
    // 0), against a closed form, on paths drawn straight into the model at
    // steps of 1/4. Each step's second half shift is decided by the next
    // step's draw, or by the step's fourth draw at an observed date (#718),
    // so nothing is left undecided at the dates.

    template <class Exact>
    void expect_absorbed_mass_exact(double F0, double alpha0, double rho, double nu, const TimeLine &dates,
                                    Exact exact, int n = 100000)
    {
        SABRSimModel<Real> model(F0, 0.0, alpha0, 0.0, rho, nu, 0.25);
        const std::vector<SampleDef> defline(dates.size());
        model.init(dates, defline);
        Scenario<Real> path;
        allocate_scenario(path, defline, model.n_underlyings());
        std::mt19937_64 gen(2026);
        std::normal_distribution<double> normal;
        std::vector<double> z(model.sim_dim());
        std::vector<double> absorbed(dates.size()), mean(dates.size()), second(dates.size());
        for (int p = 0; p < n; ++p)
        {
            for (double &x : z)
                x = normal(gen);
            model.generate_path(std::span<const double>(z), path);
            for (std::size_t d = 0; d < dates.size(); ++d)
            {
                const double F = path[d].spots[0];
                absorbed[d] += F > 0.0 ? 0.0 : 1.0;
                mean[d] += F - F0;
                second[d] += (F - F0) * (F - F0);
            }
        }
        for (std::size_t d = 0; d < dates.size(); ++d)
        {
            const double P = absorbed[d] / n, ex = exact(dates[d]);
            const double m = mean[d] / n;
            std::cout << "[measure] rho=" << rho << " nu=" << nu << " t=" << dates[d] << " P(F=0)=" << P
                      << " exact=" << ex << " z=" << (P - ex) / std::sqrt(ex * (1.0 - ex) / n) << "\n";
            EXPECT_NEAR(P, ex, 4.0 * std::sqrt(ex * (1.0 - ex) / n)) << "t=" << dates[d];
            EXPECT_NEAR(m, 0.0, 4.0 * std::sqrt((second[d] / n - m * m) / n)) << "t=" << dates[d];
        }
    }

    // At beta = 0 and nu = 0 the forward is the absorbed Brownian motion dF =
    // alpha dW1 whatever rho, and the scheme's three pieces per step (half
    // the correlated shift, the orthogonal part, the other half) are
    // Brownian pieces laid end to end, each absorbed exactly (the shift's by
    // its bridge, the orthogonal part by the Bessel transition of dimension
    // 1): P(F_t = 0) = 2 Phi(-F0 / (alpha sqrt t)) at any step. Before #690
    // the shift was a plain translation and its crossings were missed: at
    // steps of 1/4, 0.0378 for the exact 0.0455 (400,000 paths, 23 standard
    // errors). Before #718 the second half of the step ending on a date was
    // left undecided there, so the path had to end with a step of 1e-3 years
    // for this test; the date 0.5 now checks an intermediate observation.

    TEST(SABRSimModel, AbsorbedMassIsExactForTheAbsorbedBrownianMotion)
    {
        const double F0 = 0.5, alpha0 = 0.25;
        expect_absorbed_mass_exact(F0, alpha0, -0.8, 0.0, TimeLine{0.5, 1.0},
                                   [&](double t)
                                   { return std::erfc(F0 / (alpha0 * std::sqrt(t)) / std::sqrt(2.0)); });
    }

    // At beta = 0 and |rho| = 1 the forward is a function of the vol alone,
    // F_t = F0 + rho (alpha_t - alpha0) / nu (no orthogonal noise, no drift
    // in Y = F), absorbed when alpha first reaches alpha0 (1 - nu F0 /
    // (rho alpha0)), that is when W2(t) - nu t / 2 first reaches L = ln(1 -
    // nu F0 / (rho alpha0)) / nu: the first passage of a Brownian motion
    // with drift -nu / 2, P = Phi((-|L| -+ nu t / 2) / sqrt t) + e^(-nu L)
    // Phi((-|L| +- nu t / 2) / sqrt t) (L > 0 for rho = -1, L < 0 for rho =
    // 1). The scheme's shift is exact given the vol, and so is its crossing
    // (issue #718: the vol's bridge meeting a line), at any step and any nu.
    // Before #718 the crossing took the shift for a Brownian motion of the
    // vol frozen over the half step: with nu = 0.8 at steps of 1/4 to t = 2,
    // 0.409 for the exact 0.4269 at rho = -1 and 0.718 for 0.6876 at rho = 1
    // (4e6 paths, 73 and 130 standard errors, the last half's undecided
    // chance counted as absorbed; GPU prototype, 2026-12-17).

    double drifted_first_passage(double L, double mu, double t)
    {
        // P(sup or inf over [0, t] of W_s + mu s reaches L), L != 0.
        const double s = std::sqrt(t);
        if (L > 0.0)
            return 0.5 * std::erfc(-((-L + mu * t) / s) / std::sqrt(2.0)) +
                   std::exp(2.0 * mu * L) * 0.5 * std::erfc(-((-L - mu * t) / s) / std::sqrt(2.0));
        return 0.5 * std::erfc(-((L - mu * t) / s) / std::sqrt(2.0)) +
               std::exp(2.0 * mu * L) * 0.5 * std::erfc(-((L + mu * t) / s) / std::sqrt(2.0));
    }

    TEST(SABRSimModel, AbsorbedMassIsExactAtFullCorrelation)
    {
        const double alpha0 = 0.3, nu = 0.8;
        for (const double rho : {-1.0, 1.0})
        {
            const double F0 = rho < 0.0 ? 0.3 : 0.2;
            const double L = std::log(1.0 - nu * F0 / (rho * alpha0)) / nu;
            expect_absorbed_mass_exact(F0, alpha0, rho, nu, TimeLine{0.75, 2.0},
                                       [&](double t)
                                       { return drifted_first_passage(L, -0.5 * nu, t); });
        }
    }

    // ── the AAD trap, closed ─────────────────────────────────────────────

    TEST(SABRSimModel, CloneKeepsItsOwnParameterPointers)
    {
        SABRSimModel<Real> model(100.0, 0.03, 0.25, 0.6, -0.3, 0.5);
        const auto clone = model.clone();

        ASSERT_EQ(model.parameters().size(), clone->parameters().size());
        for (std::size_t i = 0; i < model.parameters().size(); ++i)
            EXPECT_NE(model.parameters()[i], clone->parameters()[i])
                << "parameter " << i << " (" << model.parameter_labels()[i] << ")";
    }

    // ── nu's adjoint matches a common-random-number bump on the same path:
    // the forward's step inverts a continuous distribution function (its
    // derivative comes from the implicit function theorem) and an absorbed
    // step starts where that function's atom ends, continuously, so there is
    // no discreteness to trip over here ─────────────────────────────────────

    TEST(SABRSimModel, NuAdjointMatchesCommonRandomNumberBump)
    {
        const Real F0 = 100, r = 0.03, alpha0 = 0.25, beta = 0.6, rho = -0.3,
                   K = 100.0, Tm = 1.0 / 50.0; // one internal step
        const double base_nu = 0.5;
        const double h = 1e-4;

        EuroCallT<Number> product(K, Tm);

        auto price_for = [&](double nu)
        {
            Tape local_tape;
            TapeSwitch guard(local_tape);
            SABRSimModel<Number> m{Number(F0), Number(r), Number(alpha0), beta,
                                   Number(rho), Number(nu)};
            m.init(product.timeline(), product.defline());
            Scenario<Number> path;
            allocate_scenario(path, product.defline(), m.n_underlyings());
            std::vector<double> z(m.sim_dim(), 0.6);
            m.generate_path(std::span<const double>(z), path);
            std::vector<Number> payoffs(1);
            product.payoffs(path, payoffs);
            return payoffs[0].value();
        };

        const double bump =
            (price_for(base_nu + h) - price_for(base_nu - h)) / (2.0 * h);

        Tape tape;
        TapeSwitch guard(tape);
        Number nu(base_nu);
        SABRSimModel<Number> model{Number(F0), Number(r), Number(alpha0),
                                   beta, Number(rho), nu};
        model.init(product.timeline(), product.defline());
        Scenario<Number> path;
        allocate_scenario(path, product.defline(), model.n_underlyings());
        std::vector<double> z(model.sim_dim(), 0.6);
        model.generate_path(std::span<const double>(z), path);
        std::vector<Number> payoffs(1);
        product.payoffs(path, payoffs);
        payoffs[0].propagate_to_start();

        EXPECT_NEAR(nu.adjoint(), bump, 1e-4);
    }

    // ── simulate_aad reports all five parameters, correctly labelled ────────

    TEST(SABRSimModel, SimulateAadReportsAllFiveParameters)
    {
        Tape tape;
        TapeSwitch guard(tape);

        EuroCallT<Number> product(100.0, 1.0);
        SABRSimModel<Number> model{Number(100.0), Number(0.03), Number(0.25),
                                   0.6, Number(-0.3), Number(0.5)};

        const AADSimulResults res = simulate_aad(product, model, 50000, 4);

        ASSERT_EQ(res.risk_labels.size(), 5u);
        EXPECT_EQ(res.risk_labels[0], "forward");
        EXPECT_EQ(res.risk_labels[1], "rate");
        EXPECT_EQ(res.risk_labels[2], "alpha");
        EXPECT_EQ(res.risk_labels[3], "rho");
        EXPECT_EQ(res.risk_labels[4], "nu");

        EXPECT_GT(res.risks[0], 0.0); // delta of an ATM call: positive
        for (double se : res.risk_std_errors)
            EXPECT_GT(se, 0.0);
    }

    // ── the absorbed CEV transition (models/equity/cev_transition.hpp) ───

    namespace
    {
        double normal_cdf(double z)
        {
            return 0.5 * std::erfc(-z / std::sqrt(2.0));
        }

        /// The absorbed squared Bessel law through its duality with the
        /// non-central chi-square (Schroder 1989): P(s' <= s) = 1 -
        /// F_chi2(2u; 2 nu, 2s), each side computed on its own.
        double lower_cdf(double u, double nu, double s)
        {
            return noncentral_chi2_ccdf(2.0 * u, 2.0 * nu, 2.0 * s);
        }
        double upper_cdf(double u, double nu, double s)
        {
            return noncentral_chi2_cdf(2.0 * u, 2.0 * nu, 2.0 * s);
        }
    } // namespace

    TEST(CevTransition, QuantileInvertsTheNonCentralChiSquare)
    {
        // Both evaluations (the mixture below u = 40, the large-argument
        // expansion above) against the library's non-central chi-square,
        // summed term by term from incomplete gammas: an independent route.
        for (const double u : {0.05, 0.7, 3.0, 15.0, 39.5, 40.5, 90.0, 600.0, 2e4})
            for (const double nu : {0.5, 1.0, 1.28125, 2.5})
                for (const double z : {-4.0, -1.5, -0.2, 0.0, 0.4, 1.7, 3.5})
                {
                    const BesselQuantile q = absorbed_besq_quantile(u, nu, z, false);
                    const double p0 = regularized_gamma_q(nu, u); // the atom at 0
                    if (q.s == 0.0)
                    {
                        EXPECT_LE(normal_cdf(z), p0 * (1.0 + 1e-12)) << "u=" << u << " nu=" << nu << " z=" << z;
                        continue;
                    }
                    const double target = z <= 0.0 ? normal_cdf(z) : normal_cdf(-z);
                    const double got = z <= 0.0 ? lower_cdf(u, nu, q.s) : upper_cdf(u, nu, q.s);
                    EXPECT_NEAR(got, target, 1e-10 * target) << "u=" << u << " nu=" << nu << " z=" << z;
                }
    }

    TEST(CevTransition, IndexOneHalfIsTheAbsorbedBrownianMotion)
    {
        // nu = 1/2 is dimension 1: y' = sqrt(s) is y + G / sqrt(2) absorbed
        // at 0, whose law the reflection principle gives in closed form.
        const double sigma = 1.0 / std::sqrt(2.0);
        for (const double u : {0.3, 4.0, 60.0})
        {
            const double y = std::sqrt(u);
            const double p0 = 2.0 * normal_cdf(-y / sigma);
            for (const double z : {-2.5, -0.6, 0.1, 1.2, 2.8})
            {
                const BesselQuantile q = absorbed_besq_quantile(u, 0.5, z, false);
                if (normal_cdf(z) <= p0)
                {
                    EXPECT_EQ(q.s, 0.0) << "u=" << u << " z=" << z;
                    continue;
                }
                const double v = std::sqrt(q.s);
                const double cdf = p0 + (normal_cdf((v - y) / sigma) - normal_cdf(-y / sigma)) -
                                   (normal_cdf((v + y) / sigma) - normal_cdf(y / sigma));
                EXPECT_NEAR(cdf, normal_cdf(z), 1e-13) << "u=" << u << " z=" << z;
            }
        }
    }

    TEST(CevTransition, DerivativesMatchCentralDifferences)
    {
        // ds/du, ds/dnu and ds/dz by the implicit function theorem, in both
        // evaluations, against a five-point difference of the quantile.
        for (const double u : {0.8, 12.0, 35.0, 55.0, 400.0, 1e4})
            for (const double nu : {0.5, 1.28125, 3.0})
                for (const double z : {-1.8, -0.3, 0.5, 2.2})
                {
                    const BesselQuantile q = absorbed_besq_quantile(u, nu, z, true);
                    if (q.s == 0.0)
                        continue;
                    auto s_at = [&](double uu, double nn)
                    { return absorbed_besq_quantile(uu, nn, z, false).s; };
                    const double hu = 1e-3 * u, hn = 1e-3 * nu;
                    const double du = (-s_at(u + 2 * hu, nu) + 8 * s_at(u + hu, nu) - 8 * s_at(u - hu, nu) +
                                       s_at(u - 2 * hu, nu)) /
                                      (12 * hu);
                    const double dn = (-s_at(u, nu + 2 * hn) + 8 * s_at(u, nu + hn) - 8 * s_at(u, nu - hn) +
                                       s_at(u, nu - 2 * hn)) /
                                      (12 * hn);
                    EXPECT_NEAR(q.ds_du, du, 1e-6 * std::abs(du) + 1e-9) << "u=" << u << " nu=" << nu << " z=" << z;
                    EXPECT_NEAR(q.ds_dnu, dn, 1e-6 * std::abs(dn) + 1e-9) << "u=" << u << " nu=" << nu << " z=" << z;
                    auto s_z = [&](double zz)
                    { return absorbed_besq_quantile(u, nu, zz, false).s; };
                    const double hz = 1e-3;
                    const double dz =
                        (-s_z(z + 2 * hz) + 8 * s_z(z + hz) - 8 * s_z(z - hz) + s_z(z - 2 * hz)) / (12 * hz);
                    EXPECT_NEAR(q.ds_dz, dz, 1e-6 * std::abs(dz) + 1e-9) << "u=" << u << " nu=" << nu << " z=" << z;
                }
    }

    TEST(CevTransition, IsContinuousAcrossItsTwoEvaluations)
    {
        for (const double z : {-2.0, -0.5, 0.7, 2.5})
        {
            const double below = absorbed_besq_quantile(40.0 * (1.0 - 1e-12), 1.28125, z, false).s;
            const double above = absorbed_besq_quantile(40.0 * (1.0 + 1e-12), 1.28125, z, false).s;
            EXPECT_NEAR(below, above, 1e-11 * above) << "z=" << z;
        }
    }

    TEST(CevTransition, StorageFreeEvaluationsMatchTheStoredWindows)
    {
        // Issue #600: the evaluations the CPU and the GPU share (no array but
        // the expansion's coefficients) against the stored windows the AAD
        // derivatives keep, on both sides and across the window, including
        // points far enough out that a window end underflows. The two sum
        // the same terms through other recurrences: rounding apart. Largest
        // relative gap measured 8.4e-15 (value) and 7.8e-15 (density), on
        // windows of up to some 900 terms, 2026-12-13.
        using namespace cev_detail;
        double worst_value = 0.0, worst_density = 0.0;
        for (const double u : {0.05, 0.7, 3.0, 15.0, 39.5, 90.0, 600.0, 2300.0})
            for (const double nu : {0.5, 1.28125, 2.5, 24.0})
            {
                Mixture stored(u, nu, false, scratch());
                const MixtureWindow window(u, nu);
                ASSERT_EQ(window.n_lo, stored.n_lo);
                ASSERT_EQ(window.n_hi, stored.n_hi);
                ASSERT_EQ(window.p0, stored.p0);
                const double sd = std::sqrt(u + 1.0);
                for (const double k : {-30.0, -12.0, -4.0, -1.0, 0.0, 0.5, 2.0, 6.0, 15.0, 40.0})
                {
                    const double s = std::max(u + k * sd, 1e-3 * (u + 1.0));
                    for (const bool lower : {true, false})
                    {
                        double v0 = 0.0, d0 = 0.0, v1 = 0.0, d1 = 0.0;
                        stored.evaluate(s, lower, v0, d0);
                        window.evaluate(s, lower, v1, d1);
                        EXPECT_NEAR(v1, v0, 1e-14 * v0 + 1e-300) << "u=" << u << " nu=" << nu << " s=" << s;
                        EXPECT_NEAR(d1, d0, 1e-14 * d0 + 1e-300) << "u=" << u << " nu=" << nu << " s=" << s;
                        if (v0 > 1e-290)
                            worst_value = std::max(worst_value, std::abs(v1 / v0 - 1.0));
                        if (d0 > 1e-290)
                            worst_density = std::max(worst_density, std::abs(d1 / d0 - 1.0));
                    }
                }
            }
        for (const double u : {40.0, 90.0, 600.0, 2e4, 1.5e6})
            for (const double nu : {0.5, 1.0, 1.28125, 2.5})
            {
                if (u < 4.0 * nu * nu)
                    continue;
                Asymptotic stored(u, nu, false, scratch());
                const AsymptoticSeries series(u, nu);
                for (const double w : {-2.5, -0.8, -0.1, 0.0, 0.3, 1.1, 2.9})
                    for (const bool lower : {true, false})
                    {
                        double v0 = 0.0, d0 = 0.0, v1 = 0.0, d1 = 0.0;
                        stored.evaluate(w, lower, v0, d0);
                        series.evaluate(w, lower, v1, d1);
                        EXPECT_NEAR(v1, v0, 1e-14 * v0 + 1e-300) << "u=" << u << " nu=" << nu << " w=" << w;
                        EXPECT_NEAR(d1, d0, 1e-14 * d0 + 1e-300) << "u=" << u << " nu=" << nu << " w=" << w;
                        worst_value = std::max(worst_value, std::abs(v1 / v0 - 1.0));
                        worst_density = std::max(worst_density, std::abs(d1 / d0 - 1.0));
                    }
            }
        std::cout << "[measure] storage_free worst_value=" << worst_value << " worst_density=" << worst_density << "\n";
    }

    void expect_adjoints_match_bumps_near_the_boundary(Time max_dt)
    {
        const double F0 = 0.07, alpha0 = 0.4, beta = 0.5, rho = -0.6, nu = 0.8, Tm = 3.0, K = 0.07;
        EuroCallT<Number> product(K, Tm);
        std::mt19937_64 gen(17);
        std::normal_distribution<double> normal;
        SABRSimModel<Real> probe(F0, 0.0, alpha0, beta, rho, nu, max_dt);
        probe.init(product.timeline(), product.defline());
        std::vector<std::vector<double>> draws(200, std::vector<double>(probe.sim_dim()));
        for (auto &z : draws)
            for (double &x : z)
                x = normal(gen);

        auto price_real = [&](const double p[4])
        {
            EuroCallT<Real> call(K, Tm);
            SABRSimModel<Real> m(p[0], 0.0, p[1], beta, p[2], p[3], max_dt);
            m.init(call.timeline(), call.defline());
            Scenario<Real> path;
            allocate_scenario(path, call.defline(), m.n_underlyings());
            std::vector<Real> out(1);
            double sum = 0.0;
            for (const auto &z : draws)
            {
                m.generate_path(std::span<const double>(z), path);
                call.payoffs(path, out);
                sum += out[0];
            }
            return sum / static_cast<double>(draws.size());
        };

        Tape tape;
        TapeSwitch guard(tape);
        Number f(F0), r(0.0), a(alpha0), c(rho), n(nu);
        SABRSimModel<Number> model(f, r, a, beta, c, n, max_dt);
        model.init(product.timeline(), product.defline());
        Scenario<Number> path;
        allocate_scenario(path, product.defline(), model.n_underlyings());
        std::vector<Number> out(1);
        Number total(0.0);
        for (const auto &z : draws)
        {
            model.generate_path(std::span<const double>(z), path);
            product.payoffs(path, out);
            total = total + out[0];
        }
        total = total / static_cast<double>(draws.size());
        total.propagate_to_start();

        const double base[4] = {F0, alpha0, rho, nu};
        const double adjoints[4] = {f.adjoint(), a.adjoint(), c.adjoint(), n.adjoint()};
        EXPECT_NEAR(total.value(), price_real(base), 1e-15);
        for (int i = 0; i < 4; ++i)
        {
            const double h = 1e-6 * std::abs(base[i]);
            double up[4], down[4];
            for (int j = 0; j < 4; ++j)
                up[j] = down[j] = base[j];
            up[i] += h;
            down[i] -= h;
            const double bump = (price_real(up) - price_real(down)) / (2.0 * h);
            EXPECT_NEAR(adjoints[i], bump, 1e-6 * std::abs(bump) + 1e-9) << "parameter " << i;
        }
    }

    TEST(SABRSimModel, AdjointsMatchBumpsNearTheBoundary)
    {
        // BENCHOP set II's low forward and high vol of vol, on 3 years:
        // paths absorbed, paths through the mixture and through the
        // expansion. Every adjoint of the call against a common-random-number
        // central bump over the same 200 paths.
        expect_adjoints_match_bumps_near_the_boundary(1.0 / 50.0);
    }

    TEST(SABRSimModel, AdjointsMatchBumpsThroughTheShiftsCrossings)
    {
        // The same at steps of 1/4, where the shift's chance of touching 0
        // (issue #690) is far from 0 on many steps: it moves the Bessel
        // step's draw, and the tape carries that move (sabr_step.hpp,
        // forward_step).
        expect_adjoints_match_bumps_near_the_boundary(0.25);
    }

} // namespace quantModeling
