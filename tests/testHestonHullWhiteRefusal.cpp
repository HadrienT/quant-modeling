#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/heston_hull_white_exact.hpp"
#include "quantModeling/engines/analytic/heston_hull_white_h1.hpp"
#include "quantModeling/market/heston_calibration.hpp"
#include "quantModeling/models/equity/heston.hpp"
#include "quantModeling/models/equity/sabr.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <iostream>
#include <limits>
#include <numbers>
#include <optional>
#include <random>
#include <string>
#include <vector>

// Where the affine approximations of Heston-Hull-White are no distribution,
// they give a price inside its no-arbitrage bounds or a refusal, never 3e20
// (issue 829): h1hw_cos_prices' comment, WP 34 "§ #829".
namespace quantModeling
{
    namespace
    {
        struct Point
        {
            HestonParams h;
            HullWhiteRatesForEquity r;
            double T, F, P;
        };

        /// The issue's point: r = 3 %, no dividend, F = 100 e^{0.18} at T = 10.
        Point issue_829(double T, double xi, double rho_sr, double rho_vr)
        {
            return {{0.01, 0.4, 0.15, xi, -0.8}, {1.0, 0.025, rho_sr, rho_vr}, T, 100.0 * std::exp(0.018 * T), std::exp(-0.03 * T)};
        }

        /// Its mirror image, v0 > theta: Var[sqrt(v)] stops growing early,
        /// where H2-HW's diffusion of sqrt(v) is floored at 0.
        Point falling_variance(double T, double xi, double rho_sr, double rho_vr)
        {
            Point p = issue_829(T, xi, rho_sr, rho_vr);
            p.h.v0 = 0.06;
            p.h.kappa = 1.0;
            p.h.theta = 0.02;
            return p;
        }

        struct Route
        {
            const char *name;
            std::vector<double> (*prices)(double, const std::vector<double> &, double, double, const HestonParams &,
                                          const HullWhiteRatesForEquity &, bool, const HestonCOSSettings &);
            std::function<std::complex<double>(double)> (*phi)(const Point &);
        };

        template <class Phi>
        std::function<std::complex<double>(double)> transform(const Point &p)
        {
            return [phi = Phi(p.h, p.r, p.T)](double u)
            { return phi(u); };
        }

        const Route kRoutes[] = {
            {"H1", h1hw_cos_prices, transform<H1HWCharacteristicFunction>},
            {"H1-linear", h1linear_hw_cos_prices, transform<H1LinearHWCharacteristicFunction>},
            {"H2", h2hw_cos_prices, transform<H2HWCharacteristicFunction>},
        };

        /// The prices, or nothing where the route refuses; any other exception
        /// is the test's failure.
        std::optional<std::vector<double>> priced(const Route &route, const Point &p, const std::vector<double> &K, bool is_call)
        {
            try
            {
                return route.prices(p.F, K, p.T, p.P, p.h, p.r, is_call, {});
            }
            catch (const HestonHullWhiteApproximationRefused &)
            {
                return std::nullopt;
            }
        }

        /// Standard deviation of ln F_T under Heston's mean variance.
        double deviation(const Point &p)
        {
            const double kT = p.h.kappa * p.T;
            return std::sqrt((p.h.theta - (p.h.theta - p.h.v0) * -std::expm1(-kT) / kT) * p.T);
        }

        /// What 1 bp of vol is worth at the money, in units of strike x
        /// discount factor: the guard's tolerance.
        double one_bp(const Point &p)
        {
            return 1e-4 * std::sqrt(p.T / (2.0 * std::numbers::pi));
        }

        void expect_inside_the_bounds(const std::vector<double> &prices, const Point &p, const std::vector<double> &K,
                                      bool is_call, const char *route)
        {
            for (std::size_t j = 0; j < K.size(); ++j)
            {
                const double floor = p.P * std::max(is_call ? p.F - K[j] : K[j] - p.F, 0.0);
                const double cap = p.P * (is_call ? p.F : K[j]) + one_bp(p) * p.P * K[j];
                EXPECT_TRUE(prices[j] >= floor && prices[j] <= cap)
                    << route << (is_call ? " call" : " put") << " K = " << K[j] << " F = " << p.F << " T = " << p.T
                    << ": " << prices[j] << " outside [" << floor << ", " << cap << "]; v0 " << p.h.v0 << " kappa "
                    << p.h.kappa << " theta " << p.h.theta << " xi " << p.h.xi << " rho " << p.h.rho << " a " << p.r.mean_reversion
                    << " sigma_r " << p.r.sigma << " rho_sr " << p.r.rho_spot << " rho_vr " << p.r.rho_variance;
            }
        }

        /// The exact transform from the PDE alone, up to the first block whose
        /// last term, 4 |phi| / (pi u), is worth `tol` or less.
        std::pair<COSGrid, std::vector<std::complex<double>>> solved_on_every_term(const Point &p, double tol, const HestonHullWhitePdeSettings &pde = {})
        {
            COSGrid grid = cos_grid(kRoutes[1].phi(p));
            std::vector<std::complex<double>> phi{1.0};
            for (double left = 1.0; left > tol && phi.size() < grid.n_terms;)
            {
                std::vector<double> u;
                for (std::size_t l = 0; l < 8; ++l)
                    u.push_back(grid.omega(phi.size() + l));
                for (const auto &z : hhw_exact_characteristic_function(u, p.h, p.r, p.T, pde))
                    phi.push_back(z);
                left = 4.0 / std::numbers::pi * std::abs(phi.back()) / u.back();
            }
            grid.n_terms = phi.size();
            return {grid, phi};
        }

        /// The default route prices p, strikes to four deviations, within
        /// `bound_bp` of the PDE on every term, for h or ln h on 300 cells.
        void expect_the_pde_on_every_term(const Point &p, bool logarithm, double bound_bp)
        {
            std::vector<double> K;
            for (const double m : {-4.0, -2.0, -1.0, 0.0, 1.0, 2.0, 4.0})
                K.push_back(p.F * std::exp(m * std::min(deviation(p), 1.0)));
            const auto puts = hhw_exact_unfloored_puts(p.F, K, p.T, p.P, p.h, p.r);
            ASSERT_EQ(first_put_outside_its_bounds(puts, p.F, K, p.T, p.P), K.size());
            HestonHullWhitePdeSettings fine;
            fine.cells = 300;
            fine.steps = 60;
            fine.logarithm = logarithm;
            const auto [grid, phi] = solved_on_every_term(p, 1e-7, fine);
            const auto reference = cos_unfloored_puts(grid, phi, p.F, K, p.P);
            double worst = 0.0;
            for (std::size_t j = 0; j < K.size(); ++j)
            {
                const double error = std::abs(puts[j] - reference[j]) / (K[j] * p.P * one_bp(p));
                EXPECT_LE(error, bound_bp) << "K = " << K[j];
                worst = std::max(worst, error);
            }
            std::cout << "[hhw] T = " << p.T << ": " << worst << " bp from the PDE on every term, " << phi.size() << " terms\n";
        }
    } // namespace

    TEST(HestonHullWhiteRefusal, TheTransformGrowsWhereTheStandInDoesNotVanishWithV)
    {
        // The cause. At large u, ln|phi_H1(u)| = c0 - c1 u - Q u^2 / 2 with
        // Q = int_0^T s^2 + 2 (rho_{S,r} - rho_{S,v} rho_{v,r}) s E[sqrt(v_t)] dt,
        // s = sigma_r B(T - t) (h1hw_cos_prices' comment). Q is read on phi as
        // the second difference at u and 2u, which leaves c0 / u^2, and by
        // Simpson's rule on the integral. Q < 0: no distribution.
        for (const auto &[rho_sr, rho_vr] : {std::pair{-0.4, 0.3}, {-0.4, 0.0}, {-0.4, -0.3}, {0.4, 0.0}, {0.4, 0.3}})
        {
            const Point p = issue_829(10.0, 1.0, rho_sr, rho_vr);
            const auto integrand = [&](double t)
            {
                const double s = p.r.sigma * -std::expm1(-p.r.mean_reversion * (p.T - t)) / p.r.mean_reversion;
                return s * s + 2.0 * (rho_sr - p.h.rho * rho_vr) * s * heston_expected_sqrt_variance(p.h.v0, p.h.kappa, p.h.theta, p.h.xi, t);
            };
            const int n = 2000;
            double q = integrand(0.0) + integrand(p.T);
            for (int i = 1; i < n; ++i)
                q += (i % 2 ? 4.0 : 2.0) * integrand(p.T * i / n);
            q *= p.T / n / 3.0;
            const H1HWCharacteristicFunction phi(p.h, p.r, p.T);
            const auto ln = [&](double u)
            { return std::log(std::abs(phi(u))); };
            const double u = q < 0.0 ? 80.0 : 20.0;
            const double read = -(ln(2.0 * u) - 2.0 * ln(u)) / (u * u);
            std::cout << "[hhw] rho_sr " << rho_sr << " rho_vr " << rho_vr << ": Q " << q << ", read on phi " << read << "\n";
            EXPECT_NEAR(read, q, 0.05 * std::abs(q));
            EXPECT_EQ(q < 0.0, rho_sr < 0.0);
        }
    }

