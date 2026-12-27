// Issue #550: the analytic engines' greeks by second-order forward-mode
// automatic differentiation of their closed forms (utils/jet.hpp,
// engines/analytic/closed_form_greeks.hpp), in place of derivatives written
// by hand engine by engine.
//
// - Jet: every operation's gradient is the first-order duals' (exact), its
//   Hessian the central differences of that exact gradient, its value the
//   plain double formula's to the bit; exprel is exact on both sides of its
//   series boundary.
// - Every closed-form engine: delta, gamma, vega, rho and theta are the
//   central differences of the engine's own price (rho moves the drift and
//   the discount, theta = -dV/dT, per year): vanilla, both Asians, both
//   digitals, FX, commodity, and the barriers in continuous
//   (Reiner-Rubinstein) and discrete (Broadie-Glasserman-Kou) monitoring.
// - Black-Scholes: the greeks are the textbook formulas.

#include <gtest/gtest.h>

#include "quantModeling/pricers/adapters/commodity.hpp"
#include "quantModeling/pricers/adapters/fx.hpp"
#include "quantModeling/pricers/inputs.hpp"
#include "quantModeling/pricers/registry.hpp"
#include "quantModeling/utils/dual.hpp"
#include "quantModeling/utils/jet.hpp"
#include "quantModeling/utils/stats.hpp"

