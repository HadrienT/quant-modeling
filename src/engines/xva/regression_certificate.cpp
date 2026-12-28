#include "quantModeling/engines/xva/regression_certificate.hpp"

#include "quantModeling/utils/philox.hpp"
#include "quantModeling/utils/stats.hpp"
#include "quantModeling/utils/thread_pool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>

namespace quantModeling
{
    namespace
    {
        /// Of one sample at level l, weights and deflator included.
        struct Sample
        {
            Real fitted = 0.0; ///< V̂⁺
            Real gap = 0.0;    ///< V̂⁺ − V_l⁺
            Real change = 0.0; ///< V_l⁺ − ½(V'⁺ + V''⁺); 0 at l = 0
        };

        struct Moments
        {
            Real n = 0.0, sum = 0.0, squares = 0.0;
            std::uint64_t events = 0; ///< samples that are not zero

            void add(Real x)
            {
                n += 1.0;
                sum += x;
                squares += x * x;
                events += x != 0.0 ? 1 : 0;
            }
            void add(const Moments &o)
            {
                n += o.n;
                sum += o.sum;
                squares += o.squares;
                events += o.events;
            }
            Real mean() const { return n > 0.0 ? sum / n : 0.0; }
            Real variance() const { return n > 1.0 ? std::max(0.0, (squares - sum * sum / n) / (n - 1.0)) : 0.0; }
            Real error() const { return n > 1.0 ? std::sqrt(variance() / n) : 0.0; }
        };

        /// Below that many samples that are not zero, a variance says nothing:
        /// where the netting set is hardly ever worth something, all of them
        /// can miss it and claim an error of zero.
        constexpr std::uint64_t kEvents = 30;
        /// The least samples of a level.
        constexpr std::uint64_t kSamples = 200;
        constexpr Real kUnknown = std::numeric_limits<Real>::infinity();

        struct LevelMoments
        {
            Moments fitted, gap, change;

            /// A bound at 97.5 % on the share of the samples whose halves
            /// disagree, from the few that did (Poisson: 3.7 for none).
            Real share_of_changes() const
            {
                const Real k = static_cast<Real>(change.events);
                return (k + 2.0 * std::sqrt(k) + 3.7) / change.n;
            }
            /// The mean square of the gap where it is not zero: the size a
            /// change that was not seen would have.
            Real square_when_seen() const
            {
                return gap.events > 0 ? gap.squares / static_cast<Real>(gap.events) : 0.0;
            }
        };

        /// One thread's: outer paths, their fitted value and the inner paths
        /// that average it again.
        class Sampler
        {
          public:
            Sampler(const std::vector<CertifiedTrade> &trades, const xva::StateDynamics &pricing,
                    const std::vector<Real> &weights, const std::vector<Real> &cumulative, std::uint64_t seed)
                : trades_(trades), pricing_(pricing), weights_(weights), cumulative_(cumulative), gaussian_(seed), dates_(weights.size()), state_(dates_), values_(dates_), flows_(dates_)
            {
                for (const CertifiedTrade &t : trades)
                    workspaces_.push_back(t.value->make_workspace());
            }