    TEST(HestonHullWhiteRefusal, PricesOrRefusesTheTableOfTheIssue)
    {
        for (const double rho_vr : {0.3, 0.0})
        {
            const Point p = issue_829(10.0, 1.0, -0.4, rho_vr);
            const std::vector<double> K{53.68, p.F, 2.0 * p.F};
            const auto exact = hhw_exact_cos_prices(p.F, K, p.T, p.P, p.h, p.r, true);
            for (const Route &route : kRoutes)
            {
                const auto calls = priced(route, p, K, true), puts = priced(route, p, K, false);
                std::cout << "[hhw] rho_vr " << rho_vr << " " << route.name << ":";
                for (std::size_t j = 0; j < K.size(); ++j)
                    if (calls)
                        std::cout << " " << (*calls)[j] << " (exact " << exact[j] << ")";
                std::cout << (calls ? "\n" : " refused\n");
                // Only H1 without rho_{v,r} has no price: |phi| turns at u = 14, at 0.09.
                ASSERT_EQ(calls.has_value(), !(rho_vr == 0.0 && std::string(route.name) == "H1"));
                ASSERT_EQ(puts.has_value(), calls.has_value());
                for (std::size_t j = 0; calls && j < K.size(); ++j)
                {
                    const double iv = black76_implied_vol((*calls)[j], p.F, K[j], p.T, p.P);
                    EXPECT_NEAR(iv, black76_implied_vol(exact[j], p.F, K[j], p.T, p.P), 60e-4) << route.name << " K = " << K[j];
                    EXPECT_NEAR((*calls)[j] - (*puts)[j], p.P * (p.F - K[j]), 1e-12 * p.F);
                }
            }
        }
    }

    TEST(HestonHullWhiteRefusal, CorrectsAWrongPriceInsideItsBounds)
    {
        // The bounds alone do not make a guard. Three sets of a random scan
        // whose series summed terms past the turn: every price stayed inside
        // its bounds, up to 3772, 40 and 65 bp of vol (at the money) from the
        // exact transform. Stopped at the turn they are 1.7, 2.2 and 2.5 bp
        // from it, the approximation's own error. The reference is the PDE on
        // every term.
        struct Case
        {
            const Route &route;
            Point p;
            double wrong_bp; ///< at least, before the guard
        };
        const Case cases[] = {
            {kRoutes[1],
             {{0.007983807222614455, 0.7817371353537874, 0.015554033633437483, 1.5332492948559293, -0.6138164941626847},
              {0.8936207881338556, 0.019210628249597315, -0.4443298192518833, 0.14442425989035634},
              0.17325998425024605,
              100.0,
              1.0},
             1000.0},
            {kRoutes[1],
             {{0.013291799220573648, 0.3549207233745816, 0.01191898093476849, 0.711668541732972, -0.3232076843232179},
              {0.7594773010247778, 0.00618470743535798, -0.26389905240395645, -0.354392314480123},
              2.8397550890511796,
              100.0,
              1.0},
             20.0},
            {kRoutes[0],
             {{0.006938434683119111, 1.6276194363449394, 0.1030709311295759, 1.820849746652743, -0.9449124483116023},
              {0.07154562683834009, 0.013616862562391465, -0.005972141404019249, -0.1018993694534619},
              1.6443056075235318,
              100.0,
              1.0},
             20.0},
        };
        for (const Case &c : cases)
        {
            const Point &p = c.p;
            std::vector<double> K;
            for (const double m : {-4.0, -2.0, -1.0, 0.0, 1.0, 2.0, 4.0})
                K.push_back(p.F * std::exp(m * deviation(p)));

            const auto [grid, phi] = solved_on_every_term(p, 0.01 * one_bp(p));
            const auto exact = cos_prices(grid, phi, p.F, K, p.P, true);
            const auto unguarded = cos_prices(c.route.phi(p), p.F, K, p.P, true);
            const auto prices = priced(c.route, p, K, true);
            ASSERT_TRUE(prices);
            expect_inside_the_bounds(unguarded, p, K, true, "unguarded");
            const auto worst = [&](const std::vector<double> &v)
            {
                double w = 0.0;
                for (std::size_t j = 0; j < K.size(); ++j)
                    w = std::max(w, std::abs(v[j] - exact[j]) / (p.P * K[j] * one_bp(p)));
                return w;
            };
            std::cout << "[hhw] " << c.route.name << " T = " << p.T << ": " << worst(unguarded) << " bp unguarded, "
                      << worst(*prices) << " bp guarded, " << grid.n_terms << " exact terms\n";
            EXPECT_GT(worst(unguarded), c.wrong_bp);
            EXPECT_LT(worst(*prices), 4.0);
        }
    }

