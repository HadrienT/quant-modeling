#include "quantModeling/market/smile_factors.hpp"

#include <algorithm>
#include <cmath>

namespace quantModeling
{
    namespace
    {
        void check_positive(Real x, const char *what)
        {
            if (!(x > 0.0) || !std::isfinite(x))
                throw InvalidInput(std::string("smile factors: ") + what + " must be finite and > 0");
        }
    } // namespace

    Real smile_moneyness(Real strike, Real forward, Time expiry)
    {
        return std::log(strike / forward) / std::sqrt(expiry);
    }

    SmileFactors fit_smile_factors(const std::vector<Real> &strikes, const std::vector<Real> &vols, Real forward,
                                   Time expiry)
    {
        if (strikes.size() != vols.size())
            throw InvalidInput("smile factors: one vol per strike");
        check_positive(forward, "the forward");
        check_positive(expiry, "the expiry");
        const std::size_t n = strikes.size();
        std::vector<Real> x(n);
        for (std::size_t i = 0; i < n; ++i)
        {
            check_positive(strikes[i], "a strike");
            check_positive(vols[i], "a vol");
            x[i] = smile_moneyness(strikes[i], forward, expiry);
        }
        std::vector<Real> distinct = strikes;
        std::sort(distinct.begin(), distinct.end());
        distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
        if (distinct.size() < 3)
            throw InvalidInput("smile factors: a parabola needs at least three distinct strikes");

        // Polynomials orthogonal on the quotes (Forsythe 1957), so that no
        // ill-conditioned normal matrix is inverted: p0 = 1, p1 = x - a,
        // p2 = (x - b) p1 - c.
        const Real count = static_cast<Real>(n);
        Real a = 0.0;
        for (Real v : x)
            a += v / count;
        Real s11 = 0.0, sx11 = 0.0;
        for (Real v : x)
        {
            const Real p1 = v - a;
            s11 += p1 * p1;
            sx11 += v * p1 * p1;
        }
        const Real b = sx11 / s11, c = s11 / count;
        Real s22 = 0.0, y0 = 0.0, y1 = 0.0, y2 = 0.0;
        for (std::size_t i = 0; i < n; ++i)
        {
            const Real p1 = x[i] - a, p2 = (x[i] - b) * p1 - c;
            s22 += p2 * p2;
            y0 += vols[i] / count;
            y1 += vols[i] * p1 / s11;
            y2 += vols[i] * p2;
        }
        y2 /= s22;
        return {y0 - a * y1 + (a * b - c) * y2, y1 - (a + b) * y2, y2};
    }

    void SmileFactorCurve::check() const
    {
        if (expiries.empty() || expiries.size() != factors.size())
            throw InvalidInput("smile factors: one level, skew and curvature per expiry, at least one expiry");
        for (std::size_t i = 0; i < expiries.size(); ++i)
        {
            if (!(expiries[i] > (i ? expiries[i - 1] : 0.0)) || !std::isfinite(expiries[i]))
                throw InvalidInput("smile factors: the expiries must be > 0 and increasing");
            check_positive(factors[i].level, "a level");
            if (!std::isfinite(factors[i].skew) || !std::isfinite(factors[i].curvature))
                throw InvalidInput("smile factors: the skew and the curvature must be finite");
        }
    }

    SmileFactors SmileFactorCurve::at(Time t) const
    {
        if (t <= expiries.front())
            return factors.front();
        if (t >= expiries.back())
            return factors.back();
        const std::size_t i =
            static_cast<std::size_t>(std::upper_bound(expiries.begin(), expiries.end(), t) - expiries.begin());
        const Time t0 = expiries[i - 1], t1 = expiries[i];
        const SmileFactors &f0 = factors[i - 1], &f1 = factors[i];
        const Real w = (t - t0) / (t1 - t0);
        const Real variance = (1.0 - w) * f0.level * f0.level * t0 + w * f1.level * f1.level * t1;
        return {std::sqrt(variance / t), f0.skew + w * (f1.skew - f0.skew),
                f0.curvature + w * (f1.curvature - f0.curvature)};
    }

    SmileFactorCurve SmileFactorCurve::on(const std::vector<Time> &pillars) const
    {
        check();
        SmileFactorCurve out;
        out.expiries = pillars;
        for (Time t : pillars)
            out.factors.push_back(at(t));
        out.check();
        return out;
    }
} // namespace quantModeling