            Sample draw(std::uint64_t path, int level)
            {
                gaussian_.set_path(path);
                const Real u = norm_cdf(gaussian_.next()) * cumulative_.back();
                const std::size_t date = std::min<std::size_t>(
                    static_cast<std::size_t>(std::upper_bound(cumulative_.begin(), cumulative_.end(), u) -
                                             cumulative_.begin()),
                    dates_ - 1);
                walk(0, date + 1, 0.0);

                const std::size_t inner = std::size_t{1} << level;
                Real known = 0.0; // the trades nothing is regressed for
                for (const CertifiedTrade &t : trades_)
                    if (!t.value->needs_pilot())
                        known += t.quantity * t.value->value(date, state_.data());
                Real fitted = known;
                std::array<Real, 2> halves{0.0, 0.0};
                for (std::size_t m = 0; m < inner; ++m)
                {
                    walk(date + 1, dates_, state_[date]);
                    Real later = 0.0;
                    for (std::size_t k = 0; k < trades_.size(); ++k)
                    {
                        const CertifiedTrade &t = trades_[k];
                        if (!t.value->needs_pilot())
                            continue;
                        if (m == 0)
                        {
                            // The fitted value reads the path up to its date
                            // alone, whatever follows.
                            t.value->evaluate_path(state_.data(), dates_, values_.data(), flows_.data(),
                                                   workspaces_[k].get());
                            fitted += t.quantity * values_[date];
                        }
                        else
                            t.value->path_cashflows(state_.data(), dates_, flows_.data(), values_.data(),
                                                    workspaces_[k].get());
                        for (std::size_t i = date + 1; i < dates_; ++i)
                            if (flows_[i] != 0.0)
                                later += t.quantity * flows_[i] * deflator(i);
                    }
                    halves[2 * m < inner ? 0 : 1] += later;
                }
                const Real discount = deflator(date);
                const auto average = [&](Real flows, std::size_t paths)
                { return known + flows / (static_cast<Real>(paths) * discount); };
                const Real scale = (weights_[date] < 0.0 ? -1.0 : 1.0) * cumulative_.back() * discount;
                const Real fine = std::max(average(halves[0] + halves[1], inner), 0.0);
                Sample out;
                out.fitted = scale * std::max(fitted, 0.0);
                out.gap = out.fitted - scale * fine;
                if (level > 0)
                {
                    // Zero when the halves have the same sign, and set so: the
                    // rounding left by the subtraction would pass for a change
                    // measured with a tiny error.
                    const Real one = average(halves[0], inner / 2), two = average(halves[1], inner / 2);
                    if ((one > 0.0) != (two > 0.0))
                        out.change = scale * (fine - 0.5 * std::max(one, two));
                }
                return out;
            }

          private:
            Real deflator(std::size_t i) const
            {
                return pricing_.weight_scale[i] * std::exp(pricing_.weight_G[i] * state_[i]);
            }
            void walk(std::size_t from, std::size_t to, Real x)
            {
                for (std::size_t i = from; i < to; ++i)
                    state_[i] = x = pricing_.decay[i] * x + pricing_.drift[i] + pricing_.sd[i] * gaussian_.next();
            }

            const std::vector<CertifiedTrade> &trades_;
            const xva::StateDynamics &pricing_;
            const std::vector<Real> &weights_;
            const std::vector<Real> &cumulative_;
            PhiloxGaussianSource gaussian_;
            std::size_t dates_;
            std::vector<Real> state_, values_, flows_;
            std::vector<std::unique_ptr<FutureValue::Workspace>> workspaces_;
        };

        /// The levels first..last with their samples.
        struct Plan
        {
            int first = 0, last = 0;
            std::vector<std::uint64_t> samples;
            Real truncation = 0.0;
        };

