// One Bermudan swaption under two models fitted to the same Europeans
// (blueprint/wp/39-rates-smile.md §8): Hull-White with a volatility that
// depends on time, and Cheyette with a stochastic volatility fitted to a
// traded smile. What is left of the difference once every European the holder
// gives up has the same price under both, and where it comes from.
//
//   build/qm_bermudan_two_models <mode> [speed = 1] [seeds = 4] [paths = 200000] [threads = 4] [strike less forward = 0]
//
// speed  the volatility's mean reversion, in units of the paper's: 0.05, 0.3,
//        1 or 2, whose fits are stored below; any other for the mode `fit`.
// mode   fit        calibrates Cheyette on the smiles (three to five minutes a thread)
//        gap        the two prices and their difference
//        parts      the same with the smile's skew alone, its curvature alone, neither
//        dates      where the difference arises, exercise date by exercise date
//        reversion  Hull-White at other mean reversions, same Europeans
//        dual       an upper bound for the exercise rule's loss
//
// 10-year annual swap, exercisable at the end of years 1 to 9. Prices in
// basis points of the notional. Checked by bermudan_two_models_check.py.
#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/market/cheyette_sv_calibration.hpp"
#include "quantModeling/models/rates/cheyette_sv_sim_model.hpp"
#include "quantModeling/scripting/exercise.hpp"
#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <numeric>
#include <string>
#include <vector>

using namespace quantModeling;

namespace
{
    constexpr int kDates = 9, kEnd = 10, kSteps = 12;
    constexpr double kBp = 1e4;
    using State = CheyetteSvModel::State;

    // ---- The market ------------------------------------------------------

    /// SOFR par rates of 2026-09-30, 1 to 10 years, annual: the market of
    /// docs/validation/bermudan-hull-white.md.
    constexpr std::array<double, kEnd> kPar{0.045493, 0.0473, 0.0477325, 0.0479214, 0.047797,
                                            0.0479683, 0.0481458, 0.048129, 0.048391, 0.04859};
    /// At-the-money normal vols, bp, of the swaptions T into 10 - T, and the
    /// smile vol(z) / vol(0) = 1 + (skew + slope ln T) z + curve z^2, z the
    /// strike less the forward in standard deviations: what
    /// benchmarks/swaption_smile_dtcc.py reads off three months of trades.
    constexpr std::array<double, kDates> kAtm{98.9, 99.9, 99.8, 99.4, 98.8, 98.2, 97.4, 96.3, 94.3};
    constexpr double kSkew = 0.024, kSkewSlope = 0.079, kCurvature = 0.055, kSkewLastExpiry = 5.0;
    /// The mean reversion that the same trades give, sigma(t) free.
    constexpr double kReversion = 0.0255;

    struct Market
    {
        std::array<double, kEnd + 1> P{};
        Market()
        {
            P[0] = 1.0;
            double annuity = 0.0;
            for (int n = 1; n <= kEnd; ++n)
            {
                P[n] = (1.0 - kPar[n - 1] * annuity) / (1.0 + kPar[n - 1]);
                annuity += P[n];
            }
        }
        DiscountCurve curve() const
        {
            std::vector<Time> t;
            std::vector<Real> df;
            for (int n = 1; n <= kEnd; ++n)
            {
                t.push_back(n);
                df.push_back(P[n]);
            }
            return {t, df, CurveExtrapolation::FlatForward};
        }
        double annuity(int T) const { return std::accumulate(P.begin() + T + 1, P.end(), 0.0); }
        double forward(int T) const { return (P[T] - P[kEnd]) / annuity(T); }
        double atm(int T) const { return kAtm[T - 1] / kBp; }
        double smile(int T, double K) const
        {
            const double z = (K - forward(T)) / (atm(T) * std::sqrt(T));
            const double skew = kSkew + kSkewSlope * std::log(std::min<double>(T, kSkewLastExpiry));
            return atm(T) * (1.0 + skew * z + kCurvature * z * z);
        }
    };

    struct Trade
    {
        bool payer;
        double strike;
        double side() const { return payer ? 1.0 : -1.0; }
    };

    /// The swap left at T, side included, from the bonds there.
    struct Bonds
    {
        std::array<double, kEnd + 1> ratio{}, G{};
        int T;
        Bonds(const Market &m, double a, int T_)
            : T(T_)
        {
            for (int n = T; n <= kEnd; ++n)
            {
                ratio[n] = m.P[n] / m.P[T];
                G[n] = a == 0.0 ? n - T : -std::expm1(-a * (n - T)) / a;
            }
        }
        double swap(const Trade &t, double x, double y) const
        {
            double v = 1.0;
            for (int n = T + 1; n <= kEnd; ++n)
                v -= (t.strike + (n == kEnd ? 1.0 : 0.0)) * ratio[n] * std::exp(-G[n] * x - 0.5 * G[n] * G[n] * y);
            return t.side() * v;
        }
    };

