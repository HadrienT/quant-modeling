#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/preintegration.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad2.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// Analytic preintegration along the spot's own Brownian motion (issue #747;
// Bayer, Ben Hammouda & Tempone, arxiv-2111.01874 §2.2).

namespace quantModeling
{
    namespace
    {
        using aad::Number;

        ValuationContext ctx()
        {
            return ValuationContext{Date::from_iso("2026-01-01")};
        }

        // ── products ────────────────────────────────────────────────────────

        std::string dated(const std::string &frequency, const std::string &knock_outs, const std::string &payment)
        {
            return "schedule(2026-01-02, 2026-12-31, " + frequency + ", US, F)\n" + knock_outs + "2027-01-01\n" +
                   knock_outs + "    pays " + payment + "\n";
        }
        const std::string kDigital = "2027-01-01\n    if spot() > 100 then pays 100 endIf\n";
        const std::string kUpAndOut = dated("1D", "    knockOutAbove(130)\n", "max(spot() - 100, 0)");
        const std::string kDoubleBarrier =
            dated("1W", "    knockOutBelow(80)\n    knockOutAbove(130)\n", "max(spot() - 100, 0)");
        const std::string kNoTouch = dated("1W", "    knockOutBelow(80)\n    knockOutAbove(130)\n", "100");
        const std::string kDownAndOutPut = dated("1W", "    knockOutBelow(75)\n", "max(105 - spot(), 0)");
        // A payment before every barrier date, one between, one after: the
        // knock-out sets are not all the same.
        const std::string kCoupons = "2026-02-02\n    if spot() > 95 then pays 5 endIf\n"
                                     "2026-04-01\n    knockOutBelow(80)\n"
                                     "2026-09-01\n    knockOutBelow(80)\n    pays 7\n"
                                     "2027-01-01\n    knockOutBelow(85)\n    pays 100 + max(spot() - 110, 0)\n";
        // Not affine in one date's spot between its roots.
        const std::string kPower = "2026-07-01\n    pays spot() / 10\n"
                                   "2027-01-01\n    if spot() > 105 then pays (spot() - 90) * (spot() - 90) / 50 endIf\n";

        // An autocall with a memory coupon written on thresholds: five levels
        // on flags and counters that only move at the levels.
        const std::string kAutocall =
            "2026-01-02\n    alive = 1\n    miss = 0\n"
            "2026-07-01\n    if spot() >= 80 then\n        pays 4\n    else\n        miss = 1\n    endIf\n"
            "    if spot() >= 105 then\n        pays 100\n        alive = 0\n    endIf\n"
            "2027-01-01\n    if spot() >= 80 then\n        pays alive * (100 + 4 * (1 + miss))\n    else\n"
            "        if spot() >= 70 then\n            pays alive * 100\n        else\n"
            "            pays alive * spot()\n        endIf\n    endIf\n";

        struct Named
        {
            const char *name;
            const std::string &script;
        };
        const std::vector<Named> kProducts = {
            {"digital", kDigital}, {"up-and-out", kUpAndOut}, {"double barrier", kDoubleBarrier}, {"double no-touch", kNoTouch}, {"down-and-out put", kDownAndOutPut}, {"coupons", kCoupons}, {"power", kPower}, {"autocall", kAutocall}};

        template <class T = Real>
        ScriptedProduct<T> product(const std::string &script, bool preintegration = true)
        {
            ScriptSettings s;
            s.preintegration = preintegration;
            return ScriptedProduct<T>(script, ctx(), s);
        }

        // ── models ──────────────────────────────────────────────────────────

        /// spot, rate, dividend, v0, kappa, theta, xi, rho.
        using Params = std::vector<double>;
        // The study's (Feller 0.19), and SPY's fit of 2026-11-18 (0.13).
        const Params kStudy{100.0, 0.05, 0.02, 0.04, 1.5, 0.04, 0.8, -0.7};
        const Params kSpy{100.0, 0.05, 0.02, 0.0485, 3.314, 0.0374, 1.377, -0.70};
        // Above Feller (2.7).
        const Params kFeller{100.0, 0.05, 0.02, 0.04, 3.0, 0.04, 0.3, -0.7};

        template <class T = Real>
        BatesSimModel<T> heston(const Params &p, Time max_dt = 1.0 / 252.0)
        {
            return BatesSimModel<T>(T(p[0]), T(p[1]), T(p[2]), T(p[3]), T(p[4]), T(p[5]), T(p[6]), T(p[7]), T(0.0),
                                    T(0.0), T(0.0), max_dt);
        }
        template <class T = Real>
        BlackScholesSimModel<T> black_scholes(double spot = 100.0, double vol = 0.2)
        {
            return BlackScholesSimModel<T>(T(spot), T(0.05), T(0.02), T(vol));
        }

        enum class Law
        {
            BlackScholes,
            Euler,
            QE,
        };
        const std::vector<std::pair<const char *, Law>> kLaws = {
            {"Black-Scholes", Law::BlackScholes}, {"Heston Euler", Law::Euler}, {"Heston QE", Law::QE}};

