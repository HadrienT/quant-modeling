#include "quantModeling/engines/xva/bermudan_sensitivities.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

namespace quantModeling
{
    namespace
    {
        constexpr Real kTimeEps = 1e-10;
        constexpr Real kInfinity = std::numeric_limits<Real>::infinity();
        constexpr std::size_t kDegree = 6;
        /// Standard deviations a conditional expectation is integrated over.
        constexpr Real kReach = 7.0;
        /// Standard deviations of today's law the tables hold.
        constexpr Real kCover = 9.0;
        /// Points on which the changes of sign of (exercise - continuation)
        /// are looked for.
        constexpr int kScan = 512;

        Real cdf(Real z)
        {
            return 0.5 * std::erfc(-z * std::numbers::sqrt2 / 2.0);
        }
        Real pdf(Real z)
        {
            return std::isinf(z) ? 0.0 : std::exp(-0.5 * z * z) * std::numbers::inv_sqrtpi / std::numbers::sqrt2;
        }

        /// Chebyshev-Lobatto points of [-1, 1], increasing.
        const std::array<Real, kDegree + 1> &lobatto()
        {
            static const auto z = []
            {
                std::array<Real, kDegree + 1> out{};
                for (std::size_t j = 0; j <= kDegree; ++j)
                    out[j] = -std::cos(std::numbers::pi * static_cast<Real>(j) / static_cast<Real>(kDegree));
                return out;
            }();
            return z;
        }

        /// Gauss-Legendre, eight points on [-1, 1].
        constexpr std::array<Real, 4> kPoint = {0.1834346424956498, 0.5255324099163290, 0.7966664774136267,
                                                0.9602898564975363};
        constexpr std::array<Real, 4> kWeight = {0.3626837833783620, 0.3137066458778873, 0.2223810344533745,
                                                 0.1012285362903763};

        struct Bend
        {
            Real at, width;
        };

        /// Halves [a, b] until every cell is resolved: no wider than
        /// the width a function bends on plus half the distance to the bend, nor
        /// than `most`.
        void grade(Real a, Real b, const std::vector<Bend> &bends, Real most, std::vector<Real> &edges)
        {
            bool resolved = b - a <= most;
            for (const Bend &bend : bends)
                resolved = resolved &&
                           b - a <= bend.width + 0.5 * std::max({a - bend.at, bend.at - b, 0.0});
            const Real middle = 0.5 * (a + b);
            if (!resolved && middle > a && middle < b)
            {
                grade(a, middle, bends, most, edges);
                grade(middle, b, bends, most, edges);
                return;
            }
            edges.push_back(b);
        }
    } // namespace

    void BermudanSensitivities::Table::add(Real x, Real weight, std::size_t first, Real *out) const
    {
        x = std::clamp(x, edges_.front(), edges_.back());
        const std::size_t cells = edges_.size() - 1;
        const std::size_t c = std::min<std::size_t>(
            static_cast<std::size_t>(std::upper_bound(edges_.begin(), edges_.end(), x) - edges_.begin()) - 1, cells - 1);
        const Real z = (2.0 * x - edges_[c] - edges_[c + 1]) / (edges_[c + 1] - edges_[c]);
        // Barycentric form at the Lobatto points: weights ±1, halved at the ends.
        std::array<Real, kDegree + 1> w{};
        Real sum = 0.0;
        for (std::size_t j = 0; j <= kDegree; ++j)
        {
            const Real gap = z - lobatto()[j];
            if (std::abs(gap) < 1e-14)
            {
                w.fill(0.0);
                w[j] = sum = 1.0;
                break;
            }
            w[j] = (j % 2 == 0 ? 1.0 : -1.0) * (j == 0 || j == kDegree ? 0.5 : 1.0) / gap;
            sum += w[j];
        }
        const Real *node = values_.data() + c * kDegree * functions_;
        for (std::size_t j = 0; j <= kDegree; ++j, node += functions_)
        {
            const Real u = weight * w[j] / sum;
            for (std::size_t f = first; f < functions_; ++f)
                out[f] += u * node[f];
        }
    }

    void BermudanSensitivities::Table::read(const BermudanSensitivities &source, Real x, Real *out) const
    {
        if (empty() || !(x >= edges_.front() && x <= edges_.back()))
        {
            source.at(t_, x, out);
            return;
        }
        std::fill(out, out + functions_, 0.0);
        add(x, 1.0, 0, out);
    }

