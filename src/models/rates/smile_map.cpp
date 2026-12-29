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

    Real SmileMap::Point::quantile(Real level) const
    {
        const Real s = level * deviation, d2 = -std::log(strike) / s - 0.5 * s;
        // P(S < K) = N(-d2) + K φ(d2) ds/dK, and one less it: the smaller of
        // the two is inverted, for the wings.
        const Real slope = strike * norm_pdf(d2) * level * skew;
        const Real below = norm_cdf(-d2) + slope, above = norm_cdf(d2) - slope;
        if (!(below > 0.0 && above > 0.0))
            return std::nan("");
        return below < above ? inverse_normal_cdf(below) : -inverse_normal_cdf(above);
    }

    SmileMap::SmileMap(const std::vector<SmileQuote> &quotes, Real forward, Time expiry, Real deviation)
        : expiry_(expiry), deviation_(deviation)
    {
        if (!(forward > 0.0) || !(expiry > 0.0) || !(deviation > 0.0) || !std::isfinite(forward) ||
            !std::isfinite(expiry) || !std::isfinite(deviation))
            throw InvalidInput("smile map: the forward, the expiry and the deviation must be finite and > 0");
        const Real root = std::sqrt(expiry);
        std::vector<Real> quantiles;
        for (const SmileQuote &q : quotes)
        {
            if (!(q.strike > 0.0) || !(q.volatility > 0.0) || !std::isfinite(q.strike) ||
                !std::isfinite(q.volatility) || !std::isfinite(q.skew) ||
                (!points_.empty() && !(q.strike / forward > points_.back().strike)))
                throw InvalidInput("smile map: the quotes must be volatilities at increasing strikes");
            points_.push_back({q.strike / forward, q.volatility * root, q.skew * forward * root});
            quantiles.push_back(points_.back().quantile(1.0));
        }
        if (points_.size() < 5)
            throw InvalidInput("smile map: at least five quotes are needed");

        // From the middle of the law outwards, the quantiles must increase.
        const std::size_t count = points_.size();
        std::size_t middle = count;
        for (std::size_t j = 0; j < count; ++j)
            if (std::isfinite(quantiles[j]) &&
                (middle == count || std::abs(quantiles[j]) < std::abs(quantiles[middle])))
                middle = j;
        const auto refuse = [&](Real strike)
        {
            throw InvalidInput("smile map: the market's probabilities do not decrease with the strike near " +
                               std::to_string(strike * forward) + ": its smile has a butterfly arbitrage");
        };
        if (middle == count || std::abs(quantiles[middle]) > 1.0)
            refuse(1.0);
        std::size_t first = middle, end = middle + 1;
        while (first > 0 && quantiles[first - 1] < quantiles[first])
            --first;
        while (end < count && quantiles[end] > quantiles[end - 1])
            ++end;
        if (first > 0 && quantiles[first] > -kWing)
            refuse(points_[first].strike);
        if (end < count && quantiles[end - 1] < kWing)
            refuse(points_[end - 1].strike);
        range_ = {points_[first].strike, points_[end - 1].strike, first > 0, end < count};
        points_ = std::vector<Point>(points_.begin() + static_cast<std::ptrdiff_t>(first),
                                     points_.begin() + static_cast<std::ptrdiff_t>(end));
        set_pieces();
        for (std::size_t j = 0; j < g_.slope.size(); ++j)
            if (!(g_.slope[j] > 0.0) || !std::isfinite(g_.slope[j]))
                refuse(g_.y[std::min(j, g_.y.size() - 1)]);
    }

    SmileMap SmileMap::at(Real deviation) const
    {
        if (!(deviation > 0.0) || !std::isfinite(deviation))
            throw InvalidInput("smile map: the deviation must be finite and > 0");
        SmileMap moved = *this;
        const Real level = deviation / deviation_;
        for (Point &p : moved.points_)
        {
            p.deviation *= level;
            p.skew *= level;
        }
        moved.deviation_ = deviation;
        moved.set_pieces();
        for (const Real slope : moved.g_.slope)
            if (!(slope > 0.0) || !std::isfinite(slope))
                throw InvalidInput("smile map: the smile has a butterfly arbitrage when its volatilities are " +
                                   std::to_string(level) + " times the quoted ones");
        return moved;
    }

    void SmileMap::set_pieces()
    {
        g_ = fit(1.0);
        constexpr Real h = 1e-4;
        const Pieces up = fit(1.0 + h), down = fit(1.0 - h);
        slope_moves_.clear();
        intercept_moves_.clear();
        for (std::size_t j = 0; j < g_.slope.size(); ++j)
        {
            slope_moves_.push_back((up.slope[j] - down.slope[j]) / (2.0 * h));
            intercept_moves_.push_back((up.intercept[j] - down.intercept[j]) / (2.0 * h));
        }
    }

    SmileMap::Pieces SmileMap::fit(Real level) const
    {
        const Real deviation = level * deviation_;
        const std::size_t n = points_.size();
        Pieces g;
        for (const Point &p : points_)
        {
            g.log_x.push_back(deviation * p.quantile(level) - 0.5 * deviation * deviation);
            g.x.push_back(std::exp(g.log_x.back()));
            g.y.push_back(p.strike);
        }
        // Chords of a convex function lie above it: the points are moved so
        // that the pieces have no bias, which would accumulate over a strip.
        for (std::size_t j = 1; j + 1 < n; ++j)
        {
            const Real below = g.x[j] - g.x[j - 1], above = g.x[j + 1] - g.x[j];
            const Real bend = (points_[j + 1].strike - points_[j].strike) / above -
                              (points_[j].strike - points_[j - 1].strike) / below;
            g.y[j] -= below * above / (6.0 * (below + above)) * bend;
        }
        // In the wings, the slope that gives the price of the last strike.
        const auto wing = [&](std::size_t j, bool call)
        {
            const Point &p = points_[j];
            return black(1.0, p.strike, -std::log(p.strike), level * p.deviation, call).price /
                   black(1.0, g.x[j], -g.log_x[j], deviation, call).price;
        };
        g.slope.push_back(wing(0, false));
        for (std::size_t j = 1; j < n; ++j)
            g.slope.push_back((g.y[j] - g.y[j - 1]) / (g.x[j] - g.x[j - 1]));
        g.slope.push_back(wing(n - 1, true));
        for (std::size_t j = 0; j <= n; ++j)
        {
            const std::size_t at = std::min(j, n - 1);
            g.intercept.push_back(g.y[at] - g.slope[j] * g.x[at]);
        }
        Real mean = g.intercept.front() + g.slope.front();
        for (std::size_t j = 0; j < n; ++j)
            mean += (g.slope[j + 1] - g.slope[j]) * black(1.0, g.x[j], -g.log_x[j], deviation, true).price;
        if (!(std::abs(mean - 1.0) < 0.01))
            throw InvalidInput("smile map: the quotes do not give the forward back; they are too far apart, or the "
                               "deviation is too large");
        for (std::vector<Real> *part : {&g.y, &g.slope, &g.intercept})
            for (Real &value : *part)
                value /= mean;
        return g;
    }

    SmileMap::Kink SmileMap::kink(Real y) const
    {
        const std::size_t j = static_cast<std::size_t>(std::lower_bound(g_.y.begin(), g_.y.end(), y) - g_.y.begin());
        return {j, (y - g_.intercept[j]) / g_.slope[j]};
    }

    Real SmileMap::simulated_strike(Real strike, Real forward_today) const
    {
        return forward_today * kink(strike / forward_today).x;
    }

    SmileMap::Value SmileMap::option(Real forward, Real deviation, Real forward_today, Real strike, bool call) const
    {
        const Kink at = kink(strike / forward_today);
        const Real log_forward = std::log(forward / forward_today);
        const Real side = call ? 1.0 : -1.0;
        // The piece the strike is on, then what each point beyond it adds. G is
        // continuous, so the points themselves add nothing by moving: the
        // level reads the moves of the pieces alone.
        const Black own = black(forward, forward_today * at.x, at.x > 0.0 ? log_forward - std::log(at.x) : 0.0,
                                deviation, call);
        const Real slope = g_.slope[at.piece];
        Value v{slope * own.price, slope * own.in, slope * own.vega,
                side * g_.intercept[at.piece] * own.exercised,
                side * (slope_moves_[at.piece] * forward * own.in +
                        intercept_moves_[at.piece] * forward_today * own.exercised)};
        const auto add = [&](std::size_t j, std::size_t to, std::size_t from)
        {
            const Real weight = g_.slope[to] - g_.slope[from];
            const Black b = black(forward, forward_today * g_.x[j], log_forward - g_.log_x[j], deviation, call);
            v.value += weight * b.price;
            v.forward += weight * b.in;
            v.deviation += weight * b.vega;
            v.forward_today -= side * weight * g_.x[j] * b.exercised;
            v.level += side * ((slope_moves_[to] - slope_moves_[from]) * forward * b.in +
                               (intercept_moves_[to] - intercept_moves_[from]) * forward_today * b.exercised);
        };
        if (call)
            for (std::size_t j = at.piece; j < g_.x.size(); ++j)
                add(j, j + 1, j);
        else
            for (std::size_t j = at.piece; j-- > 0;)
                add(j, j, j + 1);
        v.forward *= side;
        v.value = std::max(v.value, 0.0);
        return v;
    }

    SmileMap::Value SmileMap::expected_forward(Real forward, Real deviation, Real forward_today) const
    {
        const Real log_forward = std::log(forward / forward_today);
        Value v{g_.intercept.front() * forward_today + g_.slope.front() * forward, g_.slope.front(), 0.0,
                g_.intercept.front(), slope_moves_.front() * forward + intercept_moves_.front() * forward_today};
        for (std::size_t j = 0; j < g_.x.size(); ++j)
        {
            const Real weight = g_.slope[j + 1] - g_.slope[j];
            const Black b = black(forward, forward_today * g_.x[j], log_forward - g_.log_x[j], deviation, true);
            v.value += weight * b.price;
            v.forward += weight * b.in;
            v.deviation += weight * b.vega;
            v.forward_today -= weight * g_.x[j] * b.exercised;
            v.level += (slope_moves_[j + 1] - slope_moves_[j]) * forward * b.in +
                       (intercept_moves_[j + 1] - intercept_moves_[j]) * forward_today * b.exercised;
        }
        return v;
    }

    std::shared_ptr<const SmileMap> smile_under(const std::shared_ptr<const SmileMap> &map, Real deviation)
    {
        // The same model computes it with other roundings.
        if (std::abs(deviation - map->deviation()) <= 1e-13 * deviation)
            return map;
        return std::make_shared<const SmileMap>(map->at(deviation));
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
