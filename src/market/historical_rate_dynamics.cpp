#include "quantModeling/market/historical_rate_dynamics.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{
    namespace
    {
        constexpr std::size_t kMinObservations = 30;

        void require_series(const std::vector<Real> &rates, Time dt)
        {
            if (rates.size() < kMinObservations)
                throw InvalidInput("historical rate dynamics: at least 30 observations are required");
            if (!(dt > 0.0) || !std::isfinite(dt))
                throw InvalidInput("historical rate dynamics: the time step must be > 0");
            for (const Real r : rates)
                if (!std::isfinite(r))
                    throw InvalidInput("historical rate dynamics: the series holds a non-finite value");
        }
    } // namespace

    Time HistoricalRateDynamics::half_life() const
    {
        return std::log(2.0) / mean_reversion;
    }

    void HistoricalRateDynamics::validate() const
    {
        if (!(mean_reversion > 0.0) || !std::isfinite(mean_reversion))
            throw InvalidInput("historical rate dynamics: the mean reversion must be > 0");
        if (!(sigma > 0.0) || !std::isfinite(sigma))
            throw InvalidInput("historical rate dynamics: sigma must be > 0");
        if (!std::isfinite(long_run_rate))
            throw InvalidInput("historical rate dynamics: the long-run rate must be finite");
    }

    HistoricalRateDynamics::Step HistoricalRateDynamics::step(Time dt) const
    {
        const Real b = std::exp(-mean_reversion * dt);
        // 1 - b² loses its digits when the rate hardly reverts over the step.
        const Real sd = mean_reversion * dt > 1e-7
                            ? sigma * std::sqrt((1.0 - b * b) / (2.0 * mean_reversion))
                            : sigma * std::sqrt(mean_reversion > 0.0
                                                    ? -std::expm1(-2.0 * mean_reversion * dt) / (2.0 * mean_reversion)
                                                    : dt);
        return {b, mean_reversion > 0.0 ? long_run_rate * (1.0 - b) : 0.0, sd};
    }

    namespace
    {
        using Matrix3 = std::array<std::array<Real, 3>, 3>;

        /// ∫_0^dt e^{-κ u} du.
        Real decayed(Real kappa, Time dt)
        {
            return kappa > 0.0 ? -std::expm1(-kappa * dt) / kappa : dt;
        }

        /// Lower triangular L with L Lᵀ = m.
        /// @throws InvalidInput unless m is positive definite.
        Matrix3 cholesky3(const Matrix3 &m, const char *what)
        {
            Matrix3 l{};
            for (std::size_t i = 0; i < 3; ++i)
                for (std::size_t j = 0; j <= i; ++j)
                {
                    Real sum = m[i][j];
                    for (std::size_t k = 0; k < j; ++k)
                        sum -= l[i][k] * l[j][k];
                    if (i != j)
                    {
                        l[i][j] = sum / l[j][j];
                        continue;
                    }
                    if (!(sum > 1e-12 * m[i][i]))
                        throw InvalidInput(what);
                    l[i][i] = std::sqrt(sum);
                }
            return l;
        }

        /// The inverse of a symmetric positive definite matrix of size n,
        /// row by row, by Gauss-Jordan without pivoting.
        std::vector<Real> inverse(std::vector<Real> a, std::size_t n)
        {
            std::vector<Real> inv(n * n, 0.0);
            for (std::size_t i = 0; i < n; ++i)
                inv[i * n + i] = 1.0;
            for (std::size_t c = 0; c < n; ++c)
            {
                const Real pivot = a[c * n + c];
                if (!(pivot > 0.0) || !std::isfinite(pivot))
                    throw InvalidInput("historical currency dynamics: the regression is degenerate (a constant "
                                       "series, or two that move as one)");
                for (std::size_t j = 0; j < n; ++j)
                {
                    a[c * n + j] /= pivot;
                    inv[c * n + j] /= pivot;
                }
                for (std::size_t i = 0; i < n; ++i)
                {
                    const Real factor = a[i * n + c];
                    if (i == c || factor == 0.0)
                        continue;
                    for (std::size_t j = 0; j < n; ++j)
                    {
                        a[i * n + j] -= factor * a[c * n + j];
                        inv[i * n + j] -= factor * inv[c * n + j];
                    }
                }
            }
            return inv;
        }

        constexpr const char *kCorrelations =
            "historical currency dynamics: the three correlations are not those of a positive definite matrix";

        /// One fit of the three equations, each rate reverting or not.
        struct Fit
        {
            std::array<Real, 2> b{1.0, 1.0}, c{0.0, 0.0}; ///< c on the centred regressor
            std::array<Real, 2> b_error{0.0, 0.0}, c_error{0.0, 0.0};
            Real m = 0.0, m_error = 0.0;
            Matrix3 residual{};
        };

        /**
         * Iterated generalised least squares. The regressor of a rate is
         * centred, r_k − r̄: its coefficient and the intercept are then nearly
         * uncorrelated, and the intercept is the mean move from r̄.
         */
        Fit fit_equations(const std::array<std::vector<Real>, 3> &moves, const std::array<std::vector<Real>, 2> &levels,
                          const std::array<bool, 2> &reverts)
        {
            const std::size_t n = moves[0].size();
            // The columns: (equation, regressor), the constant being null.
            struct Column
            {
                std::size_t equation;
                const std::vector<Real> *regressor;
            };
            std::vector<Column> columns;
            for (std::size_t e = 0; e < 2; ++e)
                if (reverts[e])
                {
                    columns.push_back({e, nullptr});
                    columns.push_back({e, &levels[e]});
                }
            columns.push_back({2, nullptr});
            const std::size_t K = columns.size();
            const auto product = [n](const std::vector<Real> *a, const std::vector<Real> *b)
            {
                Real sum = 0.0;
                for (std::size_t k = 0; k < n; ++k)
                    sum += (a ? (*a)[k] : 1.0) * (b ? (*b)[k] : 1.0);
                return sum;
            };
            std::vector<Real> gram(K * K), against(K * 3);
            for (std::size_t i = 0; i < K; ++i)
            {
                for (std::size_t j = 0; j < K; ++j)
                    gram[i * K + j] = product(columns[i].regressor, columns[j].regressor);
                for (std::size_t e = 0; e < 3; ++e)
                    against[i * 3 + e] = product(columns[i].regressor, &moves[e]);
            }
            const std::array<Real, 3> regressors{reverts[0] ? 2.0 : 0.0, reverts[1] ? 2.0 : 0.0, 1.0};

            // Starts from least squares, equation by equation.
            Matrix3 residual{};
            for (std::size_t e = 0; e < 3; ++e)
                residual[e][e] = 1.0;
            std::vector<Real> beta(K), covariance;
            for (int iteration = 0; iteration < 200; ++iteration)
            {
                std::vector<Real> flat(9);
                for (std::size_t i = 0; i < 9; ++i)
                    flat[i] = residual[i / 3][i % 3];
                const std::vector<Real> weight = inverse(flat, 3);
                std::vector<Real> normal(K * K), right(K, 0.0);
                for (std::size_t i = 0; i < K; ++i)
                {
                    for (std::size_t j = 0; j < K; ++j)
                        normal[i * K + j] = weight[columns[i].equation * 3 + columns[j].equation] * gram[i * K + j];
                    for (std::size_t e = 0; e < 3; ++e)
                        right[i] += weight[columns[i].equation * 3 + e] * against[i * 3 + e];
                }
                covariance = inverse(normal, K);
                for (std::size_t i = 0; i < K; ++i)
                {
                    beta[i] = 0.0;
                    for (std::size_t j = 0; j < K; ++j)
                        beta[i] += covariance[i * K + j] * right[j];
                }
                std::array<std::vector<Real>, 3> e = moves;
                for (std::size_t i = 0; i < K; ++i)
                    for (std::size_t k = 0; k < n; ++k)
                        e[columns[i].equation][k] -= beta[i] * (columns[i].regressor ? (*columns[i].regressor)[k] : 1.0);
                Matrix3 next{};
                Real change = 0.0;
                for (std::size_t i = 0; i < 3; ++i)
                    for (std::size_t j = 0; j < 3; ++j)
                    {
                        // The degrees of freedom of each equation.
                        const Real count = static_cast<Real>(n);
                        next[i][j] = product(&e[i], &e[j]) /
                                     std::sqrt((count - regressors[i]) * (count - regressors[j]));
                    }
                for (std::size_t i = 0; i < 3; ++i)
                {
                    if (!(next[i][i] > 0.0))
                        throw InvalidInput("historical currency dynamics: a series is constant");
                    for (std::size_t j = 0; j < 3; ++j)
                        change = std::max(change, std::abs(next[i][j] - residual[i][j]) /
                                                      std::sqrt(next[i][i] * next[j][j]));
                }
                residual = next;
                if (change < 1e-12)
                    break;
            }

            Fit out;
            out.residual = residual;
            for (std::size_t i = 0; i < K; ++i)
            {
                const std::size_t e = columns[i].equation;
                const Real error = std::sqrt(covariance[i * K + i]);
                if (e == 2)
                {
                    out.m = beta[i];
                    out.m_error = error;
                }
                else if (columns[i].regressor == nullptr)
                {
                    out.c[e] = beta[i];
                    out.c_error[e] = error;
                }
                else
                {
                    out.b[e] = 1.0 + beta[i]; // the moves are regressed, not the next levels
                    out.b_error[e] = error;
                }
            }
            return out;
        }
    } // namespace

    void HistoricalCurrencyDynamics::validate() const
    {
        for (const HistoricalRateDynamics *rate : {&domestic, &foreign})
        {
            if (!(rate->mean_reversion >= 0.0) || !std::isfinite(rate->mean_reversion))
                throw InvalidInput("historical currency dynamics: a mean reversion must be >= 0");
            if (!(rate->sigma > 0.0) || !std::isfinite(rate->sigma))
                throw InvalidInput("historical currency dynamics: the volatility of a rate must be > 0");
            if (!std::isfinite(rate->long_run_rate))
                throw InvalidInput("historical currency dynamics: a long-run rate must be finite");
        }
        if (!(spot_volatility > 0.0) || !std::isfinite(spot_volatility) || !std::isfinite(spot_drift))
            throw InvalidInput("historical currency dynamics: the exchange rate needs a finite drift and a "
                               "volatility > 0");
        cholesky3({{{1.0, domestic_foreign, domestic_spot},
                    {domestic_foreign, 1.0, foreign_spot},
                    {domestic_spot, foreign_spot, 1.0}}},
                  kCorrelations);
    }

    std::array<std::array<Real, 3>, 3> HistoricalCurrencyDynamics::cholesky(Time dt) const
    {
        const Real a_d = domestic.mean_reversion, a_f = foreign.mean_reversion;
        const Real first = domestic.step(dt).sd, second = foreign.step(dt).sd;
        const Real rates = domestic_foreign * domestic.sigma * foreign.sigma * decayed(a_d + a_f, dt);
        const Real with_d = domestic_spot * domestic.sigma * spot_volatility * decayed(a_d, dt);
        const Real with_f = foreign_spot * foreign.sigma * spot_volatility * decayed(a_f, dt);
        Matrix3 l = cholesky3({{{first * first, rates, with_d},
                                {rates, second * second, with_f},
                                {with_d, with_f, spot_volatility * spot_volatility * dt}}},
                              kCorrelations);
        l[0][0] = first; // to the bit: the rate moves as it does alone
        return l;
    }

    HistoricalCurrencyEstimate estimate_historical_currency_dynamics(const std::vector<Real> &domestic,
                                                                     const std::vector<Real> &foreign,
                                                                     const std::vector<Real> &spot, Time dt)
    {
        for (const std::vector<Real> *series : {&domestic, &foreign, &spot})
            require_series(*series, dt);
        if (domestic.size() != foreign.size() || domestic.size() != spot.size())
            throw InvalidInput("historical currency dynamics: the three series must have the same dates");
        for (const Real s : spot)
            if (!(s > 0.0))
                throw InvalidInput("historical currency dynamics: the exchange rate must be > 0");

        const std::size_t n = domestic.size() - 1;
        std::array<std::vector<Real>, 3> moves;
        std::array<std::vector<Real>, 2> levels;
        std::array<Real, 2> mean{0.0, 0.0};
        const std::array<const std::vector<Real> *, 2> rates{&domestic, &foreign};
        for (std::size_t e = 0; e < 2; ++e)
        {
            for (std::size_t k = 0; k < n; ++k)
                mean[e] += (*rates[e])[k] / static_cast<Real>(n);
            for (std::size_t k = 0; k < n; ++k)
            {
                levels[e].push_back((*rates[e])[k] - mean[e]);
                moves[e].push_back((*rates[e])[k + 1] - (*rates[e])[k]);
            }
        }
        for (std::size_t k = 0; k < n; ++k)
            moves[2].push_back(std::log(spot[k + 1] / spot[k]));

        // A rate stops reverting for good once the sample does not show it:
        // three fits at most.
        std::array<bool, 2> reverts{true, true};
        Fit fit = fit_equations(moves, levels, reverts);
        for (int pass = 0; pass < 2; ++pass)
        {
            bool dropped = false;
            for (std::size_t e = 0; e < 2; ++e)
                // a = -ln(b) / dt against its error b_error / (b dt).
                if (reverts[e] && !(fit.b[e] > 0.0 && fit.b[e] < 1.0 && -std::log(fit.b[e]) * fit.b[e] >= fit.b_error[e]))
                {
                    if (fit.b[e] <= 0.0)
                        throw InvalidInput("historical currency dynamics: a rate that oscillates from one "
                                           "observation to the next is not a mean-reverting diffusion");
                    reverts[e] = false;
                    dropped = true;
                }
            if (!dropped)
                break;
            fit = fit_equations(moves, levels, reverts);
        }

        HistoricalCurrencyEstimate out;
        out.observations = domestic.size();
        out.domestic_reverts = reverts[0];
        out.foreign_reverts = reverts[1];
        const Real count = static_cast<Real>(n);
        const std::array<HistoricalRateDynamics *, 2> into{&out.dynamics.domestic, &out.dynamics.foreign};
        const std::array<std::array<Real *, 3>, 2> errors{
            {{&out.domestic_mean_reversion_error, &out.domestic_long_run_rate_error, &out.domestic_sigma_error},
             {&out.foreign_mean_reversion_error, &out.foreign_long_run_rate_error, &out.foreign_sigma_error}}};
        for (std::size_t e = 0; e < 2; ++e)
        {
            const Real b = fit.b[e];
            if (reverts[e])
            {
                into[e]->mean_reversion = -std::log(b) / dt;
                // r̄ moves by c on average: θ = r̄ + c / (1 − b).
                into[e]->long_run_rate = mean[e] + fit.c[e] / (1.0 - b);
                *errors[e][0] = fit.b_error[e] / (b * dt);
                // Delta method, the two coefficients being nearly uncorrelated.
                *errors[e][1] = std::hypot(fit.c_error[e], fit.c[e] / (1.0 - b) * fit.b_error[e]) / (1.0 - b);
            }
            into[e]->sigma = std::sqrt(fit.residual[e][e] / decayed(2.0 * into[e]->mean_reversion, dt));
            *errors[e][2] = into[e]->sigma / std::sqrt(2.0 * count);
        }
        HistoricalCurrencyDynamics &d = out.dynamics;
        d.spot_volatility = std::sqrt(fit.residual[2][2] / dt);
        d.spot_drift = fit.m / dt + 0.5 * d.spot_volatility * d.spot_volatility;
        out.spot_volatility_error = d.spot_volatility / std::sqrt(2.0 * count);
        out.spot_drift_error = fit.m_error / dt;
        const Real a_d = d.domestic.mean_reversion, a_f = d.foreign.mean_reversion;
        d.domestic_foreign = fit.residual[0][1] / (d.domestic.sigma * d.foreign.sigma * decayed(a_d + a_f, dt));
        d.domestic_spot = fit.residual[0][2] / (d.domestic.sigma * d.spot_volatility * decayed(a_d, dt));
        d.foreign_spot = fit.residual[1][2] / (d.foreign.sigma * d.spot_volatility * decayed(a_f, dt));
        d.validate();
        return out;
    }

    HistoricalRateEstimate estimate_historical_rate_dynamics(const std::vector<Real> &rates, Time dt)
    {
        require_series(rates, dt);
        const std::size_t n = rates.size() - 1; // pairs (r_k, r_{k+1})
        const Real count = static_cast<Real>(n);

        Real mean_x = 0.0, mean_y = 0.0;
        for (std::size_t k = 0; k < n; ++k)
        {
            mean_x += rates[k];
            mean_y += rates[k + 1];
        }
        mean_x /= count;
        mean_y /= count;
        Real sxx = 0.0, sxy = 0.0;
        for (std::size_t k = 0; k < n; ++k)
        {
            sxx += (rates[k] - mean_x) * (rates[k] - mean_x);
            sxy += (rates[k] - mean_x) * (rates[k + 1] - mean_y);
        }
        if (!(sxx > 0.0))
            throw InvalidInput("historical rate dynamics: the series is constant");

        const Real b = sxy / sxx;
        if (!(b > 0.0 && b < 1.0))
            throw InvalidInput(
                "historical rate dynamics: no measurable mean reversion in this sample (the rate "
                "behaves like a random walk over it); use a longer history or fix the mean reversion");
        const Real intercept = mean_y - b * mean_x;
        Real residual = 0.0;
        for (std::size_t k = 0; k < n; ++k)
        {
            const Real e = rates[k + 1] - intercept - b * rates[k];
            residual += e * e;
        }
        const Real residual_variance = residual / (count - 2.0);

        HistoricalRateEstimate out;
        out.observations = rates.size();
        const Real a = -std::log(b) / dt;
        out.dynamics.mean_reversion = a;
        out.dynamics.long_run_rate = intercept / (1.0 - b);
        out.dynamics.sigma = std::sqrt(residual_variance * 2.0 * a / (1.0 - b * b));

        // Standard errors: of the regression slope, carried to a = -ln(b)/dt
        // (delta method); of the mean of an AR(1), whose observations are not
        // independent — the long-run variance is Var ε / (1 - b)²; of a
        // standard deviation estimated on n residuals.
        const Real b_error = std::sqrt(residual_variance / sxx);
        out.mean_reversion_std_error = b_error / (b * dt);
        out.long_run_rate_std_error = std::sqrt(residual_variance / count) / (1.0 - b);
        out.sigma_std_error = out.dynamics.sigma / std::sqrt(2.0 * count);
        return out;
    }

    Real estimate_historical_volatility(const std::vector<Real> &rates, Time dt)
    {
        require_series(rates, dt);
        const std::size_t n = rates.size() - 1;
        Real mean = 0.0;
        for (std::size_t k = 0; k < n; ++k)
            mean += rates[k + 1] - rates[k];
        mean /= static_cast<Real>(n);
        Real sum = 0.0;
        for (std::size_t k = 0; k < n; ++k)
        {
            const Real d = rates[k + 1] - rates[k] - mean;
            sum += d * d;
        }
        const Real variance = sum / static_cast<Real>(n - 1);
        if (!(variance > 0.0))
            throw InvalidInput("historical rate dynamics: the series is constant");
        return std::sqrt(variance / dt);
    }

} // namespace quantModeling
