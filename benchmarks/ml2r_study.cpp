// Issue #374, lead 5: Multilevel Richardson-Romberg (ML2R; Lemaire & Pages,
// arxiv-1401.1177v4, eq. 3, 12-14 and 43) against multilevel Monte Carlo on the
// levels of benchmarks/mlmc_conditional.cpp: same skewed 5 x 3 local vol, same
// scripts, the library's own LevelSampler / QmcLevel, M = 2.
//
//   ML2R(R) = mean(P_0) + sum_{l=1}^{R-1} W_l mean(P_l - P_{l-1}),
//   W_l = sum_{k >= l} w_k,  sum_k w_k 2^{-alpha k m} = 1{m = 0}, m = 0..R-1
//
// (the paper's levels j = 1..R are l = j - 1 here). MLMC is W = 1.
//
// The bias is not estimated by Monte Carlo. Under local vol one step of either
// scheme is an explicit function of one gaussian, so E[P_l] is a chain of
// one-dimensional integrals: a backward recursion on a grid in ln S (6-point
// Lagrange interpolation, trapezoid in z, Gauss-Legendre up to the barrier on
// a step into a close, the last step in closed form). That gives every level's
// mean to about 1e-8, and the bias of any weighting of the levels with it.
//
//   weights                               the weights against eq. 14, and the
//                                         terms they must cancel
//   bias  <product> <scheme> <Lmax> [jump]
//                                         E[P_l], their limit, the residual
//                                         bias of MLMC and ML2R by depth;
//                                         `jump`: a surface whose sigma_loc
//                                         jumps in T, as a market grid's does
//   mc    <product> <scheme> <Lmax> <paths> <runs> <estimator> [runs2] [seed]
//                                         V_l and E[Y_l] of the levels, each
//                                         method's cheapest depth at 0.2, 0.05
//                                         and 0.01 % of the price, then `runs`
//                                         actual runs at 0.2 % and `runs2` at
//                                         0.05 % (the empirical RMS error)
//   qmc   <product> <scheme> <Lmax> <log2 points> <runs> <estimator> [runs2]
//                                         the same on randomised Sobol levels
//                                         (32 replicates a level)
//
// product: vanilla | digital | ko; scheme: euler | before (Milstein except the
// steps that reach a product date), monthly steps on level 0, or 252 a year
// (the Pricing page's) with euler252 | before252; estimator: hard | cond (lastStepCall,
// lastStepDigital, knockOutAbove, the coarse path conditioned on the fine one).
// The cost unit is the library's: a level-l sample costs its fine and its
// coarse steps. One thread. Results and reading: WP 26, "§ #374 lead 5".

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "quantModeling/core/date.hpp"
#include "quantModeling/engines/mc/mlmc.hpp"
#include "quantModeling/engines/mc/mlqmc.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/local_vol_sim_model.hpp"
#include "quantModeling/models/equity/path_steps.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

namespace qm = quantModeling;