        std::unique_ptr<ISimulationModel<Real>> model(Law law, const Params &p = kStudy, Time max_dt = 1.0 / 252.0)
        {
            if (law == Law::BlackScholes)
                return std::make_unique<BlackScholesSimModel<Real>>(black_scholes(p[0]));
            auto m = std::make_unique<BatesSimModel<Real>>(heston(p, max_dt));
            m->set_variance_scheme(law == Law::QE ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler);
            return m;
        }

        // ── draws ───────────────────────────────────────────────────────────

        std::vector<double> draws(std::size_t n, std::uint64_t seed, std::uint64_t path, Law law)
        {
            std::vector<double> z(n);
            for (std::size_t j = 0; j < n; ++j)
                if (law == Law::BlackScholes || j % 4 < 2) // Heston reads no jump draw
                    z[j] = inverse_normal_cdf(philox_uniform(seed, path, static_cast<std::uint32_t>(j)));
            return z;
        }

        /// The draws generate_path() needs to follow the path affine_log_spot
        /// builds from z (its comment): only Heston's Euler step reads them
        /// differently.
        std::vector<double> as_generated(Law law, std::vector<double> z, double rho)
        {
            if (law == Law::Euler)
                for (std::size_t i = 0; i + 3 < z.size(); i += 4)
                {
                    const double perp = z[i], v = z[i + 1], rb = std::sqrt(1.0 - rho * rho);
                    z[i] = rho * v + rb * perp;
                    z[i + 1] = rb * v - rho * perp;
                }
            return z;
        }

        /// Where the draws of W_perp are, and dy per unit of each.
        struct Direction
        {
            std::size_t first = 0, stride = 1;
            std::vector<double> d;

            Direction(Law law, const TimeLine &times)
                : first(law == Law::QE ? 1 : 0), stride(law == Law::BlackScholes ? 1 : 4)
            {
                double prev = 0.0;
                for (const Time t : times)
                    d.push_back(std::sqrt((t - prev) / times.back())), prev = t;
            }
            /// z with its terminal value replaced by y.
            std::vector<double> at(std::vector<double> z, double y) const
            {
                double own = 0.0;
                for (std::size_t k = 0; k < d.size(); ++k)
                    own += d[k] * z[k * stride + first];
                for (std::size_t k = 0; k < d.size(); ++k)
                    z[k * stride + first] += (y - own) * d[k];
                return z;
            }
        };

        /// The product's script as a hard one: thresholds for knock-outs.
        ScriptedProduct<Real> hard(const std::string &script)
        {
            ScriptSettings s;
            s.knock_outs_as_thresholds = true;
            return ScriptedProduct<Real>(script, ctx(), s);
        }

        struct Moments
        {
            double n = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0;
            void add(double x) { n += 1, s1 += x, s2 += x * x, s3 += x * x * x, s4 += x * x * x * x; }
            double mean() const { return s1 / n; }
            double variance() const { return (s2 / n - mean() * mean()) * n / (n - 1); }
            double std_error() const { return std::sqrt(variance() / n); }
            double kurtosis() const
            {
                const double m = mean(), v = s2 / n - m * m;
                return (s4 / n - 4 * m * s3 / n + 6 * m * m * s2 / n - 3 * m * m * m * m) / (v * v);
            }
        };

        PricingSettings cpu(int paths, SamplerKind sampler = SamplerKind::PseudoRandom)
        {
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = 747;
            s.mc_rng = RngKind::Philox;
            s.mc_sampler = sampler;
            s.mc_antithetic = false;
            s.mc_device = ComputeDevice::Cpu;
            return s;
        }
    } // namespace

    // ── the plan ────────────────────────────────────────────────────────────

    TEST(Preintegration, ThePlanSaysWhatIsAffineAndWhichEventsRun)
    {
        const ScriptedProduct<Real> digital = product(kDigital), ko = product(kUpAndOut), coupons = product(kCoupons),
                                    power = product(kPower);
        EXPECT_TRUE(digital.preintegration_plan()->constant_between_roots);
        EXPECT_TRUE(digital.preintegration_plan()->affine_payments);

        const SmoothingPlan &k = *ko.preintegration_plan();
        const std::size_t last = ko.defline().size() - 1;
        EXPECT_GT(last, 240u); // daily
        EXPECT_FALSE(k.constant_between_roots);
        EXPECT_TRUE(k.affine_payments);
        EXPECT_EQ(k.linear_event, last);
        // The first event sets the weight to 1, the last one pays.
        EXPECT_EQ(k.active_events, (std::vector<std::size_t>{0, last}));

        EXPECT_TRUE(coupons.preintegration_plan()->affine_payments);
        EXPECT_FALSE(coupons.preintegration_plan()->zero_once_knocked_out);
        EXPECT_FALSE(power.preintegration_plan()->affine_payments);

        const auto affine = [](const std::string &payment)
        { return product("2026-07-01\n    x = spot()\n2027-01-01\n    pays " + payment + "\n")
              .preintegration_plan()
              ->affine_payments; };
        EXPECT_TRUE(affine("3 * max(spot(), 90) / 100 + df(2028-01-01)"));
        EXPECT_TRUE(affine("abs(spot() - 100) - min(spot(), 120)"));
        EXPECT_TRUE(affine("2 * fwd(2028-01-01)"));
        EXPECT_FALSE(affine("spot() * spot()"));
        EXPECT_FALSE(affine("spot() + x"));
        EXPECT_FALSE(affine("spot() / x"));
        EXPECT_FALSE(affine("exp(spot() / 100)"));
    }

