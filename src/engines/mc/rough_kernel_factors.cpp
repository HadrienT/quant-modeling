#include "quantModeling/engines/mc/rough_kernel_factors.hpp"

#include "quantModeling/core/types.hpp"
#include "quantModeling/utils/gauss_legendre.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <mutex>
#include <numeric>
#include <tuple>
#include <utility>

namespace quantModeling::mc
{

    namespace
    {
        using Eigen::Index;
        using Eigen::MatrixXd;
        using Eigen::VectorXd;

        /// Variable projection: for given log rates the weights solve a linear
        /// least squares, and Levenberg-Marquardt moves the log rates.
        class Fit
        {
          public:
            Fit(Real H, Real n)
            {
                // Sixteen Gauss nodes on each panel of about a factor 2 in u.
                const GaussLegendre16 gl;
                const int panels = std::max(1, static_cast<int>(std::ceil(std::log2(n))));
                const Real ratio = std::pow(n, 1.0 / panels);
                const Index m = static_cast<Index>(panels) * GaussLegendre16::kNodes;
                u_.resize(m), root_weight_.resize(m), kernel_.resize(m);
                Real lo = 1.0;
                Index j = 0;
                for (int p = 0; p < panels; ++p, lo *= ratio)
                    for (int i = 0; i < GaussLegendre16::kNodes; ++i, ++j)
                    {
                        const Real half = 0.5 * lo * (ratio - 1.0);
                        u_(j) = lo + half * (1.0 + gl.node[static_cast<std::size_t>(i)]);
                        root_weight_(j) = std::sqrt(half * gl.weight[static_cast<std::size_t>(i)]);
                        kernel_(j) = root_weight_(j) * std::pow(u_(j), H - 0.5);
                    }
            }

            /// The residual at the best weights, which are stored when asked.
            VectorXd residual(const VectorXd &log_rate, VectorXd *weights = nullptr) const
            {
                MatrixXd A(u_.size(), log_rate.size());
                for (Index i = 0; i < log_rate.size(); ++i)
                    A.col(i) = (root_weight_.array() * (-std::exp(log_rate(i)) * u_.array()).exp()).matrix();
                const VectorXd norm = A.colwise().norm().transpose().cwiseMax(1e-300);
                A = A * norm.cwiseInverse().asDiagonal();
                const VectorXd c = A.colPivHouseholderQr().solve(kernel_);
                if (weights)
                    *weights = c.cwiseQuotient(norm);
                return kernel_ - A * c;
            }

            /// Improves `x` in place; the squared error.
            Real optimise(VectorXd &x) const
            {
                VectorXd r = residual(x);
                Real cost = r.squaredNorm(), lambda = 1e-2;
                for (int iteration = 0; iteration < 200; ++iteration)
                {
                    MatrixXd J(r.size(), x.size());
                    for (Index i = 0; i < x.size(); ++i)
                    {
                        constexpr Real h = 1e-4;
                        VectorXd up = x, down = x;
                        up(i) += h, down(i) -= h;
                        J.col(i) = (residual(up) - residual(down)) / (2.0 * h);
                    }
                    const MatrixXd JTJ = J.transpose() * J;
                    const VectorXd g = J.transpose() * r;
                    Real gain = 0.0;
                    for (int tries = 0; tries < 12 && gain <= 0.0; ++tries)
                    {
                        MatrixXd M = JTJ;
                        M.diagonal() *= 1.0 + lambda;
                        M.diagonal().array() += 1e-14 * JTJ.diagonal().maxCoeff();
                        const VectorXd step = (-M.ldlt().solve(g)).cwiseMax(-1.0).cwiseMin(1.0);
                        const VectorXd candidate = x + step;
                        const VectorXd rc = residual(candidate);
                        if (rc.squaredNorm() < cost)
                        {
                            gain = 1.0 - rc.squaredNorm() / cost;
                            x = candidate, r = rc, cost = rc.squaredNorm();
                            lambda = std::max(0.2 * lambda, 1e-10);
                        }
                        else
                            lambda *= 6.0;
                    }
                    if (gain < 1e-8)
                        break;
                }
                return cost;
            }

            Real kernel_norm() const { return kernel_.norm(); }

          private:
            VectorXd u_, root_weight_, kernel_;
        };

        /// int_0^1 e^(-rate s) s^alpha ds, alpha > -1: e^(-rate) times the
        /// incomplete gamma function's series, whose terms are all positive.
        Real decayed_power_integral(Real rate, Real alpha)
        {
            Real term = 1.0 / (alpha + 1.0), sum = term;
            for (int k = 1; k < 1000 && term > 1e-17 * sum; ++k)
            {
                term *= rate / (alpha + 1.0 + k);
                sum += term;
            }
            return std::exp(-rate) * sum;
        }
    } // namespace

