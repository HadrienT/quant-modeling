#include "quantModeling/engines/analytic/barrier.hpp"

#include "quantModeling/engines/analytic/closed_form_greeks.hpp"

#include <cmath>
#include <stdexcept>

namespace quantModeling
{
    namespace
    {
        template <class T>
        T N(const T &x)
        {
            using jet::normal_cdf;
            return normal_cdf(x);
        }

        template <class T>
        T black_scholes(bool call, const T &S, Real K, const T &tau, const T &r, const T &q, const T &v)
        {
            using std::exp, std::log, std::sqrt;
            const T sd = v * sqrt(tau);
            if (jet::value_of(sd) == 0.0) // sigma = 0 (#545): d1 is 0/0
                return closed_form::black_zero_vol_limit(call, exp(-r * tau), S * exp((r - q) * tau), K, sd);
            const T d1 = (log(S / K) + (r - q) * tau) / sd + 0.5 * sd;
            const Real phi = call ? 1.0 : -1.0;
            return phi * (S * exp(-q * tau) * N(phi * d1) - K * exp(-r * tau) * N(phi * (d1 - sd)));
        }

        /// Reiner-Rubinstein for any number type: double, or a Jet whose
        /// derivatives are the greeks (closed_form_greeks.hpp, #550). The
        /// barrier is a number too: the discrete correction moves it with
        /// sigma and T.
        template <class T>
        T reiner_rubinstein(BarrierType type, bool is_call, const T &S, Real K, const T &H, Real R, const T &tau,
                            const T &r, const T &q, const T &v)
        {
            using std::exp, std::log, std::sqrt;
            const bool up = type == BarrierType::UpAndIn || type == BarrierType::UpAndOut;
            const bool in = type == BarrierType::UpAndIn || type == BarrierType::DownAndIn;
            const T b = r - q;
            const T disc = exp(-r * tau);
            if (up ? S >= H : S <= H)
                return in ? black_scholes(is_call, S, K, tau, r, q, v) : R * disc;
            if (jet::value_of(v) == 0.0)
            {
                // sigma = 0 (#545): the path S e^{(r - q) t} is monotone, so it
                // touches the barrier when its end, the forward, is past it.
                const Real F = jet::value_of(S * exp(b * tau));
                const bool touched = up ? F >= jet::value_of(H) : F <= jet::value_of(H);
                return touched == in ? black_scholes(is_call, S, K, tau, r, q, v) : R * disc;
            }

            const Real phi = is_call ? 1.0 : -1.0;
            const Real eta = up ? -1.0 : 1.0;
            const T sd = v * sqrt(tau);
            const T mu = (b - 0.5 * v * v) / (v * v);
            const T x1 = log(S / K) / sd + (1.0 + mu) * sd;
            const T x2 = log(S / H) / sd + (1.0 + mu) * sd;
            const T y1 = log(H * H / (S * K)) / sd + (1.0 + mu) * sd;
            const T y2 = log(H / S) / sd + (1.0 + mu) * sd;
            const T carry = exp((b - r) * tau);

            // The reflected terms (H/S)^{2 mu + 2 delta} N(eta (y - (1 - delta) sd)),
            // delta = 1 or 0, y = y1 or y2. At a small vol the power overflows
            // and the CDF underflows: their product, finite, is exp(E + g(z)),
            // g(z) = ln N(z) + z^2 / 2 (jet::log_mills_cdf) and E = alpha h - z^2 / 2
            // written out (#589). With h = ln(H/S), k = ln(K/S), the 1 / v^2
            // part of E is a sum of squares, so no two large numbers cancel:
            //   y1: E = -[(k - b tau)^2 + 4 h (h - k)] / (2 v^2 tau) + (delta - 1/2) (k - b tau)
            //           - (delta - 1/2)^2 v^2 tau / 2,
            //   y2: the same with (h - b tau)^2 and (h - b tau).
            const T h = log(H / S);
            const T k = T(std::log(K)) - log(S);
            const T v2tau = v * v * tau;
            auto reflected = [&](const T &y, Real delta, const T &square, const T &linear)
            {
                const T z = eta * (y - (1.0 - delta) * sd);
                if (jet::value_of(z) >= 0.0)
                    return T(exp((2.0 * mu + 2.0 * delta) * h)) * N(z);
                const T E = -square / (2.0 * v2tau) + (delta - 0.5) * linear - (delta - 0.5) * (delta - 0.5) * v2tau / 2.0;
                return T(exp(E + jet::log_mills_cdf(z)));
            };
            const T k_drift = k - b * tau, h_drift = h - b * tau;
            const T square1 = k_drift * k_drift + 4.0 * h * (h - k);
            const T square2 = h_drift * h_drift;

            const T A = phi * S * carry * N(phi * x1) - phi * K * disc * N(phi * x1 - phi * sd);
            const T B = phi * S * carry * N(phi * x2) - phi * K * disc * N(phi * x2 - phi * sd);
            const T C = phi * S * carry * reflected(y1, 1.0, square1, k_drift) -
                        phi * K * disc * reflected(y1, 0.0, square1, k_drift);
            const T D = phi * S * carry * reflected(y2, 1.0, square2, h_drift) -
                        phi * K * disc * reflected(y2, 0.0, square2, h_drift);
            // The knock-in's rebate, paid at maturity when never touched.
            const T E = R * disc * (N(eta * x2 - eta * sd) - reflected(y2, 0.0, square2, h_drift));
            // The knock-out's rebate, paid at maturity when touched.
            const T F = R * disc - E;

            const bool above = K > jet::value_of(H);
            if (is_call)
            {
                switch (type)
                {
                    case BarrierType::DownAndIn:
                        return above ? C + E : A - B + D + E;
                    case BarrierType::UpAndIn:
                        return above ? A + E : B - C + D + E;
                    case BarrierType::DownAndOut:
                        return above ? A - C + F : B - D + F;
                    case BarrierType::UpAndOut:
                        return above ? F : A - B + C - D + F;
                }
            }
            switch (type)
            {
                case BarrierType::DownAndIn:
                    return above ? B - C + D + E : A + E;
                case BarrierType::UpAndIn:
                    return above ? A - B + D + E : C + E;
                case BarrierType::DownAndOut:
                    return above ? A - B + C - D + F : F;
                case BarrierType::UpAndOut:
                    return above ? B - D + F : A - C + F;
            }
            return T(0.0);
        }