    BermudanSensitivities::BermudanSensitivities(const HullWhiteCurveModel &model, std::vector<Time> rights,
                                                 const std::vector<std::vector<EnteredBond>> &entered, Real cover)
        : model_(model), rights_(std::move(rights))
    {
        const std::size_t R = rights_.size();
        if (R == 0 || entered.size() != R)
            throw InvalidInput("Bermudan sensitivities: one swap per right is required");
        if (!(cover >= 0.0) || !std::isfinite(cover))
            throw InvalidInput("Bermudan sensitivities: the states to cover must be finite and >= 0");
        for (std::size_t k = 0; k < R; ++k)
            if (!(rights_[k] > (k == 0 ? 0.0 : rights_[k - 1])))
                throw InvalidInput("Bermudan sensitivities: the rights must be in the future and increasing");
        for (const auto &bonds : entered)
            for (const EnteredBond &b : bonds)
                maturities_.push_back(b.maturity);
        std::sort(maturities_.begin(), maturities_.end());
        maturities_.erase(std::unique(maturities_.begin(), maturities_.end(), [](Time a, Time b)
                                      { return b - a < kTimeEps; }),
                          maturities_.end());
        for (const auto &bonds : entered)
        {
            entered_.emplace_back();
            for (const EnteredBond &b : bonds)
                entered_.back().push_back(
                    {static_cast<std::size_t>(std::lower_bound(maturities_.begin(), maturities_.end(), b.maturity - kTimeEps) -
                                              maturities_.begin()),
                     b.G, b.amount});
        }

        for (const Time e : rights_)
        {
            G_.emplace_back();
            for (const Time T : maturities_)
                G_.back().push_back(T > e ? model_.G(e, T) : 0.0);
        }

        // Backward: what is held on a right's date, then where it is exercised.
        const Real spread = std::sqrt(model_.y(rights_.back()));
        exercised_.resize(R);
        boundary_.resize(R);
        held_.resize(R);
        std::vector<Real> terms(size());
        for (std::size_t k = R; k-- > 0;)
        {
            const Real half = std::max(kCover * std::sqrt(model_.y(rights_[k])), cover > 0.0 ? cover + 4.0 * spread : 0.0);
            if (k + 1 < R)
                held_[k] = tabulate(rights_[k], k + 1, -half, half, true);
            // The holder enters the swap when it is worth something, and more
            // than the option kept.
            const auto exercises = [&](Real x)
            {
                Real swap = 0.0;
                for (const Entered &b : entered_[k])
                    swap += b.amount * std::exp(-b.G * x);
                if (!(swap > 0.0))
                    return false;
                if (k + 1 == R)
                    return true;
                std::fill(terms.begin(), terms.end(), 0.0);
                held_[k].add(x, 1.0, 0, terms.data());
                Real kept = 0.0;
                for (std::size_t j = 0; j < maturities_.size(); ++j)
                    kept += terms[j];
                return swap >= kept;
            };
            Real a = -half, from = -kInfinity;
            bool in = exercises(a);
            for (int s = 1; s <= kScan; ++s)
            {
                const Real b = -half + 2.0 * half * static_cast<Real>(s) / static_cast<Real>(kScan);
                if (exercises(b) != in)
                {
                    Real l = a, u = b;
                    for (int it = 0; it < 60; ++it)
                    {
                        const Real m = 0.5 * (l + u);
                        (exercises(m) == in ? l : u) = m;
                    }
                    const Real at = 0.5 * (l + u);
                    boundary_[k].push_back(at);
                    if (in)
                        exercised_[k].push_back({from, at});
                    from = at;
                    in = !in;
                }
                a = b;
            }
            if (in)
                exercised_[k].push_back({from, kInfinity});
        }
    }

    std::size_t BermudanSensitivities::next_right(Time t) const
    {
        return static_cast<std::size_t>(std::upper_bound(rights_.begin(), rights_.end(), t + kTimeEps) - rights_.begin());
    }

