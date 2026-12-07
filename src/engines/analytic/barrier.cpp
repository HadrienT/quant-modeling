#include "quantModeling/engines/analytic/barrier.hpp"

#include <cmath>
#include <stdexcept>

namespace quantModeling
{
    namespace
    {
        Real N(Real x)
        {
            return 0.5 * std::erfc(-x / std::sqrt(2.0));
        }

        Real black_scholes(bool call, Real S, Real K, Time T, Real r, Real q, Real v)
        {
            const Real sd = v * std::sqrt(T);
            const Real d1 = (std::log(S / K) + (r - q) * T) / sd + 0.5 * sd;
            const Real phi = call ? 1.0 : -1.0;
            return phi * (S * std::exp(-q * T) * N(phi * d1) - K * std::exp(-r * T) * N(phi * (d1 - sd)));
        }
    } // namespace

    Real reiner_rubinstein_barrier(const BarrierClosedFormTerms &t)
    {
        if (!(t.spot > 0.0 && t.strike > 0.0 && t.barrier > 0.0 && t.maturity > 0.0 && t.vol > 0.0))
            throw std::invalid_argument("reiner_rubinstein_barrier: needs positive spot, strike, barrier, T, vol");
        const bool up = t.type == BarrierType::UpAndIn || t.type == BarrierType::UpAndOut;
        const bool in = t.type == BarrierType::UpAndIn || t.type == BarrierType::DownAndIn;
        const Real S = t.spot, K = t.strike, H = t.barrier, R = t.rebate, T = t.maturity;
        const Real r = t.rate, b = t.rate - t.dividend, v = t.vol;
        const Real disc = std::exp(-r * T);
        if (up ? S >= H : S <= H)
            return in ? black_scholes(t.is_call, S, K, T, r, t.dividend, v) : R * disc;

        const Real phi = t.is_call ? 1.0 : -1.0;
        const Real eta = up ? -1.0 : 1.0;
        const Real sd = v * std::sqrt(T);
        const Real mu = (b - 0.5 * v * v) / (v * v);
        const Real x1 = std::log(S / K) / sd + (1.0 + mu) * sd;
        const Real x2 = std::log(S / H) / sd + (1.0 + mu) * sd;
        const Real y1 = std::log(H * H / (S * K)) / sd + (1.0 + mu) * sd;
        const Real y2 = std::log(H / S) / sd + (1.0 + mu) * sd;
        const Real carry = std::exp((b - r) * T);
        const Real hs2mu1 = std::pow(H / S, 2.0 * (mu + 1.0));
        const Real hs2mu = std::pow(H / S, 2.0 * mu);

        const Real A = phi * S * carry * N(phi * x1) - phi * K * disc * N(phi * x1 - phi * sd);
        const Real B = phi * S * carry * N(phi * x2) - phi * K * disc * N(phi * x2 - phi * sd);
        const Real C = phi * S * carry * hs2mu1 * N(eta * y1) - phi * K * disc * hs2mu * N(eta * y1 - eta * sd);
        const Real D = phi * S * carry * hs2mu1 * N(eta * y2) - phi * K * disc * hs2mu * N(eta * y2 - eta * sd);
        // The knock-in's rebate, paid at maturity when never touched.
        const Real E = R * disc * (N(eta * x2 - eta * sd) - hs2mu * N(eta * y2 - eta * sd));
        // The knock-out's rebate, paid at maturity when touched.
        const Real F = R * disc - E;

        const bool above = K > H;
        if (t.is_call)
        {
            switch (t.type)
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
        switch (t.type)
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
        return 0.0;
    }

    Real broadie_glasserman_kou_barrier(const BarrierClosedFormTerms &terms, int monitoring_dates)
    {
        if (monitoring_dates < 1)
            throw std::invalid_argument("broadie_glasserman_kou_barrier: needs at least one date");
        static const Real beta = 0.5825971579390106; // -zeta(1/2) / sqrt(2 pi)
        const bool up = terms.type == BarrierType::UpAndIn || terms.type == BarrierType::UpAndOut;
        BarrierClosedFormTerms shifted = terms;
        const Real shift = beta * terms.vol * std::sqrt(terms.maturity / static_cast<Real>(monitoring_dates));
        shifted.barrier = terms.barrier * std::exp(up ? shift : -shift);
        return reiner_rubinstein_barrier(shifted);
    }

} // namespace quantModeling