    double normal_cdf(double x)
    {
        return 0.5 * std::erfc(-x / std::sqrt(2.0));
    }

    // ---- Hull-White with sigma(t) constant each year, without simulation --

    struct HullWhite
    {
        double a;
        std::array<double, kDates> sigma{};
        double y(int T) const
        {
            double v = 0.0;
            for (int i = 0; i < T; ++i)
                v = v * std::exp(-2.0 * a) + sigma[i] * sigma[i] * (a == 0.0 ? 1.0 : -std::expm1(-2.0 * a) / (2.0 * a));
            return v;
        }
    };

    /// The right to enter at T only: one root, then Gaussian integrals
    /// (Jamshidian 1989).
    double european(const Market &m, const HullWhite &hw, const Trade &t, int T)
    {
        const Bonds b(m, hw.a, T);
        const double y = hw.y(T), sd = std::sqrt(y);
        double lo = -40.0 * sd, hi = 40.0 * sd;
        const Trade payer{true, t.strike};
        for (int i = 0; i < 200; ++i)
        {
            const double mid = 0.5 * (lo + hi);
            (b.swap(payer, mid, y) > 0.0 ? hi : lo) = mid;
        }
        // Under the T-forward measure x is N(0, y); E[e^{-Gx - G^2 y/2}; x > r].
        const double r = lo / sd;
        double v = normal_cdf(-r);
        for (int n = T + 1; n <= kEnd; ++n)
            v -= (t.strike + (n == kEnd ? 1.0 : 0.0)) * b.ratio[n] * normal_cdf(-r - b.G[n] * sd);
        const double forward = m.P[T] - m.P[kEnd] - t.strike * m.annuity(T);
        return t.payer ? m.P[T] * v : m.P[T] * v - forward;
    }

    /// sigma(t) that gives `target`, the Europeans' prices, back.
    HullWhite match(const Market &m, double a, const Trade &t, const std::array<double, kDates> &target)
    {
        HullWhite hw{a, {}};
        for (int i = 0; i < kDates; ++i)
        {
            double lo = 0.0, hi = 0.05;
            for (int k = 0; k < 60; ++k)
            {
                hw.sigma[i] = 0.5 * (lo + hi);
                (european(m, hw, t, i + 1) > target[i] ? hi : lo) = hw.sigma[i];
            }
            if (hw.sigma[i] < 1e-6 || hw.sigma[i] > 0.0499)
                throw InvalidInput("no sigma(t) gives the European of year " + std::to_string(i + 1));
        }
        return hw;
    }

    struct Rule
    {
        double price;                         ///< of the Bermudan
        std::array<double, kDates> threshold; ///< swap's value above which it is exercised
    };