    TEST(HestonHullWhiteRefusal, TheExactPriceIsTheModelsWhereItsStandInGrows)
    {
        // Issue 840. The exact route's last terms were the linear stand-in's,
        // unguarded: NaN, 1e133 and more at the first three points; inside the
        // bounds at the next three, found by comparing 6,000 random sets with
        // the PDE on every term, 0.7, 145 and 127 bp of vol from it. The last
        // two are from the calibration's box. At xi = 0.056 the PDE's default
        // grid gives |phi| = 1.2 at u = 250, where 800 cells give 5e-10:
        // going on with it after the turn left 4 bp, hence the reference's
        // finer grid. At the last one the series has not converged at the
        // turn, and does go on with the PDE.
        // Each step that leaves the PDE is held to cutoff_tolerance, 1e-7 per
        // unit of strike x discount factor: the gap at the hand-over, the
        // stand-in's growth and the last term. So 3e-7, plus the reference's
        // own last term, 1e-10.
        struct Case
        {
            Point p;
            double wrong_bp; ///< at least, with the stand-in's terms to the end
        };
        const double inf = std::numeric_limits<double>::infinity();
        const Case cases[] = {
            {{{0.04, 1.5, 0.05, 0.6, -0.7}, {1.0, 0.025, -0.4, 0.0}, 2.0, 103.7, 0.94}, inf},
            {{{0.04, 0.5, 0.02, 0.9, -0.4}, {0.27, 0.02, -0.5, 0.0}, 0.5, 100.9, 0.985}, 1e6},
            {{{0.0088566749050468484, 1.0192868649435678, 0.012491864502635543, 0.60893319478774388, -0.27072619107062307}, {0.015820380002385392, 0.012597117100909792, -0.31390575106261992, -0.41217223856181362}, 0.41332454760302395, 100.0, 1.0}, 500.0},
            {{{0.020977793927637892, 2.221145216328746, 0.018017548600367878, 1.9431599867587426, -0.55368088493949019}, {0.15260825905424913, 0.0055820147249950611, -0.48698664085153898, -0.34192800798820355}, 0.38039073209154711, 100.0, 1.0}, 0.5},
            {{{0.013089935387116875, 0.27423349467926461, 0.12879668095477026, 0.69627228538222441, -0.70049276972019181}, {0.56423947931337104, 0.0023004750040899746, -0.8811283605709066, 0.42001454326632337}, 6.8470568332456931, 100.0, 1.0}, 100.0},
            {{{0.13539640892292901, 0.054175681968172067, 0.13845328054370581, 3.3606358796772509, 0.28859055115270438}, {0.65189273307571116, 0.024878272936036682, -0.58087143539589825, -0.66547312874917908}, 0.32623447880900652, 100.0, 1.0}, 100.0},
            {{{0.012860165791951131, 0.76542647805910546, 0.0011307967475727382, 0.056263126925833733, -0.68397988927073261}, {0.16604829465959262, 0.064471469415090216, -0.63926482830886333, -0.083020292981816346}, 0.606358114030494, 100.0, 1.0}, inf},
            {{{0.00021350506898929885, 0.41539190202085302, 0.015274884491250449, 0.16179779996489019, -0.64645688415337388}, {0.013890267284899883, 0.057910896366514919, -0.40068204739320112, -0.26164301702774739}, 0.040644415315422976, 100.0, 1.0}, inf},
        };
        for (const Case &c : cases)
        {
            const Point &p = c.p;
            std::vector<double> K;
            for (const double m : {-4.0, -2.0, -1.0, 0.0, 1.0, 2.0, 4.0})
                K.push_back(p.F * std::exp(m * std::min(deviation(p), 1.0)));
            const auto worst = [&](const std::vector<double> &a, const std::vector<double> &b)
            {
                double w = 0.0;
                for (std::size_t j = 0; j < K.size(); ++j)
                {
                    const double e = std::abs(a[j] - b[j]) / (p.P * K[j]);
                    w = std::isnan(e) ? std::numeric_limits<double>::infinity() : std::max(w, e);
                }
                return w;
            };
            HestonHullWhitePdeSettings fine;
            fine.cells = 200;
            fine.steps = 40;
            const auto [grid, phi] = solved_on_every_term(p, 1e-10, p.h.xi < 0.1 ? fine : HestonHullWhitePdeSettings{});
            const auto reference = cos_unfloored_puts(grid, phi, p.F, K, p.P);

            // As before: the PDE's terms to the hand-over, then the stand-in's.
            const auto linear = kRoutes[1].phi(p);
            const COSGrid whole = cos_grid(linear);
            std::vector<std::complex<double>> glued(phi);
            double gap = 1.0;
            std::size_t k = 1;
            while (k < phi.size() && !(2.0 * gap / (std::numbers::pi * whole.omega(k - 1)) <= 1e-7 && std::abs(linear(whole.omega(k - 1))) <= std::exp(-2.0)))
            {
                gap = 0.0;
                for (std::size_t l = 0; l < 8; ++l, ++k)
                    gap = std::max(gap, std::abs(phi[k] - linear(whole.omega(k))));
            }
            glued.resize(whole.n_terms);
            for (; k < whole.n_terms; ++k)
                glued[k] = linear(whole.omega(k));
            const double before = worst(cos_unfloored_puts(whole, glued, p.F, K, p.P), reference) / one_bp(p);

            const auto puts = hhw_exact_unfloored_puts(p.F, K, p.T, p.P, p.h, p.r);
            const double now = worst(puts, reference);
            std::cout << "[hhw] exact at T = " << p.T << ": " << before << " bp with the stand-in's terms, " << now / one_bp(p)
                      << " bp now (" << now << " per unit of strike)\n";
            EXPECT_GE(before, c.wrong_bp);
            EXPECT_LE(now, 3e-7 + 1e-10);
            EXPECT_EQ(first_put_outside_its_bounds(puts, p.F, K, p.T, p.P), K.size());
        }
    }

    TEST(HestonHullWhiteRefusal, BelowThePdesSmallestVolOfVolTheSeriesStopsAtTheTurn)
    {
        // The exact route has no PDE under xi = 0.05: NaN at both points
        // before issue 840. The first series has converged at the turn: the
        // price is the linear stand-in's own, stopped there by its guard. The
        // second has not, and is refused. So is the third, whose series has
        // converged, on a stand-in that may be 4.8 bp of vol off (issue 854).
        const Point stops{{0.00073696522249806751, 6.1281298888831923, 0.00012487500830969252, 0.045573983763286134, -0.91406097766927208},
                          {0.069040327821411132, 0.031198330640401339, -0.44303247459784356, 0.077572275439549365},
                          0.13096708649803626,
                          100.0,
                          1.0};
        const std::vector<double> K{80.0, 100.0, 125.0};
        const auto exact = hhw_exact_cos_prices(stops.F, K, stops.T, stops.P, stops.h, stops.r, true);
        const auto linear = priced(kRoutes[1], stops, K, true);
        ASSERT_TRUE(linear);
        for (std::size_t j = 0; j < K.size(); ++j)
            EXPECT_NEAR(exact[j], (*linear)[j], 2e-7 * K[j]); // cutoff_tolerance, of either series

        const Point refused{{0.0076696877851304083, 0.11432296776533445, 0.0073185823551391209, 0.047022716983010117, -0.5311695933317504},
                            {1.2156474533424699, 0.027241583226943682, -0.20790101351384449, -0.62598455756395532},
                            12.466297199397536,
                            100.0,
                            1.0};
        EXPECT_THROW(hhw_exact_cos_prices(refused.F, K, refused.T, refused.P, refused.h, refused.r, true), InvalidInput);

        const Point far{{0.0042824595133096619, 0.11454503853181854, 0.00038621445043557514, 0.046159655463158887, -0.60471446412999785},
                        {0.011769734787655995, 0.0026010154431095182, 0.13144278609946336, -0.74048280525429155},
                        5.3472003310245002,
                        100.0,
                        1.0};
        EXPECT_TRUE(priced(kRoutes[1], far, K, true));
        EXPECT_THROW(hhw_exact_cos_prices(far.F, K, far.T, far.P, far.h, far.r, true), InvalidInput);
    }

    TEST(HestonHullWhiteRefusal, ThePdeGoesOnWhereTheTurnIsNotWorthNothing)
    {
        // At the turn 4 |phi| / (pi u) is still above cutoff_tolerance: the
        // PDE's own terms come next. Against the PDE on every term, same grid
        // and same range, what is left apart is the hand-over gap and the last
        // term. The tolerance allows 3e-7 for them; that would not see a wrong
        // term here, so the bound is three times the 1.1e-9 measured. A PDE
        // solved at half the frequency past the turn is 6.9e-9 off.
        const Point p{{0.00088359515957997152, 0.23319953186049944, 0.097017264994139776, 0.34547789602237733, -0.20992776434021265},
                      {0.016873520709038962, 0.045214061730436975, -0.42787543139143369, -0.66179922956103343},
                      0.16663175078229492,
                      100.0,
                      1.0};
        std::vector<double> K;
        for (const double m : {-4.0, -2.0, -1.0, 0.0, 1.0, 2.0, 4.0})
            K.push_back(p.F * std::exp(m * deviation(p)));
        const auto [grid, phi] = solved_on_every_term(p, 1e-10);
        const auto reference = cos_unfloored_puts(grid, phi, p.F, K, p.P);
        const auto puts = hhw_exact_unfloored_puts(p.F, K, p.T, p.P, p.h, p.r);
        for (std::size_t j = 0; j < K.size(); ++j)
            EXPECT_NEAR(puts[j], reference[j], 3e-9 * K[j]) << K[j];
    }