    TEST(Preintegration, AScriptOutsideTheRulesKeepsItsRouteToTheBit)
    {
        const std::string schedule = "schedule(2026-01-30, 2026-12-15, 1M, US, F)\n";
        const std::vector<std::string> outside = {
            // a running maximum; a level on a fixing to come; an average; vol()
            "2026-01-02\n    m = 0\n" + schedule + "    m = max(m, spot())\n2027-01-01\n    if m > 110 then pays 100 endIf\n",
            "2026-03-01\n    s0 = spot()\n2027-01-01\n    if spot() > s0 then pays 100 endIf\n",
            "2026-01-02\n    a = 0\n" + schedule + "    a = a + spot()\n2027-01-01\n    pays max(a / 11 - 100, 0)\n",
            "2027-01-01\n    if vol() > 0.2 then pays 100 endIf\n",
        };
        for (const std::string &script : outside)
        {
            const ScriptedProduct<Real> asked = product(script), plain = product(script, false);
            EXPECT_EQ(asked.preintegration_plan(), nullptr) << script;
            EXPECT_FALSE(asked.preintegration_refusal().empty()) << script;
            auto m = model(Law::Euler, kStudy, 1.0 / 12.0);
            EXPECT_EQ(simulate(asked, *m, cpu(2000)).npv(), simulate(plain, *m, cpu(2000)).npv());
        }
    }

    TEST(Preintegration, AModelWhoseLogSpotIsNotAffineKeepsItsRouteToTheBit)
    {
        LocalVolSimModel<Real> lv(100.0, 0.05, 0.02, {50.0, 100.0, 200.0}, {0.0, 2.0},
                                  {0.4, 0.4, 0.25, 0.25, 0.15, 0.15}, 1.0 / 12.0);
        BatesSimModel<Real> jumps(100.0, 0.05, 0.02, 0.04, 1.5, 0.04, 0.8, -0.7, 0.3, -0.1, 0.1, 1.0 / 12.0);
        BatesSimModel<Real> no_own_part = heston({100.0, 0.05, 0.02, 0.04, 1.5, 0.04, 0.8, -1.0}, 1.0 / 12.0);
        for (ISimulationModel<Real> *m : std::vector<ISimulationModel<Real> *>{&lv, &jumps, &no_own_part})
        {
            const SimulationMCResult a = simulate(product(kDigital), *m, cpu(2000)),
                                     b = simulate(product(kDigital, false), *m, cpu(2000));
            EXPECT_EQ(a.npv(), b.npv());
            EXPECT_EQ(a.std_error(), b.std_error());
            EXPECT_NE(a.diagnostics.find("no analytic preintegration"), std::string::npos) << a.diagnostics;
        }
    }

    // ── the path ────────────────────────────────────────────────────────────

    TEST(Preintegration, TheAffineLogSpotIsGeneratePathsLogSpot)
    {
        const ScriptedProduct<Real> p = product(kUpAndOut);
        const std::vector<SampleDef> defline = hard_defline(p.defline());
        const ForwardCurve curve =
            ForwardCurve::from_pillars(100.0, {0.25, 0.5, 1.5}, {101.5, 101.0, 106.0}, {0.988, 0.975, 0.93});
        for (const auto &[name, law] : kLaws)
            for (const bool on_curve : {false, true})
            {
                auto m = model(law);
                if (on_curve)
                {
                    ASSERT_TRUE(m->set_forward_curve(curve));
                }
                m->init(p.timeline(), defline);
                ASSERT_TRUE(m->prepare_affine_log_spot());
                Scenario<Real> path;
                allocate_scenario(path, defline, 1);
                std::vector<Real> A(defline.size()), c(defline.size());
                double worst = 0.0;
                for (std::uint64_t k = 0; k < 50; ++k)
                {
                    const std::vector<double> z = draws(m->sim_dim(), 1, k, law);
                    double y = 0.0;
                    m->affine_log_spot(z, A, c, y);
                    m->generate_path(as_generated(law, z, kStudy[7]), path);
                    for (std::size_t e = 0; e < path.size(); ++e)
                        worst = std::max(worst, std::fabs(std::log(path[e].spots[0]) - A[e] - c[e] * y));
                }
                EXPECT_LT(worst, 1e-12) << name << (on_curve ? " on a curve" : "");
            }
    }

    // ── the integral, path by path ──────────────────────────────────────────