    /// The Bermudan backward from date to date: x(T) given x(t) is Gaussian
    /// under the T-forward measure, mean e^{-a}(x + G y(t)).
    Rule bermudan(const Market &m, const HullWhite &hw, const Trade &t)
    {
        constexpr int N = 801, Q = 401;
        std::array<double, Q> z, w;
        double total = 0.0;
        for (int q = 0; q < Q; ++q)
        {
            z[q] = -8.0 + 16.0 * q / (Q - 1);
            total += w[q] = std::exp(-0.5 * z[q] * z[q]);
        }
        Rule rule{};
        std::vector<double> next, now(N); // continuation at the later date
        double next_h = 0.0, next_lo = 0.0;
        for (int T = kDates; T >= 1; --T)
        {
            const double lo0 = T > 1 ? -8.0 * std::sqrt(hw.y(T - 1)) : 0.0;
            const double h0 = T > 1 ? -2.0 * lo0 / (N - 1) : 0.0;
            const double y0 = T > 1 ? hw.y(T - 1) : 0.0, y1 = hw.y(T), d = std::exp(-hw.a);
            const double G = hw.a == 0.0 ? 1.0 : -std::expm1(-hw.a) / hw.a;
            const double sd = std::sqrt(y1 - d * d * y0);
            const Bonds b(m, hw.a, T);
            const auto hold = [&](double x)
            {
                if (next.empty())
                    return 0.0;
                const double u = std::clamp((x - next_lo) / next_h, 1.0, N - 3.0);
                const int i = static_cast<int>(u);
                const double f = u - i;
                return next[i - 1] * (-f * (f - 1) * (f - 2) / 6) + next[i] * ((f + 1) * (f - 1) * (f - 2) / 2) +
                       next[i + 1] * (-(f + 1) * f * (f - 2) / 2) + next[i + 2] * ((f + 1) * f * (f - 1) / 6);
            };
            // Where exercising starts to pay.
            double out = -7.9 * std::sqrt(y1) * t.side(), in = -out;
            for (int k = 0; k < 100; ++k)
            {
                const double mid = 0.5 * (out + in), v = b.swap(t, mid, y1);
                (v > std::max(hold(mid), 0.0) ? in : out) = mid;
            }
            rule.threshold[T - 1] = std::max(b.swap(t, in, y1), 0.0);
            const auto value = [&](double x)
            { return (x - in) * t.side() > 0.0 ? b.swap(t, x, y1) : hold(x); };
            for (int j = 0; j < (T > 1 ? N : 1); ++j)
            {
                const double x0 = lo0 + j * h0, mean = d * (x0 + G * y0);
                double v = 0.0;
                for (int q = 0; q < Q; ++q)
                    v += w[q] * value(mean + sd * z[q]);
                // The trapezoid's error at the jump of slope and value.
                const double c = (in - mean) / sd, dz = z[1] - z[0];
                if (std::abs(c) < 7.9)
                {
                    const double f = (c - z[0]) / dz, r = f - std::floor(f), e = 1e-6;
                    const double slope = (value(in + e) - 2.0 * value(in) + value(in - e)) / e * sd;
                    v -= slope * std::exp(-0.5 * c * c) * dz * (1.0 / 12.0 - 0.5 * r * (1.0 - r));
                }
                now[j] = v / total * (m.P[T] / (T > 1 ? m.P[T - 1] : 1.0)) * std::exp(-G * x0 - 0.5 * G * G * y0);
            }
            next = now;
            next_lo = lo0;
            next_h = h0;
        }
        rule.price = now[0];
        return rule;
    }

    // ---- Simulation --------------------------------------------------------

    /// Yearly buckets for everything: parameters may change on each date.
    struct Vol
    {
        std::array<double, kDates> alpha{}, beta{}, epsilon{};
    };
    /// The volatility's mean reversion: arXiv 2608.29423, the negative-skew
    /// regime, times what the command line says.
    double kKappa1 = 0.25, kKappa2 = 0.40;

    CheyetteSvParams params(const Vol &v, double a)
    {
        CheyetteSvParams p;
        p.mean_reversion = a;
        p.kappa1 = kKappa1;
        p.kappa2 = kKappa2;
        for (int i = 0; i < kDates; ++i)
        {
            if (i + 1 < kDates)
                p.bucket_ends.push_back(i + 1);
            p.alpha.push_back(v.alpha[i]);
            p.beta.push_back(v.beta[i]);
            p.epsilon.push_back(v.epsilon[i]);
        }
        return p;
    }

    /// What is kept of a path at a date.
    struct Node
    {
        float x, y, sigma;
        float deflator; ///< 1 / bank account
    };

    class Paths
    {
      public:
        Paths(std::size_t n, std::uint64_t seed, ThreadPool &pool)
            : n_(n), seed_(seed), pool_(pool) {}
        std::size_t size() const { return n_; }

        /// The states of year i (0-based) from those of the year before, on
        /// the normals of (seed, year, path): every model sees the same.
        void year(const Market &m, const CheyetteSvParams &p, int i, std::vector<Node> &nodes, std::vector<double> &integral) const
        {
            const CheyetteSvModel::Step step(p, static_cast<std::size_t>(i), 1.0 / kSteps);
            nodes.resize(n_ * kDates);
            integral.resize(n_ * kDates);
            run_in_chunks(&pool_, n_, 4096,
                          [&](std::size_t first, std::size_t last)
                          {
                              PhiloxGaussianSource source(seed_ * 1000 + static_cast<std::uint64_t>(i));
                              for (std::size_t q = first; q < last; ++q)
                              {
                                  State s{0.0, 0.0, 0.0, p.sigma0};
                                  if (i > 0)
                                  {
                                      const Node &b = nodes[(i - 1) * n_ + q];
                                      s = {b.x, b.y, integral[(i - 1) * n_ + q], b.sigma};
                                  }
                                  source.set_path(q / 2); // and its mirror image
                                  const double sign = q % 2 ? -1.0 : 1.0;
                                  for (int k = 0; k < kSteps; ++k)
                                  {
                                      const double z = sign * source.next(), b1 = sign * source.next(), b2 = sign * source.next();
                                      s = step(s, z, b1, b2);
                                  }
                                  nodes[i * n_ + q] = {float(s.x), float(s.y), float(s.sigma), float(m.P[i + 1] * std::exp(-s.integral))};
                                  integral[i * n_ + q] = s.integral;
                              }
                          });
        }

