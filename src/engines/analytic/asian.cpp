#include "quantModeling/engines/analytic/asian.hpp"
#include "quantModeling/engines/analytic/closed_form_greeks.hpp"
#include "quantModeling/engines/base.hpp"
#include "quantModeling/instruments/base.hpp"
#include "quantModeling/instruments/equity/asian.hpp"
#include "quantModeling/instruments/equity/future.hpp"
#include "quantModeling/models/equity/local_vol_model.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"
#include "quantModeling/utils/stats.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quantModeling
{
    namespace
    {
        template <class T>
        T call_or_put(bool call, const T &F, Real K, const T &d1, const T &d2)
        {
            using jet::normal_cdf;
            return call ? F * normal_cdf(d1) - K * normal_cdf(d2) : K * normal_cdf(-d2) - F * normal_cdf(-d1);
        }

        /// Turnbull-Wakeman: the continuous arithmetic average matched to a
        /// lognormal on its first two moments, for any number type (double, or
        /// a Jet whose derivatives are the greeks). E[A] = S exprel(mu T), and
        ///   E[A^2] = 2 S^2 / T^2 int_0^T e^{mu t} int_0^t e^{(mu + sigma^2) s} ds dt
        ///          = 2 S^2 int_0^1 x e^{mu T x} exprel((mu + sigma^2) T x) dx,
        /// a positive integrand with no cancellation (#556: the closed form
        /// (t1 - t2) / (mu + sigma^2) is 0/0 at mu = -sigma^2), integrated by
        /// Gauss-Legendre on panels where the exponents span at most 4.
        template <class T>
        T turnbull_wakeman_price(const T &S, const T &sigma, const T &r, const T &q, const T &tau, Real K, bool call)
        {
            using jet::exprel, jet::value_of;
            using std::exp, std::log, std::sqrt;
            const T mu = r - q;
            const T df = exp(-r * tau);
            const T EA = S * exprel(mu * tau);
            const T a = mu * tau;                   // exponent of E[S_t] at t = T
            const T c = (mu + sigma * sigma) * tau; // of the inner integral
            const Real span = std::max(std::abs(value_of(a)), std::abs(value_of(c)));
            const int panels = 1 + static_cast<int>(span / 4.0);
            T integral(0.0);
            for (int k = 0; k < panels; ++k)
                integral = integral + gauss_legendre(static_cast<Real>(k) / panels, static_cast<Real>(k + 1) / panels,
                                                     [&](Real x)
                                                     { return T(x * exp(a * x) * exprel(c * x)); });
            const T EA2 = 2.0 * S * S * integral;

            // Moments lost to rounding: the average is (almost) deterministic.
            const auto intrinsic = [&]() -> T
            {
                const T payoff = call ? EA - K : K - EA;
                return value_of(payoff) > 0.0 ? df * payoff : T(0.0);
            };
            if (!(value_of(EA) > 0.0) || !(value_of(EA2) > 0.0))
                return intrinsic();
            const T logM = log(EA2 / (EA * EA)); // Var(log A)
            if (!(value_of(logM) > 1e-28))
                return intrinsic();
            const T stddev = sqrt(logM);
            const T d1 = (log(EA / K) + 0.5 * stddev * stddev) / stddev;
            return df * call_or_put(call, EA, K, d1, d1 - stddev);
        }

        /// The continuous geometric average: Black on F = S e^{b_G T} with
        /// b_G = (r - q)/2 - sigma^2/12 and total stddev sigma sqrt(T/3), for
        /// any number type.
        template <class T>
        T geometric_asian_price(const T &S, const T &sigma, const T &r, const T &q, const T &tau, Real K, bool call)
        {
            using std::exp, std::log, std::sqrt;
            const T sigma_G = sigma / std::sqrt(3.0);
            const T b_G = (r - q - 0.5 * sigma * sigma) / 2.0 + 0.5 * sigma_G * sigma_G;
            const T df = exp(-r * tau);
            const T F = S * exp(b_G * tau);
            const T stddev = sigma_G * sqrt(tau);
            if (jet::value_of(stddev) == 0.0) // sigma = 0 (#545): d1 is 0/0
                return closed_form::black_zero_vol_limit(call, df, F, K, stddev);
            const T d1 = (log(F / K) + 0.5 * stddev * stddev) / stddev;
            return df * call_or_put(call, F, K, d1, d1 - stddev);
        }
    } // namespace
    void BSEuroArithmeticAsianAnalyticEngine::visit(const EquityFuture &)
    {
        throw UnsupportedInstrument("BSEuroArithmeticAsianAnalyticEngine does not support equity futures.");
    }

    void BSEuroArithmeticAsianAnalyticEngine::visit(const AsianOption &opt)
    {
        validate(opt);
        const auto &m = require_model<ILocalVolModel>("BSEuroArithmeticAsianAnalyticEngine");

        const Real S0 = m.spot0();
        const Real r = m.rate_r();
        const Real q = m.yield_q();
        const Real sigma = m.vol_sigma();

        const Real T = opt.exercise->dates().front();
        const auto &payoff = *opt.payoff;
        const OptionType type = payoff.type();
        const Real K = payoff.strike();

        PricingResult out;
        out.diagnostics = "Turnbull-Wakeman approximation (moment matching on the continuous average, Black-Scholes): "
                          "up to 2.6 % high against Linetsky (2004); the PDE engine is exact (#493)";

        // Basic validation to prevent NaNs
        if (!(S0 > 0.0) || !(K > 0.0) || !(T > 0.0))
        {
            // Degenerate: maturity now or invalid inputs
            const Real intrinsic = (type == OptionType::Call) ? std::max(S0 - K, 0.0) : std::max(K - S0, 0.0);
            out.npv = opt.notional * intrinsic; // no discount if T<=0; adjust if your convention differs
            res_ = out;
            return;
        }

        // Near-zero vol: the average is deterministic, its forward the payoff.
        if (sigma <= 0.0)
        {
            const Real df_r = m.discount_curve().discount(T);
            const Real F_A = S0 * jet::exprel((r - q) * T);
            const Real intrinsic = (type == OptionType::Call) ? std::max(F_A - K, 0.0) : std::max(K - F_A, 0.0);
            out.npv = opt.notional * df_r * intrinsic;
            res_ = out;
            return;
        }

        // The price, its greeks by automatic differentiation of this same
        // closed form (closed_form_greeks.hpp, #550): vega, rho and theta were
        // central differences with a one-day step in T.
        const auto in = closed_form::seed(S0, sigma, r, q, T);
        closed_form::fill(out, turnbull_wakeman_price(in.S, in.sigma, in.r, in.q, in.T, K, type == OptionType::Call),
                          opt.notional);
        res_ = out;
    }

    void BSEuroGeometricAsianAnalyticEngine::visit(const AsianOption &opt)
    {
        validate(opt);
        const auto &m = require_model<ILocalVolModel>("BSEuroGeometricAsianAnalyticEngine");

        const Real S0 = m.spot0();
        const Real r = m.rate_r();
        const Real q = m.yield_q();
        const Real sigma = m.vol_sigma();

        const Real T = opt.exercise->dates().front();
        const auto &payoff = *opt.payoff;
        const OptionType type = payoff.type();
        const Real K = payoff.strike();

        PricingResult out;
        out.diagnostics = "BS closed-form solution for geometric Asian (flat r,q,sigma)";

        // The price, its greeks by automatic differentiation of this same
        // closed form (closed_form_greeks.hpp, #550; #492 for the bug the
        // hand-written ones had).
        const auto in = closed_form::seed(S0, sigma, r, q, T);
        closed_form::fill(out, geometric_asian_price(in.S, in.sigma, in.r, in.q, in.T, K, type == OptionType::Call),
                          opt.notional);
        // sigma = 0 at the forward: gamma is a Dirac, no number (#545).
        if (sigma * std::sqrt(T) == 0.0 &&
            closed_form::at_the_forward(S0 * std::exp(0.5 * (r - q) * T), K))
            out.greeks.gamma.reset();

        res_ = out;
    }

    void BSEuroGeometricAsianAnalyticEngine::visit(const EquityFuture &)
    {
        throw UnsupportedInstrument("BSEuroGeometricAsianAnalyticEngine does not support equity futures.");
    }

    void BSEuroArithmeticAsianAnalyticEngine::validate(const AsianOption &opt)
    {
        if (!opt.payoff)
            throw InvalidInput("AsianOption.payoff is null");
        if (!opt.exercise)
            throw InvalidInput("AsianOption.exercise is null");
        if (opt.exercise->type() != ExerciseType::European)
            throw UnsupportedInstrument("Non-European exercise is not supported by this engine");
        if (opt.exercise->dates().size() != 1)
            throw InvalidInput("Expected single maturity date for European Asian option");
    }

    void BSEuroGeometricAsianAnalyticEngine::validate(const AsianOption &opt)
    {
        if (!opt.payoff)
            throw InvalidInput("AsianOption.payoff is null");
        if (!opt.exercise)
            throw InvalidInput("AsianOption.exercise is null");
        if (opt.exercise->type() != ExerciseType::European)
            throw UnsupportedInstrument("Non-European exercise is not supported by this engine");
        if (opt.exercise->dates().size() != 1)
            throw InvalidInput("Expected single maturity date for European Asian option");
    }

} // namespace quantModeling