        /// The cheapest plan for a half-width of `wanted`, from the variance
        /// of the gap and of the change at each level and the constant c of
        /// E[change at l] = -c 2^-l. At most `most` paths, the least samples of
        /// each level included; no level at all if no gap has a known variance.
        Plan cheapest(const std::vector<Real> &gap, const std::vector<Real> &change, Real c, Real wanted, int max_level,
                      std::uint64_t most)
        {
            Plan best;
            Real best_cost = kUnknown;
            const auto cost_of = [](int l)
            { return std::ldexp(1.0, l); };
            for (int first = 0; first < static_cast<int>(gap.size()); ++first)
            {
                if (gap[static_cast<std::size_t>(first)] == kUnknown)
                    continue;
                Real root = std::sqrt(gap[static_cast<std::size_t>(first)] * cost_of(first));
                for (int last = first; last <= max_level; ++last)
                {
                    if (last > first)
                        root += std::sqrt(change[static_cast<std::size_t>(last)] * cost_of(last));
                    const Real least = static_cast<Real>(kSamples) * (cost_of(last + 1) - cost_of(first));
                    const Real budget = static_cast<Real>(most) - least;
                    if (!(budget > 0.0))
                        break;
                    const Real truncation = c * std::ldexp(1.0, -last);
                    // Out of reach at this level: what the budget gives.
                    const Real error = std::max((wanted - truncation) / 1.96, 0.0);
                    const bool within = error > 0.0 && root * root / (error * error) <= budget;
                    const Real spent = within ? root * root / (error * error) : budget;
                    const Real reached = truncation + 1.96 * root / std::sqrt(spent);
                    // Plans within the target by their cost, then the others
                    // by the half-width they reach.
                    const Real rank = within ? spent + least : static_cast<Real>(most) * (1.0 + reached / wanted);
                    if (!(rank < best_cost))
                        continue;
                    best_cost = rank;
                    best.first = first;
                    best.last = last;
                    best.truncation = truncation;
                    best.samples.clear();
                    for (int l = first; l <= last; ++l)
                    {
                        const Real v = l == first ? gap[static_cast<std::size_t>(l)] : change[static_cast<std::size_t>(l)];
                        const Real n = root > 0.0 ? std::sqrt(v / cost_of(l)) * spent / root : 0.0;
                        best.samples.push_back(std::max(static_cast<std::uint64_t>(n), kSamples));
                    }
                }
            }
            return best;
        }
    } // namespace