        /// Mean and standard error over pairs of f(path).
        std::array<double, 2> mean(const std::function<double(std::size_t)> &f) const
        {
            const std::size_t chunk = 4096;
            std::vector<std::array<double, 2>> sums(n_ / chunk + 1);
            run_in_chunks(&pool_, n_, chunk,
                          [&](std::size_t first, std::size_t last)
                          {
                              double s = 0.0, s2 = 0.0;
                              for (std::size_t q = first; q < last; q += 2)
                              {
                                  const double v = 0.5 * (f(q) + f(q + 1));
                                  s += v;
                                  s2 += v * v;
                              }
                              sums[first / chunk] = {s, s2};
                          });
            double s = 0.0, s2 = 0.0;
            for (const auto &c : sums)
            {
                s += c[0];
                s2 += c[1];
            }
            const double k = 0.5 * static_cast<double>(n_);
            return {s / k, std::sqrt((s2 / k - s * s / k / k) / k)};
        }
        ThreadPool &pool() const { return pool_; }

      private:
        std::size_t n_;
        std::uint64_t seed_;
        ThreadPool &pool_;
    };

    struct Simulated
    {
        std::vector<Node> nodes;
        std::vector<double> integral;
        const Node &at(int i, std::size_t q, std::size_t n) const { return nodes[i * n + q]; }
    };

    Simulated simulate(const Market &m, const Paths &paths, const CheyetteSvParams &p)
    {
        Simulated s;
        for (int i = 0; i < kDates; ++i)
            paths.year(m, p, i, s.nodes, s.integral);
        return s;
    }

    Vol of(const HullWhite &hw)
    {
        Vol v;
        v.alpha = hw.sigma;
        return v;
    }

    /// alpha(t) of `v` such that its Europeans are `target` on these paths.
    Vol match_paths(const Market &m, const Paths &paths, Vol v, double a, const Trade &t,
                    const std::array<double, kDates> &target, Simulated &s)
    {
        for (int i = 0; i < kDates; ++i)
        {
            const Bonds b(m, a, i + 1);
            const auto gap = [&](double alpha)
            {
                v.alpha[i] = alpha;
                paths.year(m, params(v, a), i, s.nodes, s.integral);
                return paths.mean([&](std::size_t q)
                                  {
                    const Node &n = s.at(i, q, paths.size());
                    return n.deflator * std::max(b.swap(t, n.x, n.y), 0.0); })[0] -
                       target[i];
            };
            double a0 = v.alpha[i], f0 = gap(a0), a1 = a0 * 1.02, f1 = gap(a1);
            for (int k = 0; k < 6 && std::abs(f1) > 1e-8; ++k)
            {
                const double a2 = std::clamp(a1 - f1 * (a1 - a0) / (f1 - f0), 0.3 * a1, 3.0 * a1);
                a0 = a1;
                f0 = f1;
                a1 = a2;
                f1 = gap(a1);
            }
            if (std::abs(f1) > 1e-7)
                throw InvalidInput("the paths' Europeans cannot be matched");
        }
        return v;
    }

    /// Exercise at date i, given the swap's value and the state?
    using Policy = std::function<bool(int, double, const Node &)>;