    // Given the other draws the sample is the integral over y of the hard
    // script's payoff on generate_path()'s paths: no Monte Carlo here. The
    // payoffs with a control-variate draw average to it over that draw.
    TEST(Preintegration, GivenTheOtherDrawsTheSampleIsTheHardPayoffsIntegral)
    {
        std::vector<double> x(20), w(20);
        gauss_legendre_rule(20, x.data(), w.data());
        for (const auto &[law_name, law] : kLaws)
            for (const Named &n : kProducts)
            {
                const ScriptedProduct<Real> p = product(n.script), h = hard(n.script);
                ASSERT_NE(p.preintegration_plan(), nullptr) << n.name << p.preintegration_refusal();
                auto m = model(law, kStudy, 1.0 / 50.0), g = model(law, kStudy, 1.0 / 50.0);
                ASSERT_TRUE(preintegrates(p, *m));
                g->init(h.timeline(), h.defline());
                Preintegrator<Real> pre(p, *m, nullptr);
                const Direction direction(law, m->sim_timeline());
                Scenario<Real> path;
                allocate_scenario(path, h.defline(), 1);
                std::vector<Real> out;
                const auto payoff = [&](const std::vector<double> &z, double y)
                {
                    g->generate_path(as_generated(law, direction.at(z, y), kStudy[7]), path);
                    h.payoffs(path, out);
                    return out.at(0);
                };
                const bool sampled = !p.preintegration_plan()->affine_payments;
                double worst = 0.0;
                for (std::uint64_t k = 0; k < 12; ++k)
                {
                    const std::vector<double> z = draws(m->sim_dim(), 2, k, law);
                    double mean = 0.0;
                    if (!sampled)
                        mean = pre(z);
                    else // over the draws' own y
                        for (double left = -9.0; left < 9.0; left += 0.5)
                            for (std::size_t j = 0; j < x.size(); ++j)
                            {
                                const double y = left + 0.25 * (1.0 + x[j]);
                                mean += 0.25 * w[j] * norm_pdf(y) * pre(direction.at(z, y));
                            }
                    // The integral in y, panels of width 1/2 between the roots.
                    pre(z);
                    std::vector<double> cuts = pre.roots();
                    cuts.push_back(-9.0), cuts.push_back(9.0);
                    for (double c = -8.5; c < 9.0; c += 0.5)
                        cuts.push_back(c);
                    std::sort(cuts.begin(), cuts.end());
                    double integral = 0.0;
                    for (std::size_t i = 0; i + 1 < cuts.size(); ++i)
                        if (cuts[i] >= -9.0 && cuts[i + 1] <= 9.0 && cuts[i + 1] > cuts[i])
                            for (std::size_t j = 0; j < x.size(); ++j)
                            {
                                const double half = 0.5 * (cuts[i + 1] - cuts[i]);
                                const double y = 0.5 * (cuts[i] + cuts[i + 1]) + half * x[j];
                                integral += half * w[j] * norm_pdf(y) * payoff(z, y);
                            }
                    worst = std::max(worst, std::fabs(mean - integral));
                }
                EXPECT_LT(worst, 1e-10) << law_name << ", " << n.name;
            }
    }

    TEST(Preintegration, UnderBlackScholesADigitalIsItsClosedForm)
    {
        BlackScholesSimModel<Number> m = black_scholes<Number>();
        const AADSimulResults r = simulate_aad(product<Number>(kDigital), m, 6400, 1);
        const double T = ctx().t(Date::from_iso("2027-01-01")), sd = 0.2 * std::sqrt(T);
        const double d2 = (std::log(1.0) + (0.05 - 0.02 - 0.02) * T) / sd, df = std::exp(-0.05 * T);
        EXPECT_NEAR(r.price, 100.0 * df * norm_cdf(d2), 1e-12);
        EXPECT_LT(r.price_std_error, 1e-13);
        const double density = 100.0 * df * norm_pdf(d2);
        EXPECT_NEAR(r.risks[0], density / (100.0 * sd), 1e-12);
        EXPECT_NEAR(r.risks[1], density * std::sqrt(T) / 0.2 - T * r.price, 1e-10);
        EXPECT_NEAR(r.risks[3], -density * (d2 + sd) / 0.2, 1e-10);
    }

    // ── Monte Carlo ─────────────────────────────────────────────────────────

    // The exact price of a daily knock-out under Black-Scholes: the density of
    // the surviving ln S carried date by date, no Monte Carlo on either side
    // of the comparison but the estimator's own. The panels are half a
    // day's standard deviation, where 4 Gauss nodes are exact to 1e-9 (the
    // price does not move when they are halved).
    double density_price(const TimeLine &times, double low, double high, bool call)
    {
        constexpr double r = 0.05, q = 0.02, vol = 0.2;
        const double start = std::log(100.0), width = 0.5 * vol * std::sqrt(1.0 / 252.0);
        std::vector<double> x, w, f, g;
        Real node[4], weight[4];
        gauss_legendre_rule(4, node, weight);
        // Split at the strike, where the call's payoff has its kink.
        for (const auto &[a, b] : {std::pair{low, start}, std::pair{start, high}})
        {
            const int panels = static_cast<int>(std::ceil((b - a) / width));
            const double h = (b - a) / panels;
            for (int i = 0; i < panels; ++i)
                for (int k = 0; k < 4; ++k)
                    x.push_back(a + h * (i + 0.5 + 0.5 * node[k])), w.push_back(0.5 * h * weight[k]);
        }
        const auto step = [&](double from, double to, double dt)
        {
            const double u = to - from - (r - q - 0.5 * vol * vol) * dt, v = vol * vol * dt;
            return u * u > 100.0 * v ? 0.0 : std::exp(-0.5 * u * u / v) / std::sqrt(2.0 * std::numbers::pi * v);
        };
        for (const double to : x)
            f.push_back(step(start, to, times.front()));
        for (std::size_t d = 1; d < times.size(); ++d)
        {
            g.assign(x.size(), 0.0);
            for (std::size_t i = 0; i < x.size(); ++i)
                for (std::size_t j = 0; j < x.size(); ++j)
                    g[i] += f[j] * w[j] * step(x[j], x[i], times[d] - times[d - 1]);
            f.swap(g);
        }
        double sum = 0.0;
        for (std::size_t i = 0; i < x.size(); ++i)
            sum += f[i] * w[i] * (call ? std::max(std::exp(x[i]) - 100.0, 0.0) : 100.0);
        return std::exp(-r * times.back()) * sum;
    }