    RegressionCertificate regression_certificate(const std::vector<CertifiedTrade> &trades,
                                                 const xva::StateDynamics &pricing, const std::vector<Real> &weights,
                                                 std::uint64_t seed, const RegressionCertificateSettings &settings,
                                                 ThreadPool *pool)
    {
        if (std::none_of(trades.begin(), trades.end(), [](const CertifiedTrade &t)
                         { return t.value->needs_pilot(); }))
            throw InvalidInput("regression certificate: no trade is valued by regression");
        if (weights.empty() || weights.size() != pricing.decay.size())
            throw InvalidInput("regression certificate: one weight per date of the grid");
        if (!(settings.target > 0.0) || settings.planning_samples < 100 || settings.planning_levels < 2 ||
            settings.planning_levels > settings.max_level || settings.max_level > 20 || settings.max_paths <= kSamples)
            throw InvalidInput("regression certificate: the target must be > 0, with at least 100 planning samples on "
                               "2 levels or more, up to max_level <= 20, and a budget of more than 200 paths");
        std::vector<Real> cumulative;
        Real total = 0.0;
        for (const Real a : weights)
        {
            if (!std::isfinite(a))
                throw InvalidInput("regression certificate: the weights must be finite");
            cumulative.push_back(total += std::abs(a));
        }
        if (!(total > 0.0))
            throw InvalidInput("regression certificate: no date has a weight");

        RegressionCertificate out;
        // `run` is 0 for the planning and 1 for the estimate: each level of
        // each has its own draws. Sums by blocks of a fixed size, added in
        // order: the same bits whatever the threads.
        const auto level_run = [&](int run, int level, std::uint64_t samples)
        {
            constexpr std::size_t kBlock = 32;
            const std::size_t n = static_cast<std::size_t>(samples), blocks = (n + kBlock - 1) / kBlock;
            std::vector<LevelMoments> sums(blocks);
            const std::size_t workers = pool != nullptr ? pool->num_threads() + 1 : 1;
            const std::uint64_t stream =
                seed ^ (0xA24BAED4963EE407ull * static_cast<std::uint64_t>(2 * level + run + 1));
            run_in_chunks(pool, blocks, std::max<std::size_t>(1, blocks / (8 * workers)),
                          [&](std::size_t from, std::size_t to)
                          {
                              Sampler sampler(trades, pricing, weights, cumulative, stream);
                              for (std::size_t b = from; b < to; ++b)
                                  for (std::size_t p = b * kBlock; p < std::min(n, (b + 1) * kBlock); ++p)
                                  {
                                      const Sample s = sampler.draw(p, level);
                                      sums[b].fitted.add(s.fitted);
                                      sums[b].gap.add(s.gap);
                                      sums[b].change.add(s.change);
                                  }
                          });
            LevelMoments all;
            for (const LevelMoments &m : sums)
            {
                all.fitted.add(m.fitted);
                all.gap.add(m.gap);
                all.change.add(m.change);
            }
            out.paths += samples << level;
            return all;
        };

        // ── What each level is worth ────────────────────────────────────
        std::vector<Real> gap, change;
        Moments fitted;
        // c by least squares on the deepest levels, where E[change] = -c 2^-l
        // holds: weight 4^-l / var(mean). Only those that saw enough changes: on
        // a handful, the mean and its error are small together, and the level
        // that missed the most would weigh the most.
        const int deep = settings.planning_levels / 2;
        Real cross = 0.0, square = 0.0, unseen = 0.0;
        std::vector<Real> bound;
        for (int l = 0; l <= settings.planning_levels; ++l)
        {
            const LevelMoments m = level_run(0, l, settings.planning_samples);
            fitted.add(m.fitted);
            gap.push_back(m.gap.events < kEvents ? kUnknown : m.gap.variance());
            // A few samples of a rare event can miss it: not below the
            // theoretical decay by more than half.
            change.push_back(l < 2 ? m.change.variance()
                                   : std::max(m.change.variance(), 0.5 * change.back() * std::pow(2.0, -1.5)));
            bound.push_back(l > 0 ? m.share_of_changes() * m.square_when_seen() : 0.0);
            if (l == deep)
                unseen = std::ldexp(m.share_of_changes() * std::sqrt(m.square_when_seen()), l);
            const Real error = m.change.error();
            if (l >= deep && m.change.events >= kEvents)
            {
                const Real h = std::ldexp(1.0, -l);
                cross -= m.change.mean() * h / (error * error);
                square += h * h / (error * error);
            }
        }
        // No deep level saw enough changes: c and the variances are then what
        // the changes may be without having shown. Little next to a value
        // nearly always positive, a lot next to one that hardly ever is.
        const bool enough = square > 0.0;
        if (!enough)
            for (std::size_t l = 1; l < change.size(); ++l)
                change[l] = std::max(change[l], bound[l]);
        for (int l = settings.planning_levels + 1; l <= settings.max_level; ++l)
            change.push_back(change.back() * std::pow(2.0, -1.5));
        const Real c = enough ? std::abs(cross / square) + 1.96 / std::sqrt(square) : unseen;
        const Real scale = std::abs(fitted.mean());

        // ── The estimate ────────────────────────────────────────────────
        const Plan plan = cheapest(gap, change, c, settings.target * scale, settings.max_level, settings.max_paths);
        out.exposure = fitted.mean();
        out.exposure_std_error = fitted.error();
        out.half_width = kUnknown;
        if (plan.samples.empty())
            return out;
        Real variance = 0.0;
        bool seen = true;
        for (int l = plan.first; l <= plan.last; ++l)
        {
            const LevelMoments m = level_run(1, l, plan.samples[static_cast<std::size_t>(l - plan.first)]);
            fitted.add(m.fitted);
            const Moments &term = l == plan.first ? m.gap : m.change;
            out.bias += l == plan.first ? term.mean() : -term.mean();
            // Not below what the planning saw: a rare sign change can escape
            // the samples of a deep level.
            const Real planned = l == plan.first ? gap[static_cast<std::size_t>(l)] : change[static_cast<std::size_t>(l)];
            variance += std::max(term.variance(), planned) / term.n;
            seen = seen && (l > plan.first || term.events >= kEvents);
        }
        out.exposure = fitted.mean();
        out.exposure_std_error = fitted.error();
        out.bias_std_error = std::sqrt(variance);
        out.truncation = plan.truncation;
        if (seen)
            out.half_width = 1.96 * out.bias_std_error + plan.truncation;
        out.reached = out.half_width <= 1.1 * settings.target * std::abs(out.exposure);
        out.first_level = plan.first;
        out.last_level = plan.last;
        return out;
    }

} // namespace quantModeling