    void BermudanSensitivities::step(std::size_t k, Time t, Real x, Real *out) const
    {
        const Time e = rights_[k];
        const std::size_t M = maturities_.size(), F = size();
        std::fill(out, out + F, 0.0);
        const auto law = model_.transition(t, e, e);
        const Real mean = law.decay * x + law.drift, sd = std::sqrt(law.variance);
        const Real discount = model_.zcb(t, e, x);

        // Exercised: closed forms, each bond under its own tilted law.
        for (const auto &[lower, upper] : exercised_[k])
            for (const Entered &b : entered_[k])
            {
                const Real shift = b.G * sd;
                const Real zl = (lower - mean) / sd + shift, zu = (upper - mean) / sd + shift;
                const Real amount = discount * b.amount * std::exp(-b.G * mean + 0.5 * shift * shift);
                // The upper tail as a difference of small numbers.
                out[b.index] += amount * (zl > 0.0 ? cdf(-zl) - cdf(-zu) : cdf(zu) - cdf(zl));
                out[M + k] -= amount * shift * (pdf(zl) - pdf(zu));
            }
        if (k + 1 == rights_.size())
            return;

        // Held: panels that cross no edge of the table nor of the exercise.
        const Table &table = held_[k];
        const std::size_t first = static_cast<std::size_t>(
            std::lower_bound(maturities_.begin(), maturities_.end(), rights_[k + 1] - kTimeEps) - maturities_.begin());
        const Real longest = std::max(model_.G(e, maturities_.back()), 0.0);
        const Real lo = mean - (kReach + longest * sd) * sd, hi = mean + kReach * sd;
        std::vector<Real> terms(F);
        const auto integrate = [&](Real a, Real b)
        {
            const Real half = 0.5 * (b - a), middle = 0.5 * (a + b);
            for (std::size_t q = 0; q < 2 * kPoint.size(); ++q)
            {
                const Real X = middle + (q % 2 == 0 ? half : -half) * kPoint[q / 2];
                const Real z = (X - mean) / sd;
                const Real weight = discount * kWeight[q / 2] * half / sd * pdf(z);
                std::fill(terms.begin() + static_cast<std::ptrdiff_t>(first), terms.end(), 0.0);
                table.add(X, weight, first, terms.data());
                Real vega = 0.0;
                for (std::size_t j = first; j < M; ++j)
                {
                    const Real G = G_[k][j];
                    vega -= terms[j] * G * (X - mean + G * law.variance);
                }
                for (std::size_t f = first; f < F; ++f)
                    out[f] += terms[f];
                out[M + k] += vega;
            }
        };
        const auto hold = [&](Real a, Real b)
        {
            a = std::max(a, lo);
            b = std::min(b, hi);
            auto edge = std::upper_bound(table.edges_.begin(), table.edges_.end(), a);
            while (a < b)
            {
                const Real end = edge == table.edges_.end() ? b : std::min(b, *edge++);
                const int panels = std::max(1, static_cast<int>(std::ceil((end - a) / (2.0 * sd))));
                const Real width = (end - a) / static_cast<Real>(panels);
                for (int s = 0; s < panels; ++s)
                    integrate(a + width * static_cast<Real>(s), a + width * static_cast<Real>(s + 1));
                a = end;
            }
        };
        Real from = -kInfinity;
        for (const auto &[lower, upper] : exercised_[k])
        {
            hold(from, lower);
            from = upper;
        }
        hold(from, kInfinity);
    }

    void BermudanSensitivities::to_expiries(Time t, std::size_t next, Real *vegas) const
    {
        // w_m = Σ_{n >= m} v_n Q_m / C_n: Q_m the variance interval m puts
        // in the state of a common date, C_n that of all of them up to n.
        const Real a = model_.mean_reversion();
        const auto cumulated = [&](std::size_t m)
        { return model_.transition(t, rights_[m], rights_[m]).variance * std::exp(2.0 * a * (rights_[m] - t)); };
        Real below = 0.0;
        for (std::size_t m = next; m < rights_.size(); ++m)
        {
            const Real up_to = cumulated(m);
            vegas[m] /= up_to - below;
            below = up_to;
        }
        for (std::size_t m = next; m < rights_.size(); ++m)
            vegas[m] = cumulated(m) * (vegas[m] - (m + 1 < rights_.size() ? vegas[m + 1] : 0.0));
    }

    void BermudanSensitivities::at(Time t, Real x, Real *out) const
    {
        const std::size_t next = next_right(t);
        if (next == rights_.size())
        {
            std::fill(out, out + size(), 0.0);
            return;
        }
        step(next, t, x, out);
        to_expiries(t, next, out + maturities_.size());
    }

    BermudanSensitivities::Table BermudanSensitivities::tabulate(Time t, std::size_t next, Real from, Real to,
                                                                 bool raw) const
    {
        // Each later boundary, carried back to t: where the state must be for
        // its mean to be on it, and what it still moves by until then.
        std::vector<Bend> bends;
        for (std::size_t m = next; m < rights_.size(); ++m)
        {
            const auto law = model_.transition(t, rights_[m], rights_[m]);
            for (const Real b : boundary_[m])
                bends.push_back({(b - law.drift) / law.decay, std::sqrt(law.variance) / law.decay});
        }
        Table out;
        out.t_ = t;
        out.functions_ = size();
        out.edges_.push_back(from);
        const Real longest = std::abs(model_.G(t, maturities_.back()));
        grade(from, to, bends, std::min(0.25 * (to - from), 2.0 / longest), out.edges_);
        const std::size_t cells = out.edges_.size() - 1;
        out.values_.resize((cells * kDegree + 1) * out.functions_);
        for (std::size_t j = 0; j <= cells * kDegree; ++j)
        {
            const std::size_t c = std::min(j / kDegree, cells - 1);
            const Real a = out.edges_[c], b = out.edges_[c + 1];
            const Real x = 0.5 * (a + b) + 0.5 * (b - a) * lobatto()[j - c * kDegree];
            Real *values = out.values_.data() + j * out.functions_;
            step(next, t, x, values);
            if (!raw)
                to_expiries(t, next, values + maturities_.size());
        }
        return out;
    }

    BermudanSensitivities::Table BermudanSensitivities::table(Time t, Real from, Real to) const
    {
        if (!(to > from) || !std::isfinite(from) || !std::isfinite(to))
            throw InvalidInput("Bermudan sensitivities: the states to cover must be a finite, non-empty range");
        const std::size_t next = next_right(t);
        if (next == rights_.size())
        {
            Table none;
            none.t_ = t;
            none.functions_ = size();
            return none;
        }
        return tabulate(t, next, from, to, false);
    }

} // namespace quantModeling