    TEST(HestonHullWhiteRefusal, AnExactPriceThatHasNotConvergedIsRefused)
    {
        // Issue 852: solved for h on its first grid only (refine = false),
        // the PDE is too coarse at a small xi. At the first point puts leave
        // their bounds: 19.8, 3.7, 0, 0 and 62.9 were returned for calls on
        // F = 1. At the second they stay inside, 44 bp of vol off: only the
        // extrapolation, which moves them by more than 0.3 bp, shows it. Solved
        // again for ln h, both have a price (HestonHullWhiteExact,
        // PricesTheMonteCarloModelAtASmallVolOfVol).
        const Point outside{{0.127, 0.336, 0.00149, 0.05, 0.439}, {0.0313, 0.0412, -0.915, -0.0748}, 8.13, 1.0, 1.0};
        const Point inside{{0.24067884380714125, 0.10038961948909746, 0.007463061550899699, 0.07927130130776122, 0.2303851168909643}, {0.043747001338428924, 0.041869774709482874, -0.8921304831718401, 0.14778612295935423}, 5.298213800800114, 1.0, 1.0};
        for (const Point &p : {outside, inside})
        {
            std::vector<double> K;
            for (const double m : {-4.0, -2.0, -1.0, 0.0, 1.0, 2.0, 4.0})
                K.push_back(std::exp(m * std::min(deviation(p), 1.0)));
            HestonHullWhitePdeSettings once;
            once.refine = false;
            for (const bool is_call : {true, false})
            {
                EXPECT_THROW(hhw_exact_cos_prices(p.F, K, p.T, p.P, p.h, p.r, is_call, {}, once), InvalidInput) << p.T;
                EXPECT_NO_THROW(hhw_exact_cos_prices(p.F, K, p.T, p.P, p.h, p.r, is_call)) << p.T;
            }
            // What the default grid gives on every term.
            const auto series = [&](const HestonHullWhitePdeSettings &pde)
            {
                const auto [grid, phi] = solved_on_every_term(p, 1e-7, pde);
                return cos_unfloored_puts(grid, phi, p.F, K, p.P);
            };
            const auto coarse = series({});
            EXPECT_EQ(first_put_outside_its_bounds(coarse, p.F, K, p.T, p.P) < K.size(), p.T == outside.T);
            if (p.T == outside.T) // no grid for h converges here, up to 800 cells
                continue;
            HestonHullWhitePdeSettings fine; // 400 cells give the same 44.4 bp
            fine.cells = 200;
            fine.steps = 40;
            const auto good = series(fine);
            double worst = 0.0;
            for (std::size_t j = 0; j < K.size(); ++j)
                worst = std::max(worst, std::abs(coarse[j] - good[j]) / (K[j] * one_bp(p)));
            std::cout << "[hhw] T = " << p.T << ": default grid " << worst << " bp from the fine one\n";
            EXPECT_GT(worst, 40.0);
        }
        // A set that no grid cures: ln h overflows on each, where |phi| is
        // 1e-3, and the extrapolation still moves h's best series by 0.7 bp.
        // The Monte Carlo of PricesTheMonteCarloModelAtASmallVolOfVol is 1.3 bp
        // away from that series at K = 0.877, seven standard errors.
        const Point uncured{{0.003069, 0.3851, 0.0004565, 0.1656, -0.8144}, {0.01926, 0.06228, -0.9454, 0.6241}, 1.841, 1.0, 1.0};
        EXPECT_THROW(hhw_exact_cos_prices(1.0, {std::exp(-2.0 * 0.065465), 1.0, std::exp(2.0 * 0.065465)}, uncured.T, 1.0, uncured.h, uncured.r, false), InvalidInput);

        // The calibration takes that maturity for unpriced, and goes on.
        std::vector<HestonCalibrationQuote> quotes;
        for (const double T : {0.5, outside.T})
            for (const double K : {80.0, 100.0, 120.0})
                quotes.push_back({K, T, 0.2, 1.0});
        HestonHullWhitePdeSettings once;
        once.refine = false;
        const HestonSurfaceObjective objective(quotes, 100.0, 0.0, 0.0, {}, outside.r, once);
        std::vector<double> errors;
        ASSERT_NO_THROW(errors = objective.implied_vol_errors(outside.h));
        for (std::size_t i = 0; i < quotes.size(); ++i)
            EXPECT_EQ(std::isfinite(errors[i]), quotes[i].ttm == 0.5) << quotes[i].ttm << " " << quotes[i].strike;
        for (const double e : objective.residuals(HestonSurfaceObjective::pack(outside.h)))
            EXPECT_TRUE(std::isinf(e));
    }

    TEST(HestonHullWhiteRefusal, TheSeriesStopsWhereItsTermsAreWorthNothing)
    {
        // Issue 852, a random set of the weak corner where the stand-in never
        // meets the PDE. Without the stop at the first block worth nothing, the
        // PDE is solved up to 8192 terms: the far ones move the best series by
        // 2.7 bp, and the price is refused. With it the step is 0.04 bp.
        // Reference: ln h on 300 cells, within 1e-4 bp of h on 800. Bound:
        // three times the 5.0e-5 bp measured on 2026-12-24.
        const Point p{{0.065981614661405716, 0.1150884376292509, 0.056385891936515942, 0.061119512870669274, -0.4183411751222551},
                      {0.025917596424415969, 0.015749500359392411, -0.9340811479599902, 0.22417329162590205},
                      15.888206851927741,
                      1.0,
                      1.0};
        expect_the_pde_on_every_term(p, true, 1.5e-4);
    }

    TEST(HestonHullWhiteRefusal, TheSolveForHOnTheFinestGridIsTheLastResort)
    {
        // Issue 852, a random set of the calibration's box where ln h does
        // not converge: its best step is 1.1 bp, a refusal. h's on 4 times the
        // grid is 0.06. Reference: h on 300 cells, within 0.002 bp of 800.
        // Bound: three times the 1.3e-3 bp measured on 2026-12-24.
        const Point p{{0.095953232450150971, 0.21895954042158888, 0.0014461908512903119, 0.099278400076702938, 0.76257012037379479},
                      {0.0011952756272960675, 0.06990751157864486, 0.90651928534138682, 0.9042376566641559},
                      14.611002066551219,
                      1.0,
                      1.0};
        expect_the_pde_on_every_term(p, false, 4e-3);
    }

    TEST(HestonHullWhiteRefusal, ASeriesThatIsNotFiniteHasNotConverged)
    {
        // Issue 852, a random set of the box where a solve for ln h overflows.
        // Its step is NaN, which a maximum drops: taken for 0, that series
        // would be kept as the best, and the price refused. Reference: h on
        // 300 cells, within 5e-4 bp of 800. Bound: three times the 1.5e-4 bp
        // measured on 2026-12-24.
        const Point p{{1.8352943918204967, 0.073470516207719716, 0.66177506993548296, 0.18356168489529748, -0.91057609720458044},
                      {0.021487473321207047, 0.055167785646835492, -0.46330301852180861, 0.74323779839834359},
                      14.318815157681531,
                      1.0,
                      1.0};
        expect_the_pde_on_every_term(p, false, 4.5e-4);
    }

    TEST(HestonHullWhiteRefusal, RefusesANegativePutOfATransformThatDecays)
    {
        // |phi| falls to the end of the series, and the put is still worth
        // -8 % of its strike (6 % on the exact route): v0 = 44 theta over 17
        // years, rho_{S,v} = 0.77, rho_{v,r} = 0.83. The floor made it 0.
        const Point p{{0.39, 0.13, 0.0089, 0.53, 0.77}, {0.028, 0.022, 0.49, 0.83}, 16.7, 100.0, 1.0};
        const std::vector<double> K{13.5};
        const auto phi_of = kRoutes[0].phi(p);
        const COSGrid grid = cos_grid(phi_of);
        std::vector<std::complex<double>> phi;
        for (std::size_t k = 0; k < grid.n_terms; ++k)
        {
            phi.push_back(phi_of(grid.omega(k)));
            ASSERT_TRUE(k == 0 || std::abs(phi[k]) < std::abs(phi[k - 1])) << "u = " << grid.omega(k);
        }
        const double put = cos_unfloored_puts(grid, phi, p.F, K, p.P)[0];
        const double exact = hhw_exact_cos_prices(p.F, K, p.T, p.P, p.h, p.r, false)[0];
        std::cout << "[hhw] put " << put << ", exact " << exact << "\n";
        EXPECT_LT(put, -0.05 * K[0]);
        EXPECT_EQ(cos_prices(phi_of, p.F, K, p.P, false)[0], 0.0);
        for (const bool is_call : {true, false})
            EXPECT_FALSE(priced(kRoutes[0], p, K, is_call));
    }

    TEST(HestonHullWhiteRefusal, NamesTheRegime)
    {
        const Point p = issue_829(10.0, 1.0, -0.4, 0.0);
        try
        {
            h1hw_cos_prices(p.F, {p.F}, p.T, p.P, p.h, p.r, true);
            FAIL() << "priced";
        }
        catch (const InvalidInput &e)
        {
            const std::string what = e.what();
            std::cout << "[hhw] " << what << "\n";
            for (const char *part : {"H1-HW: no price", "|phi(u)| stops decaying at u = 13.", "T = 10", "xi = 1",
                                     "2 kappa theta / xi^2 = 0.12", "rho_{S,r} - rho_{S,v} rho_{v,r} = -0.4", "exact"})
                EXPECT_NE(what.find(part), std::string::npos) << part;
        }
    }

