#include <gtest/gtest.h>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/line_preintegration.hpp"
#include "quantModeling/engines/mc/script_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/simulation_engine_aad.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/forward_curve.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/slv_sim_model.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Preintegration along the spot's own Brownian motion where the leverage reads
// the spot (SLV, issue #747): engines/mc/line_preintegration.hpp.

namespace quantModeling
{
    namespace
    {
        using aad::Number;

        ValuationContext ctx()
        {
            return ValuationContext{Date::from_iso("2026-01-01")};
        }

        std::string dated(const std::string &frequency, const std::string &knock_outs, const std::string &payment)
        {
            return "schedule(2026-01-02, 2026-12-31, " + frequency + ", US, F)\n" + knock_outs + "2027-01-01\n" +
                   knock_outs + "    pays " + payment + "\n";
        }
        struct Named
        {
            const char *name;
            std::string script;
        };
        const std::vector<Named> kProducts = {
            {"digital", "2027-01-01\n    if spot() > 100 then pays 100 endIf\n"},
            {"up-and-out", dated("1W", "    knockOutAbove(130)\n", "max(spot() - 100, 0)")},
            {"double barrier", dated("1W", "    knockOutBelow(80)\n    knockOutAbove(130)\n", "max(spot() - 100, 0)")},
            {"double no-touch", dated("1W", "    knockOutBelow(80)\n    knockOutAbove(130)\n", "100")},
            // knock-out sets that differ, payments on several dates
            {"coupons", "2026-02-02\n    if spot() > 95 then pays 5 endIf\n"
                        "2026-04-01\n    knockOutBelow(80)\n"
                        "2026-09-01\n    knockOutBelow(80)\n    pays 7\n"
                        "2027-01-01\n    knockOutBelow(85)\n    pays 100 + max(spot() - 110, 0)\n"},
            {"power", "2026-07-01\n    pays spot() / 10\n"
                      "2027-01-01\n    if spot() > 105 then pays (spot() - 90) * (spot() - 90) / 50 endIf\n"},
            // knock-outs with a rebate, a memory coupon
            {"autocall", "2026-04-01\n    miss = 0\n    knockOutAbove(105, 104)\n"
                         "    if spot() > 80 then pays 4 else miss = 1 endIf\n"
                         "2026-09-01\n    knockOutAbove(105, 104 + 4 * miss)\n"
                         "2027-01-01\n    if spot() > 80 then pays 104 + 4 * miss else pays spot() endIf\n"}};

        template <class T = Real>
        ScriptedProduct<T> product(const std::string &script, bool preintegration = true)
        {
            ScriptSettings s;
            s.preintegration = preintegration;
            return ScriptedProduct<T>(script, ctx(), s);
        }

        // SPY's fit of 2026-11-18 (Feller 0.13).
        constexpr double kRho = -0.70;
        const std::vector<double> kSpy{100.0, 0.05, 0.02, 0.0485, 3.314, 0.0374, 1.377, kRho};
        constexpr double kWeek = 1.0 / 52.0;

        /// A skewed leverage; straight in the spot (its slope does not jump
        /// at the strikes) or bent as a calibrated one.
        template <class T = Real>
        SLVSimModel<T> slv(bool straight, const std::vector<double> &p = kSpy, Time max_dt = kWeek, double scale = 1.0)
        {
            const std::vector<Real> K{10.0, 70.0, 85.0, 100.0, 115.0, 135.0, 300.0}, times{0.25, 0.5, 1.0};
            const double bent[] = {1.5, 1.35, 1.15, 1.0, 0.82, 0.85, 0.7};
            std::vector<T> L;
            for (std::size_t i = 0; i < K.size(); ++i)
                for (std::size_t j = 0; j < times.size(); ++j)
                    L.push_back(T(scale * (straight ? 1.3 - 0.003 * K[i] : bent[i]) * (1.0 + 0.05 * static_cast<double>(j))));
            return SLVSimModel<T>(T(p[0]), T(p[1]), T(p[2]), T(p[3]), T(p[4]), T(p[5]), T(p[6]), T(p[7]), K, times, L,
                                  max_dt);
        }

