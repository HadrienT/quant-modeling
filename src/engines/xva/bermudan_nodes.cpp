#include "quantModeling/engines/xva/bermudan_nodes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace quantModeling
{
    namespace
    {
        constexpr std::size_t kDegree = 6;
        constexpr std::size_t kNodes = kDegree + 1;
        /// Last two Chebyshev coefficients of a resolved cell, relative to
        /// the largest value of the date.
        constexpr Real kResolved = 2e-7;
        /// Halvings of a cell the coefficients can ask for.
        constexpr int kMaxHalvings = 5;
        /// Points on which the changes of sign of (exercise - continuation)
        /// are looked for.
        constexpr int kScan = 256;

        using Values = std::array<Real, kNodes>;

        /// cos(pi j / 6), increasing in x.
        const std::array<Real, kNodes> &lobatto()
        {
            static const std::array<Real, kNodes> z = []
            {
                std::array<Real, kNodes> out{};
                for (std::size_t j = 0; j < kNodes; ++j)
                    out[j] = -std::cos(std::numbers::pi * static_cast<Real>(j) / static_cast<Real>(kDegree));
                out[kDegree / 2] = 0.0;
                return out;
            }();
            return z;
        }

        /// Chebyshev coefficients of the interpolant at the Lobatto points.
        Values chebyshev(const Values &v)
        {
            Values c{};
            for (std::size_t k = 0; k < kNodes; ++k)
            {
                for (std::size_t j = 0; j < kNodes; ++j)
                {
                    // Node j is at the angle pi (N - j) / N.
                    const Real angle = std::numbers::pi * static_cast<Real>(k * (kDegree - j)) / static_cast<Real>(kDegree);
                    const Real end = j == 0 || j == kDegree ? 0.5 : 1.0;
                    c[k] += end * v[j] * std::cos(angle);
                }
                c[k] *= (k == 0 || k == kDegree ? 1.0 : 2.0) / static_cast<Real>(kDegree);
            }
            return c;
        }

        /// The same polynomial on the powers of z.
        std::vector<Real> powers(const Values &c)
        {
            Values before{}, term{}; // T_{k-1} and T_k
            before[0] = 1.0;
            term[1] = 1.0;
            std::vector<Real> out(kNodes, 0.0);
            out[0] = c[0];
            for (std::size_t k = 1; k < kNodes; ++k)
            {
                for (std::size_t j = 0; j < kNodes; ++j)
                    out[j] += c[k] * term[j];
                Values next{};
                for (std::size_t j = 0; j < kNodes; ++j)
                    next[j] = (j > 0 ? 2.0 * term[j - 1] : 0.0) - before[j];
                before = term;
                term = next;
            }
            return out;
        }

        /// The interpolant of one date, cell by cell from the left.
        class Cells
        {
          public:
            /// `width`: the scale the value bends on, around `bends`.
            Cells(const std::function<Real(Real)> &f, Real lo, Real hi, Real width, const std::vector<Real> &bends)
                : f_(f), width_(width), bends_(bends)
            {
                const Real at_lo = f_(lo), at_hi = f_(hi);
                scale_ = std::max(std::abs(at_lo), std::abs(at_hi));
                grade(lo, hi, at_lo, at_hi);
                // Past the ends: the tangents.
                const auto line = [this](const PolynomialRegression &end, Real x, Real side)
                {
                    const scripting::ExerciseRegression &p = end.coefficients();
                    Real slope = 0.0;
                    for (std::size_t k = 1; k < p.beta.size(); ++k)
                        slope += static_cast<Real>(k) * p.beta[k] * (k % 2 == 0 ? side : 1.0);
                    return PolynomialRegression::of_one_regressor(x, p.scale[0], {end(&x), slope});
                };
                const PolynomialRegression left = line(pieces_.front(), lo, -1.0), right = line(pieces_.back(), hi, 1.0);
                pieces_.insert(pieces_.begin(), left);
                pieces_.push_back(right);
                edges_.insert(edges_.begin(), lo);
                edges_.push_back(hi);
            }

            BucketedRegression take() { return BucketedRegression::of_pieces(std::move(edges_), std::move(pieces_)); }

          private:
            /// Halves [a, b] until it is no wider than its distance to the
            /// bends and their own width allow, then fits it.
            void grade(Real a, Real b, Real at_a, Real at_b)
            {
                Real away = std::numeric_limits<Real>::infinity();
                for (const Real x : bends_)
                    away = std::min(away, std::max({a - x, x - b, 0.0}));
                if (b - a > 1.5 * width_ + away)
                {
                    const Real middle = 0.5 * (a + b), at_middle = f_(middle);
                    grade(a, middle, at_a, at_middle);
                    grade(middle, b, at_middle, at_b);
                    return;
                }
                fit(a, b, at_a, at_b, kMaxHalvings);
            }

            void fit(Real a, Real b, Real at_a, Real at_b, int halvings)
            {
                const Real centre = 0.5 * (a + b), half = 0.5 * (b - a);
                Values v{};
                v.front() = at_a;
                v.back() = at_b;
                for (std::size_t j = 1; j < kDegree; ++j)
                    v[j] = f_(centre + half * lobatto()[j]);
                const Values c = chebyshev(v);
                if (halvings > 0 && std::max(std::abs(c[kDegree]), std::abs(c[kDegree - 1])) > kResolved * scale_)
                {
                    fit(a, centre, at_a, v[kDegree / 2], halvings - 1);
                    fit(centre, b, v[kDegree / 2], at_b, halvings - 1);
                    return;
                }
                if (!pieces_.empty())
                    edges_.push_back(a);
                pieces_.push_back(PolynomialRegression::of_one_regressor(centre, half, powers(c)));
            }

            const std::function<Real(Real)> &f_;
            Real width_, scale_ = 0.0;
            const std::vector<Real> &bends_;
            std::vector<Real> edges_;
            std::vector<PolynomialRegression> pieces_;
        };
    } // namespace

    std::vector<BucketedRegression> bermudan_continuation(const HullWhiteBermudanLattice &lattice,
                                                          const HullWhiteCurveModel &model,
                                                          const std::vector<Time> &times,
                                                          const std::vector<std::size_t> &exercise,
                                                          const std::function<Real(std::size_t, Real)> &right,
                                                          const StateRange &range)
    {
        const std::size_t n = times.size();
        if (range.from.size() != n || range.to.size() != n)
            throw InvalidInput("Bermudan nodes: one range of states per grid date is required");
        if (exercise.empty() || exercise.back() >= n)
            throw InvalidInput("Bermudan nodes: the exercise dates must be on the grid");
        std::vector<BucketedRegression> out(n);
        std::vector<Real> boundary; // of the right `next`, on its own date
        std::size_t next = exercise.size();
        for (std::size_t i = exercise.back() + 1; i-- > 0;)
        {
            if (next < exercise.size())
            {
                const Real lo = range.from[i], hi = range.to[i];
                if (!(hi > lo) || !std::isfinite(lo) || !std::isfinite(hi))
                    throw InvalidInput("Bermudan nodes: the states to cover must be a finite, non-empty range");
                // Where the state must be for its mean on the exercise date to
                // be on the boundary, and what it still moves by until then.
                const Time T = times[exercise[next]];
                const auto step = model.transition(times[i], T, T);
                std::vector<Real> bends;
                for (const Real b : boundary)
                    bends.push_back((b - step.drift) / step.decay);
                const std::function<Real(Real)> value = [&lattice, t = times[i]](Real x)
                { return lattice.value(t, x); };
                out[i] = Cells(value, lo, hi, std::sqrt(step.variance), bends).take();
            }
            if (next > 0 && exercise[next - 1] == i)
            {
                --next;
                boundary.clear();
                const Real lo = range.from[i], hi = range.to[i];
                const auto gain = [&](Real x)
                { return right(next, x) - std::max(out[i](&x), 0.0); };
                Real a = lo, at_a = gain(lo);
                for (int s = 1; s <= kScan; ++s)
                {
                    const Real b = lo + (hi - lo) * static_cast<Real>(s) / static_cast<Real>(kScan), at_b = gain(b);
                    if ((at_a > 0.0) != (at_b > 0.0))
                    {
                        Real l = a, u = b;
                        for (int it = 0; it < 60; ++it)
                        {
                            const Real m = 0.5 * (l + u);
                            ((gain(m) > 0.0) == (at_a > 0.0) ? l : u) = m;
                        }
                        boundary.push_back(0.5 * (l + u));
                    }
                    a = b;
                    at_a = at_b;
                }
            }
        }
        return out;
    }

} // namespace quantModeling