    TEST(HestonHullWhiteRefusal, NoAbsurdPriceOnTheGridOfTheIssue)
    {
        // The issue's point and its mirror image over maturity, vol of vol
        // and correlations, its two shorter cases (T = 0.94, xi = 0.48;
        // T = 0.57, xi = 1.17) among them. Without the guard this test fails
        // on every route, NaN included.
        std::size_t kept[3] = {}, refused[3] = {};
        for (const double T : {0.57, 0.94, 10.0})
            for (const auto point : {issue_829, falling_variance})
                for (const double xi : {0.48, 1.17, 2.5})
                    for (const double rho_vr : {-0.3, 0.0, 0.3})
                        for (const double rho_sr : {-0.4, 0.4})
                        {
                            const Point p = point(T, xi, rho_sr, rho_vr);
                            const double w = deviation(p);
                            const std::vector<double> K{p.F * std::exp(-w), p.F, p.F * std::exp(w)};
                            for (std::size_t q = 0; q < 3; ++q)
                            {
                                const auto calls = priced(kRoutes[q], p, K, true);
                                ++(calls ? kept : refused)[q];
                                if (!calls)
                                    continue;
                                expect_inside_the_bounds(*calls, p, K, true, kRoutes[q].name);
                                // 0 at the money is the floor's value, not a price.
                                EXPECT_GT((*calls)[1], 0.0) << kRoutes[q].name << " T = " << T << " xi = " << xi;
                            }
                        }
        for (std::size_t q = 0; q < 3; ++q)
            std::cout << "[hhw] " << kRoutes[q].name << ": " << kept[q] << " cells priced, " << refused[q] << " refused\n";
        // A guard that refuses everything would pass the above.
        for (std::size_t q = 0; q < 3; ++q)
            EXPECT_GT(kept[q], refused[q]) << kRoutes[q].name;
    }

    TEST(HestonHullWhiteRefusal, EveryAdmissibleParameterSetIsPricedInsideItsBoundsOrRefused)
    {
        // Log-uniform over more than the calibration's box (v0, kappa, theta,
        // xi), a in [1e-3, 2], sigma_r in [0.1 %, 10 %], T from a week to 30
        // years, any admissible correlations; strikes to 4 deviations.
        std::mt19937_64 gen(829);
        const auto uniform = [&](double lo, double hi)
        { return lo + (hi - lo) * static_cast<double>(gen() >> 11) * 0x1.0p-53; };
        const auto log_uniform = [&](double lo, double hi)
        { return std::exp(uniform(std::log(lo), std::log(hi))); };
        std::size_t kept[3] = {}, refused[3] = {}, unconverged = 0;
        for (int i = 0; i < 120; ++i)
        {
            Point p;
            p.h = {log_uniform(1e-4, 2.0), log_uniform(0.05, 15.0), log_uniform(1e-4, 2.0), log_uniform(0.05, 4.0), 0.0};
            p.r = {log_uniform(1e-3, 2.0), log_uniform(1e-3, 0.1), uniform(-0.95, 0.95), uniform(-0.95, 0.95)};
            const CorrelationInterval band = spot_variance_correlation_interval(p.r.rho_spot, p.r.rho_variance);
            p.h.rho = uniform(std::max(band.lo, -0.99), std::min(band.hi, 0.99));
            p.T = log_uniform(0.02, 30.0);
            p.F = 100.0;
            p.P = 0.9;
            const double w = std::min(deviation(p), 1.0);
            std::vector<double> K;
            for (const double m : {-4.0, -2.0, -1.0, 0.0, 1.0, 2.0, 4.0})
                K.push_back(p.F * std::exp(m * w));
            const bool is_call = i % 2 == 0;
            for (std::size_t q = 0; q < 3; ++q)
            {
                const auto prices = priced(kRoutes[q], p, K, is_call);
                ++(prices ? kept : refused)[q];
                if (prices)
                    expect_inside_the_bounds(*prices, p, K, is_call, kRoutes[q].name);
            }
            // The exact route has a price where its stand-in grows (issue 840),
            // and none where its PDE has not converged (issue 852).
            try
            {
                expect_inside_the_bounds(hhw_exact_cos_prices(p.F, K, p.T, p.P, p.h, p.r, is_call), p, K, is_call, "exact");
            }
            catch (const InvalidInput &)
            {
                ++unconverged;
            }
        }
        EXPECT_LE(unconverged, 1u); // of 120: 0.65 bp off at v0 0.07, kappa 0.09, xi 0.7 over 23 years
        for (std::size_t q = 0; q < 3; ++q)
        {
            std::cout << "[hhw] " << kRoutes[q].name << ": " << kept[q] << " sets priced, " << refused[q] << " refused\n";
            EXPECT_GT(kept[q], 5 * refused[q]);
            EXPECT_GT(refused[q], 0u);
        }
    }

    TEST(HestonHullWhiteRefusal, TheGuardLeavesASoundPriceAsItWas)
    {
        // Where the transform decays, the price is cos_prices' own to the bit.
        const Point points[] = {
            {{0.0485, 3.31, 0.0374, 1.0, -0.65}, {0.03, 0.01, 0.278, 0.0}, 1.0, 101.0, 0.96},
            {{0.045, 1.8, 0.05, 0.6, -0.65}, {0.05, 0.015, 0.3, -0.2}, 0.25, 101.0, 0.99},
            {{0.045, 1.8, 0.05, 0.6, -0.65}, {0.05, 0.015, 0.3, -0.2}, 10.0, 130.0, 0.7},
            {{0.06, 1.2, 0.06, 0.5, -0.3}, {1.2, 0.05, 0.8, 0.0}, 10.0, 150.0, 0.66},
            issue_829(5.0, 0.48, 0.4, 0.3),
        };
        for (const Point &p : points)
        {
            std::vector<double> K;
            for (const double m : {-3.0, -1.0, 0.0, 1.0, 3.0})
                K.push_back(p.F * std::exp(m * deviation(p)));
            for (const Route &route : kRoutes)
                for (const bool is_call : {true, false})
                {
                    const auto prices = route.prices(p.F, K, p.T, p.P, p.h, p.r, is_call, {});
                    const auto unguarded = cos_prices(route.phi(p), p.F, K, p.P, is_call);
                    for (std::size_t j = 0; j < K.size(); ++j)
                        EXPECT_EQ(prices[j], unguarded[j]) << route.name << " T = " << p.T << " K = " << K[j];
                }
        }
    }

    // ---- Calibration ----

    namespace
    {
        constexpr double kSpot = 100.0, kRate = 0.03, kDividend = 0.012;

        /// The exact route's own surface: five strikes to one deviation at
        /// each maturity.
        std::vector<HestonCalibrationQuote> exact_surface(const HestonParams &h, const HullWhiteRatesForEquity &r,
                                                          const std::vector<double> &maturities)
        {
            std::vector<HestonCalibrationQuote> quotes;
            for (const double T : maturities)
            {
                const Point p{h, r, T, kSpot * std::exp((kRate - kDividend) * T), std::exp(-kRate * T)};
                std::vector<double> K;
                for (const double m : {-1.0, -0.5, 0.0, 0.5, 1.0})
                    K.push_back(p.F * std::exp(m * deviation(p)));
                const auto calls = hhw_exact_cos_prices(p.F, K, T, p.P, h, r, true);
                for (std::size_t j = 0; j < K.size(); ++j)
                    quotes.push_back({K[j], T, black76_implied_vol(calls[j], p.F, K[j], T, p.P), 1.0});
            }
            return quotes;
        }

        std::size_t refused_starts(const HestonSurfaceObjective &objective)
        {
            std::size_t n = 0;
            for (const auto &start : objective.initial_guess_candidates())
                n += std::isinf(objective.residuals(start).front());
            return n;
        }
    } // namespace