        std::vector<double> draws(std::size_t n, std::uint64_t seed, std::uint64_t path)
        {
            std::vector<double> z(n);
            for (std::size_t j = 0; j < n; ++j)
                z[j] = inverse_normal_cdf(philox_uniform(seed, path, static_cast<std::uint32_t>(j)));
            return z;
        }
        /// z with W_perp's terminal value replaced by y.
        std::vector<double> at(std::vector<double> z, const TimeLine &times, double y)
        {
            double own = 0.0, prev = 0.0;
            std::vector<double> d;
            for (const Time t : times)
                d.push_back(std::sqrt((t - prev) / times.back())), own += d.back() * z[2 * (d.size() - 1)], prev = t;
            for (std::size_t k = 0; k < d.size(); ++k)
                z[2 * k] += (y - own) * d[k];
            return z;
        }
        /// generate_path()'s draws for the path of z read as (W_perp, W_v).
        std::vector<double> as_generated(std::vector<double> z)
        {
            const double rb = std::sqrt(1.0 - kRho * kRho);
            for (std::size_t i = 0; i + 1 < z.size(); i += 2)
            {
                const double perp = z[i], v = z[i + 1];
                z[i] = kRho * v + rb * perp, z[i + 1] = rb * v - kRho * perp;
            }
            return z;
        }
        /// The inverse, W_v's draws added up as generate_path() does: near its
        /// floor the variance magnifies their last bit.
        std::vector<double> as_drawn(std::vector<double> z)
        {
            const double rb = std::sqrt(1.0 - kRho * kRho);
            for (std::size_t i = 0; i + 1 < z.size(); i += 2)
            {
                const double spot = z[i], own = z[i + 1];
                z[i] = rb * spot - kRho * own, z[i + 1] = kRho * spot + rb * own;
            }
            return z;
        }

        /// The hard script on generate_path()'s path.
        double hard_payoff(const ScriptedProduct<Real> &p, const SLVSimModel<Real> &m, const std::vector<double> &z,
                           Scenario<Real> &path)
        {
            std::vector<Real> out(1);
            m.generate_path(z, path);
            for (std::size_t e = 0; e < path.size(); ++e)
                fill_hard_monitors(p.defline()[e], path[e]);
            p.payoffs(path, out);
            return out[0];
        }

        double integral(const std::function<double(double)> &f, double a, double b, int cells)
        {
            double x[8], w[8], sum = 0.0;
            gauss_legendre_rule(8, x, w);
            const double h = (b - a) / cells;
            for (int c = 0; c < cells; ++c)
                for (int j = 0; j < 8; ++j)
                    sum += 0.5 * h * w[j] * f(a + h * (c + 0.5 + 0.5 * x[j]));
            return sum;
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
    } // namespace

