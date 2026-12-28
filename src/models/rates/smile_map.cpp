#include "quantModeling/models/rates/smile_map.hpp"

#include "quantModeling/utils/inverse_normal.hpp"
#include "quantModeling/utils/stats.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace quantModeling
{
    namespace
    {
        /// Quantiles further than this are cut rather than refused when the
        /// smile has an arbitrage there.
        constexpr Real kWing = 2.0;

        struct Black
        {
            Real price, in, exercised, vega; ///< in: N(±d1); exercised: N(±d2)
        };

        /// Undiscounted. A strike <= 0 is one the share is never under.
        Black black(Real forward, Real strike, Real log_moneyness, Real deviation, bool call)
        {
            if (!(strike > 0.0))
                return call ? Black{forward - strike, 1.0, 1.0, 0.0} : Black{0.0, 0.0, 0.0, 0.0};
            if (!(deviation > 1e-12))
            {
                const bool in = call ? forward > strike : forward < strike;
                return in ? Black{std::abs(forward - strike), 1.0, 1.0, 0.0} : Black{0.0, 0.0, 0.0, 0.0};
            }
            const Real d1 = log_moneyness / deviation + 0.5 * deviation, d2 = d1 - deviation;
            // Nothing is left of the time value there: most of a strip's
            // strikes, near the expiry.
            constexpr Real far = 9.0;
            if (d2 > far)
                return call ? Black{forward - strike, 1.0, 1.0, 0.0} : Black{0.0, 0.0, 0.0, 0.0};
            if (d1 < -far)
                return call ? Black{0.0, 0.0, 0.0, 0.0} : Black{strike - forward, 1.0, 1.0, 0.0};
            const Real side = call ? 1.0 : -1.0;
            const Real n1 = norm_cdf(side * d1), n2 = norm_cdf(side * d2);
            return {side * (forward * n1 - strike * n2), n1, n2, forward * norm_pdf(d1)};
        }

        Real checked_volatility(const std::function<Real(Real)> &volatility, Real strike)
        {
            const Real v = volatility(strike);
            if (!(v > 0.0) || !std::isfinite(v))
                throw InvalidInput("smile map: no volatility at strike " + std::to_string(strike));
            return v;
        }
    } // namespace

    std::vector<SmileQuote> sample_smile(const std::function<Real(Real)> &volatility, Real forward, Time expiry)
    {
        if (!(forward > 0.0) || !(expiry > 0.0) || !std::isfinite(forward) || !std::isfinite(expiry))
            throw InvalidInput("smile map: the forward and the expiry must be finite and > 0");
        const Real root = std::sqrt(expiry), unit = checked_volatility(volatility, forward) * root;
        const auto quote = [&](Real z)
        {
            const Real K = forward * std::exp(unit * z), h = 1e-4 * K;
            const Real skew =
                (checked_volatility(volatility, K + h) - checked_volatility(volatility, K - h)) / (2.0 * h);
            return SmileQuote{K, checked_volatility(volatility, K), skew};
        };
        // Whether the market leaves less than 1e-4 of mass beyond K.
        const auto last = [&](const SmileQuote &q, Real side)
        {
            const Real s = q.volatility * root;
            return side * (std::log(q.strike / forward) / s + 0.5 * s) > 3.72;
        };
        std::vector<SmileQuote> out;
        for (int j = -12; j <= 12; ++j)
            out.push_back(quote(0.25 * j));
        for (const Real side : {-1.0, 1.0})
        {
            std::vector<SmileQuote> wing;
            for (Real z = 3.5; z <= 10.0 && !last(wing.empty() ? (side < 0.0 ? out.front() : out.back()) : wing.back(), side);
                 z += 0.5)
                wing.push_back(quote(side * z));
            if (side < 0.0)
                out.insert(out.begin(), wing.rbegin(), wing.rend());
            else
                out.insert(out.end(), wing.begin(), wing.end());
        }
        return out;
    }

    SmileMap::SmileMap(const std::vector<SmileQuote> &quotes, Real forward, Time expiry, Real deviation)
        : expiry_(expiry)
    {
        if (!(forward > 0.0) || !(expiry > 0.0) || !(deviation > 0.0) || !std::isfinite(forward) ||
            !std::isfinite(expiry) || !std::isfinite(deviation))
            throw InvalidInput("smile map: the forward, the expiry and the deviation must be finite and > 0");
        const Real root = std::sqrt(expiry);
        struct Point
        {
            Real strike, deviation, quantile; ///< strike over the forward
        };
        std::vector<Point> points;
        for (const SmileQuote &q : quotes)
        {
            if (!(q.strike > 0.0) || !(q.volatility > 0.0) || !std::isfinite(q.strike) ||
                !std::isfinite(q.volatility) || !std::isfinite(q.skew) ||
                (!points.empty() && !(q.strike / forward > points.back().strike)))
                throw InvalidInput("smile map: the quotes must be volatilities at increasing strikes");
            const Real K = q.strike / forward, s = q.volatility * root;
            const Real d2 = -std::log(K) / s - 0.5 * s;
            // P(S < K) = N(-d2) + K φ(d2) ds/dK, and one less it: the smaller
            // of the two is inverted, for the wings.
            const Real slope = K * norm_pdf(d2) * q.skew * forward * root;
            const Real below = norm_cdf(-d2) + slope, above = norm_cdf(d2) - slope;
            const bool law = below > 0.0 && above > 0.0;
            points.push_back({K, s, !law ? std::nan("") : below < above ? inverse_normal_cdf(below)
                                                                        : -inverse_normal_cdf(above)});
        }
        if (points.size() < 5)
            throw InvalidInput("smile map: at least five quotes are needed");

        // From the middle of the law outwards, the quantiles must increase.
        std::size_t middle = points.size();
        for (std::size_t j = 0; j < points.size(); ++j)
            if (std::isfinite(points[j].quantile) &&
                (middle == points.size() || std::abs(points[j].quantile) < std::abs(points[middle].quantile)))
                middle = j;
        const auto refuse = [&](Real strike)
        {
            throw InvalidInput("smile map: the market's probabilities do not decrease with the strike near " +
                               std::to_string(strike * forward) + ": its smile has a butterfly arbitrage");
        };
        if (middle == points.size() || std::abs(points[middle].quantile) > 1.0)
            refuse(1.0);
        std::size_t first = middle, end = middle + 1;
        while (first > 0 && points[first - 1].quantile < points[first].quantile)
            --first;
        while (end < points.size() && points[end].quantile > points[end - 1].quantile)
            ++end;
        if (first > 0 && points[first].quantile > -kWing)
            refuse(points[first].strike);
        if (end < points.size() && points[end - 1].quantile < kWing)
            refuse(points[end - 1].strike);
        range_ = {points[first].strike, points[end - 1].strike, first > 0, end < points.size()};

        for (std::size_t j = first; j < end; ++j)
        {
            log_x_.push_back(deviation * points[j].quantile - 0.5 * deviation * deviation);
            x_.push_back(std::exp(log_x_.back()));
            y_.push_back(points[j].strike);
        }
        // Chords of a convex function lie above it: the points are moved so
        // that the pieces have no bias, which would accumulate over a strip.
        const std::size_t n = x_.size();
        const std::vector<Real> exact = y_;
        for (std::size_t j = 1; j + 1 < n; ++j)
        {
            const Real below = x_[j] - x_[j - 1], above = x_[j + 1] - x_[j];
            const Real bend = (exact[j + 1] - exact[j]) / above - (exact[j] - exact[j - 1]) / below;
            y_[j] -= below * above / (6.0 * (below + above)) * bend;
        }
        // In the wings, the slope that gives the price of the last strike.
        const auto wing = [&](std::size_t j, bool call)
        {
            const Point &p = points[first + j];
            return black(1.0, p.strike, -std::log(p.strike), p.deviation, call).price /
                   black(1.0, x_[j], -log_x_[j], deviation, call).price;
        };
        slope_.push_back(wing(0, false));
        for (std::size_t j = 1; j < n; ++j)
            slope_.push_back((y_[j] - y_[j - 1]) / (x_[j] - x_[j - 1]));
        slope_.push_back(wing(n - 1, true));
        for (std::size_t j = 0; j <= n; ++j)
        {
            if (!(slope_[j] > 0.0) || !std::isfinite(slope_[j]))
                refuse(y_[std::min(j, n - 1)]);
            const std::size_t at = std::min(j, n - 1);
            intercept_.push_back(y_[at] - slope_[j] * x_[at]);
        }
        if (!(std::abs(scale(deviation).value - 1.0) < 0.01))
            throw InvalidInput("smile map: the quotes do not give the forward back; they are too far apart, or the "
                               "deviation is too large");
    }

    SmileMap::Scale SmileMap::scale(Real deviation) const
    {
        const Value mean = expected_forward(1.0, deviation, 1.0, 1.0);
        return {1.0 / mean.value, -mean.deviation / (mean.value * mean.value)};
    }

    SmileMap::Kink SmileMap::kink(Real y) const
    {
        const std::size_t j = static_cast<std::size_t>(std::lower_bound(y_.begin(), y_.end(), y) - y_.begin());
        return {j, (y - intercept_[j]) / slope_[j]};
    }

    Real SmileMap::simulated_strike(Real strike, Real forward_today, Real scale) const
    {
        return forward_today * kink(strike / (scale * forward_today)).x;
    }

    SmileMap::Value SmileMap::option(Real forward, Real deviation, Real forward_today, Real scale, Real strike,
                                     bool call) const
    {
        const Kink at = kink(strike / (scale * forward_today));
        const Real log_forward = std::log(forward / forward_today);
        const Real side = call ? 1.0 : -1.0;
        // The piece the strike is on, then what each point beyond it adds.
        const Black own = black(forward, forward_today * at.x, at.x > 0.0 ? log_forward - std::log(at.x) : 0.0,
                                deviation, call);
        const Real slope = slope_[at.piece];
        Value v{slope * own.price, slope * own.in, slope * own.vega,
                side * intercept_[at.piece] * own.exercised, 0.0};
        const auto add = [&](std::size_t j, Real weight)
        {
            const Black b = black(forward, forward_today * x_[j], log_forward - log_x_[j], deviation, call);
            v.value += weight * b.price;
            v.forward += weight * b.in;
            v.deviation += weight * b.vega;
            v.forward_today -= side * weight * x_[j] * b.exercised;
        };
        if (call)
            for (std::size_t j = at.piece; j < x_.size(); ++j)
                add(j, slope_[j + 1] - slope_[j]);
        else
            for (std::size_t j = at.piece; j-- > 0;)
                add(j, slope_[j] - slope_[j + 1]);
        v.value *= scale;
        v.forward *= side * scale;
        v.deviation *= scale;
        v.forward_today *= scale;
        v.scale = (v.value + side * strike * own.exercised) / scale;
        v.value = std::max(v.value, 0.0);
        return v;
    }

    SmileMap::Value SmileMap::expected_forward(Real forward, Real deviation, Real forward_today, Real scale) const
    {
        const Real log_forward = std::log(forward / forward_today);
        Value v{intercept_.front() * forward_today + slope_.front() * forward, slope_.front(), 0.0,
                intercept_.front(), 0.0};
        for (std::size_t j = 0; j < x_.size(); ++j)
        {
            const Real weight = slope_[j + 1] - slope_[j];
            const Black b = black(forward, forward_today * x_[j], log_forward - log_x_[j], deviation, true);
            v.value += weight * b.price;
            v.forward += weight * b.in;
            v.deviation += weight * b.vega;
            v.forward_today -= weight * x_[j] * b.exercised;
        }
        for (Real *part : {&v.value, &v.forward, &v.deviation, &v.forward_today})
            *part *= scale;
        v.scale = v.value / scale;
        return v;
    }

    SmileCurve::SmileCurve(Function f, Real centre, Real width, Real deviation)
        : f_(std::move(f))
    {
        constexpr Real per_deviation = 8.0, longest = 2000.0;
        if (!(deviation > 0.0) || 2.0 * width * per_deviation > longest * deviation)
            return;
        step_ = deviation / per_deviation;
        const std::size_t n = static_cast<std::size_t>(std::ceil(2.0 * width / step_)) + 1;
        first_ = std::log(centre) - width;
        for (std::size_t j = 0; j < n; ++j)
        {
            const Real forward = std::exp(first_ + static_cast<Real>(j) * step_);
            const SmileMap::Value v = f_(forward);
            value_.push_back(v.value);
            slope_.push_back(v.forward * forward * step_);
        }
    }

    Real SmileCurve::operator()(Real forward) const
    {
        const Real at = (std::log(forward) - first_) / step_;
        if (value_.empty() || !(at >= 0.0) || !(at < static_cast<Real>(value_.size() - 1)))
            return f_(forward).value;
        const std::size_t j = static_cast<std::size_t>(at);
        const Real u = at - static_cast<Real>(j), w = 1.0 - u;
        return w * w * ((1.0 + 2.0 * u) * value_[j] + u * slope_[j]) +
               u * u * ((1.0 + 2.0 * w) * value_[j + 1] - w * slope_[j + 1]);
    }

} // namespace quantModeling