    TEST(HestonHullWhiteRefusal, ACalibrationCrossesTheRegionWithoutAPrice)
    {
        // Two ordinary surfaces of the exact route, some of whose eight starts
        // have no H1-HW price. Every calibration but H2's searches on H1-HW:
        // before the guard NaN residuals passed for a minimum, and the first
        // start came back "converged". So did H1 on the first surface, at
        // 87 bp with 15 quotes of 25 without a vol, and the linear stand-in
        // and the exact route, the default, on the second.
        using Approximation = HestonHullWhiteApproximation;
        struct Surface
        {
            HestonParams truth;
            double rho_vr;
            std::vector<double> maturities;
            std::vector<std::pair<Approximation, double>> misfit_bp; ///< the approximation's own, bounded
        };
        const Surface surfaces[] = {
            {{0.04, 1.5, 0.05, 0.3, -0.7},
             0.0,
             {0.25, 0.5, 1.0, 2.0, 5.0},
             {{Approximation::H1, 2.0}, {Approximation::H1Linear, 0.3}, {Approximation::H2, 0.6}, {Approximation::Exact, 0.01}}},
            {{0.04, 1.5, 0.05, 0.6, -0.7}, -0.3, {0.25, 1.0, 2.0}, {{Approximation::H1Linear, 2.0}, {Approximation::Exact, 0.01}}},
        };
        for (const Surface &s : surfaces)
        {
            HullWhiteRatesForEquity rates{1.0, 0.025, -0.4, s.rho_vr};
            const auto quotes = exact_surface(s.truth, rates, s.maturities);
            HullWhiteRatesForEquity scout = rates;
            scout.approximation = Approximation::H1;
            scout.rho_variance = 0.0;
            const HestonSurfaceObjective search(quotes, kSpot, kRate, kDividend, {}, scout);
            EXPECT_GT(refused_starts(search), 0u);
            EXPECT_LT(refused_starts(search), search.initial_guess_candidates().size());
            for (const auto &[approximation, misfit_bp] : s.misfit_bp)
            {
                rates.approximation = approximation;
                const HestonCalibration fit = calibrate_heston_hull_white(quotes, kSpot, kRate, kDividend, rates);
                std::cout << "[hhw] xi " << s.truth.xi << " approximation " << static_cast<int>(approximation) << ": iv_rmse "
                          << 1e4 * fit.iv_rmse << " bp, " << fit.n_unpriced << " unpriced, kappa " << fit.params.kappa << " xi "
                          << fit.params.xi << "\n";
                EXPECT_TRUE(fit.report.converged);
                EXPECT_FALSE(fit.report.met_no_value);
                EXPECT_EQ(fit.n_unpriced, 0u);
                EXPECT_LT(1e4 * fit.iv_rmse, misfit_bp);
            }
        }
    }

    TEST(HestonHullWhiteRefusal, AFitHeldAtTheEdgeIsNotConverged)
    {
        // Exact prices of v0 0.0262, kappa 2.66, theta 0.0427, xi 1.95,
        // rho -0.66, where H1-linear prices every quote and misses by 4.4 bp.
        // Its fit is stopped by a refusal at 316 bp, and said "converged".
        const HullWhiteRatesForEquity rates{0.06795728549031782, 0.01881782621025398, -0.47134843302497997, -0.12407200855254308,
                                            HestonHullWhiteApproximation::H1Linear};
        const std::vector<std::pair<double, std::vector<std::pair<double, double>>>> surface = {
            {0.25, {{88.1313728619, 0.228808175642}, {92.0755201748, 0.193651515493}, {96.1961800906, 0.154198806013}, {100.501252086, 0.111122318142}, {104.998989163, 0.0983431321280}, {109.698013670, 0.117536437672}}},
            {0.5, {{83.1619199966, 0.234714531486}, {88.7286730486, 0.198096395144}, {94.6680574628, 0.157362133431}, {101.005016708, 0.113052719821}, {107.766163938, 0.0989285163087}, {114.979893756, 0.118353856900}}},
            {1.0, {{76.4711320388, 0.241936967326}, {84.1834996388, 0.205276910869}, {92.6736851213, 0.164705792215}, {102.020134003, 0.120772721629}, {112.309203290, 0.102214842115}, {123.635959381, 0.118721930338}}},
            {2.0, {{68.2393628986, 0.246691963254}, {78.5501891955, 0.211783521874}, {90.4189599749, 0.173387948243}, {104.081077419, 0.132304575244}, {119.807512492, 0.108456918946}, {137.910179310, 0.117997752625}}},
            {5.0, {{55.8338850942, 0.245735460047}, {70.1038250765, 0.215937294017}, {88.0208547564, 0.183876876603}, {110.517091808, 0.151224913222}, {138.762883130, 0.126719829489}, {174.227691118, 0.120580166825}}},
        };
        std::vector<HestonCalibrationQuote> quotes;
        for (const auto &[T, slice] : surface)
            for (const auto &[K, iv] : slice)
                quotes.push_back({K, T, iv, 1.0});
        const HestonSurfaceObjective objective(quotes, 100.0, 0.03, 0.01, {}, rates);
        for (const double e : objective.implied_vol_errors({0.026232056434942298, 2.6621159969164605, 0.04267546367591421, 1.9534675571227917, -0.6597857430156383}))
            EXPECT_LT(std::fabs(e), 0.01);
        const HestonCalibration fit = calibrate_heston_hull_white(quotes, 100.0, 0.03, 0.01, rates);
        std::cout << "[hhw] held at the edge: iv_rmse " << 1e4 * fit.iv_rmse << " bp, converged " << fit.report.converged << "\n";
        EXPECT_TRUE(!fit.report.converged || 1e4 * fit.iv_rmse < 10.0);
    }

    TEST(HestonHullWhiteRefusal, AnAbsurdExactPriceIsNoValue)
    {
        // Issue 840's two points: the calls were NaN at T = 2, 1e133 at
        // T = 0.5, and these maturities unpriced. They have prices now.
        // The calibration still takes puts outside their bounds for no price
        // (WP 34 "§ #840"): here a series on a range of one deviation, which
        // cuts the law's tails, gives the put on 120 too little at T = 0.5,
        // and three puts inside their bounds at T = 2.
        struct Priced
        {
            HestonParams h;
            HullWhiteRatesForEquity rates;
            double T;
        };
        const Priced points[] = {
            {{0.04, 1.5, 0.05, 0.6, -0.7}, {1.0, 0.025, -0.4, 0.0}, 2.0},
            {{0.04, 0.5, 0.02, 0.9, -0.4}, {0.27, 0.02, -0.5, 0.0}, 0.5},
        };
        const std::vector<double> strikes{80.0, 100.0, 120.0};
        HestonCOSSettings cut;
        cut.truncation_L = 1.0;
        for (const Priced &p : points)
        {
            std::vector<HestonCalibrationQuote> quotes;
            for (const double K : strikes)
                quotes.push_back({K, p.T, 0.2, 1.0});
            const double F = kSpot * std::exp(p.T * (kRate - kDividend)), P = std::exp(-p.T * kRate);
            for (const HestonCOSSettings &cos : {HestonCOSSettings{}, cut})
            {
                const auto puts = hhw_exact_unfloored_puts(F, strikes, p.T, P, p.h, p.rates, cos);
                const bool absurd = first_put_outside_its_bounds(puts, F, strikes, p.T, P) < strikes.size();
                std::cout << "[hhw] exact puts at T = " << p.T << ", range " << cos.truncation_L << ": " << puts[0] << " " << puts[1] << " " << puts[2] << "\n";
                EXPECT_EQ(absurd, cos.truncation_L == 1.0 && p.T == 0.5);
                for (const double put : puts) // the PDE and the series have converged: only the bounds say so
                    EXPECT_TRUE(std::isfinite(put));
                if (absurd)
                    EXPECT_THROW(hhw_exact_cos_prices(F, strikes, p.T, P, p.h, p.rates, true, cos), InvalidInput);
                else
                    EXPECT_NO_THROW(hhw_exact_cos_prices(F, strikes, p.T, P, p.h, p.rates, true, cos));
                const HestonSurfaceObjective objective(quotes, kSpot, kRate, kDividend, cos, p.rates);
                for (const double e : objective.implied_vol_errors(p.h))
                    EXPECT_EQ(std::isnan(e), absurd);
                for (const double r : objective.residuals(HestonSurfaceObjective::pack(p.h)))
                    EXPECT_EQ(std::isinf(r), absurd);
            }
        }
        // A maturity without a price leaves the others theirs: the same narrow
        // range, at T = 0.5 and T = 2 for one set of parameters.
        std::vector<HestonCalibrationQuote> quotes;
        for (const double T : {0.5, 2.0})
            for (const double K : strikes)
                quotes.push_back({K, T, 0.2, 1.0});
        const std::vector<double> errors =
            HestonSurfaceObjective(quotes, kSpot, kRate, kDividend, cut, points[1].rates).implied_vol_errors(points[1].h);
        for (std::size_t i = 0; i < quotes.size(); ++i)
            EXPECT_EQ(std::isfinite(errors[i]), quotes[i].ttm == 2.0) << quotes[i].ttm << " " << quotes[i].strike;
        // The test itself, on puts at F = 100, T = 1, DF = 1: 1 bp of vol at
        // the money is 0.004 on a strike of 100.
        const std::vector<double> K{90.0, 110.0};
        const double nan = std::numeric_limits<double>::quiet_NaN();
        EXPECT_EQ(first_put_outside_its_bounds({3.0, 13.0}, 100.0, K, 1.0, 1.0), 2u);
        EXPECT_EQ(first_put_outside_its_bounds({-0.003, 9.997}, 100.0, K, 1.0, 1.0), 2u);
        EXPECT_EQ(first_put_outside_its_bounds({-0.005, 13.0}, 100.0, K, 1.0, 1.0), 0u);
        EXPECT_EQ(first_put_outside_its_bounds({3.0, 9.9}, 100.0, K, 1.0, 1.0), 1u);
        EXPECT_EQ(first_put_outside_its_bounds({3.0, 110.1}, 100.0, K, 1.0, 1.0), 1u);
        EXPECT_EQ(first_put_outside_its_bounds({3.0, nan}, 100.0, K, 1.0, 1.0), 1u);
    }