    /// Longstaff-Schwartz on (swap's value, volatility, y), cubic or more.
    Policy longstaff_schwartz(const Market &m, const Paths &pilot, const Simulated &s, double a, const Trade &t, int degree)
    {
        const std::size_t n = pilot.size();
        std::vector<double> later(n, 0.0);
        std::vector<scripting::ExerciseRegression> fits(kDates);
        for (int i = kDates - 1; i >= 0; --i)
        {
            const Bonds b(m, a, i + 1);
            std::vector<double> v(n), rows, gains;
            for (std::size_t q = 0; q < n; ++q)
            {
                const Node &e = s.at(i, q, n);
                v[q] = b.swap(t, e.x, e.y);
                if (v[q] > 0.0 && i < kDates - 1)
                {
                    rows.insert(rows.end(), {v[q], double(e.sigma), double(e.y)});
                    gains.push_back(v[q] - later[q] / e.deflator);
                }
            }
            if (i < kDates - 1)
                fits[i] = scripting::fit_exercise_regression(rows.data(), gains.size(), 3, gains.data(), degree);
            run_in_chunks(&pilot.pool(), n, 4096,
                          [&](std::size_t first, std::size_t last)
                          {
                              for (std::size_t q = first; q < last; ++q)
                              {
                                  const Node &e = s.at(i, q, n);
                                  const double r[3] = {v[q], e.sigma, e.y};
                                  if (v[q] > 0.0 && (i == kDates - 1 || fits[i].gain(r, 3) > 0.0))
                                      later[q] = v[q] * e.deflator;
                              }
                          });
        }
        return [fits](int i, double v, const Node &e)
        {
            const double r[3] = {v, e.sigma, e.y};
            return v > 0.0 && (i == kDates - 1 || fits[i].gain(r, 3) > 0.0);
        };
    }

    Policy threshold(const Rule &rule)
    {
        return [rule](int i, double v, const Node &)
        { return v > 0.0 && v > rule.threshold[i]; };
    }

    std::vector<Bonds> all_bonds(const Market &m, double a)
    {
        std::vector<Bonds> b;
        for (int i = 0; i < kDates; ++i)
            b.emplace_back(m, a, i + 1);
        return b;
    }

    double payoff(const std::vector<Bonds> &b, const Trade &t, const Simulated &s, std::size_t q, std::size_t n, const Policy &p)
    {
        for (int i = 0; i < kDates; ++i)
        {
            const Node &e = s.at(i, q, n);
            const double v = b[i].swap(t, e.x, e.y);
            if (p(i, v, e))
                return v * e.deflator;
        }
        return 0.0;
    }

    /// The gap to an upper bound of the price (Andersen & Broadie 2004): the
    /// martingale of the policy's own value, by simulations inside each path.
    std::array<double, 2> duality_gap(const Market &m, const CheyetteSvParams &p, const Trade &t, const Policy &policy,
                                      int outer, int inner, ThreadPool &pool)
    {
        const std::vector<Bonds> b = all_bonds(m, p.mean_reversion);
        std::vector<CheyetteSvModel::Step> steps;
        for (int i = 0; i < kDates; ++i)
            steps.emplace_back(p, static_cast<std::size_t>(i), 1.0 / kSteps);
        std::vector<double> gaps(outer);
        const auto node = [&](const State &s, int i)
        { return Node{float(s.x), float(s.y), float(s.sigma), float(m.P[i + 1] * std::exp(-s.integral))}; };
        run_in_chunks(&pool, static_cast<std::size_t>(outer), 8,
                      [&](std::size_t first, std::size_t last)
                      {
                          PhiloxGaussianSource source(987654), sub(123456789);
                          const auto run_year = [&](State s, int i, PhiloxGaussianSource &g, double sign)
                          {
                              for (int k = 0; k < kSteps; ++k)
                              {
                                  const double z = sign * g.next(), b1 = sign * g.next(), b2 = sign * g.next();
                                  s = steps[i](s, z, b1, b2);
                              }
                              return s;
                          };
                          // The policy's deflated value from `s` at date i - 1 on.
                          const auto later = [&](const State &from, int i, std::uint64_t key)
                          {
                              double total = 0.0;
                              for (int k = 0; k < inner; ++k)
                              {
                                  sub.set_path((key * 16 + static_cast<std::uint64_t>(i)) * 1048576ULL + static_cast<std::uint64_t>(k / 2));
                                  State s = from;
                                  for (int j = i; j < kDates; ++j)
                                  {
                                      s = run_year(s, j, sub, k % 2 ? -1.0 : 1.0);
                                      const Node e = node(s, j);
                                      const double v = b[j].swap(t, e.x, e.y);
                                      if (policy(j, v, e))
                                      {
                                          total += v * e.deflator;
                                          break;
                                      }
                                  }
                              }
                              return total / inner;
                          };
                          for (std::size_t q = first; q < last; ++q)
                          {
                              source.set_path(q);
                              State s{0.0, 0.0, 0.0, p.sigma0};
                              // V0 cancels: gap = E[max(h - M)], M from 0 at V0.
                              double held = later(s, 0, q), M = 0.0, best = -1e9;
                              const double start = held;
                              for (int i = 0; i < kDates; ++i)
                              {
                                  s = run_year(s, i, source, 1.0);
                                  const Node e = node(s, i);
                                  const double v = b[i].swap(t, e.x, e.y), h = std::max(v, 0.0) * e.deflator;
                                  const double next = i + 1 < kDates ? later(s, i + 1, q) : 0.0;
                                  const double L = policy(i, v, e) ? v * e.deflator : next;
                                  M += L - held;
                                  held = next;
                                  best = std::max(best, h - M);
                              }
                              gaps[q] = best - start;
                          }
                      });
        double s = 0.0, s2 = 0.0;
        for (const double g : gaps)
        {
            s += g;
            s2 += g * g;
        }
        return {s / outer, std::sqrt((s2 / outer - s * s / outer / outer) / outer)};
    }