    TEST(Preintegration, UnderBlackScholesDailyKnockOutsAreTheirExactPrice)
    {
        const std::string both = "    knockOutBelow(80)\n    knockOutAbove(130)\n";
        const double low = std::log(80.0), high = std::log(130.0);
        const struct
        {
            const char *name;
            std::string script;
            double low;
            bool call;
        } cases[] = {{"up-and-out", kUpAndOut, std::log(100.0) - 1.2, true}, // six standard deviations down
                     {"double knock-out", dated("1D", both, "max(spot() - 100, 0)"), low, true},
                     {"double no-touch", dated("1D", both, "100"), low, false}};
        for (const auto &c : cases)
        {
            auto m = black_scholes();
            const ScriptedProduct<Real> p = product(c.script);
            const SimulationMCResult a = simulate(p, m, cpu(200000));
            const double exact = density_price(p.timeline(), c.low, high, c.call);
            EXPECT_LT(std::fabs(a.npv() - exact), 2.0 * a.std_error())
                << c.name << ": " << a.npv() << " +- " << a.std_error() << ", exact " << exact;
            EXPECT_LT(a.std_error(), 1.1e-3 * exact) << c.name;
        }
    }

    // On the same paths, so that the error is the difference's. Of 24
    // comparisons one is expected beyond 2 standard errors by chance, so they
    // are judged together: at most 3 beyond (probability 2 % from an unbiased
    // estimator), and the sum of z^2 under the chi-square's 99.9 % quantile,
    // which catches small biases of many products. The proof is
    // the previous test's, path by path.
    TEST(Preintegration, PricesAreTheHardScriptsWithinTwoStandardErrors)
    {
        std::uint64_t seed = 100;
        int beyond = 0;
        double chi_square = 0.0;
        for (const auto &[law_name, law] : kLaws)
            for (const Named &n : kProducts)
            {
                const ScriptedProduct<Real> p = product(n.script), h = hard(n.script);
                auto m = model(law, kStudy, 1.0 / 50.0), g = model(law, kStudy, 1.0 / 50.0);
                ASSERT_TRUE(preintegrates(p, *m));
                g->init(h.timeline(), h.defline());
                Preintegrator<Real> pre(p, *m, nullptr);
                Scenario<Real> path;
                allocate_scenario(path, h.defline(), 1);
                std::vector<Real> out;
                Moments difference, plain, smooth;
                ++seed;
                for (std::uint64_t k = 0; k < 10000; ++k)
                {
                    const std::vector<double> z = draws(m->sim_dim(), seed, k, law);
                    const double s = pre(z);
                    g->generate_path(as_generated(law, z, kStudy[7]), path);
                    h.payoffs(path, out);
                    difference.add(s - out[0]), plain.add(out[0]), smooth.add(s);
                }
                const double z_score = difference.mean() / difference.std_error();
                chi_square += z_score * z_score;
                if (std::fabs(z_score) > 2.0)
                {
                    ++beyond;
                    std::printf("%s, %s: %g +- %g\n", law_name, n.name, difference.mean(), difference.std_error());
                }
                EXPECT_LT(smooth.variance(), plain.variance()) << law_name << ", " << n.name;
            }
        EXPECT_LE(beyond, 3);
        EXPECT_LT(chi_square, 51.2); // 24 degrees of freedom
    }

    // The tape against a central bump of the preintegrated price on the same
    // paths, so to the bump's own error, not a statistical one. Above Feller
    // for every parameter. Below it, the spot, the rate and the dividend
    // only: the full-truncation Euler variance has no usable pathwise
    // derivative in its own parameters there, whatever the payoff (issue
    // #311; scripting::withhold_variance_parameter_risks withholds them).
    TEST(Preintegration, AadIsTheBumpOfThePreintegratedPrice)
    {
        const int paths = 2048;
        const char *labels[] = {"spot", "rate", "div", "v0", "kappa", "theta", "xi", "rho"};
        for (const auto &[params, checked] : {std::pair{kFeller, std::size_t{8}}, std::pair{kSpy, std::size_t{3}}})
            for (const Named &n : kProducts)
            {
                const ScriptedProduct<Real> p = product(n.script);
                BatesSimModel<Number> m = heston<Number>(params, 1.0 / 50.0);
                const AADSimulResults r = simulate_aad(product<Number>(n.script), m, paths, 747, first_aad_payoff,
                                                       RngKind::Philox);
                BatesSimModel<Real> same = heston(params, 1.0 / 50.0);
                EXPECT_NEAR(r.price, simulate(p, same, cpu(paths)).npv(), 1e-11) << n.name;
                for (std::size_t j = 0; j < checked; ++j)
                {
                    ASSERT_EQ(r.risk_labels[j], labels[j]);
                    const double h = j == 0 ? 1e-3 : 1e-6;
                    Params up = params, down = params;
                    up[j] += h, down[j] -= h;
                    BatesSimModel<Real> a = heston(up, 1.0 / 50.0), b = heston(down, 1.0 / 50.0);
                    const double bump =
                        (simulate(p, a, cpu(paths)).npv() - simulate(p, b, cpu(paths)).npv()) / (2.0 * h);
                    EXPECT_NEAR(r.risks[j], bump, 1e-6 * std::max(1.0, std::fabs(bump))) << n.name << ", " << labels[j];
                }
            }
    }