    RoughKernelFactors fit_rough_kernel(Real H, std::size_t n_steps, int terms)
    {
        if (!(H > 0.0 && H < 0.5) || terms < 1)
            throw InvalidInput("fit_rough_kernel: need 0 < H < 1/2 and at least one term");
        RoughKernelFactors out;
        if (n_steps <= 1)
            return out;
        const Real n = static_cast<Real>(n_steps);
        const Fit fit(H, n);

        // Equal spacings in the log rate from the slowest scale, 1 / (4 n), to
        // several fast ends: the best local optimum is kept.
        Real best = std::numeric_limits<Real>::infinity();
        VectorXd arg;
        for (const Real fastest : {0.1, 0.4, 1.5})
        {
            const Real lo = std::log(0.25 / n), hi = std::max(std::log(fastest), lo + 0.5 * terms);
            VectorXd x(terms);
            for (int i = 0; i < terms; ++i)
                x(i) = terms == 1 ? 0.5 * (lo + hi) : lo + (hi - lo) * i / (terms - 1);
            const Real cost = fit.optimise(x);
            if (cost < best)
                best = cost, arg = x;
        }
        VectorXd w;
        fit.residual(arg, &w);
        std::vector<Index> order(static_cast<std::size_t>(terms));
        std::iota(order.begin(), order.end(), Index{0});
        std::sort(order.begin(), order.end(), [&](Index a, Index b)
                  { return arg(a) < arg(b); });
        for (const Index i : order)
        {
            out.rate.push_back(std::exp(arg(i)));
            out.weight.push_back(w(i));
        }
        out.relative_error = std::sqrt(best) / fit.kernel_norm();
        return out;
    }

    namespace
    {
        /// The fit takes 10 to 30 ms and a request asks for the same one
        /// several times (a bumped run, a group of exercise dates): the last
        /// few are kept, for every thread.
        RoughKernelFactors cached_fit(Real H, std::size_t n_steps, int terms)
        {
            using Key = std::tuple<Real, std::size_t, int>;
            constexpr std::size_t kKept = 32;
            static std::mutex mutex;
            static std::deque<std::pair<Key, RoughKernelFactors>> kept;
            const Key key{H, n_steps, terms};
            const auto find = [&]
            { return std::find_if(kept.begin(), kept.end(), [&](const auto &k)
                                  { return k.first == key; }); };
            {
                const std::lock_guard lock(mutex);
                if (const auto it = find(); it != kept.end())
                    return it->second;
            }
            RoughKernelFactors fit = fit_rough_kernel(H, n_steps, terms);
            const std::lock_guard lock(mutex);
            if (find() == kept.end())
            {
                if (kept.size() == kKept)
                    kept.pop_front();
                kept.emplace_back(key, fit);
            }
            return fit;
        }
    } // namespace

    RoughFactorScheme rough_factor_scheme(Real H, Real dt, std::size_t n_steps, int terms)
    {
        if (!(dt > 0.0) || n_steps == 0)
            throw InvalidInput("rough_factor_scheme: need dt > 0 and at least one step");
        // The far kernel is read on [1, n_steps] steps: a grid of a few steps
        // needs no more exponentials than it has lags.
        const int used = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(std::max(terms, 0)), n_steps - 1));
        const RoughKernelFactors far = cached_fit(H, n_steps, std::max(used, 1));

        const Real alpha = H - 0.5, root_dt = std::sqrt(dt), scale = std::sqrt(2.0 * H);
        // (W1's increment, the latest step's Volterra integral): the hybrid
        // scheme's joint law (Bennedsen, Lunde & Pakkanen 2017, kappa = 1).
        const Real l21 = std::pow(dt, alpha + 1.0) / (alpha + 1.0) / root_dt;
        const Real near_variance = std::pow(dt, 2.0 * H) / (2.0 * H);
        const Real l22 = std::sqrt(std::max(near_variance - l21 * l21, Real(0.0)));

        RoughFactorScheme s;
        s.near0 = scale * l21, s.near1 = scale * l22;
        s.decay.assign(static_cast<std::size_t>(terms), 0.0);
        s.gain0 = s.gain1 = s.decay;
        for (std::size_t m = 0; m < far.rate.size(); ++m)
        {
            const Real x = far.rate[m], w = scale * std::pow(dt, alpha) * far.weight[m];
            // The factor's own integral over a step, projected on the two normals.
            const Real c0 = -std::expm1(-x) / x * root_dt;
            const Real cross = std::pow(dt, alpha + 1.0) * decayed_power_integral(x, alpha);
            s.decay[m] = std::exp(-x);
            s.gain0[m] = w * c0;
            s.gain1[m] = l22 > 1e-8 * l21 ? w * (cross - l21 * c0) / l22 : 0.0;
        }

        s.variance.assign(n_steps + 1, 0.0);
        std::vector<Real> y0 = s.gain0, y1 = s.gain1; // a unit draw's trace in the factors, lag by lag
        Real v = s.near0 * s.near0 + s.near1 * s.near1;
        for (std::size_t i = 1; i <= n_steps; ++i)
        {
            s.variance[i] = v;
            Real c0 = 0.0, c1 = 0.0;
            for (std::size_t m = 0; m < s.decay.size(); ++m)
            {
                y0[m] *= s.decay[m], y1[m] *= s.decay[m];
                c0 += y0[m], c1 += y1[m];
            }
            v += c0 * c0 + c1 * c1;
        }
        return s;
    }

} // namespace quantModeling::mc