    // ---- The comparison -----------------------------------------------------

    /// SV's Bermudan under a policy, Hull-White's own on the same normals as a
    /// control, of known price.
    std::array<double, 2> controlled(const Paths &paths, const std::vector<Bonds> &b, const Trade &t, const Simulated &sv,
                                     const Policy &policy, const Simulated &hw, const Rule &rule)
    {
        const std::size_t n = paths.size();
        const Policy own = threshold(rule);
        auto r = paths.mean([&](std::size_t q)
                            { return payoff(b, t, sv, q, n, policy) - payoff(b, t, hw, q, n, own); });
        r[0] += rule.price;
        return r;
    }
} // namespace

namespace
{
    /// Cheyette on the smiles of the nine Europeans, its curvature or its skew
    /// left out on request.
    CheyetteSvCalibration calibrate(const Market &m, double a, int threads, bool coarse, const CheyetteSvCalibration *from = nullptr)
    {
        std::vector<SwaptionSmileQuote> quotes;
        for (int T = 1; T <= kDates; ++T)
            for (const double z : {-1.0, -0.5, 0.0, 0.5, 1.0})
            {
                const double K = m.forward(T) + z * m.atm(T) * std::sqrt(T);
                quotes.push_back({double(T), double(kEnd - T), K, m.smile(T, K)});
            }
        CheyetteSvParams start;
        start.mean_reversion = a;
        start.kappa1 = kKappa1;
        start.kappa2 = kKappa2;
        start.bucket_ends = {1.0, 2.0, 3.0, 5.0};
        start.alpha.assign(5, 0.011);
        start.beta.assign(5, 0.1);
        start.epsilon.assign(5, 0.3);
        if (from)
            start = from->params;
        CheyetteSvCalibrationSettings cs;
        cs.float_frequency = 1;
        cs.transform.steps_per_year = coarse ? 8 : 24;
        cs.transform.vol_points = coarse ? 81 : 161;
        cs.transform.frequencies = coarse ? 32 : 48;
        cs.threads = static_cast<std::size_t>(threads);
        const DiscountCurve curve = m.curve();
        return calibrate_cheyette_sv(curve, curve, start, quotes, cs);
    }

    Vol yearly(const CheyetteSvParams &p)
    {
        Vol v;
        for (int i = 0; i < kDates; ++i)
        {
            const int b = i < 3 ? i : i < 5 ? 3
                                            : 4;
            v.alpha[i] = p.alpha[b];
            v.beta[i] = p.beta[b];
            v.epsilon[i] = p.epsilon[b];
        }
        return v;
    }

    /// What calibrate() finds (mode `fit`, minutes each), for a volatility that
    /// reverts `speed` times as fast as the paper's: 5 buckets.
    struct Fitted
    {
        double speed;
        std::array<double, 5> alpha, beta, epsilon;
    };
    constexpr std::array<Fitted, 4> kFitted{{
        {0.05, {0.010636, 0.010867, 0.011038, 0.011210, 0.010630}, {0.0438, 0.2953, 0.1736, 0.0990, 0.0429}, {0.4153, 0.0010, 0.0010, 0.0675, 0.0010}},
        {0.3, {0.010566, 0.011044, 0.011564, 0.011116, 0.011353}, {0.0449, 0.3575, 0.1500, 0.2800, 0.1208}, {0.5239, 0.0010, 0.0010, 0.5082, 0.0010}},
        {1, {0.010570, 0.011495, 0.011486, 0.012106, 0.011203}, {0.0531, 0.4408, 0.4142, 0.5293, 0.5373}, {0.7277, 0.4214, 0.8279, 0.6528, 1.3020}},
        {2, {0.010697, 0.011743, 0.011675, 0.012859, 0.012047}, {0.0648, 0.5730, 0.7615, 1.0380, 1.0782}, {0.9579, 0.8772, 1.5116, 1.3500, 2.3578}},
    }};