namespace
{
    double cpu_seconds()
    {
        timespec t{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return static_cast<double>(t.tv_sec) + 1e-9 * static_cast<double>(t.tv_nsec);
    }

    double ncdf(double x)
    {
        return 0.5 * std::erfc(-x / std::numbers::sqrt2);
    }

    // ---------------------------------------------------------------- weights

    /// w of eq. 14 (geometric refiners n_i = M^{i-1}), i = 1..R.
    std::vector<double> small_weights(int R, double alpha, double M = 2.0)
    {
        std::vector<double> w(static_cast<std::size_t>(R));
        for (int i = 1; i <= R; ++i)
        {
            double den = 1.0;
            for (int j = 1; j <= i - 1; ++j)
                den *= 1.0 - std::pow(M, -j * alpha);
            for (int j = 1; j <= R - i; ++j)
                den *= 1.0 - std::pow(M, -j * alpha);
            const double sign = (R - i) % 2 == 0 ? 1.0 : -1.0;
            w[static_cast<std::size_t>(i - 1)] = sign * std::pow(M, -0.5 * alpha * (R - i) * (R - i + 1)) / den;
        }
        return w;
    }
    /// W_j = w_j + ... + w_R (the paper, below eq. 3).
    std::vector<double> level_weights(int R, double alpha, double M = 2.0)
    {
        std::vector<double> W = small_weights(R, alpha, M);
        for (std::size_t j = W.size() - 1; j-- > 0;)
            W[j] += W[j + 1];
        return W;
    }

    enum class Method
    {
        Mlmc,
        Ml2r,
        LastRichardson ///< MLMC, the finest correction counted twice: c_1 h alone removed
    };
    constexpr std::array<Method, 3> kMethods{Method::Mlmc, Method::Ml2r, Method::LastRichardson};
    const char *name_of(Method m)
    {
        return m == Method::Mlmc ? "MLMC" : m == Method::Ml2r ? "ML2R"
                                                              : "MLMC+RR";
    }
    std::vector<double> weights_of(Method m, int R)
    {
        if (m == Method::Ml2r)
            return level_weights(R, 1.0);
        std::vector<double> W(static_cast<std::size_t>(R), 1.0);
        if (m == Method::LastRichardson && R > 1)
            W.back() = 2.0;
        return W;
    }

    int run_weights()
    {
        double worst_cramer = 0.0, worst_moment = 0.0, worst_residual = 0.0, worst_sum = 0.0;
        for (const double alpha : {0.5, 1.0})
            for (const double M : {2.0, 3.0, 4.0})
                for (int R = 2; R <= 8; ++R)
                {
                    const std::vector<double> w = small_weights(R, alpha, M), W = level_weights(R, alpha, M);
                    std::vector<double> n;
                    for (int i = 0; i < R; ++i)
                        n.push_back(std::pow(M, i));
                    double scale = 0.0;
                    for (const double x : w)
                        scale = std::max(scale, std::fabs(x));
                    // eq. 12, the general refiners' form (Cramer)
                    for (std::size_t i = 0; i < n.size(); ++i)
                    {
                        double den = 1.0;
                        for (std::size_t j = 0; j < n.size(); ++j)
                            if (j < i)
                                den *= std::pow(n[i], alpha) - std::pow(n[j], alpha);
                            else if (j > i)
                                den *= std::pow(n[j], alpha) - std::pow(n[i], alpha);
                        const double sign = (n.size() - 1 - i) % 2 == 0 ? 1.0 : -1.0;
                        const double c = sign * std::pow(n[i], alpha * (R - 1)) / den;
                        worst_cramer = std::max(worst_cramer, std::fabs(c - w[i]) / scale);
                    }
                    // the Vandermonde system (eq. 11) on the telescoped form:
                    // sum_l W_l (n_l^{-am} - n_{l-1}^{-am}) is 1 for m = 0 and
                    // 0 for m = 1..R-1; eq. 13 gives m = R
                    worst_sum = std::max(worst_sum, std::fabs(W[0] - 1.0));
                    double nfact = 1.0;
                    for (const double x : n)
                        nfact *= x;
                    for (int m = 1; m <= R; ++m)
                    {
                        double s = W[0];
                        for (std::size_t l = 1; l < n.size(); ++l)
                            s += W[l] * (std::pow(n[l], -alpha * m) - std::pow(n[l - 1], -alpha * m));
                        if (m < R)
                            worst_moment = std::max(worst_moment, std::fabs(s));
                        else
                        {
                            const double expect = (R % 2 == 1 ? 1.0 : -1.0) * std::pow(nfact, -alpha);
                            worst_residual = std::max(worst_residual, std::fabs(s - expect));
                        }
                    }
                }
        std::printf("Weights, R = 2..8, M = 2, 3, 4, alpha = 0.5, 1: largest error\n"
                    "  eq. 14 against eq. 12 (relative to max |w|) %.1e\n  W_1 = 1: %.1e\n"
                    "  h^(alpha m) terms, m = 1..R-1, must be 0:   %.1e\n"
                    "  h^(alpha R) term against eq. 13:            %.1e\n",
                    worst_cramer, worst_sum, worst_moment, worst_residual);
        std::printf("\nW_l (level l = 0..R-1), M = 2\n");
        for (const double alpha : {1.0, 0.5})
            for (int R = 2; R <= 6; ++R)
            {
                std::printf("  alpha %.1f R %d:", alpha, R);
                for (const double x : level_weights(R, alpha))
                    std::printf(" %9.4f", x);
                std::printf("\n");
            }
        return worst_cramer < 1e-12 && worst_sum < 1e-12 && worst_moment < 1e-10 && worst_residual < 1e-10 ? 0 : 1;
    }

    // ------------------------------------------------------- products, market

    enum class Prod
    {
        Vanilla,
        Digital,
        Ko
    };
    constexpr double kStrike = 100.0, kBarrier = 130.0, kPay = 100.0;

    const char *script_of(Prod p, bool cond)
    {
        // benchmarks/mlmc_conditional.cpp's, word for word
        switch (p)
        {
            case Prod::Vanilla:
                return cond ? "2027-01-01\n    pays lastStepCall(100)\n" : "2027-01-01\n    pays max(spot() - 100, 0)\n";
            case Prod::Digital:
                return cond ? "2027-01-01\n    pays 100 * lastStepDigital(100)\n"
                            : "2027-01-01\n    if spot() > 100 then pays 100 endIf\n";
            default:
                return cond ? "2026-01-01\n    k = 100\nschedule(2026-01-02, 2026-12-31, 1D, US, F)\n    knockOutAbove(130)\n"
                              "2027-01-01\n    knockOutAbove(130)\n    pays max(spot() - k, 0)\n"
                            : "2026-01-01\n    alive = 1\nschedule(2026-01-02, 2026-12-31, 1D, US, F)\n"
                              "    if spot() >= 130 then alive = 0 endIf\n2027-01-01\n"
                              "    if spot() >= 130 then alive = 0 endIf\n"
                              "    if alive = 1 then pays max(spot() - 100, 0) endIf\n";
        }
    }

    qm::scripting::ScriptModelSpec surface(bool jump, bool daily)
    {
        qm::scripting::ScriptModelSpec s;
        s.model = "local_vol";
        s.spot = 100.0;
        s.rate = 0.05;
        s.dividend = 0.02;
        s.K_grid = {50.0, 80.0, 100.0, 120.0, 200.0};
        s.max_dt = daily ? 1.0 / 252.0 : 1.0 / 12.0;
        if (!jump)
        {
            s.T_grid = {0.0, 0.5, 2.0};
            s.sigma_loc_flat = {0.80, 0.70, 0.60, 0.45, 0.40, 0.35, 0.25, 0.24, 0.22,
                                0.16, 0.15, 0.14, 0.10, 0.10, 0.10};
            return s;
        }
        // The same smile with sigma_loc falling by a third at T = 0.37 (two
        // columns 1e-9 apart, as build_local_vol_grid writes a maturity
        // slice's jump); synthetic, the size of SPY's in WP 26 26.5.
        s.T_grid = {0.0, 0.37, 0.37 * (1.0 + 1e-9), 2.0};
        const double base[5] = {0.70, 0.40, 0.24, 0.15, 0.10};
        for (const double b : base)
            for (const double f : {1.2, 1.2, 0.8, 0.9})
                s.sigma_loc_flat.push_back(b * f);
        return s;
    }

    std::unique_ptr<qm::ISimulationModel<qm::Real>> make_model(bool before, bool jump, bool daily)
    {
        auto model = qm::scripting::make_script_model<qm::Real>(surface(jump, daily));
        auto *lv = dynamic_cast<qm::LocalVolSimModel<qm::Real> *>(model.get());
        lv->set_milstein_before_dates(before);
        return model;
    }

    const qm::ValuationContext &context()
    {
        static const qm::ValuationContext ctx{qm::Date::from_iso("2025-12-31")};
        return ctx;
    }

    struct Problem
    {
        Prod prod;
        bool before, jump, daily; ///< daily: level 0 at 252 steps a year, the page's
        std::string label() const
        {
            return std::string(prod == Prod::Vanilla ? "vanilla call K=100"
                               : prod == Prod::Digital
                                   ? "digital K=100 (pays 100)"
                                   : "up-and-out call K=100 B=130, daily closes") +
                   (before ? ", Milstein before dates" : ", log-Euler") + (jump ? ", surface with a jump in T" : "") +
                   (daily ? ", level 0 at 252 steps a year" : "");
        }
        std::unique_ptr<qm::ScriptedProduct<qm::Real>> product(bool cond) const
        {
            return std::make_unique<qm::ScriptedProduct<qm::Real>>(script_of(prod, cond), context());
        }
        std::unique_ptr<qm::ISimulationModel<qm::Real>> model() const { return make_model(before, jump, daily); }
    };

    // --------------------------------------------- the levels' means, exactly

    /// E[P_l] (moment 1) or E[P_l^2] of the hard or of the conditioned
    /// estimator, by backward recursion. `fine` divides the spacing of the
    /// ln S grid and doubles the quadrature: the recursion's own check.
    class Recursion
    {
      public:
        Recursion(const Problem &pb, int level, int fine)
            : pb_(pb), spec_(surface(pb.jump, pb.daily)), slopes_()
        {
            g_ = qm::mc::GridView<double>{spec_.K_grid.data(), static_cast<int>(spec_.K_grid.size()), spec_.T_grid.data(),
                                          static_cast<int>(spec_.T_grid.size()), spec_.sigma_loc_flat.data()};
            slopes_ = g_.node_slopes();
            g_.slope = slopes_.data();
            // the library's own time grid at this level, and its dates
            const auto product = pb.product(false);
            const auto base = pb.model();
            const auto m = qm::mlmc_detail::at_refinement(*base, 1 << level, *product);
            times_ = m->brownian_layout().times;
            events_ = qm::event_index_of_step(times_, product->timeline());

            const double dt = times_.back() / static_cast<double>(times_.size());
            const double sd = 0.12 * std::sqrt(dt); // about the smallest vol where the value lives
            lo_ = std::log(4.0), hi_ = pb.prod == Prod::Ko ? std::log(kBarrier) + 12.0 * sd : std::log(900.0);
            n_ = static_cast<std::size_t>((hi_ - lo_) / (sd / 5.0)) * static_cast<std::size_t>(fine) + 8;
            dx_ = (hi_ - lo_) / static_cast<double>(n_ - 1);
            const int half = 17 * fine;
            for (int j = -half; j <= half; ++j)
            {
                const double z = 8.5 * j / half;
                z_.push_back(z), w_.push_back(8.5 / half * density(z));
            }
            gauss_legendre(24 + 12 * fine);
        }
        const std::vector<double> &times() const { return times_; }

        double operator()(int moment, bool cond) const
        {
            const double x0 = std::log(spec_.spot), lb = std::log(kBarrier);
            std::vector<double> u(n_), v(n_), sig(n_), curv(n_);
            const std::size_t K = times_.size();
            for (std::size_t k = K; k-- > 0;)
            {
                const double t = times_[k], dt = t - (k > 0 ? times_[k - 1] : 0.0), sdt = std::sqrt(dt);
                const bool date = events_[k] >= 0;
                // the first date of the knock-out only sets a variable
                const bool barrier = pb_.prod == Prod::Ko && date && events_[k] > 0;
                const bool milstein = pb_.before && !date;
                const std::size_t count = k == 0 ? 1 : n_;
                for (std::size_t i = 0; i < count; ++i)
                {
                    const double x = k == 0 ? x0 : lo_ + dx_ * static_cast<double>(i), S = std::exp(x);
                    double slope = 0.0;
                    const double s = qm::mc::local_vol_with_slope(g_, S, t, slope), sd = s * sdt;
                    const double mean = x + (spec_.rate - spec_.dividend - 0.5 * s * s) * dt;
                    if (k + 1 == K)
                    {
                        v[i] = last_step(mean, sd, moment, cond);
                        continue;
                    }
                    double a = 0.0;
                    if (barrier)
                    {
                        const double zb = std::min((lb - mean) / sd, 8.5);
                        if (zb > -8.5)
                        {
                            const double h = 0.5 * (zb + 8.5), c = 0.5 * (zb - 8.5);
                            for (std::size_t j = 0; j < gx_.size(); ++j)
                            {
                                const double z = c + h * gx_[j];
                                a += h * gw_[j] * density(z) * at(u, mean + sd * z);
                            }
                            // the weight p multiplies the path's payoff:
                            // E[(p Y)^2] = p^2 E[Y^2 | survival]
                            if (cond && moment == 2)
                                a *= ncdf((lb - mean) / sd);
                        }
                    }
                    else
                    {
                        const double c = milstein ? 0.5 * s * S * slope * dt : 0.0;
                        for (std::size_t j = 0; j < z_.size(); ++j)
                            a += w_[j] * at(u, mean + sd * z_[j] + c * (z_[j] * z_[j] - 1.0));
                    }
                    v[i] = a;
                }
                u.swap(v);
            }
            const double T = times_.back();
            return u[0] * std::exp(-spec_.rate * T * moment);
        }

      private:
        static double density(double z)
        {
            return std::exp(-0.5 * z * z) * std::numbers::inv_sqrtpi / std::numbers::sqrt2;
        }
        /// E[S'^n 1{a < ln S' < b}], ln S' gaussian.
        static double partial(double mean, double sd, int n, double a, double b)
        {
            const double nd = static_cast<double>(n), c = mean + nd * sd * sd;
            return std::exp(nd * mean + 0.5 * nd * nd * sd * sd) *
                   (b - c < 0.0 ? ncdf((b - c) / sd) - ncdf((a - c) / sd) : ncdf((c - a) / sd) - ncdf((c - b) / sd));
        }
        double last_step(double mean, double sd, int moment, bool cond) const
        {
            const double lk = std::log(kStrike), lb = std::log(kBarrier);
            const double top = pb_.prod == Prod::Ko ? lb : 1e3;
            if (pb_.prod == Prod::Digital)
            {
                const double p = ncdf((mean - lk) / sd);
                return moment == 1 ? kPay * p : kPay * kPay * (cond ? p * p : p);
            }
            const double m1 = partial(mean, sd, 1, lk, top) - kStrike * partial(mean, sd, 0, lk, top);
            if (moment == 1)
                return m1;
            if (cond && pb_.prod == Prod::Vanilla)
                return m1 * m1;
            const double m2 = partial(mean, sd, 2, lk, top) - 2.0 * kStrike * partial(mean, sd, 1, lk, top) +
                              kStrike * kStrike * partial(mean, sd, 0, lk, top);
            return cond ? m2 * ncdf((lb - mean) / sd) : m2;
        }
        double at(const std::vector<double> &u, double x) const
        {
            const double y = (x - lo_) / dx_;
            if (y <= 0.0)
                return u.front();
            if (y >= static_cast<double>(n_ - 1))
                return u.back();
            std::size_t i = static_cast<std::size_t>(y);
            i = std::clamp<std::size_t>(i, 2, n_ - 4);
            const double t = y - static_cast<double>(i), a = t + 2, b = t + 1, c = t, d = t - 1, e = t - 2, f = t - 3;
            const double *p = &u[i - 2];
            const double ab = a * b, cd = c * d, ef = e * f;
            return -p[0] * b * cd * ef / 120.0 + p[1] * a * cd * ef / 24.0 - p[2] * ab * d * ef / 12.0 +
                   p[3] * ab * c * ef / 12.0 - p[4] * ab * cd * f / 24.0 + p[5] * ab * cd * e / 120.0;
        }
        void gauss_legendre(int n)
        {
            for (int i = 0; i < n; ++i)
            {
                double z = std::cos(std::numbers::pi * (i + 0.75) / (n + 0.5)), d = 1.0;
                for (int it = 0; it < 50; ++it)
                {
                    double p0 = 1.0, p1 = z;
                    for (int k = 2; k <= n; ++k)
                    {
                        const double p2 = ((2.0 * k - 1.0) * z * p1 - (k - 1.0) * p0) / k;
                        p0 = p1, p1 = p2;
                    }
                    d = n * (z * p1 - p0) / (z * z - 1.0);
                    const double step = p1 / d;
                    z -= step;
                    if (std::fabs(step) < 1e-15)
                        break;
                }
                gx_.push_back(z), gw_.push_back(2.0 / ((1.0 - z * z) * d * d));
            }
        }

        Problem pb_;
        qm::scripting::ScriptModelSpec spec_;
        std::vector<double> slopes_, times_, z_, w_, gx_, gw_;
        std::vector<std::ptrdiff_t> events_;
        qm::mc::GridView<double> g_;
        double lo_ = 0.0, hi_ = 0.0, dx_ = 0.0;
        std::size_t n_ = 0;
    };

    struct Means
    {
        std::vector<double> e; ///< E[P_l]
        double limit = 0.0;    ///< E[P], extrapolated from the finest levels
        double limit_error = 0.0;
    };

    double combine(const std::vector<double> &e, const std::vector<double> &W, std::size_t start)
    {
        double v = e[start];
        for (std::size_t l = 1; l < W.size(); ++l)
            v += W[l] * (e[start + l] - e[start + l - 1]);
        return v;
    }

    Means level_means(const Problem &pb, int L)
    {
        Means m;
        for (int l = 0; l <= L; ++l)
            m.e.push_back(Recursion(pb, l, 1)(1, false));
        // c_1 h removed on the finest three levels, then the h^2 of what is left
        const std::size_t n = m.e.size();
        const double a = combine(m.e, level_weights(3, 1.0), n - 3), b = combine(m.e, level_weights(2, 1.0), n - 2);
        m.limit = a, m.limit_error = std::fabs(a - b);
        if (pb.jump && !pb.before)
        {
            // log-Euler has no expansion across a jump of sigma_loc inside a
            // step: the limit is the other scheme's, whose steps end on it
            const Means other = level_means(Problem{pb.prod, true, true, pb.daily}, L);
            m.limit = other.limit, m.limit_error = other.limit_error;
        }
        return m;
    }

    int run_bias(const Problem &pb, int L)
    {
        std::printf("Bias by quadrature: %s\n", pb.label().c_str());
        const double t0 = cpu_seconds();
        const Means m = level_means(pb, L);
        const int check = std::min(L, 3);
        const double again = Recursion(pb, check, 2)(1, false);
        std::printf("  quadrature's own error (level %d, half the spacing, twice the nodes): %.1e\n", check,
                    std::fabs(again - m.e[static_cast<std::size_t>(check)]));
        std::printf("  E[P] = %.8f +- %.1e (extrapolated)\n", m.limit, m.limit_error);
        std::printf("  %-5s %7s %14s %13s %9s %8s\n", "level", "steps", "E[P_l]", "bias", "% price", "ratio");
        for (std::size_t l = 0; l < m.e.size(); ++l)
        {
            const double b = m.e[l] - m.limit;
            std::printf("  %-5zu %7zu %14.8f %13.5e %9.5f", l, Recursion(pb, static_cast<int>(l), 1).times().size(), m.e[l], b,
                        100.0 * b / m.limit);
            if (l > 0)
                std::printf(" %8.3f", (m.e[l - 1] - m.limit) / b);
            std::printf("\n");
        }
        std::printf("  residual bias of ML2R, %% of the price; (r) its ratio to the same depth started one level "
                    "coarser, 2^R if the expansion holds\n  %-6s",
                    "depth");
        for (int s = 0; s + 1 < L; ++s)
            std::printf("   start level %d     ", s);
        std::printf("\n");
        for (int R = 2; R <= std::min(6, L); ++R)
        {
            std::printf("  R = %d ", R);
            double prev = 0.0;
            for (int s = 0; s + R <= L; ++s) // the finest level is kept for the limit
            {
                const double r = combine(m.e, level_weights(R, 1.0), static_cast<std::size_t>(s)) - m.limit;
                std::printf(" %11.2e (%6.1f)", 100.0 * r / m.limit, s > 0 ? prev / r : 0.0);
                prev = r;
            }
            std::printf("\n");
        }
        std::printf("  CPU %.1f s\n\n", cpu_seconds() - t0);
        return 0;
    }

    // ------------------------------------------------------- plans and costs

    /// Levels start .. start + W.size() - 1 with their weights.
    struct Plan
    {
        Method method = Method::Mlmc;
        int start = 0;
        std::vector<double> W;
        std::vector<double> n; ///< samples a level (QMC: points a replicate)
        double bias = 0.0, var = 0.0, cost = 0.0;
        bool ok = false, extrapolated = false;
        std::string levels() const
        {
            return std::to_string(start) + ".." + std::to_string(start + static_cast<int>(W.size()) - 1);
        }
    };

    /// What the allocation knows of an estimator's levels.
    struct LevelData
    {
        std::vector<double> v, c;   ///< of P_0, then of P_l - P_{l-1}
        std::vector<double> v0, c0; ///< Var(P_s), steps of P_s alone, by start level s
    };

    /// The cheapest weighted multilevel estimator of a method at an RMS error
    /// eps, its bias known: cost (sum |W_l| sqrt(V_l C_l))^2 / (eps^2 - bias^2)
    /// (the paper's eq. 8 with the optimal allocation of Lemma 3.5), over the
    /// depth and the start level.
    Plan cheapest(Method method, const LevelData &d, const Means &m, double eps, int depth_min = 1, bool library_rule = false)
    {
        Plan best;
        best.method = method;
        const int levels = static_cast<int>(d.v.size());
        const int starts = library_rule ? 1 : static_cast<int>(d.v0.size());
        for (int s = 0; s < starts; ++s)
            for (int R = depth_min; s + R <= levels; ++R)
            {
                const std::vector<double> W = weights_of(method, R);
                const double bias = combine(m.e, W, static_cast<std::size_t>(s)) - m.limit;
                const double room = library_rule ? 0.5 * eps * eps : eps * eps - bias * bias;
                if (!(room > 0.0) || (library_rule && std::fabs(bias) > eps / std::numbers::sqrt2))
                    continue;
                double sum = 0.0;
                std::vector<double> v, c;
                for (int l = 0; l < R; ++l)
                {
                    const auto i = static_cast<std::size_t>(l), k = static_cast<std::size_t>(s + l);
                    v.push_back(W[i] * W[i] * (l == 0 ? d.v0[k] : d.v[k]));
                    c.push_back(l == 0 ? d.c0[k] : d.c[k]);
                    sum += std::sqrt(v.back() * c.back());
                }
                const double cost = sum * sum / room;
                if (best.ok && cost >= best.cost)
                    continue;
                best.ok = true, best.cost = cost, best.start = s, best.W = W, best.bias = bias, best.var = room;
                best.n.clear();
                for (std::size_t i = 0; i < v.size(); ++i)
                    best.n.push_back(std::ceil(sum * std::sqrt(v[i] / c[i]) / room));
                if (library_rule)
                    break; // the first depth that passes, as the adaptive run
            }
        return best;
    }

    /// The means of the levels past the quadrature's finest: the polynomial in
    /// h through its last three (their residual is in the `bias` table).
    void extend(Means &m, int L)
    {
        while (static_cast<int>(m.e.size()) <= L)
        {
            const std::size_t n = m.e.size();
            const double a = m.e[n - 1] - m.limit, b = m.e[n - 2] - m.limit;
            // a = c1 h + c2 h^2, b = 2 c1 h + 4 c2 h^2
            const double c2 = 0.5 * (b - 2.0 * a), c1 = a - c2;
            m.e.push_back(m.limit + 0.5 * c1 + 0.25 * c2);
        }
    }

    struct Error
    {
        double mean = 0.0, sd = 0.0, rmse = 0.0, rmse_se = 0.0, steps = 0.0, cpu = 0.0;
    };
    Error error_of(const std::vector<double> &x, double truth)
    {
        Error e;
        const double n = static_cast<double>(x.size());
        double s = 0.0, s2 = 0.0, q = 0.0;
        for (const double v : x)
            s += v, s2 += (v - truth) * (v - truth), q += std::pow(v - truth, 4);
        e.mean = s / n;
        double w = 0.0;
        for (const double v : x)
            w += (v - e.mean) * (v - e.mean);
        e.sd = std::sqrt(w / (n - 1.0));
        e.rmse = std::sqrt(s2 / n);
        e.rmse_se = std::sqrt(std::max(q / n - std::pow(s2 / n, 2), 0.0) / n) / (2.0 * e.rmse);
        return e;
    }

    constexpr std::array<double, 3> kTargets{0.002, 0.0005, 0.0001};

    void print_run(const Plan &p, const Error &e, double eps, std::size_t runs)
    {
        std::printf("    %-8s levels %-5s %4zu runs: RMSE / target %.3f +- %.3f   bias %9.2e +- %.1e (exact %9.2e)   "
                    "steps a run %.3e   CPU %.3f s\n",
                    name_of(p.method), p.levels().c_str(), runs, e.rmse / eps, e.rmse_se / eps, e.mean,
                    e.sd / std::sqrt(static_cast<double>(runs)), p.bias, e.steps, e.cpu);
    }

    // ------------------------------------------------------------------- mc

    /// P_s alone, at refinement 2^s (a run that starts above level 0).
    class PlainSampler
    {
      public:
        PlainSampler(const qm::ScriptedProduct<qm::Real> &product, const qm::ISimulationModel<qm::Real> &base, int level,
                     std::uint64_t seed)
            : product_(product), model_(qm::mlmc_detail::at_refinement(base, 1 << level, product)), state_(product.make_payoff_state()), rng_(seed, 100 + static_cast<std::uint64_t>(level)), z_(model_->sim_dim())
        {
            qm::allocate_scenario(path_, product.defline(), product.n_underlyings());
        }
        double operator()()
        {
            for (double &x : z_)
                x = bm_(rng_);
            model_->generate_path(z_, path_);
            product_.payoffs_with_state(path_, out_, *state_);
            return out_[0];
        }
        double cost() const { return static_cast<double>(z_.size()); }

      private:
        const qm::ScriptedProduct<qm::Real> &product_;
        std::unique_ptr<qm::ISimulationModel<qm::Real>> model_;
        std::unique_ptr<qm::ISimulatableProduct<qm::Real>::PayoffState> state_;
        Pcg32 rng_;
        NormalBoxMuller bm_;
        std::vector<double> z_;
        qm::Scenario<qm::Real> path_;
        std::vector<qm::Real> out_;
    };

    int run_mc(const Problem &pb, int L, long long paths, int runs, const std::string &estimator, int fine_runs,
               std::uint64_t seed)
    {
        const bool cond = estimator == "cond";
        const int quad = std::min(L, pb.prod == Prod::Ko || pb.daily ? 4 : 7);
        Means m = level_means(pb, quad);
        extend(m, L);
        const auto product = pb.product(cond);
        const auto model = pb.model();
        std::printf("Multilevel, i.i.d. draws: %s, %s\n  E[P] = %.7f (quadrature on levels 0..%d)\n", pb.label().c_str(),
                    cond ? "conditioned" : "hard", m.limit, quad);
        std::printf("  %-5s %9s %12s %8s %9s %22s %12s %6s\n", "level", "samples", "V_l", "+- %", "kurtosis", "E[Y_l], sampled",
                    "quadrature", "z");
        LevelData d;
        double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
        for (int l = 0; l <= L; ++l)
        {
            // fewer samples on the finer levels: equal work a level from 2 on
            const long long n = l <= 2 ? paths : std::max(paths >> (l - 2), 20000LL);
            qm::mlmc_detail::LevelSampler s(*product, *model, l, 11);
            Pcg32 rng(seed, static_cast<std::uint64_t>(l));
            NormalBoxMuller bm;
            double s1 = 0.0, s2 = 0.0, s3 = 0.0, s4 = 0.0;
            for (long long i = 0; i < n; ++i)
            {
                for (double &z : s.draws())
                    z = bm(rng);
                const double y = s.evaluate();
                s1 += y, s2 += y * y, s3 += y * y * y, s4 += y * y * y * y;
            }
            const double N = static_cast<double>(n), mu = s1 / N, v = s2 / N - mu * mu;
            const double k = (s4 / N - 4.0 * mu * s3 / N + 6.0 * mu * mu * s2 / N - 3.0 * mu * mu * mu * mu) / (v * v);
            const auto i = static_cast<std::size_t>(l);
            const double exact = m.e[i] - (l > 0 ? m.e[i - 1] : 0.0);
            d.v.push_back(v), d.c.push_back(s.cost());
            if (l > 0)
            {
                const double x = l, y = std::log2(v);
                sx += x, sy += y, sxx += x * x, sxy += x * y;
            }
            std::printf("  %-5d %9lld %12.4e %8.1f %9.1f %11.4e +- %.1e %12.4e %6.2f\n", l, n, v,
                        100.0 * std::sqrt((k - 1.0) / N), k, mu, std::sqrt(v / N), exact, (mu - exact) / std::sqrt(v / N));
        }
        const double nl = L;
        std::printf("  beta %.2f (levels 1..%d)\n", -(nl * sxy - sx * sy) / (nl * sxx - sx * sx), L);
        const int starts = pb.prod == Prod::Ko ? 2 : 4;
        std::printf("  Var(P_s), start level s, by quadrature:");
        for (int s = 0; s < std::min(starts, L + 1); ++s)
        {
            const Recursion r(pb, s, 1);
            const double e = m.e[static_cast<std::size_t>(s)];
            d.v0.push_back(r(2, cond) - e * e), d.c0.push_back(static_cast<double>(r.times().size()));
            std::printf(" %.4f", d.v0.back());
        }
        std::printf("\n");

        std::printf("\n  Cheapest estimator, bias and variances known (steps; levels; |bias| / target)\n  %-9s", "target");
        for (const Method mt : kMethods)
            std::printf(" %-29s", name_of(mt));
        std::printf(" %-10s %-10s %s\n", "MLMC/ML2R", "MLMC/RR", "level 0's share, MLMC");
        for (const double rel : kTargets)
        {
            const double eps = rel * m.limit;
            std::printf("  %5.2f %%  ", 100.0 * rel);
            std::array<double, 3> cost{};
            double share = 0.0;
            for (std::size_t i = 0; i < kMethods.size(); ++i)
            {
                const Plan p = cheapest(kMethods[i], d, m, eps);
                cost[i] = p.cost;
                if (p.ok)
                    std::printf(" %.3e  %-5s  %.2f     ", p.cost, p.levels().c_str(), std::fabs(p.bias) / eps);
                else
                    std::printf(" %-29s", "(needs finer levels)");
                if (i == 0 && p.ok)
                    share = p.n[0] * d.c0[static_cast<std::size_t>(p.start)] / p.cost;
            }
            if (cost[0] > 0.0)
                std::printf(" %-10.2f %-10.2f %.0f %%\n", cost[0] / cost[1], cost[0] / cost[2], 100.0 * share);
            else
                std::printf(" -\n");
        }
        std::printf("  By depth at the fixed start level 0: cost relative to that target's MLMC optimum\n");
        for (const double rel : kTargets)
        {
            const double eps = rel * m.limit, ref = cheapest(Method::Mlmc, d, m, eps).cost;
            for (const Method mt : {Method::Mlmc, Method::Ml2r})
            {
                std::printf("  %5.2f %% %-5s", 100.0 * rel, name_of(mt));
                for (int R = 1; R <= L + 1; ++R)
                {
                    LevelData one = d;
                    one.v0.resize(1);
                    const auto r = static_cast<std::size_t>(R);
                    one.v.resize(r), one.c.resize(r);
                    const Plan p = cheapest(mt, one, m, eps, R);
                    if (p.ok)
                        std::printf("  0..%d %.2f", R - 1, p.cost / ref);
                    else
                        std::printf("  0..%d -", R - 1);
                }
                std::printf("\n");
            }
        }
        std::printf("  The library's rule (levels 0..2 at least, |bias| <= target / sqrt 2, half the mean square to the "
                    "variance):\n");
        for (const double rel : kTargets)
        {
            std::printf("  %5.2f %%  ", 100.0 * rel);
            double first = 0.0;
            for (const Method mt : kMethods)
            {
                const Plan p = cheapest(mt, d, m, rel * m.limit, 3, true);
                if (mt == Method::Mlmc)
                    first = p.cost;
                if (p.ok)
                    std::printf(" %s %s %.3e (x%.2f)", name_of(mt), p.levels().c_str(), p.cost, p.cost / first);
                else
                    std::printf(" %s (needs finer levels)", name_of(mt));
            }
            std::printf("\n");
        }

        if (runs <= 0)
            return 0;
        std::printf("\n  Actual runs of those plans (independent replicates)\n");
        for (const double rel : {kTargets[0], kTargets[1]})
        {
            const double eps = rel * m.limit;
            const int count = rel == kTargets[0] ? runs : fine_runs;
            if (count < 2)
                continue;
            std::printf("  target %.2f %%\n", 100.0 * rel);
            for (const Method mt : {Method::Mlmc, Method::Ml2r})
            {
                const Plan p = cheapest(mt, d, m, eps);
                if (!p.ok)
                    continue;
                PlainSampler first(*product, *model, p.start, 77 + static_cast<std::uint64_t>(mt));
                std::vector<std::unique_ptr<qm::mlmc_detail::LevelSampler>> corr;
                for (std::size_t l = 1; l < p.W.size(); ++l)
                    corr.push_back(std::make_unique<qm::mlmc_detail::LevelSampler>(
                        *product, *model, p.start + static_cast<int>(l), 7700 + static_cast<std::uint64_t>(mt)));
                std::vector<double> x;
                const double t0 = cpu_seconds();
                double steps = 0.0;
                for (int r = 0; r < count; ++r)
                {
                    double s = 0.0;
                    const auto n0 = static_cast<long long>(p.n[0]);
                    for (long long i = 0; i < n0; ++i)
                        s += first();
                    double est = s / static_cast<double>(n0);
                    steps += static_cast<double>(n0) * first.cost();
                    for (std::size_t l = 1; l < p.W.size(); ++l)
                    {
                        qm::MlmcLevel acc;
                        corr[l - 1]->run(static_cast<long long>(p.n[l]), acc);
                        est += p.W[l] * acc.mean();
                        steps += static_cast<double>(acc.n) * acc.cost;
                    }
                    x.push_back(est);
                }
                Error e = error_of(x, m.limit);
                e.mean -= m.limit, e.steps = steps / count, e.cpu = (cpu_seconds() - t0) / count;
                print_run(p, e, eps, x.size());
            }
        }
        std::printf("\n");
        return 0;
    }

    // ------------------------------------------------------------------ qmc

    /// One level's variance of a 32-replicate estimate against the points a
    /// replicate, at powers of two, and the power law fitted to it.
    struct QmcCurve
    {
        std::vector<double> v; ///< at 2^i points
        double c = 0.0, a = 0.0, rate = 1.0;
        double at(double n) const { return a * std::pow(n, -rate); }
    };

    /// The cheapest QMC plan on the fitted curves: minimise sum C_l N_l under
    /// sum W_l^2 a_l N_l^{-rate_l} = room (a Lagrange multiplier).
    Plan cheapest_qmc(Method method, const std::vector<QmcCurve> &q, const Means &m, double eps, double n_max)
    {
        Plan best;
        best.method = method;
        for (int R = 1; R <= static_cast<int>(q.size()); ++R)
        {
            const std::vector<double> W = weights_of(method, R);
            const double bias = combine(m.e, W, 0), room = eps * eps - (bias - m.limit) * (bias - m.limit);
            if (!(room > 0.0))
                continue;
            const auto points = [&](double lambda)
            {
                std::vector<double> n;
                for (std::size_t l = 0; l < W.size(); ++l)
                    n.push_back(std::max(1.0, std::pow(lambda * W[l] * W[l] * q[l].a * q[l].rate / q[l].c, 1.0 / (1.0 + q[l].rate))));
                return n;
            };
            const auto variance = [&](const std::vector<double> &n)
            {
                double v = 0.0;
                for (std::size_t l = 0; l < W.size(); ++l)
                    v += W[l] * W[l] * q[l].at(n[l]);
                return v;
            };
            double lo = 1e-10, hi = 1e30;
            for (int it = 0; it < 200; ++it)
            {
                const double mid = std::sqrt(lo * hi);
                (variance(points(mid)) > room ? lo : hi) = mid;
            }
            const std::vector<double> n = points(hi);
            double cost = 0.0;
            bool ex = false;
            for (std::size_t l = 0; l < W.size(); ++l)
                cost += 32.0 * n[l] * q[l].c, ex = ex || n[l] > n_max;
            if (best.ok && cost >= best.cost)
                continue;
            best.ok = true, best.cost = cost, best.W = W, best.n = n, best.bias = bias - m.limit, best.var = room, best.extrapolated = ex;
        }
        return best;
    }

    /// The library's greedy doubling (Giles & Waterhouse) from n, until the
    /// weighted variance fits `room`; returns it.
    double double_points(const std::vector<double> &W, const std::vector<QmcCurve> &q, double room, std::vector<long long> &n)
    {
        for (;;)
        {
            double v = 0.0, best = -1.0;
            std::size_t arg = 0;
            for (std::size_t l = 0; l < n.size(); ++l)
            {
                const double x = W[l] * W[l] * q[l].at(static_cast<double>(n[l]));
                v += x;
                const double score = x / (q[l].c * static_cast<double>(n[l]));
                if (score > best)
                    best = score, arg = l;
            }
            if (v <= room)
                return v;
            n[arg] *= 2;
        }
    }

    int run_qmc(const Problem &pb, int L, int log2n, int runs, const std::string &estimator, int fine_runs)
    {
        const bool cond = estimator == "cond";
        const int quad = std::min(std::max(L, 3), pb.prod == Prod::Ko || pb.daily ? 4 : 7);
        Means m = level_means(pb, quad);
        extend(m, L);
        const auto product = pb.product(cond);
        const auto model = pb.model();
        constexpr int kReplicates = 128; // for the variances; the estimates below use the library's 32
        std::printf("Multilevel RQMC (Sobol, digital shift, Brownian bridge): %s, %s\n  E[P] = %.7f\n", pb.label().c_str(),
                    cond ? "conditioned" : "hard", m.limit);
        std::printf("  Variance of a 32-replicate level estimate (measured on %d replicates, +- %.0f %%)\n  %-6s", kReplicates,
                    100.0 * std::sqrt(2.0 / (kReplicates - 1)), "points");
        std::vector<QmcCurve> q;
        std::vector<double> z;
        for (int l = 0; l <= L; ++l)
        {
            qm::MlqmcSettings s;
            s.replicates = kReplicates, s.seed = 5;
            qm::mlqmc_detail::QmcLevel level(*product, *model, l, s, nullptr);
            QmcCurve c;
            c.c = level.cost();
            // fewer points on the finer levels, equal work from level 2 on
            const int top = std::max(l <= 2 ? log2n : log2n - (l - 2), 7);
            level.add(1);
            for (int i = 0;; ++i)
            {
                c.v.push_back(level.estimator_variance() * kReplicates / 32.0);
                if (i == top)
                    break;
                level.add(level.points());
            }
            double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
            for (std::size_t i = 4; i < c.v.size(); ++i)
            {
                const double x = static_cast<double>(i), y = std::log2(c.v[i]);
                n += 1, sx += x, sy += y, sxx += x * x, sxy += x * y;
            }
            c.rate = std::max(0.5, -(n * sxy - sx * sy) / (n * sxx - sx * sx));
            c.a = std::exp2((sy + c.rate * sx) / n);
            q.push_back(c);
            const auto i = static_cast<std::size_t>(l);
            z.push_back((level.mean() - (m.e[i] - (l > 0 ? m.e[i - 1] : 0.0))) / std::sqrt(level.estimator_variance()));
            std::printf(" %10s%d", "level ", l);
        }
        std::printf("\n");
        for (int i = 4; i <= log2n; ++i)
        {
            std::printf("  %-6d", 1 << i);
            for (const QmcCurve &c : q)
                if (static_cast<std::size_t>(i) < c.v.size())
                    std::printf(" %11.3e", c.v[static_cast<std::size_t>(i)]);
                else
                    std::printf(" %11s", "");
            std::printf("\n");
        }
        std::printf("  %-6s", "rate");
        for (const QmcCurve &c : q)
            std::printf(" %11.2f", -c.rate);
        std::printf("\n  %-6s", "z mean");
        for (const double x : z)
            std::printf(" %11.2f", x);
        std::printf("   (against the quadrature)\n");
        std::printf("\n  Cheapest estimator on the fitted laws (steps, 32 replicates; levels; |bias| / target; * = points "
                    "past those measured)\n  %-9s",
                    "target");
        for (const Method mt : kMethods)
            std::printf(" %-29s", name_of(mt));
        std::printf(" %-10s %-10s %s\n", "MLMC/ML2R", "MLMC/RR", "level 0's share, MLMC");
        const double n_max = std::exp2(log2n);
        for (const double rel : kTargets)
        {
            const double eps = rel * m.limit;
            std::printf("  %5.2f %%  ", 100.0 * rel);
            std::array<double, 3> cost{};
            double share = 0.0;
            for (std::size_t i = 0; i < kMethods.size(); ++i)
            {
                const Plan p = cheapest_qmc(kMethods[i], q, m, eps, n_max);
                cost[i] = p.cost;
                if (p.ok)
                    std::printf(" %.3e%c %-5s  %.2f     ", p.cost, p.extrapolated ? '*' : ' ', p.levels().c_str(), std::fabs(p.bias) / eps);
                else
                    std::printf(" %-29s", "(needs finer levels)");
                if (i == 0 && p.ok)
                    share = 32.0 * p.n[0] * q[0].c / p.cost;
            }
            if (cost[0] > 0.0)
                std::printf(" %-10.2f %-10.2f %.0f %%\n", cost[0] / cost[1], cost[0] / cost[2], 100.0 * share);
            else
                std::printf(" -\n");
        }
        // The adaptive run as the page's GPU route sets it (MlqmcSettings):
        // levels 0..2 at least, 1,024 points a replicate at least, half the
        // mean square to each error -- its bias test given the true bias.
        std::printf("  The page's rule (levels 0..2 and 1,024 points at least, |bias| <= target / sqrt 2, half to the "
                    "variance)\n");
        for (const double rel : kTargets)
        {
            const double eps = rel * m.limit;
            double first = 0.0;
            std::printf("  %5.2f %%", 100.0 * rel);
            for (const Method mt : {Method::Mlmc, Method::Ml2r})
            {
                std::size_t R = 3;
                double bias = 0.0;
                for (;; ++R)
                {
                    if (R > q.size())
                        break;
                    bias = combine(m.e, weights_of(mt, static_cast<int>(R)), 0) - m.limit;
                    if (std::fabs(bias) <= eps / std::numbers::sqrt2)
                        break;
                }
                if (R > q.size())
                {
                    std::printf("   %s (needs finer levels)", name_of(mt));
                    continue;
                }
                std::vector<long long> n(R, 1024);
                const double var = double_points(weights_of(mt, static_cast<int>(R)), q, 0.5 * eps * eps, n);
                double cost = 0.0;
                bool floor = true;
                for (std::size_t l = 0; l < R; ++l)
                    cost += 32.0 * static_cast<double>(n[l]) * q[l].c, floor = floor && n[l] == 1024;
                if (mt == Method::Mlmc)
                    first = cost;
                std::printf("   %s 0..%zu %.3e steps%s, RMS / target %.2f", name_of(mt), R - 1, cost,
                            floor ? " (the floor)" : "", std::sqrt(bias * bias + var) / eps);
                if (mt == Method::Ml2r && first > 0.0)
                    std::printf("   MLMC/ML2R %.2f", first / cost);
            }
            std::printf("\n");
        }

        if (runs <= 0)
            return 0;
        std::printf("\n  Actual runs of those plans (points rounded to the nearest power of two that keeps the variance)\n");
        for (const double rel : {kTargets[0], kTargets[1]})
        {
            const double eps = rel * m.limit;
            const int count = rel == kTargets[0] ? runs : fine_runs;
            if (count < 2)
                continue;
            std::printf("  target %.2f %%\n", 100.0 * rel);
            for (const Method mt : {Method::Mlmc, Method::Ml2r})
            {
                const Plan p = cheapest_qmc(mt, q, m, eps, n_max);
                if (!p.ok || p.extrapolated)
                {
                    std::printf("    %-8s not run (past the points measured)\n", name_of(mt));
                    continue;
                }
                // powers of two: down, then the library's greedy doubling
                std::vector<long long> n;
                for (const double x : p.n)
                    n.push_back(1LL << static_cast<int>(std::floor(std::log2(x))));
                double_points(p.W, q, p.var, n);
                std::vector<double> x;
                double steps = 0.0;
                const double t0 = cpu_seconds();
                for (int r = 0; r < count; ++r)
                {
                    double est = 0.0;
                    for (std::size_t l = 0; l < n.size(); ++l)
                    {
                        qm::MlqmcSettings s;
                        s.seed = 1000 + static_cast<std::uint64_t>(r) + 100000 * static_cast<std::uint64_t>(mt);
                        qm::mlqmc_detail::QmcLevel level(*product, *model, static_cast<int>(l), s, nullptr);
                        level.add(n[l]);
                        est += p.W[l] * level.mean();
                        steps += 32.0 * static_cast<double>(n[l]) * level.cost();
                    }
                    x.push_back(est);
                }
                Error e = error_of(x, m.limit);
                e.mean -= m.limit, e.steps = steps / count, e.cpu = (cpu_seconds() - t0) / count;
                print_run(p, e, eps, x.size());
                std::printf("             points a replicate:");
                for (const long long k : n)
                    std::printf(" %lld", k);
                std::printf("\n");
            }
        }
        std::printf("\n");
        return 0;
    }
} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "weights")
        return run_weights();
    const auto arg = [&](int i)
    { return std::string(argc > i ? argv[i] : ""); };
    const auto num = [&](int i, int fallback)
    { return argc > i ? std::atoi(argv[i]) : fallback; };
    const Problem pb{arg(2) == "vanilla" ? Prod::Vanilla : arg(2) == "digital" ? Prod::Digital
                                                                               : Prod::Ko,
                     arg(3).starts_with("before"), mode == "bias" && arg(5) == "jump", arg(3).ends_with("252")};
    if (mode == "bias")
        return run_bias(pb, num(4, 6));
    if (mode == "mc")
        return run_mc(pb, num(4, 6), num(5, 100000), num(6, 0), arg(7), num(8, 0), static_cast<std::uint64_t>(num(9, 2024)));
    if (mode == "qmc")
        return run_qmc(pb, num(4, 5), num(5, 11), num(6, 0), arg(7), num(8, 0));
    std::fprintf(stderr, "usage: see the header of benchmarks/ml2r_study.cpp\n");
    return 2;
}
