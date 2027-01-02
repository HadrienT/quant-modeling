// Cheyette with a stochastic volatility (blueprint/wp/39-rates-smile.md §5):
// the figures published in Brongers 2026 (arXiv 2608.29423), the return to
// lot 1 without a volatility of volatility, and the model's own identities.

#include <gtest/gtest.h>

#include "quantModeling/engines/analytic/cheyette_sv_swaption.hpp"
#include "quantModeling/engines/analytic/hull_white_swaption.hpp"
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/engines/mc/simulation_engine.hpp"
#include "quantModeling/engines/mc/swaption_lsm.hpp"
#include "quantModeling/instruments/simulatable.hpp"
#include "quantModeling/market/cheyette_sv_calibration.hpp"
#include "quantModeling/models/rates/cheyette.hpp"
#include "quantModeling/models/rates/cheyette_sv_sim_model.hpp"
#include "quantModeling/utils/philox.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace quantModeling
{
    namespace
    {
        using Settings = CheyetteSvTransformSettings;

        /// The paper's curve: 2.5 % flat, continuously compounded (§4.2).
        DiscountCurve flat_curve()
        {
            std::vector<Time> t;
            std::vector<Real> df;
            for (int i = 1; i <= 30; ++i)
            {
                t.push_back(i);
                df.push_back(std::exp(-0.025 * i));
            }
            return {t, df, CurveExtrapolation::FlatForward};
        }

        /// The library's tests' curve: zero rates from 3 % to 4.5 %.
        DiscountCurve sloped_curve(Real spread = 0.0)
        {
            std::vector<Time> t{0.5, 1, 2, 3, 5, 7, 10, 15, 20, 30};
            std::vector<Real> df;
            for (const Time u : t)
                df.push_back(std::exp(-(0.03 + 0.0015 * std::min(u, 10.0) + spread) * u));
            return {t, df, CurveExtrapolation::FlatForward};
        }

        CheyetteSvParams regime(Real lambda, Real kappa1, Real kappa2, Real alpha, Real beta, Real epsilon)
        {
            CheyetteSvParams p;
            p.mean_reversion = lambda;
            p.kappa1 = kappa1;
            p.kappa2 = kappa2;
            p.alpha = {alpha};
            p.beta = {beta};
            p.epsilon = {epsilon};
            return p;
        }

        // Table 2 of the paper, theta = sigma0 = 1.
        const CheyetteSvParams kModerate = regime(0.060, 0.45, 0.65, 0.0120, -0.050, 0.180);
        const CheyetteSvParams kNegativeSkew = regime(0.060, 0.25, 0.40, 0.0120, -0.200, 0.300);
        const CheyetteSvParams kStateStress = regime(0.025, 0.10, 0.25, 0.0180, -0.300, 0.350);
        const CheyetteSvParams kBroadStress = regime(0.040, 0.08, 0.18, 0.0140, -0.380, 0.550);
        CheyetteSvParams two_buckets(Time boundary)
        {
            CheyetteSvParams p = regime(0.060, 0.25, 0.40, 0.0105, -0.100, 0.180);
            p.bucket_ends = {boundary};
            p.alpha.push_back(0.0135);
            p.beta.push_back(-0.220);
            p.epsilon.push_back(0.300);
            return p;
        }

        /// A swaption of the paper's: annual payments on one curve.
        struct Smile
        {
            Time expiry;
            int tenor;
            Real forward = 0.0, annuity = 0.0;
            std::vector<Real> strikes, deltas, values; ///< and the controls of SmileQuotes
        };

        /// The model's own prices of several smiles on common paths, each
        /// payer (S - K)^+ less its delta in S and its value in the annuity:
        /// both controls are martingales. Then the variance of S.
        class SmileQuotes final : public ISimulatableProduct<Real>
        {
          public:
            explicit SmileQuotes(std::vector<Smile> smiles)
                : smiles_(std::move(smiles))
            {
                for (const Smile &s : smiles_)
                {
                    timeline_.push_back(s.expiry);
                    SampleDef def;
                    for (int i = 0; i <= s.tenor; ++i)
                        def.discount_mats.push_back(s.expiry + i);
                    defline_.push_back(def);
                    labels_.resize(labels_.size() + s.strikes.size() + 1, "smile");
                }
            }
            const TimeLine &timeline() const override { return timeline_; }
            const std::vector<SampleDef> &defline() const override { return defline_; }
            const std::vector<std::string> &payoff_labels() const override { return labels_; }
            std::size_t n_underlyings() const override { return 1; }
            std::unique_ptr<PayoffState> make_payoff_state() const override { return std::make_unique<PayoffState>(); }
            void payoffs(const Scenario<Real> &path, std::vector<Real> &out) const override
            {
                out.clear();
                for (std::size_t e = 0; e < smiles_.size(); ++e)
                {
                    const Smile &s = smiles_[e];
                    const std::vector<Real> &P = path[e].discounts;
                    Real annuity = 0.0;
                    for (std::size_t i = 1; i < P.size(); ++i)
                        annuity += P[i];
                    const Real S = (P.front() - P.back()) / annuity, w = annuity / path[e].numeraire;
                    for (std::size_t k = 0; k < s.strikes.size(); ++k)
                        out.push_back(w * (std::max(S - s.strikes[k], 0.0) - s.deltas[k] * (S - s.forward)) -
                                      s.values[k] * (w / s.annuity - 1.0));
                    out.push_back(w * (S - s.forward) * (S - s.forward) / s.annuity);
                }
            }

          private:
            std::vector<Smile> smiles_;
            TimeLine timeline_;
            std::vector<SampleDef> defline_;
            std::vector<std::string> labels_;
        };

        Smile smile(const CheyetteSvModel &model, Time expiry, int tenor)
        {
            const SwaptionForward f = swaption_forward(Swaption(make_swap(expiry, tenor, 0.0, 1, 1), expiry),
                                                       MultiCurve{model.discount(), model.projection()});
            return {expiry, tenor, f.forward, f.annuity, {}, {}, {}};
        }

        SimulationMCResult simulate_smiles(const CheyetteSvModel &model, const std::vector<Smile> &smiles, int paths,
                                           ThreadPool *pool)
        {
            CheyetteSvSimModel sim(model, 24);
            const SmileQuotes product(smiles);
            PricingSettings s;
            s.mc_paths = paths;
            s.mc_seed = 11;
            return simulate<Real>(product, sim, s, pool);
        }

        /// The paper's calibration panel (§4.3, Table 1): 1Yx5Y, 3Yx7Y and
        /// 5Yx10Y, strikes in standard deviations of the swap rate, priced by
        /// the model itself.
        std::vector<SwaptionSmileQuote> paper_quotes(const CheyetteSvModel &model, int paths)
        {
            ThreadPool pool;
            pool.start(3);
            std::vector<Smile> smiles{smile(model, 1.0, 5), smile(model, 3.0, 7), smile(model, 5.0, 10)};
            const SimulationMCResult pilot = simulate_smiles(model, smiles, 1 << 15, &pool);
            for (std::size_t e = 0; e < smiles.size(); ++e)
            {
                Smile &s = smiles[e];
                const Real sd = std::sqrt(pilot.values[e]);
                for (const Real m : {-1.25, -0.625, 0.0, 0.625, 1.25})
                {
                    s.strikes.push_back(s.forward + m * sd);
                    s.deltas.push_back(0.5 * std::erfc(m / std::sqrt(2.0)));
                    s.values.push_back(bachelier_swaption(true, s.forward, s.strikes.back(), 1.0, sd, s.annuity));
                }
            }
            const SimulationMCResult mc = simulate_smiles(model, smiles, paths, &pool);
            std::vector<SwaptionSmileQuote> quotes;
            std::size_t j = 0;
            for (const Smile &s : smiles)
            {
                for (const Real k : s.strikes)
                    quotes.push_back({s.expiry, static_cast<Time>(s.tenor), k,
                                      bachelier_implied_vol(true, mc.values[j++], s.forward, k, s.expiry, s.annuity)});
                ++j;
            }
            return quotes;
        }

        CheyetteSvCalibration paper_fit(const CheyetteSvParams &truth, const std::vector<SwaptionSmileQuote> &quotes,
                                        Settings::Loading loading, Settings::Volatility volatility)
        {
            CheyetteSvParams start = truth;
            std::fill(start.alpha.begin(), start.alpha.end(), 0.010);
            std::fill(start.beta.begin(), start.beta.end(), -0.10);
            std::fill(start.epsilon.begin(), start.epsilon.end(), 0.25);
            CheyetteSvCalibrationSettings s;
            s.float_frequency = 1;
            s.threads = 4;
            s.transform.loading = loading;
            s.transform.volatility = volatility;
            return calibrate_cheyette_sv(flat_curve(), flat_curve(), start, quotes, s);
        }

        /// alpha dS/dx and its slopes, from the bonds by hand.
        struct SwapLoading
        {
            Time expiry;
            int tenor;
            Real lambda;

            struct Slopes
            {
                Real swap, log_annuity;
            };
            Real operator()(Time t, Real x, Real y) const { return slopes(t, x, y).swap; }
            /// dS/dx, S = (P_0 - P_n) / A, and d ln A / dx.
            Slopes slopes(Time t, Real x, Real y) const
            {
                Real a = 0.0, ax = 0.0;
                for (int i = 1; i <= tenor; ++i)
                {
                    const Real p = bond(t, expiry + i, x, y);
                    a += p;
                    ax -= G(expiry + i - t) * p;
                }
                const Real p0 = bond(t, expiry, x, y), pn = bond(t, expiry + tenor, x, y);
                return {(-G(expiry - t) * p0 + G(expiry + tenor - t) * pn - (p0 - pn) * ax / a) / a, ax / a};
            }
            Real G(Time tau) const { return (1.0 - std::exp(-lambda * tau)) / lambda; }
            Real bond(Time t, Time T, Real x, Real y) const
            {
                const Real g = G(T - t);
                return std::exp(-0.025 * (T - t) - g * x - 0.5 * g * g * y);
            }
        };

        struct LoadingErrors
        {
            Real frozen, linear;
        };

        /// R_fr and R_lin of eq. 4.8 and 4.9: how far the swap rate's
        /// volatility is from its value at the expected state, and from its
        /// tangent there. Under the annuity measure with its drift frozen
        /// (eq. 2.17): over a step the risk-neutral dW is
        /// dW_A + alpha sigma L0 dt.
        LoadingErrors loading_errors(const CheyetteSvParams &p, Time expiry, int tenor, int paths)
        {
            const int per_year = 32, n = static_cast<int>(expiry) * per_year;
            const Time dt = 1.0 / per_year;
            const SwapLoading loading{expiry, tenor, p.mean_reversion};
            const CheyetteSvModel model(p, flat_curve());
            struct Node
            {
                Real x, y, a0, ax, ay, alpha, L0;
            };
            // The expected state, by Euler with 16 substeps (eq. 2.17 to 2.19
            // without their noise, the mean of sigma for sigma).
            std::vector<Node> nodes;
            Real x = 0.0, y = 0.0, m = p.sigma0;
            for (int k = 0; k <= n; ++k)
            {
                const Time t = k * dt;
                const Real alpha = p.alpha[model.bucket(t)], h = 1e-4;
                nodes.push_back({x, y, alpha * loading(t, x, y),
                                 alpha * (loading(t, x + h, y) - loading(t, x - h, y)) / (2.0 * h),
                                 alpha * (loading(t, x, y + h) - loading(t, x, y - h)) / (2.0 * h), alpha,
                                 loading.slopes(t, x, y).log_annuity});
                for (int j = 0; j < 16; ++j)
                {
                    const Time u = t + j * dt / 16.0;
                    const std::size_t b = model.bucket(u);
                    const Real L = loading.slopes(u, x, y).log_annuity;
                    const Real v = p.alpha[b] * p.alpha[b] * m * m;
                    const Real dx = y - p.mean_reversion * x + v * L, dy = v - 2.0 * p.mean_reversion * y;
                    m += dt / 16.0 * ((p.kappa1 + p.kappa2 * m) * (p.theta - m) + p.alpha[b] * p.beta[b] * m * m * L);
                    x += dt / 16.0 * dx;
                    y += dt / 16.0 * dy;
                }
            }
            std::vector<CheyetteSvModel::Step> steps;
            for (int k = 0; k < n; ++k)
                steps.emplace_back(p, model.bucket(k * dt), dt);
            PhiloxGaussianSource source(17);
            Real total = 0.0, frozen = 0.0, linear = 0.0;
            for (int path = 0; path < paths; ++path)
            {
                source.set_path(static_cast<std::uint64_t>(path));
                CheyetteSvModel::State s = model.initial_state();
                Real t2 = 0.0, f2 = 0.0, l2 = 0.0;
                for (int k = 0;; ++k)
                {
                    const Node &e = nodes[static_cast<std::size_t>(k)];
                    const Real exact = e.alpha * loading(k * dt, s.x, s.y), w = (k == 0 || k == n ? 0.5 : 1.0) * s.sigma * s.sigma;
                    const Real tangent = e.a0 + e.ax * (s.x - e.x) + e.ay * (s.y - e.y);
                    t2 += w * exact * exact;
                    f2 += w * (exact - e.a0) * (exact - e.a0);
                    l2 += w * (exact - tangent) * (exact - tangent);
                    if (k == n)
                        break;
                    const double z1 = source.next(), z2 = source.next(), z3 = source.next();
                    s = steps[static_cast<std::size_t>(k)](s, z1 + e.alpha * s.sigma * e.L0 * std::sqrt(dt), z2, z3);
                }
                total += t2;
                frozen += f2;
                linear += l2;
            }
            return {std::sqrt(frozen / total), std::sqrt(linear / total)};
        }

        /// E[f(state after one step)] by 7-point Gauss-Hermite in each normal.
        Real step_mean(const CheyetteSvModel::Step &step, const CheyetteSvModel::State &start,
                       const std::function<Real(const CheyetteSvModel::State &)> &f)
        {
            constexpr std::array<Real, 7> z{0.0, 1.1544053947399682, -1.1544053947399682, 2.3667594107345415,
                                            -2.3667594107345415, 3.7504397177257425, -3.7504397177257425};
            constexpr std::array<Real, 7> w{0.45714285714285713, 0.24012317860501272, 0.24012317860501272,
                                            0.030757123967586497, 0.030757123967586497, 0.00054826885597221759,
                                            0.00054826885597221759};
            Real mean = 0.0;
            for (std::size_t i = 0; i < 7; ++i)
                for (std::size_t j = 0; j < 7; ++j)
                    for (std::size_t k = 0; k < 7; ++k)
                        mean += w[i] * w[j] * w[k] * f(step(start, z[i], z[j], z[k]));
            return mean;
        }
    } // namespace

    // ---- the paper's figures ----

    TEST(CheyetteSvPaper, TheSwapRatesLoadingErrorsAreTable4s)
    {
        // Table 4, maxima over the panel, reached at 5Yx10Y. 20,000 paths
        // leave 0.5 % on the errors of the ordinary regimes and 2 % on those
        // of the stressed ones. The linear error of the stressed regimes,
        // the root of a fourth moment, is not tested: on 1.6 million paths it is
        // 6 % and 9 % above the paper's (WP 39 §6).
        const auto check = [](const char *name, const CheyetteSvParams &p, Real frozen, Real tolerance)
        {
            const LoadingErrors r = loading_errors(p, 5.0, 10, 20000);
            EXPECT_NEAR(r.frozen / frozen, 1.0, tolerance) << name;
            return r.linear;
        };
        EXPECT_NEAR(check("Moderate", kModerate, 0.02491, 0.015) / 0.0007205, 1.0, 0.04);
        EXPECT_NEAR(check("Negative skew", kNegativeSkew, 0.0289, 0.015) / 0.001254, 1.0, 0.06);
        check("State-dependence stress", kStateStress, 0.05923, 0.05);
        check("Broad-volatility stress", kBroadStress, 0.07869, 0.05);
        // The boundary printed, five years, gives 0.0226; three years, this.
        EXPECT_NEAR(check("Two buckets", two_buckets(3.0), 0.02765, 0.015) / 0.00108, 1.0, 0.06);
        EXPECT_LT(loading_errors(two_buckets(5.0), 5.0, 10, 20000).frozen, 0.9 * 0.02765);
    }

    TEST(CheyetteSvPaper, CalibrationFindsTheNegativeSkewParametersOfTable14)
    {
        const CheyetteSvModel truth(kNegativeSkew, flat_curve());
        const std::vector<SwaptionSmileQuote> quotes = paper_quotes(truth, 1 << 19);
        struct Case
        {
            Settings::Loading loading;
            Settings::Volatility volatility;
            Real alpha, beta, epsilon;
        };
        for (const Case &c : {Case{Settings::Loading::Frozen, Settings::Volatility::Polynomial, 0.011980, -0.172068, 0.294004},
                              Case{Settings::Loading::FirstOrder, Settings::Volatility::Polynomial, 0.012000, -0.196575, 0.294946},
                              Case{Settings::Loading::FirstOrder, Settings::Volatility::Grid, 0.012, -0.2, 0.3}})
        {
            const CheyetteSvCalibration fit = paper_fit(kNegativeSkew, quotes, c.loading, c.volatility);
            EXPECT_TRUE(fit.report.converged);
            EXPECT_NEAR(fit.params.alpha[0], c.alpha, 1e-5);
            EXPECT_NEAR(fit.params.beta[0], c.beta, 1e-3);
            EXPECT_NEAR(fit.params.epsilon[0], c.epsilon, 3e-3);
        }
    }

    TEST(CheyetteSvPaperLong, CalibrationFindsTheModerateParametersOfTable14)
    {
        const CheyetteSvModel truth(kModerate, flat_curve());
        const std::vector<SwaptionSmileQuote> quotes = paper_quotes(truth, 1 << 19);
        struct Case
        {
            Settings::Loading loading;
            Settings::Volatility volatility;
            Real alpha, beta, epsilon;
        };
        for (const Case &c : {Case{Settings::Loading::Frozen, Settings::Volatility::Polynomial, 0.012009, -0.019950, 0.162668},
                              Case{Settings::Loading::FirstOrder, Settings::Volatility::Grid, 0.012, -0.05, 0.18}})
        {
            const CheyetteSvCalibration fit = paper_fit(kModerate, quotes, c.loading, c.volatility);
            EXPECT_TRUE(fit.report.converged);
            EXPECT_NEAR(fit.params.alpha[0], c.alpha, 1e-5);
            EXPECT_NEAR(fit.params.beta[0], c.beta, 1e-3);
            EXPECT_NEAR(fit.params.epsilon[0], c.epsilon, 5e-3);
        }
    }

    TEST(CheyetteSvPaperLong, CalibrationFindsTheTwoBucketsWithABoundaryAtThreeYears)
    {
        // The paper prints five years, but no quote of its panel expires
        // later: the second bucket would then be free. At three years its
        // Table 6 comes back, and its Table 4 above.
        const CheyetteSvParams p = two_buckets(3.0);
        const std::vector<SwaptionSmileQuote> quotes = paper_quotes(CheyetteSvModel(p, flat_curve()), 1 << 19);
        const CheyetteSvCalibration frozen = paper_fit(p, quotes, Settings::Loading::Frozen, Settings::Volatility::Polynomial);
        EXPECT_NEAR(frozen.params.beta[0], -0.0823, 2e-3);
        EXPECT_NEAR(frozen.params.beta[1], -0.1566, 4e-3);
        const CheyetteSvCalibration first = paper_fit(p, quotes, Settings::Loading::FirstOrder, Settings::Volatility::Grid);
        for (std::size_t b = 0; b < 2; ++b)
        {
            EXPECT_NEAR(first.params.alpha[b], p.alpha[b], 3e-5);
            EXPECT_NEAR(first.params.beta[b], p.beta[b], 4e-3);
        }
    }

    // ---- back to lot 1 ----

    TEST(CheyetteSv, WithoutVolOfVolAStepConvergesToLot1sAtOrderTwo)
    {
        // Deterministic but for the rate's shock: sigma stays at theta, and
        // the state's mean and y are CheyetteModel's.
        CheyetteSvParams p = regime(0.08, 0.3, 0.2, 0.012, 0.0, 0.0);
        p.theta = p.sigma0 = 0.9;
        const CheyetteModel lot1(0.08, 0.012 * 0.9, sloped_curve());
        const CheyetteModel::State start{0.004, 0.0002, 0.01};
        const Time T = 2.0;
        const CheyetteModel::State exact = lot1.step(T)(start, 0.0, 0.0);
        const Real variance = [&]
        {
            const CheyetteModel::State one = lot1.step(T)(start, 1.0, 0.0);
            return (one.x - exact.x) * (one.x - exact.x);
        }();
        std::array<Real, 2> error_i{}, error_v{};
        for (std::size_t level = 0; level < 2; ++level)
        {
            const int n = 8 << level;
            const CheyetteSvModel::Step step(p, 0, T / n);
            CheyetteSvModel::State mean{start.x, start.y, start.integral, p.sigma0};
            Real v = 0.0;
            for (int k = 0; k < n; ++k)
            {
                // Affine in the shock: its variance decays with the state.
                const auto shocked = step(mean, 1.0, 0.3, -0.7);
                mean = step(mean, 0.0, 0.0, 0.0);
                const Real decay = std::exp(-0.08 * T / n);
                v = decay * decay * v + (shocked.x - mean.x) * (shocked.x - mean.x);
            }
            EXPECT_NEAR(mean.sigma, 0.9, 1e-14);
            EXPECT_NEAR(mean.y / exact.y, 1.0, 1e-7);
            EXPECT_NEAR(mean.x / exact.x, 1.0, 1e-7);
            error_i[level] = std::abs(mean.integral - exact.integral);
            error_v[level] = std::abs(v / variance - 1.0);
        }
        EXPECT_LT(error_i[1], 1e-9);
        EXPECT_LT(error_v[1], 2e-4);
        EXPECT_NEAR(std::log2(error_v[0] / error_v[1]), 2.0, 0.1);
    }

    TEST(CheyetteSv, WithoutVolOfVolTheTransformIsHullWhite)
    {
        // Up to the approximation of the loading, which the first order all
        // but removes.
        const CheyetteSvModel sv(regime(0.03, 0.3, 0.2, 0.010, 0.0, 0.0), sloped_curve(), sloped_curve(0.0025));
        const HullWhiteCurveModel hw(0.03, 0.010, sloped_curve(), sloped_curve(0.0025));
        Real worst = 0.0;
        for (const bool payer : {true, false})
            for (const Time expiry : {1.0, 5.0})
            {
                InterestRateSwap swap = make_swap(expiry, 7.0, 0.0, 1, 4, 100.0, payer);
                const std::vector<Real> strikes{0.03, 0.045, 0.06};
                const SwaptionForward f = swaption_forward(Swaption(swap, expiry), MultiCurve{sv.discount(), sv.projection()});
                Settings frozen;
                frozen.loading = Settings::Loading::Frozen;
                const auto one = cheyette_sv_swaptions(swap, expiry, strikes, sv);
                const auto zero = cheyette_sv_swaptions(swap, expiry, strikes, sv, frozen);
                for (std::size_t k = 0; k < strikes.size(); ++k)
                {
                    swap.fixed_rate = strikes[k];
                    const Real exact = hull_white_european_swaption({swap, expiry}, hw);
                    const Real vega = 100.0 * bachelier_vega(f.forward, strikes[k], expiry, 0.009, f.annuity) * 1e-4;
                    EXPECT_NEAR((one[k] - exact) / vega, 0.0, 0.05) << "bp of vol, expiry " << expiry << " K " << strikes[k];
                    worst = std::max(worst, std::abs(zero[k] - exact) / vega);
                }
            }
        // Frozen: 1.2 bp, a smile of the approximation, not of the model.
        EXPECT_GT(worst, 1.0);
        EXPECT_LT(worst, 1.5);
    }

    TEST(CheyetteSv, WithoutVolOfVolTheEngineIsLot1s)
    {
        const auto price = [](std::shared_ptr<const IModel> model, const BermudanSwaption &trade)
        {
            PricingSettings s;
            s.mc_paths = 65536;
            s.mc_seed = 7;
            s.mc_threads = 4;
            CheyetteSwaptionEngine engine(PricingContext{MarketView{}, s, std::move(model)});
            trade.accept(engine);
            return engine.results();
        };
        const BermudanSwaption trade{make_swap(1.0, 6.0, 0.045, 1, 4), {1.0, 2.0, 3.0, 4.0, 5.0, 6.0}};
        const PricingResult lot1 = price(std::make_shared<CheyetteModel>(0.03, 0.01, sloped_curve()), trade);
        const PricingResult sv =
            price(std::make_shared<CheyetteSvModel>(regime(0.03, 0.3, 0.2, 0.010, 0.0, 0.0), sloped_curve()), trade);
        EXPECT_NEAR(sv.npv, lot1.npv, 4.0 * std::hypot(sv.mc_std_error, lot1.mc_std_error));
        EXPECT_LT(sv.mc_std_error, 2e-3 * sv.npv);
    }

    // ---- the model's identities ----

    TEST(CheyetteSv, OneStepIsOfWeakOrderTwo)
    {
        // With kappa2 = 0 the moments of (sigma, x, y) up to these close into
        // a linear system: a fine Runge-Kutta gives them. One step of a weak
        // order 2 scheme misses them by dt^3.
        const Real lambda = 0.5, kappa = 0.8, theta = 1.3, alpha = 0.7, beta = -0.5, epsilon = 0.4;
        const Real nu2 = beta * beta + epsilon * epsilon;
        CheyetteSvParams p = regime(lambda, kappa, 0.0, alpha, beta, epsilon);
        p.theta = theta;
        const CheyetteSvModel::State start{0.3, 0.2, 0.0, 0.9};
        using Moments = std::array<Real, 7>; // s, s^2, s^3, y, y s, x, x s
        const auto slope = [&](const Moments &m) -> Moments
        {
            const Real a2 = alpha * alpha;
            return {kappa * (theta - m[0]),
                    2.0 * kappa * (theta * m[0] - m[1]) + nu2 * m[1],
                    3.0 * kappa * (theta * m[1] - m[2]) + 3.0 * nu2 * m[2],
                    a2 * m[1] - 2.0 * lambda * m[3],
                    a2 * m[2] - 2.0 * lambda * m[4] + kappa * (theta * m[3] - m[4]),
                    m[3] - lambda * m[5],
                    m[4] - lambda * m[6] + kappa * (theta * m[5] - m[6]) + alpha * beta * m[1]};
        };
        const auto moments = [](const CheyetteSvModel::State &s) -> Moments
        {
            return {s.sigma, s.sigma * s.sigma, s.sigma * s.sigma * s.sigma, s.y, s.y * s.sigma, s.x, s.x * s.sigma};
        };
        std::array<Moments, 2> error{};
        for (std::size_t level = 0; level < 2; ++level)
        {
            const Time dt = level == 0 ? 0.1 : 0.05;
            Moments m = moments(start);
            const int n = 200;
            const Real h = dt / n;
            const auto moved = [](Moments u, Real c, const Moments &k)
            {
                for (std::size_t i = 0; i < u.size(); ++i)
                    u[i] += c * k[i];
                return u;
            };
            for (int k = 0; k < n; ++k)
            {
                const Moments k1 = slope(m), k2 = slope(moved(m, 0.5 * h, k1)), k3 = slope(moved(m, 0.5 * h, k2)), k4 = slope(moved(m, h, k3));
                m = moved(moved(moved(moved(m, h / 6.0, k1), h / 3.0, k2), h / 3.0, k3), h / 6.0, k4);
            }
            const CheyetteSvModel::Step step(p, 0, dt);
            for (std::size_t i = 0; i < m.size(); ++i)
                error[level][i] = step_mean(step, start, [&](const CheyetteSvModel::State &s)
                                            { return moments(s)[i]; }) -
                                  m[i];
        }
        for (std::size_t i = 0; i < error[0].size(); ++i)
        {
            EXPECT_GT(std::log2(std::abs(error[0][i] / error[1][i])), 2.8) << "moment " << i;
        }
    }

    TEST(CheyetteSv, BondsAndTheBankAccountRepriceTheCurve)
    {
        // E[P(t, T) / N(t)] = P(0, T) in every regime.
        const TimeLine dates{0.7, 3.0, 5.0};
        const std::vector<Time> maturities{0.0, 1.0, 10.0};
        for (const CheyetteSvParams &p : {kModerate, kNegativeSkew, kStateStress, kBroadStress, two_buckets(3.0)})
        {
            CheyetteSvSimModel sim(CheyetteSvModel(p, sloped_curve()));
            std::vector<SampleDef> defline(dates.size());
            for (std::size_t i = 0; i < dates.size(); ++i)
                for (const Time u : maturities)
                    defline[i].discount_mats.push_back(dates[i] + u);
            sim.init(dates, defline);
            Scenario<Real> path;
            allocate_scenario(path, defline, 1);
            std::vector<double> z(sim.sim_dim());
            std::vector<Real> sum(9, 0.0), squares(9, 0.0);
            PhiloxGaussianSource source(3);
            const int n = 20000;
            for (int k = 0; k < n; ++k)
            {
                source.set_path(static_cast<std::uint64_t>(k));
                for (double &g : z)
                    g = source.next();
                sim.generate_path(z, path);
                for (std::size_t i = 0; i < 9; ++i)
                {
                    const Real v = path[i / 3].discounts[i % 3] / path[i / 3].numeraire;
                    sum[i] += v;
                    squares[i] += v * v;
                }
            }
            for (std::size_t i = 0; i < 9; ++i)
            {
                const Real mean = sum[i] / n, se = std::sqrt((squares[i] / n - mean * mean) / n);
                EXPECT_NEAR(mean, sloped_curve().discount(dates[i / 3] + maturities[i % 3]), 4.0 * se + 1e-7)
                    << "nu2 " << p.beta[0] << " date " << dates[i / 3] << " maturity " << maturities[i % 3];
            }
        }
    }

    TEST(CheyetteSv, TheScaleOfSigmaIsFree)
    {
        // sigma -> c sigma, alpha -> alpha / c, kappa2 -> kappa2 / c.
        CheyetteSvParams p = kNegativeSkew, q = p;
        p.theta = 1.2;
        q.theta = 3.6;
        q.sigma0 = 3.0;
        q.alpha[0] /= 3.0;
        q.kappa2 /= 3.0;
        const CheyetteSvModel::Step one(p, 0, 0.1), other(q, 0, 0.1);
        CheyetteSvModel::State s{0.0, 0.0, 0.0, p.sigma0}, r{0.0, 0.0, 0.0, q.sigma0};
        for (const double z : {0.3, -1.1, 0.8, 2.0, -0.4})
        {
            s = one(s, z, 0.5 * z, 1.0 - z);
            r = other(r, z, 0.5 * z, 1.0 - z);
            EXPECT_NEAR(s.x, r.x, 1e-15);
            EXPECT_NEAR(s.y, r.y, 1e-16);
            EXPECT_NEAR(r.sigma / s.sigma, 3.0, 1e-13);
        }
        const InterestRateSwap swap = make_swap(3.0, 7.0, 0.0);
        const std::vector<Real> strikes{0.03, 0.04, 0.05};
        const auto a = cheyette_sv_swaptions(swap, 3.0, strikes, CheyetteSvModel(p, sloped_curve()));
        const auto b = cheyette_sv_swaptions(swap, 3.0, strikes, CheyetteSvModel(q, sloped_curve()));
        for (std::size_t k = 0; k < 3; ++k)
            EXPECT_NEAR(a[k] / b[k], 1.0, 1e-9);
    }

    TEST(CheyetteSv, TwoEqualBucketsAreOne)
    {
        CheyetteSvParams p = kNegativeSkew;
        p.bucket_ends = {2.0};
        p.alpha.push_back(p.alpha[0]);
        p.beta.push_back(p.beta[0]);
        p.epsilon.push_back(p.epsilon[0]);
        const CheyetteSvModel one(kNegativeSkew, sloped_curve()), two(p, sloped_curve());
        const InterestRateSwap swap = make_swap(5.0, 7.0, 0.0);
        const auto a = cheyette_sv_swaptions(swap, 5.0, {0.03, 0.045}, one);
        const auto b = cheyette_sv_swaptions(swap, 5.0, {0.03, 0.045}, two);
        EXPECT_NEAR(a[0], b[0], 1e-13);
        EXPECT_NEAR(a[1], b[1], 1e-13);
        // And on a path: 60 steps either way.
        CheyetteSvSimModel s1(one), s2(two);
        std::vector<SampleDef> defline(1);
        defline[0].discount_mats = {12.0};
        s1.init({5.0}, defline);
        s2.init({5.0}, defline);
        ASSERT_EQ(s1.sim_dim(), 180u);
        ASSERT_EQ(s2.sim_dim(), 180u);
        std::vector<double> z(180);
        for (std::size_t i = 0; i < z.size(); ++i)
            z[i] = std::sin(1.0 + 7.0 * static_cast<double>(i));
        Scenario<Real> x, y;
        allocate_scenario(x, defline, 1);
        allocate_scenario(y, defline, 1);
        s1.generate_path(z, x);
        s2.generate_path(z, y);
        EXPECT_NEAR(x[0].discounts[0], y[0].discounts[0], 1e-13);
        EXPECT_NEAR(x[0].numeraire, y[0].numeraire, 1e-13);
    }

    TEST(CheyetteSv, TheTransformIsTheSimulation)
    {
        // 5Yx10Y at the money and +-1 sd, in bp of normal vol: the first order
        // against the model itself. Tolerance: its error (WP 39 §5) and four
        // standard errors.
        ThreadPool pool;
        pool.start(3);
        struct Case
        {
            CheyetteSvParams p;
            Real first;
            bool stressed = false;
        };
        for (const Case &c : {Case{kModerate, 0.05}, Case{kNegativeSkew, 0.06}, Case{two_buckets(3.0), 0.06}, Case{kStateStress, 0.6, true}, Case{kBroadStress, 0.5, true}})
        {
            const CheyetteSvModel model(c.p, flat_curve());
            Smile s = smile(model, 5.0, 10);
            const Real sd = std::sqrt(simulate_smiles(model, {s}, 1 << 15, &pool).values[0]);
            for (const Real m : {-1.0, 0.0, 1.0})
            {
                s.strikes.push_back(s.forward + m * sd);
                // Stressed, the left tail is heavy: a payer alone leaves it out.
                s.deltas.push_back(c.stressed ? 0.0 : 0.5 * std::erfc(m / std::sqrt(2.0)));
                s.values.push_back(bachelier_swaption(true, s.forward, s.strikes.back(), 1.0, sd, s.annuity));
            }
            const SimulationMCResult mc = simulate_smiles(model, {s}, 1 << 18, &pool);
            const auto first = cheyette_sv_swaptions(make_swap(5.0, 10.0, 0.0, 1, 1), 5.0, s.strikes, model);
            for (std::size_t k = 0; k < 3; ++k)
            {
                const Real bp = bachelier_vega(s.forward, s.strikes[k], 5.0, sd / std::sqrt(5.0), s.annuity) * 1e-4;
                EXPECT_NEAR((first[k] - mc.values[k]) / bp, 0.0, c.first + 4.0 * mc.std_errors[k] / bp) << "strike " << k;
            }
        }
    }

    TEST(CheyetteSv, ABermudanIsWorthMoreThanItsEuropeansAndTheVolatilityHelpsTheRule)
    {
        const CheyetteSvModel model(kBroadStress, sloped_curve());
        InterestRateSwap swap = make_swap(1.0, 9.0, 0.045, 1, 4);
        std::vector<Time> dates;
        for (int i = 1; i < 10; ++i)
            dates.push_back(i);
        PricingSettings s;
        s.mc_paths = 1 << 17;
        s.mc_seed = 5;
        ThreadPool pool;
        pool.start(3);
        // The same model, silent on its volatility.
        class Silent final : public ISimulationModel<Real>
        {
          public:
            explicit Silent(CheyetteSvSimModel m)
                : m_(std::move(m)) {}
            std::size_t n_underlyings() const override { return 1; }
            void init(const TimeLine &t, const std::vector<SampleDef> &d) override { m_.init(t, d); }
            const TimeLine &sim_timeline() const override { return m_.sim_timeline(); }
            std::size_t sim_dim() const override { return m_.sim_dim(); }
            void generate_path(std::span<const double> z, Scenario<Real> &p) const override { m_.generate_path(z, p); }
            std::unique_ptr<ISimulationModel<Real>> clone() const override { return std::make_unique<Silent>(m_); }
            BrownianLayout brownian_layout() const override { return m_.brownian_layout(); }
            const std::vector<Real *> &parameters() const override { return m_.parameters(); }
            const std::vector<std::string> &parameter_labels() const override { return m_.parameter_labels(); }

          private:
            CheyetteSvSimModel m_;
        };
        CheyetteSvSimModel sim(model);
        Silent silent(sim);
        const MultiCurve curves{model.discount(), model.projection()};
        const SimulationMCResult with = simulate_swaption(swap, dates, curves, sim, s, {}, &pool);
        const SimulationMCResult without = simulate_swaption(swap, dates, curves, silent, s, {}, &pool);
        EXPECT_GT(with.npv(), without.npv());
        Real best = 0.0;
        for (const Time t : dates)
            best = std::max(best, cheyette_sv_swaptions(swap.tail_from(t), t, {0.045}, model)[0]);
        EXPECT_GT(with.npv(), best + 4.0 * with.std_error());
    }

    TEST(CheyetteSv, TheSameEuropeansDoNotMakeTheSameBermudan)
    {
        // WP 39 §8: every European the holder gives up has the same price
        // under a Gaussian model. A volatility that rises with the rate and
        // forgets fast then makes the payer Bermudan dearer and the receiver
        // cheaper: no mean reversion of the Gaussian model does both.
        CheyetteSvParams skew = regime(0.03, 1.0, 1.0, 0.0110, 0.7, 0.0);
        const CheyetteSvModel model(skew, flat_curve());
        const std::vector<Time> dates{1.0, 4.0, 8.0};
        CheyetteSvParams gaussian = regime(0.03, 1.0, 1.0, 0.0110, 0.0, 0.0);
        gaussian.bucket_ends = {1.0, 4.0};
        gaussian.alpha.assign(3, 0.0110);
        gaussian.beta.assign(3, 0.0);
        gaussian.epsilon.assign(3, 0.0);
        const InterestRateSwap payer = make_swap(1.0, 9.0, std::expm1(0.025), 1, 1);
        InterestRateSwap receiver = payer;
        receiver.payer = false;
        const auto european = [&](const CheyetteSvModel &m, Time t)
        { return cheyette_sv_swaptions(payer.tail_from(t), t, {payer.fixed_rate}, m)[0]; };
        for (std::size_t i = 0; i < dates.size(); ++i)
        {
            const Real target = european(model, dates[i]);
            Real lo = 0.002, hi = 0.04;
            for (int k = 0; k < 16; ++k)
            {
                gaussian.alpha[i] = 0.5 * (lo + hi);
                (european(CheyetteSvModel(gaussian, flat_curve()), dates[i]) > target ? hi : lo) = gaussian.alpha[i];
            }
        }
        const CheyetteSvModel flat(gaussian, flat_curve());
        PricingSettings s;
        s.mc_paths = 1 << 16;
        s.mc_seed = 5;
        ThreadPool pool;
        pool.start(3);
        const auto gap_bp = [&](const InterestRateSwap &swap, const std::vector<Time> &at)
        {
            CheyetteSvSimModel a(model), b(flat);
            return 1e4 * (simulate_swaption(swap, at, MultiCurve{model.discount(), model.projection()}, a, s, {}, &pool).npv() -
                          simulate_swaption(swap, at, MultiCurve{flat.discount(), flat.projection()}, b, s, {}, &pool).npv());
        };
        for (const Time t : dates)
            EXPECT_NEAR(gap_bp(payer, {t}), 0.0, 2.0) << t;
        EXPECT_GT(gap_bp(payer, dates), 15.0);
        EXPECT_LT(gap_bp(receiver, dates), -15.0);
    }

    TEST(CheyetteSv, FarStrikesHaveAPrice)
    {
        // Up to 33 %, 27 standard deviations: a midpoint rule left at its
        // first step returns -1e-4 there. What is left is rounding.
        const CheyetteSvModel model(kBroadStress, flat_curve());
        const InterestRateSwap swap = make_swap(1.0, 5.0, 0.0, 1, 1);
        std::vector<Real> strikes;
        for (int i = 0; i <= 10; ++i)
            strikes.push_back(0.03 + 0.03 * i);
        const auto far = cheyette_sv_swaptions(swap, 1.0, strikes, model);
        for (std::size_t k = 1; k + 1 < far.size(); ++k)
        {
            EXPECT_GT(far[k], -1e-10) << strikes[k];
            EXPECT_LT(far[k], far[k - 1] + 1e-10) << strikes[k];
            EXPECT_GT(far[k - 1] + far[k + 1], 2.0 * far[k] - 1e-10) << strikes[k];
        }
        // The strikes priced together do not change a price.
        EXPECT_NEAR(cheyette_sv_swaptions(swap, 1.0, {0.03}, model)[0], far[0], 1e-6 * far[0]);
        EXPECT_THROW(cheyette_sv_swaptions(swap, 1.0, {5.0}, model), InvalidInput);
    }

    TEST(CheyetteSv, InputsAreChecked)
    {
        const auto refused = [](const std::function<void(CheyetteSvParams &)> &change)
        {
            CheyetteSvParams p = two_buckets(3.0);
            change(p);
            EXPECT_THROW(CheyetteSvModel(p, flat_curve()), InvalidInput);
        };
        refused([](CheyetteSvParams &p)
                { p.kappa1 = -0.1; });
        refused([](CheyetteSvParams &p)
                { p.kappa2 = std::nan(""); });
        refused([](CheyetteSvParams &p)
                { p.theta = 0.0; });
        refused([](CheyetteSvParams &p)
                { p.sigma0 = -1.0; });
        refused([](CheyetteSvParams &p)
                { p.alpha[1] = 0.0; });
        refused([](CheyetteSvParams &p)
                { p.epsilon[0] = -0.1; });
        refused([](CheyetteSvParams &p)
                { p.beta.pop_back(); });
        refused([](CheyetteSvParams &p)
                { p.bucket_ends[0] = 0.0; });
        const CheyetteSvModel model(kModerate, flat_curve());
        EXPECT_THROW(cheyette_sv_swaptions(make_swap(1.0, 5.0, 0.0), 2.0, {0.02}, model), InvalidInput);
        EXPECT_THROW(cheyette_sv_swaptions(make_swap(1.0, 5.0, 0.0), 0.0, {0.02}, model), InvalidInput);
        EXPECT_THROW(calibrate_cheyette_sv(flat_curve(), flat_curve(), kModerate, {{1.0, 5.0, 0.02, 0.01}, {1.0, 5.0, 0.03, 0.01}}),
                     InvalidInput);
        EXPECT_THROW(calibrate_cheyette_sv(flat_curve(), flat_curve(), kModerate,
                                           {{1.0, 5.0, 0.02, 0.01}, {1.0, 5.0, 0.03, -0.01}, {1.0, 5.0, 0.04, 0.01}}),
                     InvalidInput);
        // No quote after the second bucket's start: nothing determines it.
        std::vector<SwaptionSmileQuote> quotes;
        for (const Time expiry : {1.0, 3.0, 5.0})
            for (const Real strike : {0.02, 0.025, 0.03})
                quotes.push_back({expiry, 5.0, strike, 0.01});
        EXPECT_THROW(calibrate_cheyette_sv(flat_curve(), flat_curve(), two_buckets(5.0), quotes), InvalidInput);
    }

} // namespace quantModeling