    TEST(PreintegrationSlv, TheLinesPathIsGeneratePathsAndItsSlopeItsDerivative)
    {
        const ScriptedProduct<Real> p = product(kProducts[1].script);
        const std::vector<SampleDef> defline = hard_defline(p.defline());
        const ForwardCurve curve =
            ForwardCurve::from_pillars(100.0, {0.25, 0.5, 1.5}, {101.5, 101.0, 106.0}, {0.988, 0.975, 0.93});
        for (const bool on_curve : {false, true})
        {
            SLVSimModel<Real> m = slv(false, kSpy, 1.0 / 252.0);
            if (on_curve)
            {
                ASSERT_TRUE(m.set_forward_curve(curve));
            }
            m.init(p.timeline(), defline);
            ASSERT_TRUE(m.prepare_log_spot_line());
            Scenario<Real> path;
            allocate_scenario(path, defline, 1);
            const std::size_t n = defline.size();
            std::vector<Real> spot(n), x(n), slope(n), up(n), down(n), unused(n);
            LogSpotLine<Real> line;
            double worst = 0.0;
            int checked = 0, off = 0;
            for (std::uint64_t k = 0; k < 40; ++k)
            {
                const std::vector<double> z = as_generated(draws(m.sim_dim(), 1, k));
                m.generate_path(z, path);
                m.set_log_spot_line(as_drawn(z), line);
                m.spots_on_line(line, line.y, spot);
                m.log_spot_on_line(line, line.y, x, slope);
                const double h = 1e-6;
                m.log_spot_on_line(line, line.y + h, up, unused);
                m.log_spot_on_line(line, line.y - h, down, unused);
                for (std::size_t e = 0; e < n; ++e)
                {
                    worst = std::max({worst, std::fabs(spot[e] / path[e].spots[0] - 1.0),
                                      std::fabs(std::exp(x[e]) / spot[e] - 1.0)});
                    // Off where a strike node stands between the two bumps.
                    ++checked, off += std::fabs((up[e] - down[e]) / (2 * h) - slope[e]) > 1e-6;
                }
            }
            EXPECT_LT(worst, 1e-11);
            EXPECT_LT(off, checked / 50);
        }
    }

    // Given the other draws, the sample averaged over the draws' own y is the
    // integral of the hard script on generate_path()'s paths: no Monte Carlo.
    // With a bent leverage the spot jumps where a path crosses a strike node
    // (the step reads the leverage's slope), and the reference quadrature sees
    // these jumps to the size of its cells only: a looser bound there.
    TEST(PreintegrationSlv, GivenTheOtherDrawsTheSampleIsTheHardPayoffsIntegral)
    {
        for (const bool straight : {true, false})
            for (const Named &named : kProducts)
            {
                const ScriptedProduct<Real> p = product(named.script);
                SLVSimModel<Real> m = slv(straight);
                ASSERT_TRUE(preintegrates_on_line(p, m)) << named.name;
                LinePreintegrator<Real> pre(p, m, nullptr);
                Scenario<Real> path;
                allocate_scenario(path, p.defline(), 1);
                for (std::uint64_t k = 0; k < 4; ++k)
                {
                    const std::vector<double> z = draws(m.sim_dim(), 7, k);
                    (void)pre(z);
                    std::vector<double> cuts{-8.0};
                    for (const double r : pre.roots())
                        if (r > -8.0 && r < 8.0)
                            cuts.push_back(r);
                    cuts.push_back(8.0);
                    double exact = 0.0, mean = 0.0;
                    for (std::size_t i = 0; i + 1 < cuts.size(); ++i)
                    {
                        exact += integral([&](double y)
                                          { return norm_pdf(y) * hard_payoff(p, m, as_generated(at(z, m.sim_timeline(), y)), path); },
                                          cuts[i], cuts[i + 1], 40);
                        mean += integral([&](double y)
                                         { return norm_pdf(y) * pre(at(z, m.sim_timeline(), y)); },
                                         cuts[i], cuts[i + 1], 40);
                    }
                    EXPECT_NEAR(mean, exact, (straight ? 1e-8 : 1e-4) * std::max(1.0, std::fabs(exact)))
                        << named.name << " " << k << (straight ? "" : ", bent");
                }
                EXPECT_EQ(pre.missed(), 0) << named.name;
            }
    }