    TEST(Preintegration, AadIsTheBumpUnderBlackScholesOnACurve)
    {
        const ForwardCurve curve =
            ForwardCurve::from_pillars(100.0, {0.25, 0.5, 1.5}, {101.5, 101.0, 106.0}, {0.988, 0.975, 0.93});
        const auto run = [&]<class T>(const std::string &script, double spot, double vol, T)
        {
            BlackScholesSimModel<T> m = black_scholes<T>(spot, vol);
            EXPECT_TRUE(m.set_forward_curve(curve));
            if constexpr (std::is_same_v<T, Real>)
                return simulate(product(script), m, cpu(1024)).npv();
            else
                return simulate_aad(product<Number>(script), m, 1024, 747, first_aad_payoff, RngKind::Philox).risks;
        };
        for (const Named &n : kProducts)
        {
            const std::vector<Real> risks = run(n.script, 100.0, 0.2, Number(0.0));
            const double ds = (run(n.script, 100.001, 0.2, 0.0) - run(n.script, 99.999, 0.2, 0.0)) / 2e-3;
            const double dv = (run(n.script, 100.0, 0.2 + 1e-5, 0.0) - run(n.script, 100.0, 0.2 - 1e-5, 0.0)) / 2e-5;
            EXPECT_NEAR(risks[0], ds, 1e-6 * std::max(1.0, std::fabs(ds))) << n.name;
            EXPECT_NEAR(risks[3], dv, 1e-6 * std::max(1.0, std::fabs(dv))) << n.name;
        }
    }

    // Issue #747's acceptance: a finite-variance delta below Feller, where
    // one path in 200,000 held most of the conditioned writings' variance.
    // ── second order ────────────────────────────────────────────────────────

    TEST(Preintegration, UnderBlackScholesTheDigitalsHessianRowIsItsClosedForm)
    {
        // Every sample is the closed form: no Monte-Carlo error. V = 100 e^{-rT}
        // N(d2) at T = 1 under ACT/365F.
        const auto p = product<SecondOrderNumber>(kDigital);
        auto m = black_scholes<SecondOrderNumber>();
        const AADSecondOrderResults a = simulate_aad_second_order(p, m, 0, 64);
        const double s = 100.0, r = 0.05, q = 0.02, vol = 0.2;
        const double d2 = (std::log(s / 100.0) + r - q - 0.5 * vol * vol) / vol, d1 = d2 + vol;
        const double df = 100.0 * std::exp(-r), pdf = norm_pdf(d2);
        EXPECT_NEAR(a.price, df * norm_cdf(d2), 1e-9);
        EXPECT_NEAR(a.first, df * pdf / (s * vol), 1e-10);
        EXPECT_NEAR(a.second[0], -df * pdf * d1 / (s * s * vol * vol), 1e-11);
        // d/d vol of the delta: delta (d1 d2 - 1) / vol
        EXPECT_NEAR(a.second[3], a.first * (d1 * d2 - 1.0) / vol, 1e-9);
    }

    TEST(Preintegration, TheTangentsHessianRowIsTheBumpOfTheAdjoint)
    {
        // Same paths: they differ by the bump's O(h^2) only. The power runs
        // the quadrature and its correction, whose nodes move with the root.
        const std::string power = "2027-01-01\n    if spot() > 105 then pays (spot() - 90) * (spot() - 90) / 50 endIf\n";
        const std::string one_barrier = "2027-01-01\n    knockOutAbove(130)\n    pays max(spot() - 100, 0)\n";
        for (const std::string &script : {kDigital, power, one_barrier})
        {
            const auto p2 = product<SecondOrderNumber>(script);
            const auto p1 = product<Number>(script);
            auto m2 = heston<SecondOrderNumber>(kSpy, 1.0 / 32.0);
            auto m1 = heston<Number>(kSpy, 1.0 / 32.0);
            const AADSecondOrderResults a = simulate_aad_second_order(p2, m2, 0, 2048, 747);
            const AADSecondOrderResults b = simulate_aad_bumped_second_order(p1, m1, 0, 2048, 747, 1e-5);
            EXPECT_NEAR(a.price, b.price, 1e-10 * std::abs(b.price));
            EXPECT_NEAR(a.first, b.first, 1e-9 * std::abs(b.first));
            for (const std::size_t j : {0, 1, 2}) // spot, rate, dividend: finite below Feller
                EXPECT_NEAR(a.second[j], b.second[j], 1e-5 * std::abs(b.second[j]) + 1e-9) << script << j;
        }
    }

