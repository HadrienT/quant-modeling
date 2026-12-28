/**
 * @file nested_mlmc_cva.cpp
 * @brief Issue #374, leads 2 and 6: the CVA of a trade without a closed form,
 *        by nested multilevel Monte Carlo and by today's regression.
 *
 *   CVA = LGD sum_i dPD_i D(t_i) E[ V(t_i)^+ ],   V(t_i) = E[X_i | state(t_i)],
 *
 * X_i being the flows after t_i discounted to t_i. The trade is known by its
 * flows only. Estimators:
 *  - nested MLMC over the inner sample count 2^l, antithetic: the coarse value
 *    is the average of f(first half) and f(second half) (Haji-Ali & Spence,
 *    arXiv 2308.07835, eq. (5)); one random exposure date per outer path,
 *    drawn with probability proportional to dPD_i D(t_i);
 *  - the library's regression on a pilot (utils/bucketed_regression.hpp,
 *    degree 2, 4 buckets, 4 pilot paths per main path between 20 000 and
 *    200 000: HullWhiteExposureEngine::pilot_paths), with the regressors and
 *    regimes script_future_value.cpp would pick;
 *  - the randomised single-term estimator (Rhee & Glynn): Delta_l / p_l.
 *
 * Cases:
 *  a: five yearly flows (S - K) - 2 (S - K2)^+ under Black-Scholes, V in closed
 *     form, exposure by quadrature: every bias is measured exactly;
 *  b: a worst-of-three phoenix autocall with memory coupons against a funding
 *     leg, 12 quarterly dates, no closed form; reference by plain nested.
 *
 * Cost unit: a path-step, one move of the whole state to the next date it is
 * needed at. Second unit: thread CPU time. One thread.
 *
 *   qm_nested_mlmc_cva <a|b|c> <ref|levels|reg|floor|run|cert> [scale] [seed]
 *
 * `scale` multiplies the sample sizes (default 1), `seed`
 * moves the runs of mode run. Prints to stdout.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "quantModeling/utils/bucketed_regression.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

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
        return 0.5 * std::erfc(-x / std::sqrt(2.0));
    }

    /// xoshiro256++ (Blackman & Vigna), seeded by splitmix64 of (seed, stream).
    class Rng
    {
      public:
        Rng(std::uint64_t seed, std::uint64_t stream)
        {
            std::uint64_t z = seed * 0x9E3779B97F4A7C15ull ^ (stream + 1) * 0xD1342543DE82EF95ull;
            for (auto &s : s_)
            {
                z += 0x9E3779B97F4A7C15ull;
                std::uint64_t y = z;
                y = (y ^ (y >> 30)) * 0xBF58476D1CE4E5B9ull;
                y = (y ^ (y >> 27)) * 0x94D049BB133111EBull;
                s = y ^ (y >> 31);
            }
        }
        double uniform() { return (static_cast<double>(next() >> 12) + 0.5) * 0x1.0p-52; }
        double normal() { return qm::inverse_normal_cdf(uniform()); }

      private:
        static std::uint64_t rotl(std::uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
        std::uint64_t next()
        {
            const std::uint64_t r = rotl(s_[0] + s_[3], 23) + s_[0], t = s_[1] << 17;
            s_[2] ^= s_[0], s_[3] ^= s_[1], s_[1] ^= s_[2], s_[0] ^= s_[3];
            s_[2] ^= t;
            s_[3] = rotl(s_[3], 45);
            return r;
        }
        std::array<std::uint64_t, 4> s_{};
    };

    struct Moments
    {
        double n = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0;
        void add(double x)
        {
            const double x2 = x * x;
            n += 1, s1 += x, s2 += x2, s3 += x2 * x, s4 += x2 * x2;
        }
        double mean() const { return s1 / n; }
        double var() const { return std::max(0.0, s2 / n - mean() * mean()); }
        double se() const { return std::sqrt(var() / n); }
        double kurtosis() const
        {
            const double m = mean(), v = var();
            return v > 0 ? (s4 / n - 4 * m * s3 / n + 6 * m * m * s2 / n - 3 * m * m * m * m) / (v * v) : 0.0;
        }
    };

    constexpr double kDt = 0.25, kHazard = 0.02, kLgd = 0.6;

    // ------------------------------------------------------------ the cases
    /// Black-Scholes; at each year end the bank receives S - K - 2 (S - K2)^+.
    struct CaseA
    {
        static constexpr int nd = 20;
        static constexpr double S0 = 100, K = 100, K2 = 165, ratio = 2, r = 0.03, vol = 0.25;
        static constexpr double mu = r - 0.5 * vol * vol;
        struct State
        {
            double x = 0; ///< ln(S / S0)
            static constexpr bool alive = true;
            static constexpr int memory = 0;
        };
        static double pays(double x)
        {
            const double S = S0 * std::exp(x);
            return S - K - ratio * std::max(S - K2, 0.0);
        }
        /// Moves the state from date i-1 to date i; returns the flow of date i.
        static double step(Rng &g, State &s, int i)
        {
            s.x += mu * kDt + vol * std::sqrt(kDt) * g.normal();
            return i % 4 == 0 ? pays(s.x) : 0.0;
        }
        /// The state at date i, in one jump; returns the steps taken.
        static long outer(Rng &g, State &s, int i)
        {
            const double t = i * kDt;
            s.x = mu * t + vol * std::sqrt(t) * g.normal();
            return 1;
        }
        /// One draw of X_i given the state.
        static double inner(Rng &g, const State &s, int i, long &steps)
        {
            static const double yearly = vol, drift = mu, df1 = std::exp(-r);
            int j = (i / 4 + 1) * 4;
            const double tau = (j - i) * kDt;
            double x = s.x + mu * tau + vol * std::sqrt(tau) * g.normal();
            double df = std::exp(-r * tau), sum = df * pays(x);
            ++steps;
            for (j += 4; j <= nd; j += 4)
            {
                x += drift + yearly * g.normal();
                df *= df1;
                sum += df * pays(x);
                ++steps;
            }
            return sum;
        }
        static int regressors(const State &s, double *z)
        {
            z[0] = s.x;
            return 1;
        }
        static double exact(double x, int i)
        {
            double v = 0;
            const double S = S0 * std::exp(x);
            for (int j = (i / 4 + 1) * 4; j <= nd; j += 4)
            {
                const double tau = (j - i) * kDt, sd = vol * std::sqrt(tau), df = std::exp(-r * tau);
                const double d1 = (std::log(S / K2) + (r + 0.5 * vol * vol) * tau) / sd;
                v += S - K * df - ratio * (S * ncdf(d1) - K2 * df * ncdf(d1 - sd));
            }
            return v;
        }
    };

    /// Worst-of-three phoenix with memory: the bank receives the coupons and
    /// bears the capital loss at maturity, and pays a funding leg (case b); the
    /// same trade from the other side (case c).
    struct CaseB
    {
        static constexpr int nd = 12;
        static constexpr double r = 0.03, coupon = 3.0, funding = 0.5, coupon_barrier = 0.75, protection = 0.6;
        struct State
        {
            std::array<double, 3> x{}; ///< ln(S / S0)
            int memory = 0;
            bool alive = true;
        };
        static inline double side = 1.0;
        static double worst(const State &s) { return std::min({s.x[0], s.x[1], s.x[2]}); }
        static double step(Rng &g, State &s, int i)
        {
            static constexpr std::array<double, 3> vol{0.20, 0.25, 0.30};
            static const double lcb = std::log(coupon_barrier), lp = std::log(protection), a = std::sqrt(0.5);
            static const std::array<double, 3> drift{(r - 0.02) * kDt, (r - 0.03125) * kDt, (r - 0.045) * kDt};
            if (!s.alive)
                return 0.0;
            // Correlation 1/2: a common factor and three own ones.
            const double common = a * g.normal();
            for (std::size_t k = 0; k < 3; ++k)
                s.x[k] += drift[k] + vol[k] * 0.5 * (common + a * g.normal());
            const double w = worst(s);
            double flow = -funding;
            if (w >= lcb)
                flow += coupon * (1 + s.memory), s.memory = 0;
            else
                ++s.memory;
            if (i == nd && w < lp)
                flow -= 100.0 * (1.0 - std::exp(w));
            if (w >= 0.0 || i == nd)
                s.alive = false;
            return side * flow;
        }
        static long outer(Rng &g, State &s, int i)
        {
            long steps = 0;
            for (int j = 1; j <= i && s.alive; ++j, ++steps)
                step(g, s, j);
            return steps;
        }
        static double inner(Rng &g, const State &s0, int i, long &steps)
        {
            static const double df1 = std::exp(-r * kDt);
            State s = s0;
            double df = 1.0, sum = 0.0;
            for (int j = i + 1; s.alive; ++j, ++steps)
            {
                df *= df1;
                sum += df * step(g, s, j);
            }
            return sum;
        }
        static inline bool worst_first = false; ///< buckets on the worst rather than on the first asset
        static int regressors(const State &s, double *z)
        {
            const double w = worst(s);
            z[0] = worst_first ? w : s.x[0];
            z[1] = worst_first ? s.x[0] : w;
            z[2] = s.x[1];
            z[3] = s.x[2];
            return 4;
        }
        static double exact(double, int) { return std::nan(""); }
    };

    // ----------------------------------------------------- dates and weights
    template <class C>
    struct Dates
    {
        std::vector<double> w, cumulative; ///< w[i] = LGD dPD_i D(t_i); no exposure at the last date
        double total = 0;
        Dates()
            : w(C::nd + 1, 0.0), cumulative(C::nd + 1, 0.0)
        {
            for (int i = 1; i < C::nd; ++i)
            {
                const auto k = static_cast<std::size_t>(i);
                w[k] = kLgd * (std::exp(-kHazard * (i - 1) * kDt) - std::exp(-kHazard * i * kDt)) * std::exp(-C::r * i * kDt);
                total += w[k];
                cumulative[k] = total;
            }
        }
        int draw(Rng &g) const
        {
            const double u = g.uniform() * total;
            int i = 1;
            while (i < C::nd - 1 && cumulative[static_cast<std::size_t>(i)] < u)
                ++i;
            return i;
        }
    };

    // ----------------------------------------------------- the regression
    std::size_t default_pilot(std::size_t paths)
    {
        return std::clamp<std::size_t>(4 * paths, 20000, 200000);
    }

    template <class C>
    struct Fit
    {
        struct Date
        {
            bool memory_is_regime = false, memory_is_regressor = false;
            std::map<int, qm::BucketedRegression> values;
        };
        std::array<Date, C::nd + 1> date;
        double steps = 0;

        double value(const typename C::State &s, int i) const
        {
            if (!s.alive || i >= C::nd)
                return 0.0;
            const Date &d = date[static_cast<std::size_t>(i)];
            const auto it = d.values.find(d.memory_is_regime ? s.memory : 0);
            if (it == d.values.end())
                return 0.0;
            std::array<double, qm::kMaxRegressors> z{};
            const int n = C::regressors(s, z.data());
            if (d.memory_is_regressor)
                z[static_cast<std::size_t>(n)] = s.memory;
            return it->second(z.data());
        }

        /// As regression_future_value.cpp and script_future_value.cpp: a
        /// variable that takes at most four values on the pilot is a regime.
        /// exact_targets (case a): the projection of the true V.
        void fit(std::size_t paths, Rng &g, const qm::RegressionSettings &settings = {}, bool exact_targets = false)
        {
            constexpr std::size_t nd = C::nd;
            std::vector<typename C::State> states(paths * (nd + 1));
            std::vector<double> flows(paths * (nd + 1), 0.0);
            for (std::size_t p = 0; p < paths; ++p)
            {
                typename C::State s;
                for (std::size_t i = 1; i <= nd && s.alive; ++i)
                {
                    flows[p * (nd + 1) + i] = C::step(g, s, static_cast<int>(i));
                    states[p * (nd + 1) + i] = s;
                    steps += 1;
                }
                if (!s.alive)
                    for (std::size_t i = 1; i <= nd; ++i)
                        if (i > 1 && !states[p * (nd + 1) + i - 1].alive)
                            states[p * (nd + 1) + i] = s;
            }
            const double df = std::exp(-C::r * kDt);
            std::vector<double> future(paths, 0.0);
            for (std::size_t i = nd - 1; i >= 1; --i)
            {
                Date &d = date[i];
                d = Date{};
                std::map<int, int> seen;
                for (std::size_t p = 0; p < paths; ++p)
                {
                    future[p] = df * (future[p] + flows[p * (nd + 1) + i + 1]);
                    const auto &s = states[p * (nd + 1) + i];
                    if (s.alive)
                        ++seen[s.memory];
                }
                d.memory_is_regime = seen.size() > 1 && seen.size() <= 4;
                d.memory_is_regressor = seen.size() > 4;
                std::map<int, std::pair<std::vector<double>, std::vector<double>>> sample;
                std::size_t width = 0;
                for (std::size_t p = 0; p < paths; ++p)
                {
                    const auto &s = states[p * (nd + 1) + i];
                    if (!s.alive)
                        continue;
                    auto &[rows, targets] = sample[d.memory_is_regime ? s.memory : 0];
                    std::array<double, qm::kMaxRegressors> z{};
                    int n = C::regressors(s, z.data());
                    if (d.memory_is_regressor)
                        z[static_cast<std::size_t>(n++)] = s.memory;
                    width = static_cast<std::size_t>(n);
                    rows.insert(rows.end(), z.begin(), z.begin() + n);
                    targets.push_back(exact_targets ? C::exact(z[0], static_cast<int>(i)) : future[p]);
                }
                for (auto &[regime, rt] : sample)
                    d.values.emplace(regime, qm::BucketedRegression::fit(rt.first, width, rt.second, settings));
            }
        }
    };

    /// Main simulation of the exposure engine: every date of every path. Gives
    /// production's sum_i w_i Vhat_i^+ and the sign-only sum_i w_i 1{Vhat_i > 0} X_i,
    /// X_i being the path's own later flows.
    template <class C>
    struct MainRun
    {
        double value = 0, value_se = 0, sign = 0, sign_se = 0, steps = 0;
    };
    template <class C>
    MainRun<C> main_run(const Fit<C> &fit, const Dates<C> &dates, std::size_t paths, Rng &g)
    {
        MainRun<C> out;
        Moments v, sg;
        const double df = std::exp(-C::r * kDt);
        std::array<double, C::nd + 1> flow{}, hat{};
        for (std::size_t p = 0; p < paths; ++p)
        {
            typename C::State s;
            std::size_t last = 0;
            for (std::size_t i = 1; i <= C::nd && s.alive; ++i)
            {
                flow[i] = C::step(g, s, static_cast<int>(i));
                hat[i] = std::max(fit.value(s, static_cast<int>(i)), 0.0);
                out.steps += 1;
                last = i;
            }
            double a = 0, b = 0, future = 0;
            for (std::size_t i = last; i >= 1; --i)
            {
                a += dates.w[i] * hat[i];
                if (hat[i] > 0.0)
                    b += dates.w[i] * future;
                future = df * (future + flow[i]);
            }
            v.add(a), sg.add(b);
        }
        out.value = v.mean(), out.value_se = v.se(), out.sign = sg.mean(), out.sign_se = sg.se();
        return out;
    }

    // ------------------------------------------------------- nested sampler
    struct Sample
    {
        double fine = 0, coarse = 0, hat = 0; ///< W V^+ at 2^l, the antithetic coarse, W Vhat^+
        double value = 0;                     ///< W times the inner average, no positive part
        double ind_fine = 0, ind_coarse = 0;  ///< the same with 1{V > 0} instead of V^+
        int date = 0;
        long steps = 0;
    };
    template <class C>
    Sample nested(Rng &g, const Dates<C> &dates, int level, const Fit<C> *fit, int fixed_date = 0)
    {
        Sample out;
        const int i = fixed_date > 0 ? fixed_date : dates.draw(g);
        out.date = i;
        typename C::State s;
        out.steps = C::outer(g, s, i);
        if (!s.alive)
            return out;
        double a = 0, b = 0;
        const long n = 1L << level;
        if (level == 0)
            a = b = C::inner(g, s, i, out.steps);
        else
        {
            for (long k = 0; k < n / 2; ++k)
                a += C::inner(g, s, i, out.steps);
            for (long k = 0; k < n / 2; ++k)
                b += C::inner(g, s, i, out.steps);
            a /= static_cast<double>(n / 2), b /= static_cast<double>(n / 2);
        }
        const double W = dates.total;
        out.value = 0.5 * W * (a + b);
        out.fine = std::max(out.value, 0.0);
        out.coarse = 0.5 * W * (std::max(a, 0.0) + std::max(b, 0.0));
        out.ind_fine = a + b > 0 ? 1.0 : 0.0;
        out.ind_coarse = 0.5 * ((a > 0 ? 1.0 : 0.0) + (b > 0 ? 1.0 : 0.0));
        if (fit != nullptr)
            out.hat = W * std::max(fit->value(s, i), 0.0);
        return out;
    }

    // ---------------------------------------------------------- level table
    constexpr int kLevels = 13;
    template <class C>
    struct Levels
    {
        std::array<Moments, kLevels> plain, paired, delta, ind;
        std::array<double, kLevels> cost{}; ///< mean steps of a sample
        std::array<std::array<Moments, C::nd + 1>, kLevels> plain_date, delta_date;
        std::array<std::array<double, C::nd + 1>, kLevels> cost_date{};
        double bias0 = 0; ///< E[Delta_l] ~ -bias0 2^-l, fitted from l = 5
        /// E[P_l] - E[P_infinity]: the corrections above l, extrapolated beyond the table.
        double bias(int l) const
        {
            double b = bias0 * std::pow(2.0, -std::max(l, kLevels - 1));
            for (int k = l + 1; k < kLevels; ++k)
                b -= delta[static_cast<std::size_t>(k)].mean();
            return b;
        }
        double beta = 0;

        void measure(const Dates<C> &dates, const Fit<C> &fit, double scale, std::uint64_t seed)
        {
            for (int l = 0; l < kLevels; ++l)
            {
                const auto k = static_cast<std::size_t>(l);
                const long M = std::max(20000L, static_cast<long>(scale * std::min(2e6, 6e7 / std::pow(2.0, l))));
                Rng g(seed, 1000 + k);
                double steps = 0;
                for (long m = 0; m < M; ++m)
                {
                    const Sample s = nested(g, dates, l, &fit);
                    const auto d = static_cast<std::size_t>(s.date);
                    plain[k].add(s.fine);
                    paired[k].add(s.fine - s.hat);
                    delta[k].add(s.fine - s.coarse);
                    ind[k].add(s.ind_fine - s.ind_coarse);
                    plain_date[k][d].add(s.fine), delta_date[k][d].add(s.fine - s.coarse);
                    cost_date[k][d] += static_cast<double>(s.steps);
                    steps += static_cast<double>(s.steps);
                }
                cost[k] = steps / static_cast<double>(M);
                for (std::size_t d = 1; d < C::nd; ++d)
                    cost_date[k][d] /= std::max(1.0, plain_date[k][d].n);
            }
            // Weighted estimate of the constant of E[Delta_l] = -c 2^-l, from level 5.
            double a = 0, b = 0;
            for (std::size_t l = 5; l < kLevels; ++l)
            {
                const double h = std::pow(2.0, -static_cast<double>(l)), v = delta[l].se() * delta[l].se();
                a += -delta[l].mean() * h / v, b += h * h / v;
            }
            bias0 = a / b;
            beta = -slope([this](std::size_t l)
                          { return delta[l].var(); });
        }
        template <class F>
        static double slope(F f)
        {
            double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
            for (std::size_t l = 4; l < kLevels; ++l)
            {
                const double x = static_cast<double>(l), y = std::log2(std::fabs(f(l)));
                n += 1, sx += x, sy += y, sxx += x * x, sxy += x * y;
            }
            return (n * sxy - sx * sy) / (n * sxx - sx * sx);
        }
    };

    /// The plan of an MLMC run for a target RMS error: first and last level and
    /// samples, minimising the cost with var + bias^2 = eps^2, on a measured table.
    struct Plan
    {
        int first = 0, last = 0;
        double cost = 0, bias = 0, root = 0; ///< root = sum_l sqrt(V_l C_l)
        std::vector<double> samples;
    };
    /// Levels above the table are extrapolated at V 2^-1.5, C 2: `last` says so.
    template <class C>
    Plan plan(const Levels<C> &t, double eps, bool paired)
    {
        const auto V = [&](int l, int first)
        {
            const auto k = static_cast<std::size_t>(std::min(l, kLevels - 1));
            const double v = l == first ? (paired ? t.paired[k] : t.plain[k]).var() : t.delta[k].var();
            return l < kLevels ? v : v * std::pow(2.0, -1.5 * (l - kLevels + 1));
        };
        const auto cost = [&](int l)
        {
            const auto k = static_cast<std::size_t>(std::min(l, kLevels - 1));
            return t.cost[k] * std::pow(2.0, std::max(0, l - kLevels + 1));
        };
        Plan best;
        best.cost = 1e300;
        for (int first = 0; first < kLevels; ++first)
        {
            double root = 0;
            for (int L = first; L < 26; ++L)
            {
                root += std::sqrt(V(L, first) * cost(L));
                const double bias = t.bias(L);
                const double room = eps * eps - bias * bias;
                if (room <= 0 || root * root / room >= best.cost)
                    continue;
                best = Plan{first, L, root * root / room, bias, root, {}};
                for (int l = first; l <= L; ++l)
                    best.samples.push_back(std::max(2.0, std::ceil(std::sqrt(V(l, first) / cost(l)) * root / room)));
            }
        }
        return best;
    }

    template <class C>
    std::pair<double, double> run_mlmc(const Plan &p, const Dates<C> &dates, const Fit<C> *fit, Rng &g)
    {
        double value = 0, steps = 0;
        for (std::size_t j = 0; j < p.samples.size(); ++j)
        {
            const int l = p.first + static_cast<int>(j);
            double sum = 0;
            const long M = static_cast<long>(p.samples[j]);
            for (long m = 0; m < M; ++m)
            {
                const Sample s = nested(g, dates, l, fit);
                sum += s.fine - (j == 0 ? s.hat : s.coarse);
                steps += static_cast<double>(s.steps);
            }
            value += sum / static_cast<double>(M);
        }
        return {value, steps};
    }

    // ----------------------------------------------------------- references
    /// Case a: sum_i w_i E[f_i(x)] over the Gaussian state, trapezoid.
    template <class F>
    double integrate_a(const Dates<CaseA> &dates, F f)
    {
        constexpr int n = 8000;
        const double h = 16.0 / n;
        double total = 0;
        for (int i = 1; i < CaseA::nd; ++i)
        {
            const double t = i * kDt;
            double sum = 0;
            for (int k = 0; k <= n; ++k)
            {
                const double z = -8.0 + k * h;
                sum += std::exp(-0.5 * z * z) * f(CaseA::mu * t + CaseA::vol * std::sqrt(t) * z, i);
            }
            total += dates.w[static_cast<std::size_t>(i)] * sum * h / std::sqrt(2.0 * 3.14159265358979323846);
        }
        return total;
    }
    double exact_a()
    {
        const Dates<CaseA> dates;
        return integrate_a(dates, [](double x, int i)
                           { return std::max(CaseA::exact(x, i), 0.0); });
    }

    /// CVA = E[W Vhat^+] + E[W (V^+ - Vhat^+)], whatever Vhat. The first term
    /// is a plain simulation. The second is plain nested Monte Carlo (one
    /// level, no telescoping sum) with the inner bias in 1/K removed by
    /// 2 P_K - P_{K/2}; two values of K show what is left of it. The check has
    /// no inner average in its main term: E[W 1{Vhat>0} X] + E[W |V| 1{signs differ}].
    template <class C>
    void reference(const Dates<C> &dates, const Fit<C> &fit, double scale)
    {
        Rng g(991, 1);
        const MainRun<C> first = main_run(fit, dates, static_cast<std::size_t>(scale * 2e7), g);
        std::printf("E[W Vhat^+]        %.7f +- %.7f\nE[W 1{Vhat>0} X]   %.7f +- %.7f\n", first.value, first.value_se, first.sign,
                    first.sign_se);
        std::fflush(stdout);
        for (const int level : {10, 12})
        {
            Moments second, differ, missed;
            Rng h(992, static_cast<std::uint64_t>(level));
            const long N = static_cast<long>(scale * (level == 10 ? 6e5 : 3e5));
            for (long m = 0; m < N; ++m)
            {
                const Sample s = nested(h, dates, level, &fit);
                second.add(2 * s.fine - s.coarse - s.hat);
                missed.add(2 * s.fine - s.coarse - (s.hat > 0 ? s.value : 0.0));
                differ.add((s.fine > 0) != (s.hat > 0) ? 1.0 : 0.0);
            }
            std::printf("K = %4d: E[W (V^+ - Vhat^+)] %+.7f +- %.7f (%ld outer paths, signs differ on %.2f%%) => CVA %.7f +- %.7f\n",
                        1 << level, second.mean(), second.se(), N, 100 * differ.mean(), first.value + second.mean(),
                        std::hypot(first.value_se, second.se()));
            std::printf("          check: E[W |V| 1{signs differ}] %.7f +- %.7f => CVA %.7f +- %.7f\n", missed.mean(), missed.se(),
                        first.sign + missed.mean(), std::hypot(first.sign_se, missed.se()));
            std::fflush(stdout);
        }
    }

    // ---------------------------------------------------------------- modes
    template <class C>
    bool fit_on_worst()
    {
        if constexpr (C::nd == 12)
            return C::worst_first;
        return false;
    }

    /// The bias of production's default fit, 20 000 main paths' pilot.
    template <class C>
    void certify(const Dates<C> &dates, double scale, double ref, double ref_se)
    {
        const double unit = 100 / ref;
        Fit<C> fit;
        Rng seed(7, 0);
        fit.fit(default_pilot(20000), seed);
        Levels<C> t;
        t.measure(dates, fit, scale, 42);
        // The bias of one fitted regression, E[W Vhat^+] - CVA, on the same outer paths.
        double truth = 0, truth_se = 0;
        if constexpr (C::nd == 20)
            truth = unit * (integrate_a(dates, [&](double x, int i)
                                        { return std::max(fit.value(typename C::State{x}, i), 0.0); }) -
                            ref);
        else
        {
            Rng g(77, 7);
            const MainRun<C> r = main_run(fit, dates, 10000000, g);
            truth = unit * (r.value - ref), truth_se = unit * std::hypot(r.value_se, ref_se);
        }
        std::printf("the regression certified: 80 000 pilot paths, basis %s; its true bias %+.4f(%.4f)%%\n",
                    C::nd == 12 ? (fit_on_worst<C>() ? "worst first" : "first asset first") : "of the state", truth, truth_se);
        for (const double e : {0.25, 0.1})
            for (const bool paired : {true, false})
            {
                const Plan p = plan(t, e / unit, paired);
                if (!paired)
                {
                    std::printf("unpaired (an MLMC of the CVA itself) at rms %.2f%%: %.3e steps\n", e, p.cost);
                    continue;
                }
                if (p.cost > 3e9)
                {
                    std::printf("paired at rms %.2f%%: levels %d..%d, %.3e steps, planned only\n", e, p.first, p.last, p.cost);
                    continue;
                }
                const int reps = std::max(4, static_cast<int>(scale * std::min(100.0, 1.5e9 / p.cost)));
                Moments m;
                double steps = 0;
                const double c0 = cpu_seconds();
                for (int k = 0; k < reps; ++k)
                {
                    Rng g(8800, static_cast<std::uint64_t>(k) + (e < 0.2 ? 1000u : 0u));
                    const auto [v, s] = run_mlmc<C>(p, dates, &fit, g);
                    m.add(unit * -v), steps += s;
                }
                std::printf("paired at rms %.2f%%: levels %d..%d, %d runs: estimated bias %+.4f(%.4f)%%, sd of a run %.4f%%, %.3e steps, "
                            "%.3f s CPU a run\n",
                            e, p.first, p.last, reps, m.mean(), m.se(), std::sqrt(m.var()), steps / reps,
                            (cpu_seconds() - c0) / reps);
                std::fflush(stdout);
            }
    }

    template <class C>
    int run(const char *name_of_case, const std::string &mode, double scale, double ref, double ref_se, std::uint64_t seed)
    {
        const Dates<C> dates;
        const bool b = C::nd == 12;
        std::printf("== case %s, mode %s, scale %g; reference CVA %.6f +- %.6f\n", name_of_case, mode.c_str(), scale, ref,
                    ref_se);
        Fit<C> fit;
        {
            Rng g(7, 0);
            fit.fit(default_pilot(20000), g); // production's default at 20 000 paths
        }

        if (mode == "ref")
        {
            Rng g(5, 5);
            Moments v0;
            long steps = 0;
            for (int m = 0; m < 2000000; ++m)
                v0.add(C::inner(g, typename C::State{}, 0, steps));
            std::printf("value today %.4f +- %.4f, sd of X_0 %.2f\n", v0.mean(), v0.se(), std::sqrt(v0.var()));
            if constexpr (C::nd == 12)
                C::worst_first = true; // the better control variate
            Rng gp(6, 6);
            Fit<C> best;
            best.fit(400000, gp);
            reference(dates, best, scale);
            return 0;
        }

        if (mode == "reg" || mode == "floor")
        {
            std::printf("%-12s %8s %8s %4s | %-24s | %-24s | %11s %8s\n", "basis", "paths", "pilot", "reps",
                        "Vhat^+: bias%, sd%, rms%", "sign: bias%, sd%, rms%", "path-steps", "CPU s");
            const auto line = [&](const char *name, std::size_t paths, std::size_t pilot, int reps, bool worst_first)
            {
                if constexpr (C::nd == 12)
                    C::worst_first = worst_first;
                Moments v, sg;
                double steps = 0;
                const double t0 = cpu_seconds();
                for (int k = 0; k < reps; ++k)
                {
                    Rng gp(100 + paths, static_cast<std::uint64_t>(2 * k)), gm(100 + paths, static_cast<std::uint64_t>(2 * k + 1));
                    Fit<C> f;
                    f.fit(pilot, gp);
                    const MainRun<C> r = main_run(f, dates, paths, gm);
                    v.add(100 * (r.value / ref - 1)), sg.add(100 * (r.sign / ref - 1));
                    steps += f.steps + r.steps;
                }
                const auto rms = [](const Moments &m)
                { return std::sqrt(m.s2 / m.n); };
                std::printf("%-12s %8zu %8zu %4d | %+6.3f(%.3f) %5.3f %5.3f | %+6.3f(%.3f) %5.3f %5.3f | %11.3e %8.3f\n",
                            name, paths, pilot, reps, v.mean(), v.se(), std::sqrt(v.var()), rms(v), sg.mean(), sg.se(),
                            std::sqrt(sg.var()), rms(sg), steps / reps, (cpu_seconds() - t0) / reps);
                std::fflush(stdout);
                if constexpr (C::nd == 12)
                    C::worst_first = false;
            };
            const auto reps = [&](double n)
            { return std::max(4, static_cast<int>(scale * n)); };
            if (mode == "reg")
            {
                for (const std::size_t paths : {2000u, 5000u, 20000u, 50000u, 200000u})
                    line("default", paths, default_pilot(paths), reps(paths > 100000 ? 30 : 60), false);
                line("default", 1000000, 200000, reps(16), false);
                if (b)
                {
                    line("worst first", 20000, 80000, reps(60), true);
                    line("worst first", 1000000, 200000, reps(16), true);
                }
            }
            else
            {
                line("default", 1000000, 800000, reps(8), false);
                if (b)
                    line("worst first", 1000000, 800000, reps(8), true);
            }
            if constexpr (C::nd == 20)
                if (mode == "floor")
                {
                    // Without the main simulation's noise: quadrature given the fit.
                    const auto cva_of = [&](const Fit<C> &f)
                    {
                        return integrate_a(dates, [&](double x, int i)
                                           { return std::max(f.value(typename C::State{x}, i), 0.0); });
                    };
                    const auto sign_of = [&](const Fit<C> &f)
                    {
                        return integrate_a(dates, [&](double x, int i)
                                           { return f.value(typename C::State{x}, i) > 0 ? C::exact(x, i) : 0.0; });
                    };
                    for (const std::size_t pilot : {20000u, 80000u, 200000u, 800000u})
                    {
                        Moments v, sg;
                        for (int k = 0; k < reps(pilot > 200000 ? 12 : 40); ++k)
                        {
                            Rng g(300 + pilot, static_cast<std::uint64_t>(k));
                            Fit<C> f;
                            f.fit(pilot, g);
                            v.add(100 * (cva_of(f) / ref - 1)), sg.add(100 * (sign_of(f) / ref - 1));
                        }
                        std::printf("infinitely many main paths, pilot %7zu: Vhat^+ bias %+.4f(%.4f)%% sd over pilots %.4f%% | "
                                    "sign bias %+.4f(%.4f)%% sd %.4f%%\n",
                                    pilot, v.mean(), v.se(), std::sqrt(v.var()), sg.mean(), sg.se(), std::sqrt(sg.var()));
                        std::fflush(stdout);
                    }
                    for (const auto &[degree, buckets] : {std::pair{2, 4}, std::pair{2, 8}, std::pair{3, 8}, std::pair{2, 16}})
                    {
                        Rng g(400, 1);
                        Fit<C> f;
                        f.fit(400000, g, {degree, buckets, 0.0}, true);
                        std::printf("basis alone (degree %d, %2d buckets, fitted on the exact V): Vhat^+ bias %+.4f%% | sign bias "
                                    "%+.5f%%\n",
                                    degree, buckets, 100 * (cva_of(f) / ref - 1), 100 * (sign_of(f) / ref - 1));
                    }
                }
            return 0;
        }

        if (mode == "cert")
        {
            for (const bool worst : {false, true})
            {
                if constexpr (C::nd == 12)
                    C::worst_first = worst;
                else if (worst)
                    break;
                certify(dates, scale, ref, ref_se);
            }
            return 0;
        }

        Levels<C> t;
        const double t0 = cpu_seconds();
        t.measure(dates, fit, scale, 42);
        std::printf("level table: %.1f s CPU\n", cpu_seconds() - t0);
        const double unit = 100 / ref; // everything in % of the CVA
        if (mode == "levels")
        {
            std::printf("%2s %8s | %9s %8s | %9s %9s %8s | %9s | %9s | %8s | %9s\n", "l", "M", "E[P_l]-ref", "se", "E[Delta]",
                        "se", "", "Var Delta", "kurtosis", "steps", "Var ind.");
            for (std::size_t l = 0; l < kLevels; ++l)
                std::printf("%2zu %8.0f | %+9.3f %8.3f | %+9.4f %9.4f %8s | %9.3e | %9.1f | %8.1f | %9.3e\n", l,
                            t.delta[l].n, unit * (t.plain[l].mean() - ref), unit * t.plain[l].se(), unit * t.delta[l].mean(),
                            unit * t.delta[l].se(), "", unit * unit * t.delta[l].var(), t.delta[l].kurtosis(), t.cost[l],
                            t.ind[l].var());
            std::printf("(P, Delta in %% of the CVA; Var Delta in %%^2; level l = 2^l inner paths)\n");
            std::printf("fits on l = 4..12: alpha %.2f, beta %.2f, gamma %.2f, kurtosis 2^(%.2f l), beta of the indicator %.2f\n",
                        -Levels<C>::slope([&](std::size_t l)
                                          { return t.delta[l].mean(); }),
                        t.beta, Levels<C>::slope([&](std::size_t l)
                                                 { return t.cost[l]; }),
                        Levels<C>::slope([&](std::size_t l)
                                         { return t.delta[l].kurtosis(); }),
                        -Levels<C>::slope([&](std::size_t l)
                                          { return t.ind[l].var(); }));
            std::printf("bias at 2^l inner paths: %.3f%% x 2^-l\n", unit * t.bias0);
            std::printf("Var P_l and Var (P_l - Vhat^+), %%^2: ");
            for (std::size_t l = 0; l < 9; ++l)
                std::printf(" %.0f/%.0f", unit * unit * t.plain[l].var(), unit * unit * t.paired[l].var());
            std::printf("\nplans (cost in path-steps, without the level table's):\n");
            for (const bool paired : {false, true})
                for (const double e : {1.0, 0.5, 0.25, 0.2, 0.05})
                {
                    const Plan p = plan(t, e / unit, paired);
                    // Plain nested at the same target: one level, best inner count.
                    double plain = 1e300;
                    for (std::size_t l = 0; l < kLevels; ++l)
                    {
                        const double bias = t.bias(static_cast<int>(l)), room = e * e / unit / unit - bias * bias;
                        if (room > 0)
                            plain = std::min(plain, (paired ? t.paired[l] : t.plain[l]).var() * t.cost[l] / room);
                    }
                    std::printf("  %-22s rms %.2f%%: levels %d..%d, bias %.3f%%, %.3e steps; plain nested ",
                                paired ? "bias of the regression" : "CVA", e, p.first, p.last, unit * p.bias, p.cost);
                    if (plain < 1e300)
                        std::printf("%.3e\n", plain);
                    else
                        std::printf("needs more than 4096 inner paths\n");
                }
            // The exposure profile: one MLMC a date, RMS error 1 % of the peak EE.
            double peak = 0, profile = 0;
            for (std::size_t d = 1; d < C::nd; ++d)
                peak = std::max(peak, t.plain_date[8][d].mean());
            for (std::size_t d = 1; d < C::nd; ++d)
            {
                double best = 1e300;
                for (std::size_t first = 0; first < 6; ++first)
                {
                    double root = std::sqrt(t.plain_date[first][d].var() * t.cost_date[first][d]);
                    for (std::size_t l = first + 1; l < 10; ++l)
                        root += std::sqrt(t.delta_date[l][d].var() * t.cost_date[l][d]);
                    best = std::min(best, root * root);
                }
                profile += best / (0.01 * 0.01 * peak * peak);
            }
            std::printf("EE profile, every date at 1%% of the peak EE (levels up to 9): %.3e steps\n", profile);
            return 0;
        }

        if (mode == "run")
        {
            std::printf("independent runs of the plans of a table measured apart\n");
            for (const double e : {1.0, 0.2, 0.05})
            {
                const Plan p = plan(t, e / unit, false);
                if (p.cost > 3e9)
                {
                    std::printf("MLMC target %.2f%%: levels %d..%d, %.3e steps, planned only\n", e, p.first, p.last, p.cost);
                    continue;
                }
                const int reps = std::max(4, static_cast<int>(scale * std::min(100.0, 1.5e9 / p.cost)));
                Moments m;
                double steps = 0;
                const double c0 = cpu_seconds();
                for (int k = 0; k < reps; ++k)
                {
                    Rng g(seed + static_cast<std::uint64_t>(p.last), static_cast<std::uint64_t>(k));
                    const auto [v, s] = run_mlmc<C>(p, dates, nullptr, g);
                    m.add(unit * (v - ref)), steps += s;
                }
                std::printf("MLMC target %.2f%%: levels %d..%d, %3d runs: bias %+.4f(%.4f)%% rms %.4f%%, %.3e steps, %.3f s CPU a run\n",
                            e, p.first, p.last, reps, m.mean(), m.se(), std::sqrt(m.s2 / m.n), steps / reps,
                            (cpu_seconds() - c0) / reps);
                std::fflush(stdout);
            }
            // Rhee & Glynn's single term. The second moments above the table are
            // extrapolated at 2^-1.5 a level, the costs at 2.
            const auto second_moment = [&](int l, int first)
            {
                const auto k = static_cast<std::size_t>(std::min(l, kLevels - 1));
                const Moments &m = l == first ? t.plain[k] : t.delta[k];
                return m.s2 / m.n * std::pow(2.0, -1.5 * std::max(0, l - kLevels + 1));
            };
            const auto cost = [&](int l)
            { return t.cost[static_cast<std::size_t>(std::min(l, kLevels - 1))] * std::pow(2.0, std::max(0, l - kLevels + 1)); };
            constexpr int kTop = 60;
            double mlmc = 1e300;
            for (int first = 0; first < kLevels; ++first)
            {
                double root = 0;
                for (int l = first; l < kTop; ++l)
                    root += std::sqrt((l == first ? t.plain[static_cast<std::size_t>(l)].var() : second_moment(l, first)) * cost(l));
                mlmc = std::min(mlmc, root * root);
            }
            std::printf("work x variance, %%^2 x steps: MLMC without its bias term %.4e\n", unit * unit * mlmc);
            for (const bool geometric : {true, false})
            {
                double best = 1e300;
                int best_first = 0;
                std::vector<double> best_p;
                for (int first = 0; first < kLevels; ++first)
                {
                    std::vector<double> p(kTop, 0.0);
                    double total = 0;
                    for (int l = first; l < kTop; ++l)
                    {
                        const double x = geometric ? std::pow(2.0, -1.25 * (l - first)) : std::sqrt(second_moment(l, first) / cost(l));
                        p[static_cast<std::size_t>(l)] = x, total += x;
                    }
                    double var = -ref * ref, work = 0;
                    for (int l = first; l < kTop; ++l)
                    {
                        const auto k = static_cast<std::size_t>(l);
                        p[k] /= total;
                        var += second_moment(l, first) / p[k], work += p[k] * cost(l);
                    }
                    if (var * work < best)
                        best = var * work, best_first = first, best_p = p;
                }
                std::printf("single term, %s: first level %d, work x variance %.4e = %.2f x MLMC; P(level > 12) = %.1e\n",
                            geometric ? "p_l ~ 2^(-1.25 l)       " : "p_l ~ sqrt(E D^2 / C_l)", best_first, unit * unit * best,
                            best / mlmc, [&]
                            { double s = 0; for (std::size_t l = kLevels; l < kTop; ++l) s += best_p[l]; return s; }());
                // Run it, unbounded in the level, for an RMS error of 0.2 % (1 % when that is too long).
                const double target = best / std::pow(0.2 / unit, 2) < 2e8 ? 0.2 : 1.0;
                const double budget = best / std::pow(target / unit, 2);
                double mean_cost = 0;
                for (int l = best_first; l < kTop; ++l)
                    mean_cost += best_p[static_cast<std::size_t>(l)] * cost(l);
                const long M = static_cast<long>(budget / mean_cost);
                const int reps = std::max(4, static_cast<int>(scale * std::min(100.0, 1.5e9 / budget)));
                Moments m, single;
                double steps = 0, top = 0, largest = 0;
                for (int k = 0; k < reps; ++k)
                {
                    Rng g(seed + 1000 + (geometric ? 1u : 0u), static_cast<std::uint64_t>(k));
                    double sum = 0;
                    for (long j = 0; j < M; ++j)
                    {
                        double u = g.uniform();
                        int l = best_first;
                        while (l < kTop - 1 && u > best_p[static_cast<std::size_t>(l)])
                            u -= best_p[static_cast<std::size_t>(l)], ++l;
                        const Sample s = nested(g, dates, l, static_cast<const Fit<C> *>(nullptr));
                        const double z = (l == best_first ? s.fine : s.fine - s.coarse) / best_p[static_cast<std::size_t>(l)];
                        sum += z, steps += static_cast<double>(s.steps);
                        single.add(z), top = std::max(top, static_cast<double>(l)), largest = std::max(largest, std::pow(z - ref, 2));
                    }
                    m.add(unit * (sum / static_cast<double>(M) - ref));
                }
                std::printf("  %d runs for %.1f%%: bias %+.4f(%.4f)%% rms %.4f%%, %.3e steps; one draw: variance %.4e (table: %.4e) %%^2, "
                            "kurtosis %.0f, largest draw %.2f%% of the sum of squares, deepest level %.0f\n",
                            reps, target, m.mean(), m.se(), std::sqrt(m.s2 / m.n), steps / reps, unit * unit * single.var(),
                            unit * unit * best / mean_cost, single.kurtosis(), 100 * largest / (single.var() * single.n), top);
                std::fflush(stdout);
            }
            return 0;
        }

        std::fprintf(stderr, "unknown mode %s\n", mode.c_str());
        return 1;
    }
} // namespace

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: %s <a|b|c> <ref|levels|reg|floor|run|cert> [scale] [seed]\n", argv[0]);
        return 1;
    }
    const double scale = argc > 3 ? std::atof(argv[3]) : 1.0;
    // Cases b and c: `b ref 2` and `c ref 1`, both K, inverse-variance weights.
    const std::uint64_t seed = argc > 4 ? std::strtoull(argv[4], nullptr, 10) : 8000;
    const std::string which = argv[1];
    if (which == "a")
        return run<CaseA>("a", argv[2], scale, exact_a(), 0.0, seed);
    CaseB::side = which == "b" ? 1.0 : -1.0;
    return which == "b" ? run<CaseB>("b", argv[2], scale, 0.0080701, 0.0000063, seed) : run<CaseB>("c", argv[2], scale, 0.2134301, 0.0000795, seed);
}