    TEST(PreintegrationSlv, ThePriceIsTheHardScripts)
    {
        double chi2 = 0.0;
        int beyond = 0;
        for (const Named &named : kProducts)
        {
            const ScriptedProduct<Real> p = product(named.script);
            SLVSimModel<Real> m = slv(false);
            ASSERT_TRUE(preintegrates_on_line(p, m));
            LinePreintegrator<Real> pre(p, m, nullptr);
            Scenario<Real> path;
            allocate_scenario(path, p.defline(), 1);
            for (std::uint64_t seed = 1; seed <= 3; ++seed)
            {
                Moments gap;
                for (std::uint64_t k = 0; k < 6000; ++k)
                {
                    const std::vector<double> z = draws(m.sim_dim(), seed, k);
                    gap.add(pre(z) - hard_payoff(p, m, as_generated(z), path));
                }
                const double t = gap.mean() / gap.std_error();
                chi2 += t * t, beyond += std::fabs(t) > 2.0;
            }
        }
        EXPECT_LE(beyond, 3);  // of 21, 1 expected
        EXPECT_LT(chi2, 46.8); // the 99.9 % quantile of chi2(21)
    }

    // A leverage so steep that ln S jumps, and goes down, along the line: roots
    // that fall on a jump, and roots missed. The value stays unbiased.
    TEST(PreintegrationSlv, ASteepLeverageLeavesThePriceUnbiased)
    {
        const std::vector<Real> K{10.0, 90.0, 95.0, 100.0, 105.0, 110.0, 300.0}, times{0.5, 1.0};
        std::vector<Real> L;
        for (const double l : {2.5, 2.5, 1.7, 1.0, 1.6, 0.3, 0.3})
            L.insert(L.end(), times.size(), l);
        for (const std::size_t i : {0u, 1u, 3u})
        {
            const ScriptedProduct<Real> p = product(kProducts[i].script);
            SLVSimModel<Real> m(kSpy[0], kSpy[1], kSpy[2], kSpy[3], kSpy[4], kSpy[5], kSpy[6], kSpy[7], K, times, L, kWeek);
            ASSERT_TRUE(preintegrates_on_line(p, m));
            LinePreintegrator<Real> pre(p, m, nullptr);
            Scenario<Real> path;
            allocate_scenario(path, p.defline(), 1);
            Moments gap;
            for (std::uint64_t k = 0; k < 40000; ++k)
            {
                const std::vector<double> z = draws(m.sim_dim(), 21, k);
                gap.add(pre(z) - hard_payoff(p, m, as_generated(z), path));
            }
            EXPECT_GT(pre.missed(), 0) << kProducts[i].name;
            EXPECT_LT(std::fabs(gap.mean()), 3.0 * gap.std_error()) << kProducts[i].name << " " << gap.mean();
        }
    }

    // A payment worth 0 today keeps its risks (testPreintegrationAutocalls.cpp).
    TEST(PreintegrationSlv, APaymentWorthZeroTodayKeepsItsRisks)
    {
        const std::string script = "2027-01-01\n    if spot() > 90 then pays spot() * (1 - df(2028-01-01)) endIf\n";
        const auto run = [&](double rate)
        {
            std::vector<double> q{100.0, rate, 0.02, 0.04, 3.0, 0.04, 0.3, kRho};
            SLVSimModel<Number> m = slv<Number>(true, q);
            return simulate_aad(product<Number>(script), m, 256, 5, first_aad_payoff, RngKind::Philox);
        };
        const double bump = (run(1e-5).price - run(-1e-5).price) / 2e-5;
        EXPECT_GT(bump, 10.0);
        EXPECT_NEAR(run(0.0).risks[1], bump, 1e-4 * bump);
    }