    TEST(Preintegration, LevelsOnSeveralDatesRefuseTheTangentAndTakeTheBump)
    {
        const auto p2 = product<SecondOrderNumber>(kNoTouch);
        auto m2 = heston<SecondOrderNumber>(kSpy, 1.0 / 32.0);
        EXPECT_THROW((void)simulate_aad_second_order(p2, m2, 0, 64), InvalidInput);

        // The second difference of each path's price, spot +-1 %.
        const auto p0 = product<Real>(kNoTouch);
        const std::size_t paths = 20000;
        const double h = 1.0;
        std::vector<BatesSimModel<Real>> at;
        std::vector<Preintegrator<Real>> price;
        at.reserve(3), price.reserve(3); // the integrators hold references
        for (const double shift : {-h, 0.0, h})
        {
            Params p = kSpy;
            p[0] += shift;
            at.push_back(heston<Real>(p, 1.0 / 32.0));
            ASSERT_TRUE(preintegrates(p0, at.back()));
            price.emplace_back(p0, at.back(), nullptr);
        }

        // The pathwise second derivative misses the derivative's jumps where
        // the first date to knock out changes: 9 % of this gamma.
        aad::Tape &tape = *Number::tape;
        tape.rewind();
        for (std::size_t j = 0; j < m2.parameters().size(); ++j) // all: the refused run above cleared their nodes
        {
            m2.parameters()[j]->v.put_on_tape();
            m2.parameters()[j]->d = Number(j == 0 ? 1.0 : 0.0);
        }
        ASSERT_TRUE(preintegrates(p2, m2));
        Preintegrator<SecondOrderNumber> tangent(p2, m2, nullptr);
        tape.mark();
        Moments difference, missed;
        for (std::size_t n = 0; n < paths; ++n)
        {
            const std::vector<double> z = draws(m2.sim_dim(), 747, n, Law::Euler);
            const double second = (price[0](z) - 2.0 * price[1](z) + price[2](z)) / (h * h);
            tape.rewind_to_mark();
            tape.reset_adjoints_before_mark();
            SecondOrderNumber y = tangent(z);
            y.d.propagate_to_mark();
            Number::propagate_mark_to_start();
            difference.add(second);
            missed.add(second - m2.parameters()[0]->v.adjoint());
        }
        tape.clear();
        std::printf("weekly no-touch: gamma %f, missed by the tangent %f +- %f\n", difference.mean(), missed.mean(),
                    missed.std_error());
        EXPECT_GT(std::abs(missed.mean()), 4.0 * missed.std_error());

        // The bump of the adjoint, on the same draws, does not.
        const auto p1 = product<Number>(kNoTouch);
        auto m1 = heston<Number>(kSpy, 1.0 / 32.0);
        const AADSecondOrderResults b = simulate_aad_bumped_second_order(p1, m1, 0, paths, 747, 0.01);
        EXPECT_NEAR(b.second[0], difference.mean(), 0.5 * std::abs(missed.mean()));
        EXPECT_NEAR(b.second[0], difference.mean(), 2.0 * b.second_std_errors[0]);
    }

    TEST(Preintegration, TheDeltasKurtosisIsBoundedBelowFeller)
    {
        for (const Params &params : {kStudy, kSpy})
            for (const Named &n : {kProducts[0], kProducts[1], kProducts[2]})
            {
                const ScriptedProduct<Number> p = product<Number>(n.script);
                BatesSimModel<Number> m = heston<Number>(params);
                aad::Tape &tape = *Number::tape;
                tape.rewind();
                m.put_parameters_on_tape();
                ASSERT_TRUE(preintegrates(p, m));
                Preintegrator<Number> pre(p, m, nullptr);
                tape.mark();
                Moments delta;
                for (std::uint64_t k = 0; k < 10000; ++k)
                {
                    tape.rewind_to_mark();
                    tape.reset_adjoints_before_mark();
                    Number v = pre(draws(m.sim_dim(), 3, k, Law::Euler));
                    v.propagate_to_mark();
                    Number::propagate_mark_to_start();
                    delta.add(m.parameters()[0]->adjoint());
                }
                tape.clear();
                EXPECT_LT(delta.kurtosis(), 50.0) << n.name;
                EXPECT_GT(delta.variance(), 0.0);
            }
    }

    // ── the engines ─────────────────────────────────────────────────────────