    TEST(HestonHullWhiteRefusal, ASteepEquitySmileIsFitted)
    {
        // An SVI smile (a 0.005, b 0.16, rho -0.75, sigma 0.08) at
        // rho_{S,r} = -0.4, on the site's default route. The exact route was
        // absurd next to its fits (issue 840): the first start came back
        // "converged" at 385 bp.
        std::vector<HestonCalibrationQuote> quotes;
        for (const double T : {0.1, 0.25, 0.5, 1.0, 2.0})
        {
            const auto variance = [T](double k)
            {
                const double x = k * std::sqrt(0.5 / T);
                return 0.005 + 0.16 * (-0.75 * x + std::sqrt(x * x + 0.0064));
            };
            for (const double z : {-2.0, -1.0, 0.0, 1.0})
            {
                const double k = z * std::sqrt(variance(0.0) * T);
                quotes.push_back({kSpot * std::exp(0.03 * T + k), T, std::sqrt(variance(k)), 1.0});
            }
        }
        const HestonCalibration fit = calibrate_heston_hull_white(quotes, kSpot, 0.03, 0.0, {0.03, 0.01, -0.4, 0.0});
        std::cout << "[hhw] steep smile: iv_rmse " << 1e4 * fit.iv_rmse << " bp, " << fit.n_unpriced << " unpriced, converged "
                  << fit.report.converged << ", " << fit.report.wall_time_seconds << " s\n";
        // 40.5 bp measured, on every quote.
        EXPECT_LT(1e4 * fit.iv_rmse, 60.0);
        EXPECT_TRUE(fit.report.converged);
        EXPECT_EQ(fit.n_unpriced, 0u);
    }

    TEST(HestonHullWhiteRefusal, AQuietSurfaceIsFitted)
    {
        // 7 % of vol against 1 % a year of rate vol at rho_{S,r} = -0.8, on
        // the site's default route: no start has an H1-HW price, and the exact
        // route had none next to the first (issue 840). It came back as the
        // fit, 117 bp from the surface: v0 = theta, kappa 1, xi 0.3.
        std::vector<HestonCalibrationQuote> quotes;
        for (const double T : {0.1, 0.25, 0.5, 1.0, 2.0})
            for (const double z : {-1.0, 0.0, 1.0})
                quotes.push_back({kSpot * std::exp(0.03 * T + z * 0.07 * std::sqrt(T)), T, 0.07 * std::sqrt(1.0 - 0.25 * z + 0.06 * z * z), 1.0});
        const HullWhiteRatesForEquity rates{0.03, 0.01, -0.8, 0.0};
        HullWhiteRatesForEquity scout = rates;
        scout.approximation = HestonHullWhiteApproximation::H1;
        EXPECT_EQ(refused_starts(HestonSurfaceObjective(quotes, kSpot, 0.03, 0.0, {}, scout)), 8u);
        const HestonCalibration fit = calibrate_heston_hull_white(quotes, kSpot, 0.03, 0.0, rates);
        std::cout << "[hhw] quiet surface: iv_rmse " << 1e4 * fit.iv_rmse << " bp, kappa " << fit.params.kappa << ", xi " << fit.params.xi << "\n";
        EXPECT_TRUE(fit.report.converged);
        EXPECT_EQ(fit.n_unpriced, 0u);
        EXPECT_LT(1e4 * fit.iv_rmse, 20.0);
    }

    TEST(HestonHullWhiteRefusal, AStartingGuessIsNotAFit)
    {
        // 11.4 % of vol against 5.1 % a year of rate vol at rho_{S,r} = -0.93:
        // no start has an H1-HW price. The exact route's PDE did not
        // converge at the first one before issue 852; it does now, and the
        // surface is fitted. A series on a range of half a deviation has no
        // price inside its bounds there: nothing can move the start, which is
        // refused, not returned as a fit.
        const double v = 0.11404240477713315, T = 0.5344946698281009;
        const HullWhiteRatesForEquity rates{0.022016181925477801, 0.051102524285593656, -0.9285823519229951, 0.16548158993016926};
        std::vector<HestonCalibrationQuote> quotes;
        for (const double z : {-1.0, 0.0, 1.0})
            quotes.push_back({kSpot * std::exp(0.03 * T + z * v * std::sqrt(T)), T, v * std::sqrt(1.0 - 0.25 * z + 0.06 * z * z), 1.0});
        HullWhiteRatesForEquity scout = rates;
        scout.approximation = HestonHullWhiteApproximation::H1;
        EXPECT_EQ(refused_starts(HestonSurfaceObjective(quotes, kSpot, 0.03, 0.0, {}, scout)), 8u);
        try
        {
            HestonCOSSettings cut;
            cut.truncation_L = 0.5;
            const HestonCalibration fit = calibrate_heston_hull_white(quotes, kSpot, 0.03, 0.0, rates, heston_lm_settings(), cut);
            FAIL() << "a fit: kappa " << fit.params.kappa << " xi " << fit.params.xi << " rmse " << fit.iv_rmse;
        }
        catch (const InvalidInput &e)
        {
            EXPECT_NE(std::string(e.what()).find("never left its starting guess (kappa = 1, xi = 0.3)"), std::string::npos) << e.what();
        }
        // Three quotes, five parameters: an exact fit.
        const HestonCalibration fit = calibrate_heston_hull_white(quotes, kSpot, 0.03, 0.0, rates);
        std::cout << "[hhw] exact from refused starts: iv_rmse " << 1e4 * fit.iv_rmse << " bp, kappa " << fit.params.kappa << "\n";
        EXPECT_TRUE(fit.report.converged);
        EXPECT_EQ(fit.n_unpriced, 0u);
        EXPECT_LT(1e4 * fit.iv_rmse, 0.1);
    }

    TEST(HestonHullWhiteRefusal, AStartThatIsTheAnswerIsKept)
    {
        // A surface the exact route prices at the first start's parameters,
        // 15 % of vol, rho_{S,r} = -0.8. With no price at the last maturity
        // (issue 840) the fit, 0.2 bp away, was refused as a starting guess
        // that nothing had been fitted to.
        const double b = 0.0225;
        const HestonParams h{b, 1.0, b, 0.3, -0.599};
        const HullWhiteRatesForEquity rates{0.03, 0.01, -0.8, 0.0};
        std::vector<HestonCalibrationQuote> quotes;
        for (const double T : {0.1, 0.25, 0.5, 1.0, 2.0})
        {
            const double F = kSpot * std::exp(0.03 * T), P = std::exp(-0.03 * T);
            std::vector<double> K;
            for (const double z : {-2.0, -1.0, -0.5, 0.0, 0.5, 1.0})
                K.push_back(F * std::exp(z * std::sqrt(b * T)));
            const auto calls = hhw_exact_cos_prices(F, K, T, P, h, rates, true);
            for (std::size_t j = 0; j < K.size(); ++j)
                quotes.push_back({K[j], T, black76_implied_vol(calls[j], F, K[j], T, P), 1.0});
        }
        const HestonCalibration fit = calibrate_heston_hull_white(quotes, kSpot, 0.03, 0.0, rates);
        std::cout << "[hhw] at a start: iv_rmse " << 1e4 * fit.iv_rmse << " bp, kappa " << fit.params.kappa << ", xi " << fit.params.xi
                  << ", " << fit.report.wall_time_seconds << " s\n";
        EXPECT_TRUE(fit.report.converged);
        EXPECT_EQ(fit.n_unpriced, 0u);
        EXPECT_LT(1e4 * fit.iv_rmse, 0.1); // the quotes are the model's own; 0.1 bp is #769's target
    }