    // With a leverage straight in the spot the path does not jump in the
    // parameters: the adjoint is the derivative of the preintegrated price.
    TEST(PreintegrationSlv, TheAdjointIsTheBumpOfThePreintegratedPrice)
    {
        const std::vector<double> feller{100.0, 0.05, 0.02, 0.04, 3.0, 0.04, 0.3, kRho}; // 2.7
        for (const Named &named : kProducts)
        {
            const ScriptedProduct<Number> p = product<Number>(named.script);
            const auto run = [&](const std::vector<double> &q, double scale)
            {
                SLVSimModel<Number> m = slv<Number>(true, q, kWeek, scale);
                return simulate_aad(p, m, 256, 5, first_aad_payoff, RngKind::Philox);
            };
            const AADSimulResults r = run(feller, 1.0);
            EXPECT_NE(r.diagnostics.find("roots by Newton"), std::string::npos);
            const auto expect = [&](double risk, double up, double down, double h, const std::string &what)
            {
                const double bump = (up - down) / (2.0 * h);
                EXPECT_NEAR(risk, bump, 1e-4 * std::max(1.0, std::fabs(bump))) << named.name << " " << what;
            };
            for (std::size_t j = 0; j < feller.size(); ++j)
            {
                const double h = 1e-5 * std::max(0.1, std::fabs(feller[j]));
                std::vector<double> up = feller, down = feller;
                up[j] += h, down[j] -= h;
                expect(r.risks[j], run(up, 1.0).price, run(down, 1.0).price, h, "parameter " + std::to_string(j));
            }
            double all = 0.0; // every leverage node scaled together
            const SLVSimModel<Real> nodes = slv(true);
            for (std::size_t j = feller.size(); j < r.risks.size(); ++j)
                all += r.risks[j] * *nodes.parameters()[j];
            expect(all, run(feller, 1.0 + 1e-5).price, run(feller, 1.0 - 1e-5).price, 1e-5, "leverage");
        }
    }

    TEST(PreintegrationSlv, ALeverageOfOneIsHestonsPreintegration)
    {
        const auto n = [](std::size_t j)
        { return Number(kSpy[j]); };
        double chi2 = 0.0;
        for (const std::size_t i : {0u, 1u, 3u})
        {
            const ScriptedProduct<Number> p = product<Number>(kProducts[i].script);
            SLVSimModel<Number> m(n(0), n(1), n(2), n(3), n(4), n(5), n(6), n(7), {50.0, 200.0}, {0.5, 1.0},
                                  std::vector<Number>(4, Number(1.0)), kWeek);
            BatesSimModel<Number> h(n(0), n(1), n(2), n(3), n(4), n(5), n(6), n(7), Number(0.0), Number(0.0), Number(0.0),
                                    kWeek);
            const AADSimulResults a = simulate_aad(p, m, 20000, 3, first_aad_payoff, RngKind::Philox);
            const AADSimulResults b = simulate_aad(p, h, 20000, 4, first_aad_payoff, RngKind::Philox);
            const auto add = [&](double x, double y, double ex, double ey)
            { chi2 += (x - y) * (x - y) / (ex * ex + ey * ey); };
            add(a.price, b.price, a.price_std_error, b.price_std_error);
            for (std::size_t j = 0; j < 3; ++j)
                add(a.risks[j], b.risks[j], a.risk_std_errors[j], b.risk_std_errors[j]);
        }
        EXPECT_LT(chi2, 32.9); // the 99.9 % quantile of chi2(12)
    }

    TEST(PreintegrationSlv, TheDeltasKurtosisIsFiniteBelowFeller)
    {
        aad::Tape &tape = *Number::tape;
        for (const Named &named : kProducts)
        {
            // A redemption moves the payoff by hundreds at the first date:
            // above 50 below Feller, as testPreintegrationAutocalls.cpp.
            if (std::string(named.name) == "autocall")
                continue;
            tape.rewind();
            const ScriptedProduct<Number> p = product<Number>(named.script);
            SLVSimModel<Number> m = slv<Number>(false);
            m.put_parameters_on_tape();
            ASSERT_TRUE(preintegrates_on_line(p, m));
            LinePreintegrator<Number> pre(p, m, nullptr);
            tape.mark();
            Moments d;
            for (std::uint64_t k = 0; k < 4000; ++k)
            {
                tape.rewind_to_mark();
                Number v = pre(draws(m.sim_dim(), 11, k));
                v.propagate_to_mark();
                Number::propagate_mark_to_start();
                d.add(m.parameters()[0]->adjoint());
                tape.reset_adjoints_before_mark();
            }
            EXPECT_LT(d.kurtosis(), 50.0) << named.name;
        }
        tape.clear();
    }