    /// Named results, one value a seed: their mean and standard error.
    class Table
    {
      public:
        void add(const std::string &name, double v)
        {
            for (auto &[n, values] : rows_)
                if (n == name)
                {
                    values.push_back(v);
                    return;
                }
            rows_.push_back({name, {v}});
        }
        void print() const
        {
            for (const auto &[name, v] : rows_)
            {
                double s = 0.0, s2 = 0.0;
                for (const double x : v)
                {
                    s += x;
                    s2 += x * x;
                }
                const double k = static_cast<double>(v.size());
                std::printf("  %-38s %9.2f", name.c_str(), s / k);
                if (v.size() > 1)
                    std::printf(" +- %.2f", std::sqrt(std::max(s2 / k - s * s / k / k, 0.0) / (k - 1)));
                std::printf("\n");
            }
        }

      private:
        std::vector<std::pair<std::string, std::vector<double>>> rows_;
    };
} // namespace

int main(int argc, char **argv)
{
    std::setbuf(stdout, nullptr);
    const std::string what = argc > 1 ? argv[1] : "gap";
    const double speed = argc > 2 ? std::atof(argv[2]) : 1.0;
    const int seeds = argc > 3 ? std::atoi(argv[3]) : 4;
    const std::size_t n = argc > 4 ? std::strtoull(argv[4], nullptr, 10) / 2 * 2 : 200000;
    const int threads = argc > 5 ? std::atoi(argv[5]) : 4;
    const std::vector<double> shifts = argc > 6 ? std::vector<double>{std::atof(argv[6])} : std::vector<double>{0.0};
    kKappa1 *= speed;
    kKappa2 *= speed;
    ThreadPool pool;
    if (threads > 1)
        pool.start(static_cast<std::size_t>(threads - 1));
    const Market m;
    const double a = kReversion;
    CheyetteSvParams fitted;
    if (what == "fit")
    {
        // A coarse fit first: a third of the time in all.
        const CheyetteSvCalibration coarse = calibrate(m, a, threads, true), fit = calibrate(m, a, threads, false, &coarse);
        std::printf("volatility's reversion x %.2f: fit rmse %.2f bp, worst %.2f, %.0f s%s\n", speed, fit.report.rmse, fit.report.worst_residual,
                    coarse.report.wall_time_seconds + fit.report.wall_time_seconds, fit.report.converged ? "" : ", NOT CONVERGED");
        fitted = fit.params;
    }
    else
    {
        const auto f = std::find_if(kFitted.begin(), kFitted.end(), [&](const Fitted &k)
                                    { return k.speed == speed; });
        if (f == kFitted.end())
            throw InvalidInput("no fit stored for that reversion: run `fit`");
        std::printf("volatility's reversion x %.2f\n", speed);
        fitted.alpha.assign(f->alpha.begin(), f->alpha.end());
        fitted.beta.assign(f->beta.begin(), f->beta.end());
        fitted.epsilon.assign(f->epsilon.begin(), f->epsilon.end());
    }
    for (std::size_t i = 0; i < 5; ++i)
        std::printf("  bucket %zu: alpha %.6f beta %+.4f epsilon %.4f\n", i, fitted.alpha[i], fitted.beta[i], fitted.epsilon[i]);
    if (what == "fit")
        return 0;
    const Vol full = yearly(fitted);
    const std::vector<Bonds> b = all_bonds(m, a);

    for (const double shift : shifts)
        for (const bool payer : {true, false})
        {
            const Trade t{payer, m.forward(1) + shift};
            Table out;
            for (int seed = 1; seed <= seeds; ++seed)
            {
                const Paths pilot(200000, static_cast<std::uint64_t>(1000 + seed), pool), paths(n, static_cast<std::uint64_t>(seed), pool);
                const auto european_of = [&](const Simulated &s, int i)
                {
                    return [&, i](std::size_t q)
                    {
                        const Node &e = s.at(i, q, n);
                        return e.deflator * std::max(b[i].swap(t, e.x, e.y), 0.0);
                    };
                };
                const Simulated sv = simulate(m, paths, params(full, a));
                // Hull-White on the smile model's Europeans, twice: the
                // second time on the same normals, whose noise cancels.
                std::array<double, kDates> target{}, seen{};
                for (int i = 0; i < kDates; ++i)
                    target[i] = paths.mean(european_of(sv, i))[0];
                HullWhite hw = match(m, a, t, target);
                Simulated hwp = simulate(m, paths, params(of(hw), a));
                for (int i = 0; i < kDates; ++i)
                    target[i] += european(m, hw, t, i + 1) - paths.mean(european_of(hwp, i))[0];
                hw = match(m, a, t, target);
                hwp = simulate(m, paths, params(of(hw), a));
                for (int i = 0; i < kDates; ++i)
                    seen[i] = paths.mean(european_of(hwp, i))[0];
                const Rule rule = bermudan(m, hw, t);
                const Policy own = threshold(rule);
                out.add("best European", *std::max_element(target.begin(), target.end()) * kBp);
                out.add("Hull-White", rule.price * kBp);
                const auto compare = [&](const std::string &name, const Simulated &s, const Vol &v)
                {
                    const Simulated sp = simulate(m, pilot, params(v, a));
                    const Policy lsm = longstaff_schwartz(m, pilot, sp, a, t, 3);
                    const double best = controlled(paths, b, t, s, lsm, hwp, rule)[0];
                    const double same = controlled(paths, b, t, s, own, hwp, rule)[0];
                    out.add(name + ": gap", (best - rule.price) * kBp);
                    out.add(name + ": of which its rule", (best - same) * kBp);
                    return lsm;
                };
                const Policy lsm = compare("smile", sv, full);
                if (what == "dates")
                    for (int i = 0; i < kDates; ++i)
                    {
                        // Under Hull-White's rule in both models: how often a
                        // date is the one, and what it pays.
                        const auto here = [&](const Simulated &z, bool value)
                        {
                            return paths.mean([&](std::size_t q)
                                              {
                                for (int j = 0; j <= i; ++j)
                                {
                                    const Node &e = z.at(j, q, n);
                                    const double v = b[j].swap(t, e.x, e.y);
                                    if (own(j, v, e))
                                        return j == i ? (value ? v * e.deflator * kBp : 100.0) : 0.0;
                                }
                                return 0.0; })[0];
                        };
                        const std::string d = "date " + std::to_string(i + 1);
                        out.add(d + ": exercised, %, HW", here(hwp, false));
                        out.add(d + ": exercised, %, smile less HW", here(sv, false) - here(hwp, false));
                        out.add(d + ": value, smile less HW", here(sv, true) - here(hwp, true));
                        for (int j = i + 1; j < kDates; ++j)
                        {
                            const auto both = [&](const Simulated &z)
                            {
                                return paths.mean([&](std::size_t q)
                                                  {
                                    const Node &e = z.at(i, q, n);
                                    return b[i].swap(t, e.x, e.y) > rule.threshold[i] ? european_of(z, j)(q) : 0.0; })[0] /
                                       seen[j];
                            };
                            out.add("overlap " + std::to_string(i + 1) + "," + std::to_string(j + 1), 100.0 * (both(sv) - both(hwp)));
                        }
                    }
                if (what == "parts")
                    for (const int part : {0, 1, 2})
                    {
                        Vol half = full;
                        if (part != 1)
                            half.epsilon.fill(0.0);
                        if (part != 0)
                            half.beta.fill(0.0);
                        Simulated s;
                        half = match_paths(m, paths, half, a, t, seen, s);
                        compare(part == 0 ? "skew" : part == 1 ? "curvature"
                                                               : "neither",
                                s, half);
                    }
                if (what == "dual" && seed == 1)
                    out.add("duality gap", duality_gap(m, params(full, a), t, lsm, 2000, 400, pool)[0] * kBp);
                if (what == "reversion")
                {
                    // One sigma, on one European only: what a price given
                    // without its calibration set may hide.
                    for (const int i : {0, 4})
                    {
                        HullWhite flat{a, {}};
                        double lo = 1e-4, hi = 0.05;
                        for (int k = 0; k < 60; ++k)
                        {
                            flat.sigma.fill(0.5 * (lo + hi));
                            (european(m, flat, t, i + 1) > target[i] ? hi : lo) = flat.sigma[0];
                        }
                        out.add("Hull-White, one sigma on European " + std::to_string(i + 1), bermudan(m, flat, t).price * kBp);
                    }
                    for (const double a2 : {-0.02, 0.0, 0.01, 0.04, 0.06, 0.08, 0.10})
                        out.add("Hull-White, a = " + std::to_string(a2).substr(0, 6), bermudan(m, match(m, a2, t, target), t).price * kBp);
                }
            }
            std::printf("%s struck at %.3f %%\n", payer ? "payer" : "receiver", 100.0 * t.strike);
            out.print();
        }
}