        void check(const BarrierClosedFormTerms &t)
        {
            if (!(t.spot > 0.0 && t.strike > 0.0 && t.barrier > 0.0 && t.maturity > 0.0 && t.vol >= 0.0))
                throw std::invalid_argument(
                    "reiner_rubinstein_barrier: needs positive spot, strike, barrier and T, and a vol >= 0");
        }

        /// sigma = 0 and the price is the vanilla's at its forward: gamma is a
        /// Dirac there, no number (#545).
        bool zero_vol_vanilla_at_the_forward(const BarrierClosedFormTerms &t)
        {
            if (t.vol != 0.0)
                return false;
            const Real F = t.spot * std::exp((t.rate - t.dividend) * t.maturity);
            if (!closed_form::at_the_forward(F, t.strike))
                return false;
            const bool up = t.type == BarrierType::UpAndIn || t.type == BarrierType::UpAndOut;
            const bool in = t.type == BarrierType::UpAndIn || t.type == BarrierType::DownAndIn;
            const bool beyond = up ? t.spot >= t.barrier : t.spot <= t.barrier;
            const bool touched = beyond || (up ? F >= t.barrier : F <= t.barrier);
            return touched == in;
        }

        constexpr Real kBgkBeta = 0.5825971579390106; // -zeta(1/2) / sqrt(2 pi)

        /// The barrier the formula takes: the contract's (continuous
        /// monitoring), or Broadie-Glasserman-Kou's on m dates, moved away
        /// from the spot by e^{+-beta sigma sqrt(T/m)}.
        template <class T>
        T effective_barrier(const BarrierClosedFormTerms &t, const T &tau, const T &v, int monitoring_dates)
        {
            using std::exp, std::sqrt;
            if (monitoring_dates == 0)
                return T(t.barrier);
            const bool up = t.type == BarrierType::UpAndIn || t.type == BarrierType::UpAndOut;
            const T shift = kBgkBeta * v * sqrt(tau / static_cast<Real>(monitoring_dates));
            return t.barrier * exp(up ? shift : -shift);
        }
    } // namespace

    Real reiner_rubinstein_barrier(const BarrierClosedFormTerms &t)
    {
        check(t);
        return reiner_rubinstein<Real>(t.type, t.is_call, t.spot, t.strike, t.barrier, t.rebate, t.maturity, t.rate,
                                       t.dividend, t.vol);
    }

    PricingResult barrier_closed_form(const BarrierClosedFormTerms &t, int monitoring_dates)
    {
        if (monitoring_dates < 0)
            throw std::invalid_argument("barrier_closed_form: monitoring_dates is 0 (continuous) or positive");
        check(t);
        const auto in = closed_form::seed(t.spot, t.vol, t.rate, t.dividend, t.maturity);
        const closed_form::Number H = effective_barrier(t, in.T, in.sigma, monitoring_dates);
        PricingResult out;
        closed_form::fill(out,
                          reiner_rubinstein(t.type, t.is_call, in.S, t.strike, H, t.rebate, in.T, in.r, in.q, in.sigma),
                          1.0);
        if (zero_vol_vanilla_at_the_forward(t))
            out.greeks.gamma.reset();
        return out;
    }

    Real broadie_glasserman_kou_barrier(const BarrierClosedFormTerms &terms, int monitoring_dates)
    {
        if (monitoring_dates < 1)
            throw std::invalid_argument("broadie_glasserman_kou_barrier: needs at least one date");
        BarrierClosedFormTerms shifted = terms;
        shifted.barrier = effective_barrier<Real>(terms, terms.maturity, terms.vol, monitoring_dates);
        return reiner_rubinstein_barrier(shifted);
    }

} // namespace quantModeling