    TEST(PreintegrationSlv, ThreadsGiveTheSameBits)
    {
        const ScriptedProduct<Number> p = product<Number>(kProducts[1].script);
        ThreadPool pool;
        pool.start(1);
        SLVSimModel<Number> m = slv<Number>(false), n = slv<Number>(false);
        const AADSimulResults a = simulate_aad(p, m, 1024, 1, first_aad_payoff, RngKind::Philox, SamplerKind::Sobol);
        const AADSimulResults b =
            simulate_aad(p, n, 1024, 1, first_aad_payoff, RngKind::Philox, SamplerKind::Sobol, nullptr, &pool);
        EXPECT_NE(b.diagnostics.find("threads"), std::string::npos) << b.diagnostics;
        EXPECT_EQ(a.price, b.price);
        EXPECT_EQ(a.risks, b.risks);
    }

    TEST(PreintegrationSlv, WhatItDoesNotTakeKeepsItsRouteToTheBit)
    {
        const std::string &up_and_out = kProducts[1].script;
        // The flag off; and a perfect correlation, which leaves the spot no
        // Brownian motion of its own.
        SLVSimModel<Number> m = slv<Number>(false);
        EXPECT_EQ(simulate_aad(product<Number>(up_and_out, false), m, 64).diagnostics.find("Newton"), std::string::npos);
        std::vector<double> perfect = kSpy;
        perfect[7] = -1.0;
        SLVSimModel<Number> locked = slv<Number>(false, perfect);
        const AADSimulResults a = simulate_aad(product<Number>(up_and_out), locked, 256);
        const AADSimulResults b = simulate_aad(product<Number>(up_and_out, false), locked, 256);
        EXPECT_EQ(a.price, b.price);
        for (std::size_t j = 0; j < a.risks.size(); ++j)
            EXPECT_TRUE(a.risks[j] == b.risks[j] || (std::isnan(a.risks[j]) && std::isnan(b.risks[j])))
                << j; // rho's is NaN at -1: sqrt(1 - rho^2)
        // The price runs keep the conditioned step, cheaper there.
        SLVSimModel<Real> r = slv(false);
        PricingSettings s;
        s.mc_paths = 2000;
        s.mc_device = ComputeDevice::Cpu;
        EXPECT_EQ(simulate(product(up_and_out), r, s).npv(), simulate(product(up_and_out, false), r, s).npv());
        // QE: another law given the variance path.
        r.set_variance_scheme(mc::VarianceScheme::QE);
        EXPECT_FALSE(preintegrates_on_line(product(up_and_out), r));
    }

    /// What price_script(preintegration=True) asks before its adjoint run: a
    /// run it accepts is one the engine preintegrates, and a refused one says
    /// why instead of differentiating the hard payoff.
    TEST(PreintegrationSlv, TheRefusalSaysWhetherTheRisksAreIntegrated)
    {
        const std::string &digital = kProducts[0].script;
        const SLVSimModel<Real> m = slv(false);
        const auto refusal = [&](const std::string &script, const ISimulationModel<Real> &model)
        { return preintegrated_risks_refusal(product(script), model, true); };
        for (const Named &n : kProducts)
        {
            EXPECT_EQ(refusal(n.script, m), "") << n.name;
            SLVSimModel<Number> a = slv<Number>(false);
            EXPECT_NE(simulate_aad(product<Number>(n.script), a, 16).diagnostics.find("preintegration"), std::string::npos)
                << n.name;
        }
        EXPECT_NE(preintegrated_risks_refusal(product(digital, false), m, true), "");
        std::vector<double> perfect = kSpy;
        perfect[7] = -1.0;
        EXPECT_NE(refusal(digital, slv(false, perfect)), "");
        EXPECT_NE(refusal("2026-07-01\n    top = spot()\n2027-01-01\n    top = max(top, spot())\n    pays top\n", m), "");
    }
} // namespace quantModeling
