#include "quantModeling/engines/analytic/variance_swap.hpp"

#include "quantModeling/models/equity/jump_diffusion.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace quantModeling
{
    namespace
    {
        constexpr Real kPi = 3.14159265358979323846;

        // ── stable exponential integrals ─────────────────────────────────

        /// (1 - e^{-x}) / x.
        Real phi1(Real x)
        {
            return x == 0.0 ? 1.0 : -std::expm1(-x) / x;
        }

        /// (x - 1 + e^{-x}) / x^2 = sum_n (-x)^n / (n + 2)!, by its series
        /// below 1 (the closed form cancels there).
        Real phi2(Real x)
        {
            if (x >= 1.0)
                return (x + std::expm1(-x)) / (x * x);
            Real term = 0.5, sum = 0.5;
            for (int n = 0; n < 60 && std::abs(term) > 1e-18 * sum; ++n)
            {
                term *= -x / static_cast<Real>(n + 3);
                sum += term;
            }
            return sum;
        }

        /// (1 - e^{-x} - x e^{-x}) / x^2 = sum_j (j + 1) (-x)^j / (j + 2)!.
        Real psi(Real x)
        {
            if (x >= 1.0)
                return (-std::expm1(-x) - x * std::exp(-x)) / (x * x);
            Real f = 0.5, sum = 0.5;
            for (int j = 1; j < 60 && std::abs(f) * j > 1e-18 * sum; ++j)
            {
                f *= -x / static_cast<Real>(j + 2);
                sum += static_cast<Real>(j + 1) * f;
            }
            return sum;
        }

        /// log E[exp(-c X^2)] for X ~ N(m, v).
        Real gaussian_square_log_laplace(Real m, Real v, Real c)
        {
            const Real d = 2.0 * c * v;
            return -c * m * m / (1.0 + d) - 0.5 * std::log1p(d);
        }

        // ── the terms of a swap ──────────────────────────────────────────

        /// What a variance or volatility swap fixes: its schedule (empty:
        /// continuous), its annualisation A, its realised sum R and the known
        /// part c of its straddling return.
        struct Terms
        {
            Time T = 0.0;
            std::vector<Time> dates;
            Real scale = 0.0;
            Real realised = 0.0;
            Real straddle = 0.0;
            bool discrete() const { return !dates.empty(); }
        };

        template <class Swap>
        Terms terms_of(const Swap &vs, const char *name, Real spot)
        {
            const std::string who(name);
            if (!(vs.maturity > 0.0))
                throw InvalidInput(who + ": maturity must be > 0");
            if (vs.notional == 0.0)
                throw InvalidInput(who + ": notional must be non-zero");
            if (!(vs.realised_sum_sq >= 0.0) || !std::isfinite(vs.realised_sum_sq))
                throw InvalidInput(who + ": the realised sum of squares must be finite and >= 0");
            if (!(vs.last_fixing >= 0.0) || !std::isfinite(vs.last_fixing))
                throw InvalidInput(who + ": the last fixing must be finite and >= 0 (0: none)");
            if (!(vs.annualisation >= 0.0) || !std::isfinite(vs.annualisation))
                throw InvalidInput(who + ": the annualisation must be finite and >= 0 (0: 1 / maturity)");
            Terms t;
            t.T = vs.maturity;
            if (!vs.observation_dates.empty())
            {
                t.dates = vs.observation_dates;
                std::sort(t.dates.begin(), t.dates.end());
                t.dates.erase(std::unique(t.dates.begin(), t.dates.end()), t.dates.end());
                if (!(t.dates.front() > 0.0) || t.dates.back() > t.T * (1.0 + 1e-12))
                    throw InvalidInput(who + ": observation dates must lie in (0, maturity]");
            }
            const bool seasoned = vs.realised_sum_sq > 0.0 || vs.last_fixing > 0.0;
            if (seasoned && vs.annualisation == 0.0)
                throw InvalidInput(who + ": a seasoned swap needs its annualisation (1 / its whole observation "
                                         "period, or 252 / n), not 1 / the time left");
            if (vs.last_fixing > 0.0 && !t.discrete())
                throw InvalidInput(who + ": a continuously monitored swap has no last fixing (its realised part "
                                         "is all in the realised sum of squares)");
            t.scale = vs.annualisation > 0.0 ? vs.annualisation : 1.0 / t.T;
            t.realised = vs.realised_sum_sq;
            t.straddle = vs.last_fixing > 0.0 ? std::log(spot / vs.last_fixing) : 0.0;
            return t;
        }

        // ── what an engine reads of a model ──────────────────────────────

        /// The law of the ln-returns: the moments of the diffusion part over
        /// [s, t] (its drift r - q - lambda k included), its expected
        /// integrated variance and the transform of it, and the jumps.
        struct Law
        {
            LogNormalJumps jumps;
            std::function<std::pair<Real, Real>(Time, Time)> diffusion_moments;
            std::function<Real(Time)> expected_integrated_variance;
            std::function<Real(Time, Real)> integrated_variance_log_laplace; ///< log E e^{-s int_0^T v}
            /// >= 0: the diffusion part is Black-Scholes at this vol, its
            /// returns Gaussian (the discrete volatility swap's transform).
            Real gaussian_vol = -1.0;
            Real gaussian_drift = 0.0; ///< r - q - sigma^2 / 2 - lambda k
            std::string name;
        };

        Law black_scholes_law(Real r, Real q, Real sigma, const LogNormalJumps &j, std::string name)
        {
            Law law;
            law.jumps = j;
            const Real mu = r - q - 0.5 * sigma * sigma - j.compensator();
            law.diffusion_moments = [=](Time s, Time t)
            {
                const Real D = t - s;
                return std::pair<Real, Real>{mu * D, sigma * sigma * D + mu * mu * D * D};
            };
            law.expected_integrated_variance = [=](Time T)
            { return sigma * sigma * T; };
            law.integrated_variance_log_laplace = [=](Time T, Real s)
            { return -s * sigma * sigma * T; };
            law.gaussian_vol = sigma;
            law.gaussian_drift = mu;
            law.name = std::move(name);
            return law;
        }

        /// Heston's ln-return over [s, t], X = mu D - I / 2 + M with
        /// I = int_s^t v, M = int sqrt(v) dW1, from the first two moments of
        /// v: E[v_u] = theta + (v0 - theta) e^{-kappa u}, Var v_u = c0 +
        /// c1 e^{-kappa u} + c2 e^{-2 kappa u} and Cov(v_u, v_w) =
        /// e^{-kappa (w - u)} Var v_u (u <= w). In closed form, with
        /// x = kappa D:
        ///   E[I]   = theta D + (v0 - theta) e^{-kappa s} D phi1(x),
        ///   Var I  = 2 D^2 (c0 phi2(x) + C1 psi(x) + C2 phi1(x)^2 / 2),
        ///   E[I M] = rho xi D^2 (theta phi2(x) + (v0 - theta) e^{-kappa s} psi(x)),
        /// (C1 = c1 e^{-kappa s}, C2 = c2 e^{-2 kappa s}); the last one is
        /// rho / xi Cov(I, v_t - v_s + kappa I), the M of W2. Then E[M^2] =
        /// E[I] and E[X^2] = mu^2 D^2 - mu D E[I] + E[I^2] / 4 + E[I] - E[I M].
        Law heston_law(Real r, Real q, const HestonParams &p, const LogNormalJumps &j, std::string name)
        {
            Law law;
            law.jumps = j;
            const Real mu = r - q - j.compensator();
            const Real k = p.kappa, th = p.theta, a = p.v0 - p.theta, xi2 = p.xi * p.xi;
            const Real c0 = th * xi2 / (2.0 * k), c1 = a * xi2 / k, c2 = (0.5 * th - p.v0) * xi2 / k;
            law.diffusion_moments = [=](Time s, Time t)
            {
                const Real D = t - s, x = k * D, es = std::exp(-k * s);
                const Real f1 = phi1(x), f2 = phi2(x), g = psi(x);
                const Real EI = th * D + a * es * D * f1;
                const Real varI = 2.0 * D * D * (c0 * f2 + c1 * es * g + 0.5 * c2 * es * es * f1 * f1);
                const Real EIM = p.rho * p.xi * D * D * (th * f2 + a * es * g);
                const Real second = mu * mu * D * D - mu * D * EI + 0.25 * (EI * EI + varI) + EI - EIM;
                return std::pair<Real, Real>{mu * D - 0.5 * EI, second};
            };
            law.expected_integrated_variance = [=](Time T)
            { return th * T + a * T * phi1(k * T); };
            // E exp(-s int_0^T v) = exp(A - B v0), CIR's bond price with the
            // rate s v: gamma = sqrt(kappa^2 + 2 xi^2 s), g = gamma - kappa,
            // B = 2 s (1 - e^{-gamma T}) / (gamma + kappa + g e^{-gamma T}),
            // A = (2 kappa theta / xi^2) (-g T / 2 - log(1 - g (1 - e^{-gamma T}) / (2 gamma))),
            // written so that nothing cancels as s -> 0.
            law.integrated_variance_log_laplace = [=](Time T, Real s)
            {
                const Real gamma = std::sqrt(k * k + 2.0 * xi2 * s);
                const Real gm = 2.0 * xi2 * s / (gamma + k);
                const Real e = std::exp(-gamma * T), em = -std::expm1(-gamma * T);
                const Real B = 2.0 * s * em / (gamma + k + gm * e);
                const Real A = 2.0 * k * th / xi2 * (-0.5 * gm * T - std::log1p(-gm * em / (2.0 * gamma)));
                return A - B * p.v0;
            };
            law.name = std::move(name);
            return law;
        }

        // ── variance ─────────────────────────────────────────────────────

        /// E[sum of the squared returns to come], the straddling one with
        /// its known part c: E[(c + X + J)^2] = c^2 + 2 c E[X + J] + E[X^2] +
        /// 2 E[X] E[J] + E[J^2], the jumps independent of the diffusion.
        Real expected_future_sum(const Terms &t, const Law &law)
        {
            const LogNormalJumps &j = law.jumps;
            const Real jump_square = j.mean * j.mean + j.vol * j.vol;
            if (!t.discrete())
                return law.expected_integrated_variance(t.T) + j.intensity * t.T * jump_square;
            Real sum = 0.0, prev = 0.0;
            for (std::size_t i = 0; i < t.dates.size(); ++i)
            {
                const Time dt = t.dates[i] - prev;
                const auto [EX, EX2] = law.diffusion_moments(prev, t.dates[i]);
                const Real EJ = j.intensity * dt * j.mean;
                const Real EJ2 = j.intensity * dt * jump_square + EJ * EJ;
                const Real c = i == 0 ? t.straddle : 0.0;
                sum += c * c + 2.0 * c * (EX + EJ) + EX2 + 2.0 * EX * EJ + EJ2;
                prev = t.dates[i];
            }
            return sum;
        }

        Real fair_variance(const Terms &t, const Law &law)
        {
            return t.scale * (t.realised + expected_future_sum(t, law));
        }

        // ── volatility ───────────────────────────────────────────────────

        /// log E[e^{-s F}], F the future sum of squared returns.
        Real future_log_laplace(const Terms &t, const Law &law, Real s)
        {
            const LogNormalJumps &j = law.jumps;
            if (!t.discrete())
                return law.integrated_variance_log_laplace(t.T, s) +
                       j.intensity * t.T * std::expm1(gaussian_square_log_laplace(j.mean, j.vol * j.vol, s));
            // each return: given k jumps, N(c + mu dt + k a, sigma^2 dt + k b^2);
            // E[e^{-s X^2}] - 1 summed term by term, so that it keeps its digits
            const Real sigma2 = law.gaussian_vol * law.gaussian_vol;
            Real total = 0.0, prev = 0.0;
            for (std::size_t i = 0; i < t.dates.size(); ++i)
            {
                const Time dt = t.dates[i] - prev;
                const Real c = i == 0 ? t.straddle : 0.0;
                const Real m = j.intensity * dt;
                Real pk = std::exp(-m), minus_one = 0.0, level = 0.0;
                for (int n = 0; n < 400; ++n)
                {
                    const Real kn = static_cast<Real>(n);
                    const Real g = gaussian_square_log_laplace(c + law.gaussian_drift * dt + kn * j.mean,
                                                               sigma2 * dt + kn * j.vol * j.vol, s);
                    minus_one += pk * std::expm1(g);
                    level += pk * std::exp(g);
                    if (m == 0.0 || (kn > m && pk < 1e-20))
                        break;
                    pk *= m / (kn + 1.0);
                }
                // near s = 0 the digits are in E - 1; far out, E itself (the
                // Poisson weights sum to 1 only to rounding)
                total += minus_one > -0.5 ? std::log1p(minus_one) : std::log(level);
                prev = t.dates[i];
            }
            return total;
        }

        /// E[sqrt(Y)], Y = A (R + F), by E[sqrt(Y)] = (1 / sqrt(pi))
        /// int_0^inf (1 - E e^{-u^2 Y}) u^{-2} du, u = e^y: the integrand
        /// (1 - L(e^{2y})) e^{-y} behaves as E[Y] e^{y} on the left and
        /// e^{-y} on the right; the trapezoidal rule at step 0.1 on the
        /// range where it exceeds 1e-18 sqrt(E[Y]) (its error falls as
        /// e^{-pi^2 / (2 h)}, L being analytic for Re s > 0).
        Real fair_volatility(const Terms &t, const Law &law)
        {
            const Real mean = fair_variance(t, law);
            if (!(mean > 0.0))
                return 0.0;
            const Real h = 0.1, floor = std::log(1e-18);
            const Real y_lo = floor - 0.5 * std::log(mean), y_hi = -floor - 0.5 * std::log(mean);
            const int n = static_cast<int>(std::ceil((y_hi - y_lo) / h));
            Real sum = 0.0;
            for (int i = 0; i <= n; ++i)
            {
                const Real y = y_lo + h * static_cast<Real>(i);
                const Real s = std::exp(2.0 * y);
                const Real log_l = -s * t.scale * t.realised + future_log_laplace(t, law, s * t.scale);
                sum += -std::expm1(log_l) * std::exp(-y);
            }
            return h * sum / std::sqrt(kPi);
        }

        std::string describe(const char *engine, const Law &law, const Terms &t, const char *what, Real value)
        {
            std::ostringstream out;
            out.precision(10);
            out << engine << " (" << law.name << ", " << (t.discrete() ? "discrete" : "continuous") << ", " << what
                << "=" << value;
            if (t.realised > 0.0 || t.straddle != 0.0)
                out << ", seasoned: realised " << t.scale * t.realised << " of the annualised variance";
            out << ")";
            return out.str();
        }

        PricingResult variance_result(const VarianceSwap &vs, const Law &law, Real spot, Real df, const char *engine)
        {
            const Terms t = terms_of(vs, "VarianceSwap", spot);
            const Real fair = fair_variance(t, law);
            PricingResult out;
            out.npv = vs.notional * (fair - vs.strike_var) * df;
            out.diagnostics = describe(engine, law, t, "fair_var", fair);
            return out;
        }

        PricingResult volatility_result(const VolatilitySwap &vs, const Law &law, Real spot, Real df,
                                        const char *engine)
        {
            const Terms t = terms_of(vs, "VolatilitySwap", spot);
            if (t.discrete() && law.gaussian_vol < 0.0)
                throw UnsupportedInstrument(std::string(engine) +
                                            ": a discretely monitored volatility swap under stochastic variance "
                                            "has no transform here; price it by Monte Carlo (the volatility-swap "
                                            "template)");
            const Real fair = fair_volatility(t, law);
            PricingResult out;
            out.npv = vs.notional * (fair - vs.strike_vol) * df;
            out.diagnostics = describe(engine, law, t, "fair_vol", fair);
            return out;
        }

        Law black_scholes_law_of(const ILocalVolModel &m)
        {
            return black_scholes_law(m.rate_r(), m.yield_q(), m.vol_sigma(), {}, "BS");
        }

        Law bates_law_of(const BatesModel &m)
        {
            return heston_law(m.rate, m.dividend, m.heston, m.jumps, m.jumps.intensity > 0.0 ? "Bates" : "Heston");
        }

        Law merton_law_of(const MertonJumpDiffusionModel &m)
        {
            return black_scholes_law(m.rate, m.dividend, m.sigma, m.jumps, "Merton");
        }
    } // namespace

    // Continuous monitoring: the fair variance is sigma^2. On a schedule
    // t_1 < ... < t_n each ln-return is N(mu dt, sigma^2 dt) with
    // mu = r - q - sigma^2 / 2, so the fair variance is exactly
    // (1/T) sum (sigma^2 dt_i + mu^2 dt_i^2) (#504).
    void VarianceSwapAnalyticEngine::visit(const VarianceSwap &vs)
    {
        const auto &m = require_model<ILocalVolModel>("VarianceSwapAnalyticEngine");
        res_ = variance_result(vs, black_scholes_law_of(m), m.spot0(), m.discount_curve().discount(vs.maturity),
                               "VarianceSwapAnalyticEngine");
    }

    void VarianceSwapAnalyticEngine::visit(const VolatilitySwap &vs)
    {
        const auto &m = require_model<ILocalVolModel>("VarianceSwapAnalyticEngine");
        res_ = volatility_result(vs, black_scholes_law_of(m), m.spot0(), m.discount_curve().discount(vs.maturity),
                                 "VarianceSwapAnalyticEngine");
    }

    void HestonVarianceSwapAnalyticEngine::visit(const VarianceSwap &vs)
    {
        const auto &m = require_model<BatesModel>("HestonVarianceSwapAnalyticEngine");
        res_ = variance_result(vs, bates_law_of(m), m.spot, std::exp(-m.rate * vs.maturity),
                               "HestonVarianceSwapAnalyticEngine");
    }

    void HestonVarianceSwapAnalyticEngine::visit(const VolatilitySwap &vs)
    {
        const auto &m = require_model<BatesModel>("HestonVarianceSwapAnalyticEngine");
        res_ = volatility_result(vs, bates_law_of(m), m.spot, std::exp(-m.rate * vs.maturity),
                                 "HestonVarianceSwapAnalyticEngine");
    }

    void MertonVarianceSwapAnalyticEngine::visit(const VarianceSwap &vs)
    {
        const auto &m = require_model<MertonJumpDiffusionModel>("MertonVarianceSwapAnalyticEngine");
        res_ = variance_result(vs, merton_law_of(m), m.spot, std::exp(-m.rate * vs.maturity),
                               "MertonVarianceSwapAnalyticEngine");
    }

    void MertonVarianceSwapAnalyticEngine::visit(const VolatilitySwap &vs)
    {
        const auto &m = require_model<MertonJumpDiffusionModel>("MertonVarianceSwapAnalyticEngine");
        res_ = volatility_result(vs, merton_law_of(m), m.spot, std::exp(-m.rate * vs.maturity),
                                 "MertonVarianceSwapAnalyticEngine");
    }

} // namespace quantModeling