    TEST(Preintegration, EverySamplerAndTheTreeEvaluatorGiveTheSamePrice)
    {
        const ScriptedProduct<Real> p = product(kUpAndOut);
        auto m = model(Law::Euler, kStudy, 1.0 / 50.0);
        const SimulationMCResult ref = simulate(p, *m, cpu(1 << 15, SamplerKind::Sobol));
        EXPECT_NE(ref.diagnostics.find("analytic preintegration"), std::string::npos) << ref.diagnostics;
        std::vector<PricingSettings> runs(5, cpu(20000));
        runs[1].mc_antithetic = true;
        runs[2].mc_rng = RngKind::Pcg32;
        runs[3].mc_sampler = SamplerKind::Stratified;
        runs[4].mc_spot_control = runs[4].mc_importance_drift = true;
        for (const PricingSettings &s : runs)
        {
            const SimulationMCResult r = simulate(p, *m, s);
            EXPECT_NE(r.diagnostics.find("analytic preintegration"), std::string::npos) << r.diagnostics;
            EXPECT_NEAR(r.npv(), ref.npv(), 3.0 * std::hypot(r.std_error(), ref.std_error())) << r.diagnostics;
        }
        ScriptSettings tree;
        tree.preintegration = true;
        tree.bytecode = false;
        for (const Named &n : kProducts)
            EXPECT_EQ(simulate(ScriptedProduct<Real>(n.script, ctx(), tree), *m, cpu(500)).npv(),
                      simulate(product(n.script), *m, cpu(500)).npv())
                << n.name;
    }

    TEST(Preintegration, TheBitsDoNotDependOnTheThreads)
    {
        ThreadPool pool;
        pool.start(3);
        for (const SamplerKind sampler : {SamplerKind::PseudoRandom, SamplerKind::Sobol})
            for (const Named &n : {kProducts[2], kProducts[6]})
            {
                const ScriptedProduct<Real> p = product(n.script);
                auto m = model(Law::Euler, kStudy, 1.0 / 50.0);
                const SimulationMCResult a = simulate(p, *m, cpu(4096, sampler)),
                                         b = simulate(p, *m, cpu(4096, sampler), &pool);
                EXPECT_EQ(a.npv(), b.npv()) << n.name;
                EXPECT_EQ(a.std_error(), b.std_error()) << n.name;

                const ScriptedProduct<Number> q = product<Number>(n.script);
                BatesSimModel<Number> one = heston<Number>(kStudy, 1.0 / 50.0), many = one;
                const AADSimulResults c =
                    simulate_aad(q, one, 2048, 5, first_aad_payoff, RngKind::Philox, sampler);
                const AADSimulResults d = simulate_aad(q, many, 2048, 5, first_aad_payoff, RngKind::Philox, sampler,
                                                       nullptr, &pool);
                EXPECT_EQ(c.price, d.price) << n.name;
                EXPECT_EQ(c.risks, d.risks) << n.name;
                EXPECT_EQ(c.risk_std_errors, d.risk_std_errors) << n.name;
            }
    }

    TEST(Preintegration, TheScriptRoutePricesItOnTheCpuAndOnOneLevel)
    {
        const ScriptedProduct<Real> p = product(kDigital);
        auto m = model(Law::QE, kStudy, 1.0 / 50.0);
        PricingSettings s = cpu(4000, SamplerKind::Sobol);
        s.mc_device = ComputeDevice::Auto;
        const SimulationMCResult plain = simulate_script(p, *m, s);
        EXPECT_NE(plain.device, "gpu");
        EXPECT_NE(plain.diagnostics.find("analytic preintegration"), std::string::npos) << plain.diagnostics;
        s.mc_mlmc_eps = 0.05;
        EXPECT_EQ(simulate_script(p, *m, s).npv(), plain.npv());
        s.mc_mlmc_eps = 0.0;
        s.mc_bias_estimate = true;
        EXPECT_TRUE(simulate_script(p, *m, s).discretisation_bias.has_value());
    }

    // ── edges ───────────────────────────────────────────────────────────────

    TEST(Preintegration, BarriersOnTheSpotCrossedCorridorsAndTinyVols)
    {
        auto m = model(Law::Euler, kStudy, 1.0 / 50.0);
        // Knocked out on the way in, whatever y: levels past the spot at the
        // first date by hundreds of standard deviations.
        EXPECT_EQ(simulate(product(dated("1M", "    knockOutBelow(1000)\n", "100")), *m, cpu(500)).npv(), 0.0);
        EXPECT_EQ(simulate(product(dated("1M", "    knockOutBelow(110)\n    knockOutAbove(105)\n", "100")), *m, cpu(500)).npv(),
                  0.0);
        // On the spot: finite, and between nothing and the discounted payment.
        const SimulationMCResult at =
            simulate(product(dated("1D", "    knockOutBelow(100)\n", "100")), *m, cpu(2000));
        EXPECT_GT(at.npv(), 0.0);
        EXPECT_LT(at.npv(), 20.0);
        // No volatility to speak of: the forward's payoff, and finite risks.
        for (const double spot : {90.0, 110.0})
        {
            BlackScholesSimModel<Number> flat = black_scholes<Number>(spot, 1e-6);
            const AADSimulResults r = simulate_aad(product<Number>(kUpAndOut), flat, 128, 1);
            const double T = ctx().t(Date::from_iso("2027-01-01"));
            const double expected = std::max(spot * std::exp(-0.02 * T) - 100.0 * std::exp(-0.05 * T), 0.0);
            EXPECT_NEAR(r.price, expected, 1e-9);
            for (const double x : r.risks)
                EXPECT_TRUE(std::isfinite(x));
        }
    }

} // namespace quantModeling