#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        /// Every operation the closed forms use, written once for any number type.
        template <class T>
        T mix(const T &x, const T &y)
        {
            using jet::exprel, jet::normal_cdf, jet::normal_pdf;
            using std::exp, std::expm1, std::log, std::sqrt;
            T a = exp(x * y) / sqrt(x) + log(y) * expm1(-x) - 2.0 / y;
            a = (a + 3.0) * normal_cdf(x - y) - normal_pdf(y) / (1.0 + x);
            a = 0.5 * a + exprel(x * y - 2.5) * (2.0 - x) - (-y);
            return a / (x + y) - 1.5;
        }

        // Dual<N> has no normal_pdf, expm1 nor exprel: their duals, from the
        // Jet's own first derivatives would be circular, so the reference is
        // written in Dual's primitives.
        template <int N>
        Dual<N> mix_dual(const Dual<N> &x, const Dual<N> &y)
        {
            using dual::exp, dual::log, dual::sqrt, dual::normal_cdf;
            const auto pdf = [](const Dual<N> &z)
            { return 0.39894228040143267794 * exp(-0.5 * z * z); };
            const auto exprel_ = [](const Dual<N> &z)
            { return (exp(z) - 1.0) / z; };
            Dual<N> a = exp(x * y) / sqrt(x) + log(y) * (exp(-x) - 1.0) - 2.0 / y;
            a = (a + 3.0) * normal_cdf(x - y) - pdf(y) / (1.0 + x);
            a = 0.5 * a + exprel_(x * y - 2.5) * (2.0 - x) - (-y);
            return a / (x + y) - 1.5;
        }
    } // namespace

    TEST(Jet, GradientIsTheDualsAndHessianTheirCentralDifferences)
    {
        for (const double x : {0.3, 0.9, 1.7})
            for (const double y : {0.4, 1.1, 2.5})
            {
                const Jet<2> f = mix(Jet<2>::variable(x, 0), Jet<2>::variable(y, 1));
                EXPECT_EQ(f.value(), mix(x, y)) << "the value is the double formula's, to the bit";

                const auto grad = [](double a, double b)
                {
                    const Dual<2> d = mix_dual(Dual<2>::variable(a, 0), Dual<2>::variable(b, 1));
                    return std::vector<double>{d.d[0], d.d[1]};
                };
                const std::vector<double> g = grad(x, y);
                for (int i = 0; i < 2; ++i)
                    EXPECT_NEAR(f.gradient(i), g[i], 1e-12 * std::max(1.0, std::abs(g[i])));

                const double h = 1e-6;
                const std::vector<double> gxp = grad(x + h, y), gxm = grad(x - h, y);
                const std::vector<double> gyp = grad(x, y + h), gym = grad(x, y - h);
                for (int i = 0; i < 2; ++i)
                {
                    const double hx = (gxp[i] - gxm[i]) / (2 * h), hy = (gyp[i] - gym[i]) / (2 * h);
                    EXPECT_NEAR(f.hessian(i, 0), hx, 1e-7 * std::max(1.0, std::abs(hx))) << x << " " << y;
                    EXPECT_NEAR(f.hessian(i, 1), hy, 1e-7 * std::max(1.0, std::abs(hy))) << x << " " << y;
                }
                EXPECT_EQ(f.hessian(0, 1), f.hessian(1, 0)) << "symmetric by construction";
            }
    }

    TEST(Jet, ExprelIsExactOnBothSidesOfItsSeries)
    {
        // f = (e^x - 1)/x, f' = (x e^x - e^x + 1)/x^2, f'' = (e^x (x^2 - 2x + 2) - 2)/x^3:
        // f(0) = 1, f'(0) = 1/2, f''(0) = 1/3; f(1) = e - 1, f'(1) = 1, f''(1) = e - 2;
        // f(-1) = 1 - 1/e, f'(-1) = 1 - 2/e, f''(-1) = 2 - 5/e.
        const double e = std::exp(1.0);
        struct Case
        {
            double x, f, d1, d2;
        };
        for (const Case &c : {Case{0.0, 1.0, 0.5, 1.0 / 3.0}, Case{1.0, e - 1.0, 1.0, e - 2.0},
                              Case{-1.0, 1.0 - 1.0 / e, 1.0 - 2.0 / e, 2.0 - 5.0 / e}})
        {
            const Jet<1> j = jet::exprel(Jet<1>::variable(c.x, 0));
            EXPECT_NEAR(j.value(), c.f, 4e-16) << c.x;
            EXPECT_NEAR(j.gradient(0), c.d1, 4e-16) << c.x;
            EXPECT_NEAR(j.hessian(0, 0), c.d2, 4e-16) << c.x;
        }
        // Continuous across |x| = 1, where the series hands over to the closed forms.
        for (const double x : {1.0, -1.0})
        {
            const Jet<1> in = jet::exprel(Jet<1>::variable(x, 0));
            const Jet<1> out = jet::exprel(Jet<1>::variable(std::nextafter(x, 2.0 * x), 0));
            EXPECT_NEAR(in.value(), out.value(), 1e-15);
            EXPECT_NEAR(in.gradient(0), out.gradient(0), 1e-15);
            EXPECT_NEAR(in.hessian(0, 0), out.hessian(0, 0), 1e-14);
        }
        EXPECT_EQ(jet::exprel(1e-300), 1.0);
    }

    namespace
    {
        /// The price of one product as a function of the closed form's five inputs.
        using PriceFn = std::function<PricingResult(double S, double sigma, double r, double q, double T)>;

        struct Product
        {
            std::string name;
            PriceFn price;
        };

        PricingResult registry(InstrumentKind i, const PricingInput &in)
        {
            return default_registry().price(PricingRequest{i, ModelKind::BlackScholes, EngineKind::Analytic, in});
        }

        std::vector<Product> closed_form_products()
        {
            std::vector<Product> out;
            for (const bool call : {true, false})
            {
                const std::string side = call ? " call" : " put";
                out.push_back({"vanilla" + side, [call](double S, double v, double r, double q, double T)
                               { return registry(InstrumentKind::EquityVanillaOption,
                                                 PricingInput{VanillaBSInput{S, 105.0, T, r, q, v, call}}); }});
                for (const auto avg : {AsianAverageType::Arithmetic, AsianAverageType::Geometric})
                    out.push_back({std::string(avg == AsianAverageType::Arithmetic ? "arithmetic" : "geometric") +
                                       " Asian" + side,
                                   [call, avg](double S, double v, double r, double q, double T)
                                   {
                                       AsianBSInput in{S, 98.0, T, r, q, v, call};
                                       in.average_type = avg;
                                       return registry(InstrumentKind::EquityAsianOption, PricingInput{in});
                                   }});
                for (const auto kind : {DigitalPayoffType::CashOrNothing, DigitalPayoffType::AssetOrNothing})
                    out.push_back({std::string(kind == DigitalPayoffType::CashOrNothing ? "cash" : "asset") +
                                       " digital" + side,
                                   [call, kind](double S, double v, double r, double q, double T)
                                   {
                                       DigitalBSInput in{S, 103.0, T, r, q, v, call};
                                       in.payoff_type = kind;
                                       in.cash_amount = 1.5;
                                       return registry(InstrumentKind::EquityDigitalOption, PricingInput{in});
                                   }});
                struct BarrierCase
                {
                    const char *name;
                    BarrierType type;
                    double level, rebate;
                    bool continuous;
                };
                for (const BarrierCase &b : {BarrierCase{" down-and-out", BarrierType::DownAndOut, 85.0, 2.0, true},
                                             BarrierCase{" up-and-in", BarrierType::UpAndIn, 120.0, 1.0, true},
                                             BarrierCase{" up-and-out, 12 dates", BarrierType::UpAndOut, 130.0, 0.0, false},
                                             BarrierCase{" down-and-in, 12 dates", BarrierType::DownAndIn, 90.0, 0.0, false}})
                    out.push_back({std::string("barrier") + b.name + side,
                                   [call, b](double S, double v, double r, double q, double T)
                                   {
                                       BarrierBSInput in{S, 104.0, T, r, q, v, call};
                                       in.barrier_type = b.type;
                                       in.barrier_level = b.level;
                                       in.rebate = b.rebate;
                                       in.brownian_bridge = b.continuous;
                                       in.n_steps = 12;
                                       return registry(InstrumentKind::EquityBarrierOption, PricingInput{in});
                                   }});
                out.push_back({"FX" + side, [call](double S, double v, double r, double q, double T)
                               {
                                   FXOptionInput in{S, r, q, v, 101.0, T, call, 2.0};
                                   return price_fx_option_analytic(in);
                               }});
                out.push_back({"commodity" + side, [call](double S, double v, double r, double q, double T)
                               {
                                   CommodityOptionInput in{S, r, 0.015, q, v, 97.0, T, call, 3.0};
                                   return price_commodity_option_analytic(in);
                               }});
            }
            return out;
        }
    } // namespace

    TEST(AnalyticGreeks, EveryClosedFormEngineReturnsTheDerivativesOfItsPrice)
    {
        const double S = 100.0, v = 0.27, r = 0.04, q = 0.015, T = 1.3;
        const double hS = 1e-2, hx = 1e-5;
        for (const Product &p : closed_form_products())
        {
            const auto V = [&](double s, double vv, double rr, double tt)
            { return p.price(s, vv, rr, q, tt).npv; };
            const auto g = p.price(S, v, r, q, T).greeks;
            const double fd[] = {
                (V(S + hS, v, r, T) - V(S - hS, v, r, T)) / (2 * hS),
                (V(S + hS, v, r, T) - 2 * V(S, v, r, T) + V(S - hS, v, r, T)) / (hS * hS),
                (V(S, v + hx, r, T) - V(S, v - hx, r, T)) / (2 * hx),
                (V(S, v, r + hx, T) - V(S, v, r - hx, T)) / (2 * hx),
                -(V(S, v, r, T + hx) - V(S, v, r, T - hx)) / (2 * hx),
            };
            const std::optional<double> got[] = {g.delta, g.gamma, g.vega, g.rho, g.theta};
            const char *names[] = {"delta", "gamma", "vega", "rho", "theta"};
            for (int k = 0; k < 5; ++k)
            {
                ASSERT_TRUE(got[k].has_value()) << p.name << " " << names[k];
                EXPECT_NEAR(*got[k], fd[k], 1e-6 * std::max(1.0, std::abs(fd[k]))) << p.name << " " << names[k];
            }
        }
    }

    // A spot already beyond the barrier (#822): the knock-out is a bond that
    // pays the rebate at T, the knock-in is the vanilla, greeks included, on
    // both routes.
    TEST(AnalyticGreeks, ABarrierAlreadyCrossedIsTheRebateOrTheVanilla)
    {
        const double S = 100.0, K = 104.0, v = 0.27, r = 0.04, q = 0.07, T = 0.8, R = 2.0;
        for (const bool call : {true, false})
            for (const bool continuous : {true, false})
                for (const bool up : {true, false})
                {
                    const auto barrier = [&](BarrierType type)
                    {
                        BarrierBSInput in{S, K, T, r, q, v, call};
                        in.barrier_type = type;
                        in.barrier_level = up ? 95.0 : 105.0;
                        in.rebate = R;
                        in.brownian_bridge = continuous;
                        in.n_steps = 12;
                        return registry(InstrumentKind::EquityBarrierOption, PricingInput{in});
                    };
                    const auto expect = [&](const PricingResult &got, const Greeks &want, double npv)
                    {
                        const auto &g = got.greeks;
                        ASSERT_TRUE(g.delta && g.gamma && g.vega && g.rho && g.theta);
                        EXPECT_NEAR(got.npv, npv, 1e-13);
                        EXPECT_NEAR(*g.delta, *want.delta, 1e-13);
                        EXPECT_NEAR(*g.gamma, *want.gamma, 1e-13);
                        EXPECT_NEAR(*g.vega, *want.vega, 1e-12);
                        EXPECT_NEAR(*g.rho, *want.rho, 1e-12);
                        EXPECT_NEAR(*g.theta, *want.theta, 1e-12);
                    };
                    const double bond = R * std::exp(-r * T);
                    Greeks dead;
                    dead.delta = dead.gamma = dead.vega = 0.0;
                    dead.rho = -T * bond;
                    dead.theta = r * bond;
                    expect(barrier(up ? BarrierType::UpAndOut : BarrierType::DownAndOut), dead, bond);
                    const PricingResult vanilla = registry(InstrumentKind::EquityVanillaOption,
                                                           PricingInput{VanillaBSInput{S, K, T, r, q, v, call}});
                    expect(barrier(up ? BarrierType::UpAndIn : BarrierType::DownAndIn), vanilla.greeks, vanilla.npv);
                }
    }

    TEST(AnalyticGreeks, BlackScholesGreeksAreTheTextbookFormulas)
    {
        // Hull 11e section 19: the greeks the engine wrote by hand before #550.
        const double S = 100.0, K = 105.0, v = 0.27, r = 0.04, q = 0.015, T = 1.3;
        const double sT = std::sqrt(T), dq = std::exp(-q * T), dr = std::exp(-r * T);
        const double d1 = (std::log(S / K) + (r - q + 0.5 * v * v) * T) / (v * sT), d2 = d1 - v * sT;
        const double n1 = norm_pdf(d1);
        for (const bool call : {true, false})
        {
            const double w = call ? 1.0 : -1.0;
            const double N1 = norm_cdf(w * d1), N2 = norm_cdf(w * d2);
            const auto g = registry(InstrumentKind::EquityVanillaOption,
                                    PricingInput{VanillaBSInput{S, K, T, r, q, v, call}})
                               .greeks;
            const double delta = w * dq * N1;
            const double gamma = dq * n1 / (S * v * sT);
            const double vega = S * dq * n1 * sT;
            const double rho = w * K * T * dr * N2;
            const double theta = -S * dq * n1 * v / (2 * sT) - w * r * K * dr * N2 + w * q * S * dq * N1;
            EXPECT_NEAR(*g.delta, delta, 1e-15);
            EXPECT_NEAR(*g.gamma, gamma, 1e-16);
            EXPECT_NEAR(*g.vega, vega, 1e-13);
            EXPECT_NEAR(*g.rho, rho, 1e-13);
            EXPECT_NEAR(*g.theta, theta, 1e-14);
        }
    }
} // namespace quantModeling