    TEST(HestonHullWhiteRefusal, ACalibrationWithoutAnyPriceSaysWhy)
    {
        // 10 % of vol against 4.5 % a year of rate vol at rho_{S,r} = -0.6:
        // ln F has a negative variance at v = 0, and none of the eight starts
        // has an H1-HW price.
        HullWhiteRatesForEquity rates{0.03, 0.045, -0.6, 0.0, HestonHullWhiteApproximation::H1};
        std::vector<HestonCalibrationQuote> quotes;
        for (const double K : {92.0, 102.0, 113.0})
            quotes.push_back({K, 1.0, 0.1, 1.0});
        const HestonSurfaceObjective objective(quotes, kSpot, kRate, kDividend, {}, rates);
        EXPECT_EQ(refused_starts(objective), 8u);
        const auto start = HestonSurfaceObjective::unpack(objective.initial_guess_candidates().front());
        EXPECT_THROW(objective.implied_vol_errors(start), HestonHullWhiteApproximationRefused);
        EXPECT_THROW(calibrate_heston_hull_white(quotes, kSpot, kRate, kDividend, rates), HestonHullWhiteApproximationRefused);
        // The default route searches on H1-HW too, and prices the model itself:
        // it fits from the first start.
        rates.approximation = HestonHullWhiteApproximation::Exact;
        const HestonCalibration fit = calibrate_heston_hull_white(quotes, kSpot, kRate, kDividend, rates);
        std::cout << "[hhw] exact from refused starts: iv_rmse " << 1e4 * fit.iv_rmse << " bp\n";
        EXPECT_EQ(fit.n_unpriced, 0u);
        EXPECT_LT(1e4 * fit.iv_rmse, 1.0);
    }

    TEST(HestonHullWhiteRefusal, ASeriesCutByItsCapIsRefused)
    {
        // The three sets of issue 851: |phi| decays too slowly for 8192 terms,
        // and the price came back up to 34 bp of vol off, inside its bounds.
        // Under Heston, the linear stand-in and the exact route.
        const HullWhiteRatesForEquity rates{0.05, 0.001, -0.3, 0.0};
        const std::pair<HestonParams, double> sets[] = {
            {{0.000541, 0.078, 0.594, 3.89, -0.5}, 29.3},
            {{0.000376, 0.123, 0.0079, 3.99, -0.5}, 21.8},
            {{0.372, 0.072, 0.533, 3.08, -0.5}, 23.7}};
        const std::vector<double> K{0.3, 0.6, 1.0, 1.5};
        HestonCOSSettings more;
        more.max_terms = 262144;
        for (const auto &[h, T] : sets)
        {
            const auto phi = [&h = h, T = T](double u)
            { return heston_log_return_characteristic_function(u, T, h); };
            const auto capped = cos_prices(phi, 1.0, K, 1.0, false);
            const auto good = heston_cos_prices(1.0, K, T, 1.0, h, false, more);
            double off = 0.0;
            for (std::size_t j = 0; j < K.size(); ++j)
                off = std::max(off, std::abs(capped[j] - good[j]) / (K[j] * one_bp_at_the_money(T)));
            std::cout << "[cos] xi " << h.xi << ", T " << T << ": 8192 terms " << off << " bp off\n";
            EXPECT_GT(off, 1.0);
            EXPECT_THROW(heston_cos_prices(1.0, K, T, 1.0, h, false), COSSeriesNotConverged);
            EXPECT_THROW(h1linear_hw_cos_prices(1.0, K, T, 1.0, h, rates, false), HestonHullWhiteApproximationRefused);
            for (const double put : hhw_exact_unfloored_puts(1.0, K, T, 1.0, h, rates))
                EXPECT_TRUE(std::isnan(put));

            // A calibration goes on to 65,536 terms. That is not enough for the
            // second set, which has no value there; its short maturity keeps
            // its own.
            const std::vector<HestonCalibrationQuote> quotes{{1.0, 0.1, 0.2, 1.0}, {1.0, T, 0.2, 1.0}};
            const HestonSurfaceObjective objective(quotes, 1.0, 0.0, 0.0);
            const auto errors = objective.implied_vol_errors(h);
            EXPECT_TRUE(std::isfinite(errors[0]));
            const bool unfinished = T == 21.8;
            EXPECT_EQ(std::isnan(errors[1]), unfinished);
            for (const double r : objective.residuals(HestonSurfaceObjective::pack(h)))
                EXPECT_EQ(std::isinf(r), unfinished);
        }
    }

    TEST(HestonHullWhiteRefusal, WhatTheCapLeavesOutIsNeverUnderestimated)
    {
        // Issue 851, on random sets of the calibration's box and beyond: a
        // price that 8192 terms do not reach is refused, one that is given is
        // within 1 bp of the same series on 65536 terms. The estimate is
        // above the error wherever that is over 0.01 bp.
        std::mt19937_64 gen(851);
        const auto uniform = [&gen](double a, double b)
        { return a + (b - a) * static_cast<double>(gen() >> 11) * 0x1p-53; };
        const auto log_uniform = [&uniform](double a, double b)
        { return std::exp(uniform(std::log(a), std::log(b))); };
        std::size_t capped = 0, refused = 0;
        double closest = 0.0;
        for (std::size_t s = 0; s < 800; ++s)
        {
            const HestonParams h{log_uniform(1e-4, 2.0), log_uniform(0.05, 15.0), log_uniform(1e-4, 2.0), log_uniform(0.05, 4.0), uniform(-0.99, 0.99)};
            const double T = log_uniform(0.02, 30.0);
            const auto phi_of = [&](double u)
            { return heston_log_return_characteristic_function(u, T, h); };
            COSGrid grid = cos_grid(phi_of);
            if (grid.n_terms < 8192)
                continue;
            ++capped;
            std::vector<std::complex<double>> phi;
            const auto up_to = [&](std::size_t n)
            {
                for (std::size_t k = phi.size(); k < n; ++k)
                    phi.push_back(phi_of(grid.omega(k)));
                grid.n_terms = n;
            };
            const std::vector<double> K{0.25, 0.5, 0.8, 1.0, 1.25, 2.0, 4.0};
            up_to(8192);
            const double estimate = cos_truncation_error(grid, phi) / one_bp_at_the_money(T);
            const auto given = cos_unfloored_puts(grid, phi, 1.0, K, 1.0);
            up_to(65536);
            const auto reference = cos_unfloored_puts(grid, phi, 1.0, K, 1.0);
            double off = 0.0;
            for (std::size_t j = 0; j < K.size(); ++j)
                off = std::max(off, std::abs(given[j] - reference[j]) / (K[j] * one_bp_at_the_money(T)));
            if (off > 0.01)
            {
                EXPECT_LT(off, estimate) << "xi " << h.xi << " T " << T;
                closest = std::max(closest, off / estimate);
            }
            const bool throws = [&]
            {
                try
                {
                    heston_cos_prices(1.0, K, T, 1.0, h, false);
                    return false;
                }
                catch (const COSSeriesNotConverged &)
                {
                    return true;
                }
            }();
            refused += throws;
            EXPECT_EQ(throws, estimate > 1.0);
        }
        std::cout << "[cos] " << capped << " sets at the cap, " << refused << " refused, error up to " << closest << " of its estimate\n";
        EXPECT_GT(refused, 5u);
        EXPECT_LT(refused, capped / 2);
    }
} // namespace quantModeling
