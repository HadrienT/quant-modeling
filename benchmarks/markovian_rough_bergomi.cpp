// Issue #374, lead 7 (second half): Markovian approximations of the rough
// Bergomi model. The Volterra driver of the variance,
//
//   I_t = sqrt(2H) int_0^t K(t - s) dW_s,   K(t) = t^(H - 1/2),
//   V_t = xi0 exp(eta I_t - eta^2 Var[I_t] / 2),
//
// is replaced by N Ornstein-Uhlenbeck factors, K(t) ~ sum_i w_i exp(-x_i t),
// and compared with the library's hybrid scheme (kappa = 1, Bennedsen, Lunde &
// Pakkanen, arXiv 1507.03004; engines/mc/rough_bergomi_surface.cpp) and with
// the exact Gaussian law, all on the SAME Brownian path.
//
// Kernel rules (x, w):
//   BB     geometric Gaussian rule of Bayer & Breneis, arXiv 2108.05048 §2.1,
//          with the "numerical estimates" of xi_0, xi_n, m of its §4.2, plus
//          the node x_0 = 0 with the optimal weight of its Remark 2.14;
//   BBthm  the same with the parameters of its Corollary 3.1 (H = 0.1; only
//          to check the errors against its Table 1);
//   GG     geometric Gaussian rule of arXiv 2309.07023, Definition 3.1 and
//          Theorem 3.9 (L1 rate), with a = 4/T, b = 1/(2T) (its §4 "GG");
//   OL2    nodes and weights minimising the L2 error on [0, T];
//   BL2    the same with bounded nodes x <= L (its Appendix F); L is the
//          largest node its Table 1 publishes for H = 0.1, T = 1. The paper
//          describes the algorithm roughly; this version adds a ridge that
//          keeps the weights finite when nodes meet at the bound;
//   MS     hybrid multifactor: the kernel exact over the latest step, as in
//          the hybrid scheme, the exponentials only on [dt, T] (Romer's scheme
//          as described by Teng & Li, arXiv 2512.00448 eq. 2.3), here with
//          nodes and weights minimising the L2 error on [dt, T].
//
// How the noise is shared. Over one step, every scheme needs linear
// functionals of the same Brownian increment path: dW, int u^(H-1/2) dW,
// int (k+u)^(H-1/2) dW for each lag k, int exp(-x u) dW for each node. They
// are orthonormalised together (Gram-Schmidt with pivoting on a quadrature
// grid; the numerical rank is 45 for all the rules below together), so that one vector of independent
// normals a step drives the exact law, the hybrid scheme and every rule. The
// first two directions are the hybrid scheme's own two normals.
//
// Each kernel uses its own variance in the exponent, so E[V_t] = xi0 exactly;
// "hybrid-lib" keeps the library's t^(2H) instead.
//
// European prices are conditional on W (Romano & Touzi): the exact expectation
// of the log-Euler scheme over the orthogonal Brownian motion.
//
// Modes:
//   kernel <H> <steps/yr>                      L2 errors, nodes, E[V] error
//   smile  <H> <eta> <rho> <steps/yr> <pairs>  implied vols and an up-and-out
//   time   <H> <eta> <rho> <finest/yr> <pairs> time step error, multilevel beta
//   dense  <H> <eta> <rho> <pairs>             independent Cholesky reference
//   calib  <H> <eta> <rho> <steps/yr> <pairs>  the parameter shift that absorbs
//                                              the kernel error
//   cost   <H> <eta> <rho>                     CPU of the plain loops
//   library <H> <eta> <rho> <steps/yr> <paths> the library's surface pricer on
//                                              the same smile
// Build: g++ -std=c++20 -O3 -DNDEBUG -march=x86-64-v3 -ffp-contract=off
//   -Iinclude -I/usr/include/eigen3 benchmarks/markovian_rough_bergomi.cpp
//   libquantModeling.a -lpthread
// One thread. Results and reading: WP 26, "§ #374 lead 7, rough Bergomi".

#include "quantModeling/engines/mc/rough_bergomi_surface.hpp"
#include "quantModeling/utils/philox.hpp"

#include <Eigen/Dense>
#include <unsupported/Eigen/FFT>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace
{
    using Eigen::Index;
    using Mat = Eigen::MatrixXd;
    using RowMat = Eigen::Matrix<double, Eigen::Dynamic, Eigen::Dynamic, Eigen::RowMajor>;
    using Vec = Eigen::VectorXd;

    constexpr double kPi = 3.14159265358979323846;
    constexpr double kXi0 = 0.04;
    constexpr int kWeeks[4] = {1, 4, 13, 52}; // maturities, a year = 52 weeks
    const char *const kMatName[4] = {"1w", "4w", "13w", "52w"};
    constexpr int kNz = 7;
    constexpr double kZ[kNz] = {-2.0, -1.0, -0.5, 0.0, 0.5, 1.0, 2.0};
    constexpr double kBarrier = 1.25;

    double cpu_seconds()
    {
        timespec t{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
        return static_cast<double>(t.tv_sec) + 1e-9 * static_cast<double>(t.tv_nsec);
    }

    // ---------------------------------------------------------------- quadrature

    struct Quad
    {
        std::vector<double> x, w;
    };

    Quad gauss_legendre(int m)
    {
        Quad q;
        for (int i = 0; i < m; ++i)
        {
            double z = std::cos(kPi * (i + 0.75) / (m + 0.5)), dp = 0.0;
            for (int it = 0; it < 100; ++it)
            {
                double p0 = 1.0, p1 = z;
                for (int k = 2; k <= m; ++k)
                {
                    const double p2 = ((2.0 * k - 1.0) * z * p1 - (k - 1.0) * p0) / k;
                    p0 = p1;
                    p1 = p2;
                }
                if (m == 1)
                    p1 = z, p0 = 1.0;
                dp = m * (z * p1 - p0) / (z * z - 1.0);
                const double dz = p1 / dp;
                z -= dz;
                if (std::abs(dz) < 1e-16)
                    break;
            }
            q.x.push_back(z);
            q.w.push_back(2.0 / ((1.0 - z * z) * dp * dp));
        }
        return q;
    }

    void add_panel(Quad &out, double a, double b, const Quad &gl)
    {
        for (std::size_t i = 0; i < gl.x.size(); ++i)
        {
            out.x.push_back(0.5 * (a + b) + 0.5 * (b - a) * gl.x[i]);
            out.w.push_back(0.5 * (b - a) * gl.w[i]);
        }
    }

    /// Nodes on (0, T] for integrals of t^(2H-1), t^(H-1/2) and exponentials
    /// of any rate: t = T v^(1/2H), dyadic panels in v.
    Quad singular_quadrature(double T, double H, int nodes = 16)
    {
        const Quad gl = gauss_legendre(nodes);
        Quad v;
        double hi = 1.0;
        const double shrink = std::pow(0.5, 2.0 * H); // panels dyadic in t
        for (int p = 0; p < 90; ++p, hi *= shrink)
            add_panel(v, hi * shrink, hi, gl);
        add_panel(v, 0.0, hi, gl);
        for (std::size_t i = 0; i < v.x.size(); ++i)
        {
            const double p = 1.0 / (2.0 * H), vi = v.x[i];
            v.w[i] *= T * p * std::pow(vi, p - 1.0);
            v.x[i] = T * std::pow(vi, p);
        }
        return v;
    }

    Quad log_quadrature(double a, double b)
    {
        static const Quad gl = gauss_legendre(16);
        const int panels = std::max(1, static_cast<int>(std::ceil(std::log2(b / a))));
        Quad v;
        const double r = std::pow(b / a, 1.0 / panels);
        double lo = a;
        for (int p = 0; p < panels; ++p, lo *= r)
            add_panel(v, lo, lo * r, gl);
        return v;
    }

    /// m-point Gauss rule of the discrete measure (x, w): Stieltjes recurrence
    /// then Golub-Welsch.
    Quad gauss_of_measure(const Quad &mu, int m)
    {
        const auto n = static_cast<Index>(mu.x.size());
        const Eigen::ArrayXd x = Eigen::Map<const Eigen::ArrayXd>(mu.x.data(), n);
        const Eigen::ArrayXd w = Eigen::Map<const Eigen::ArrayXd>(mu.w.data(), n);
        Eigen::ArrayXd p0 = Eigen::ArrayXd::Zero(n), p1 = Eigen::ArrayXd::Constant(n, 1.0 / std::sqrt(w.sum()));
        Mat J = Mat::Zero(m, m);
        double b = 0.0;
        for (int k = 0; k < m; ++k)
        {
            const double a = (w * x * p1 * p1).sum();
            J(k, k) = a;
            Eigen::ArrayXd p2 = (x - a) * p1 - b * p0;
            b = std::sqrt((w * p2 * p2).sum());
            if (k + 1 < m)
                J(k, k + 1) = J(k + 1, k) = b;
            p0 = p1;
            p1 = p2 / b;
        }
        const Eigen::SelfAdjointEigenSolver<Mat> es(J);
        Quad q;
        for (int i = 0; i < m; ++i)
        {
            q.x.push_back(es.eigenvalues()(i));
            q.w.push_back(w.sum() * es.eigenvectors()(0, i) * es.eigenvectors()(0, i));
        }
        return q;
    }

    // ---------------------------------------------------------------- the rules

    struct Rule
    {
        std::string name;
        std::vector<double> x, w; ///< t^(H-1/2) ~ sum w exp(-x t), t in years
        bool near = false;        ///< the kernel exact over the latest step
        bool two = false;         ///< innovations carried by two normals
        double max_node() const { return *std::max_element(x.begin(), x.end()); }
    };

    /// ||K - sum w exp(-x .)||_2 over the quadrature's interval.
    double l2_error(const Rule &r, const Quad &q, double H)
    {
        double s = 0.0;
        for (std::size_t j = 0; j < q.x.size(); ++j)
        {
            double e = std::pow(q.x[j], H - 0.5);
            for (std::size_t i = 0; i < r.x.size(); ++i)
                e -= r.w[i] * std::exp(-r.x[i] * q.x[j]);
            s += q.w[j] * e * e;
        }
        return std::sqrt(s);
    }

    double l1_error(const Rule &r, const Quad &q, double H)
    {
        double s = 0.0;
        for (std::size_t j = 0; j < q.x.size(); ++j)
        {
            double e = std::pow(q.x[j], H - 0.5);
            for (std::size_t i = 0; i < r.x.size(); ++i)
                e -= r.w[i] * std::exp(-r.x[i] * q.x[j]);
            s += q.w[j] * std::abs(e);
        }
        return s;
    }

    /// Variable projection: the weights solve the linear least squares for the
    /// nodes exp(theta); Levenberg-Marquardt on theta <= log L.
    class L2Fit
    {
      public:
        /// ridge > 0 penalises the weights of the normalised exponentials:
        /// without it, nodes held under a bound coalesce there and their
        /// weights diverge with opposite signs.
        L2Fit(const Quad &q, double H, double ridge = 0.0)
            : q_(q), ridge_(ridge)
        {
            const auto n = static_cast<Index>(q.x.size());
            sw_.resize(n);
            b_.resize(n);
            for (Index j = 0; j < n; ++j)
            {
                const auto jj = static_cast<std::size_t>(j);
                sw_(j) = std::sqrt(q.w[jj]);
                b_(j) = sw_(j) * std::pow(q.x[jj], H - 0.5);
            }
        }

        Vec residual(const Vec &theta, Vec *weights = nullptr) const
        {
            Mat A(b_.size(), theta.size());
            for (Index i = 0; i < theta.size(); ++i)
            {
                const double x = std::exp(theta(i));
                for (Index j = 0; j < b_.size(); ++j)
                    A(j, i) = sw_(j) * std::exp(-x * q_.x[static_cast<std::size_t>(j)]);
            }
            const Vec norms = A.colwise().norm().transpose().cwiseMax(1e-300);
            A = A * norms.cwiseInverse().asDiagonal();
            Vec b = b_;
            if (ridge_ > 0.0)
            {
                A.conservativeResize(b_.size() + theta.size(), Eigen::NoChange);
                A.bottomRows(theta.size()) = ridge_ * Mat::Identity(theta.size(), theta.size());
                b.conservativeResize(A.rows());
                b.tail(theta.size()).setZero();
            }
            const Eigen::ColPivHouseholderQR<Mat> qr(A);
            const Vec c = qr.solve(b);
            if (weights)
                *weights = c.cwiseQuotient(norms);
            return b - A * c;
        }

        double optimise(Vec &theta, double log_l) const
        {
            theta = theta.cwiseMin(log_l);
            Vec r = residual(theta);
            double cost = r.squaredNorm(), lambda = 1e-2;
            for (int it = 0; it < 300; ++it)
            {
                Mat J(r.size(), theta.size());
                for (Index i = 0; i < theta.size(); ++i)
                {
                    Vec p = theta, m = theta;
                    p(i) += 1e-4;
                    m(i) -= 1e-4;
                    J.col(i) = (residual(p) - residual(m)) / 2e-4;
                }
                Mat JTJ = J.transpose() * J;
                Vec g = J.transpose() * r;
                for (Index i = 0; i < theta.size(); ++i) // the active bound
                    if (theta(i) >= log_l && g(i) < 0.0)
                    {
                        JTJ.row(i).setZero();
                        JTJ.col(i).setZero();
                        JTJ(i, i) = 1.0;
                        g(i) = 0.0;
                    }
                bool moved = false;
                double gain = 0.0;
                for (int tries = 0; tries < 12 && !moved; ++tries)
                {
                    Mat M = JTJ;
                    M.diagonal() *= 1.0 + lambda;
                    M.diagonal().array() += 1e-14 * JTJ.diagonal().maxCoeff();
                    Vec step = -M.ldlt().solve(g);
                    step = step.cwiseMax(-1.0).cwiseMin(1.0);
                    const Vec t = (theta + step).cwiseMin(log_l);
                    const Vec rt = residual(t);
                    if (rt.squaredNorm() < cost)
                    {
                        gain = 1.0 - rt.squaredNorm() / cost;
                        theta = t;
                        r = rt;
                        cost = rt.squaredNorm();
                        lambda = std::max(lambda * 0.2, 1e-10);
                        moved = true;
                    }
                    else
                        lambda *= 6.0;
                }
                if (!moved || gain < 1e-8)
                    break;
            }
            return std::sqrt(cost);
        }

        /// Best of several starts: the previous optimum plus one node at
        /// several places, and equal spacings in log x.
        Rule fit(const std::string &name, int n, double max_x, const std::vector<double> &previous,
                 double x_low, double x_high) const
        {
            const double log_l = std::log(max_x);
            std::vector<Vec> starts;
            for (const double f : {0.25, 0.5, 0.75, 1.0})
            {
                Vec t(n);
                const double lo = std::log(x_low), hi = lo + f * (std::min(std::log(x_high), log_l) - lo);
                for (int i = 0; i < n; ++i)
                    t(i) = n == 1 ? 0.5 * (lo + hi) : lo + (hi - lo) * i / (n - 1);
                starts.push_back(t);
            }
            if (static_cast<int>(previous.size()) == n - 1 && n > 1)
            {
                std::vector<double> s = previous;
                std::sort(s.begin(), s.end());
                std::vector<double> extra{std::log(s.front()) - 1.5, std::log(s.back()) + 1.0,
                                          std::log(s.back()) + 3.0};
                for (std::size_t i = 0; i + 1 < s.size(); ++i)
                    extra.push_back(0.5 * std::log(s[i] * s[i + 1]));
                for (const double e : extra)
                {
                    Vec t(n);
                    for (int i = 0; i + 1 < n; ++i)
                        t(i) = std::log(s[static_cast<std::size_t>(i)]);
                    t(n - 1) = e;
                    starts.push_back(t);
                }
            }
            double best = std::numeric_limits<double>::infinity();
            Vec arg;
            for (Vec &t : starts)
            {
                const double e = optimise(t, log_l);
                if (e < best)
                {
                    best = e;
                    arg = t;
                }
            }
            Vec w;
            residual(arg, &w);
            Rule r;
            r.name = name;
            for (int i = 0; i < n; ++i)
            {
                r.x.push_back(std::exp(arg(i)));
                r.w.push_back(w(i));
            }
            return r;
        }

      private:
        Quad q_;
        double ridge_;
        Vec sw_, b_;
    };

    /// The Gauss rule of level m of x^(-H-1/2) dx / Gamma(1/2 - H) on each of
    /// the n geometric intervals of [xi0, xin], and x_0 = 0 with the weight
    /// minimising the L2 error (arXiv 2108.05048 §2.1, Remark 2.14).
    Rule geometric_rule(const std::string &name, int m, int n, double xi0, double xin, double T, double H)
    {
        Rule r;
        r.name = name;
        const double c = 1.0 / std::tgamma(0.5 - H), ratio = std::pow(xin / xi0, 1.0 / n);
        double lo = xi0;
        for (int i = 0; i < n; ++i, lo *= ratio)
        {
            Quad mu = log_quadrature(lo, lo * ratio);
            for (std::size_t j = 0; j < mu.x.size(); ++j)
                mu.w[j] *= c * std::pow(mu.x[j], -H - 0.5);
            const Quad g = gauss_of_measure(mu, m);
            r.x.insert(r.x.end(), g.x.begin(), g.x.end());
            r.w.insert(r.w.end(), g.w.begin(), g.w.end());
        }
        // The best constant is the mean of K - sum over [0, T].
        double mean = std::pow(T, H + 0.5) / (H + 0.5);
        for (std::size_t i = 0; i < r.x.size(); ++i)
            mean -= r.w[i] * -std::expm1(-r.x[i] * T) / r.x[i];
        r.x.push_back(0.0);
        r.w.push_back(mean / T);
        return r;
    }

    double bb_a(double H)
    {
        return std::sqrt(1.0 / H + 1.0 / (1.5 - H));
    }

    /// arXiv 2108.05048 §4.2, "numerical estimates".
    Rule bb_rule(int N, double T, double H)
    {
        const double A = bb_a(H), s = std::sqrt(static_cast<double>(N));
        const int m = std::max(1, static_cast<int>(std::lround(0.9 / A * s)));
        const int n = std::max(1, static_cast<int>(std::lround(static_cast<double>(N) / m)));
        const double xi0 = 0.65 / T * std::exp(3.1 * H) * std::exp(-1.8 * s / ((1.5 - H) * A));
        const double xin = 1.0 / T * std::exp(3.0 * std::pow(H, -0.4)) * std::exp(1.8 * s / (H * A));
        return geometric_rule("BB-" + std::to_string(N), m, n, xi0, xin, T, H);
    }

    /// The constants its Corollary 3.1 prints for H = 0.1, T = 1.
    Rule bb_corollary_rule(int N)
    {
        const double s = std::sqrt(static_cast<double>(N)), nd = N;
        const int m = std::max(1, static_cast<int>(std::ceil(0.1306 * s)));
        const int n = std::max(1, static_cast<int>(std::lround(nd / m)));
        return geometric_rule("BBthm-" + std::to_string(N), m, n,
                              4.3679 * std::pow(nd, 0.1135) * std::exp(-0.2322 * s),
                              0.1421 * std::pow(nd, -1.5889) * std::exp(3.2511 * s), 1.0, 0.1);
    }

    /// arXiv 2309.07023 Definition 3.1 / Theorem 3.9 with its §4's a and b.
    Rule gg_rule(int N, double T, double H)
    {
        const double h = H + 0.5, alpha = std::log(3.0 + 2.0 * std::sqrt(2.0)), a = 4.0 / T, b = 0.5 / T;
        const int m = std::max(1, static_cast<int>(std::lround(std::sqrt(h * N))));
        const int n = std::max(1, static_cast<int>(std::lround(std::sqrt(N / h))));
        const double xin = b * std::exp(alpha / std::sqrt(h) * std::sqrt(static_cast<double>(N)));
        Rule r;
        r.name = "GG-" + std::to_string(N);
        const double c = 1.0 / std::tgamma(0.5 - H);
        const auto xi = [&](int i)
        { return a * std::pow(xin / a, static_cast<double>(i) / n); };
        // [0, xi_1]: weight x^(-H-1/2), by x = xi_1 v^(1/(1/2-H)).
        Quad mu;
        const Quad gl = gauss_legendre(16);
        double hi = 1.0;
        for (int p = 0; p < 50; ++p, hi *= 0.5)
            add_panel(mu, 0.5 * hi, hi, gl);
        const double q = 1.0 / (0.5 - H);
        for (std::size_t j = 0; j < mu.x.size(); ++j)
        {
            mu.w[j] *= c * q * std::pow(xi(1), 0.5 - H);
            mu.x[j] = xi(1) * std::pow(mu.x[j], q);
        }
        const Quad g = gauss_of_measure(mu, m);
        r.x = g.x;
        r.w = g.w;
        const Quad glm = gauss_legendre(m);
        for (int i = 1; i < n; ++i)
        {
            Quad pn;
            add_panel(pn, xi(i), xi(i + 1), glm);
            for (std::size_t j = 0; j < pn.x.size(); ++j)
            {
                r.x.push_back(pn.x[j]);
                r.w.push_back(c * pn.w[j] * std::pow(pn.x[j], -H - 0.5));
            }
        }
        return r;
    }

    /// Largest nodes arXiv 2309.07023 Table 1 publishes for BL2, H = 0.1, T = 1.
    constexpr double kBl2Log10[10] = {0.34, 0.94, 1.67, 2.24, 2.81, 3.32, 3.77, 4.52, 4.90, 5.27};

    struct RuleSet
    {
        std::vector<Rule> bb, gg, ol2, bl2, ms; ///< index N - 1 for the optimised ones
    };

    RuleSet make_rules(double H, double dt, int n_ol2, int n_bl2, int n_ms)
    {
        RuleSet s;
        const Quad far = log_quadrature(dt, 1.0);
        for (const int N : {2, 4, 8, 16})
        {
            s.bb.push_back(bb_rule(N, 1.0, H));
            s.gg.push_back(gg_rule(N, 1.0, H));
        }
        const L2Fit f0(singular_quadrature(1.0, H, 6), H), f1(far, H), f2(singular_quadrature(1.0, H, 6), H, 1e-3);
        std::vector<double> prev;
        for (int N = 1; N <= n_ol2; ++N)
        {
            s.ol2.push_back(f0.fit("OL2-" + std::to_string(N), N, 1e18, prev, 0.3, std::pow(10.0, 1.6 * N)));
            prev = s.ol2.back().x;
        }
        prev.clear();
        for (int N = 1; N <= n_bl2; ++N)
        {
            const double L = std::pow(10.0, kBl2Log10[N - 1]);
            s.bl2.push_back(f2.fit("BL2-" + std::to_string(N), N, L, prev, 0.05, L));
            prev = s.bl2.back().x;
        }
        prev.clear();
        for (int N = 1; N <= n_ms; ++N)
        {
            s.ms.push_back(f1.fit("MS-" + std::to_string(N), N, 1e18, prev, 0.05, 2.0 / dt));
            s.ms.back().near = true;
            s.ms.back().two = true;
            prev = s.ms.back().x;
        }
        return s;
    }

    // ------------------------------------------------- one noise for every scheme

    enum class Kind
    {
        exact,
        hybrid,
        hybrid_lib,
        factors
    };

    struct Scheme
    {
        std::string name;
        Kind kind = Kind::factors;
        Rule rule;
        RowMat lag;              ///< exact, hybrid: coefficient of normal r at lag k
        Mat inn;                 ///< factors: innovation of each on the normals
        Vec decay, weight;       ///< exp(-x dt), w in units of the step
        std::vector<double> var; ///< Var[I at step m]
    };

    /// The orthonormal directions of one step of length dt and every scheme's
    /// coefficients on them. In units of the step: I = sqrt(2H) dt^H (...).
    class Noise
    {
      public:
        Noise(double H, double dt, std::size_t n, const std::vector<Rule> &rules, bool with_exact = true)
            : H_(H), dt_(dt), n_(n), scale_(std::sqrt(2.0 * H) * std::pow(dt, H))
        {
            const Quad q = singular_quadrature(1.0, H);
            const auto Q = static_cast<Index>(q.x.size());
            const double alpha = H - 0.5;
            std::vector<Vec> f; // functional j as a vector of L2(0, 1)
            const auto vec = [&](const std::function<double(double)> &g)
            {
                Vec v(Q);
                for (Index j = 0; j < Q; ++j)
                    v(j) = std::sqrt(q.w[static_cast<std::size_t>(j)]) * g(q.x[static_cast<std::size_t>(j)]);
                return v;
            };
            f.push_back(vec([](double)
                            { return 1.0; }));
            const std::size_t lags = with_exact ? n : 1;
            for (std::size_t k = 0; k < lags; ++k)
                f.push_back(vec([&](double u)
                                { return std::pow(static_cast<double>(k) + u, alpha); }));
            const std::size_t first_node = f.size();
            std::vector<double> scale(f.size(), 1.0);
            for (const Rule &r : rules)
                for (std::size_t i = 0; i < r.x.size(); ++i)
                {
                    const double x = r.x[i] * dt;
                    f.push_back(vec([&](double u)
                                    { return std::exp(-x * u); }));
                    scale.push_back(std::abs(r.w[i]) * std::pow(dt, -alpha));
                }
            // Pivoted Gram-Schmidt, dW then the near integral first.
            std::vector<Vec> basis, res = f;
            for (;;)
            {
                std::size_t pick = basis.size();
                if (basis.size() >= 2)
                {
                    double best = 0.0;
                    for (std::size_t j = 0; j < f.size(); ++j)
                    {
                        const double e = scale[j] * res[j].norm();
                        if (e > best)
                        {
                            best = e;
                            pick = j;
                        }
                    }
                    if (best < 1e-7 || basis.size() >= 60)
                    {
                        dropped_ = best;
                        break;
                    }
                }
                Vec e = res[pick];
                for (const Vec &b : basis)
                    e -= b.dot(e) * b;
                e.normalize();
                for (Vec &v : res)
                    v -= e.dot(v) * e;
                basis.push_back(e);
            }
            R_ = static_cast<Index>(basis.size());
            Mat C(static_cast<Index>(f.size()), R_);
            for (std::size_t j = 0; j < f.size(); ++j)
                for (Index r = 0; r < R_; ++r)
                    C(static_cast<Index>(j), r) = basis[static_cast<std::size_t>(r)].dot(f[j]);
            near_ = C.row(1).transpose();

            if (with_exact)
            {
                Scheme e;
                e.name = "exact";
                e.kind = Kind::exact;
                e.lag = C.middleRows(1, static_cast<Index>(n));
                schemes.push_back(e);
            }
            for (const Kind kind : {Kind::hybrid, Kind::hybrid_lib})
            {
                Scheme h;
                h.name = kind == Kind::hybrid ? "hybrid" : "hybrid-lib";
                h.kind = kind;
                h.lag = RowMat::Zero(static_cast<Index>(n), R_);
                h.lag.row(0) = near_.transpose();
                for (std::size_t k = 1; k < n; ++k)
                {
                    const double kk = static_cast<double>(k);
                    h.lag(static_cast<Index>(k), 0) =
                        (std::pow(kk + 1.0, alpha + 1.0) - std::pow(kk, alpha + 1.0)) / (alpha + 1.0);
                }
                schemes.push_back(h);
            }
            auto row = static_cast<Index>(first_node);
            for (const Rule &r : rules)
            {
                Scheme s;
                s.name = r.name + (r.two ? "" : r.near ? "f"
                                                       : "");
                s.rule = r;
                const auto N = static_cast<Index>(r.x.size());
                s.inn = C.middleRows(row, N);
                row += N;
                s.decay.resize(N);
                s.weight.resize(N);
                for (Index i = 0; i < N; ++i)
                {
                    s.decay(i) = std::exp(-r.x[static_cast<std::size_t>(i)] * dt);
                    s.weight(i) = r.w[static_cast<std::size_t>(i)] * std::pow(dt, -alpha);
                }
                if (r.two) // project the innovations on dW and one more normal
                {
                    Vec y = near_;
                    if (!r.near)
                        y = s.inn.transpose() * s.weight;
                    y(0) = 0.0;
                    y.normalize();
                    const Vec a0 = s.inn.col(0), a1 = s.inn * y;
                    s.inn = a1 * y.transpose();
                    s.inn.col(0) = a0;
                }
                schemes.push_back(s);
            }
            for (Scheme &s : schemes)
                s.var = variance(s);
        }

        Index rank() const { return R_; }
        double dropped() const { return dropped_; }
        double scale() const { return scale_; }
        double dt() const { return dt_; }
        std::size_t steps() const { return n_; }
        double H() const { return H_; }
        const Vec &near() const { return near_; }

        /// The kernel at lag k on the normals, whatever the scheme.
        Mat lag_table(const Scheme &s) const
        {
            if (s.kind != Kind::factors)
                return s.lag;
            Mat t(static_cast<Index>(n_), R_);
            Vec w = s.weight;
            for (std::size_t k = 0; k < n_; ++k)
            {
                t.row(static_cast<Index>(k)) = (s.inn.transpose() * w).transpose();
                w = w.cwiseProduct(s.decay);
            }
            if (s.rule.near)
                t.row(0) = near_.transpose();
            return t;
        }

        /// I at steps 1..n from the normals Z (rank x steps).
        void drive(const Scheme &s, const Mat &Z, Eigen::ArrayXd &out) const
        {
            const auto n = static_cast<Index>(n_);
            out.setZero(n);
            if (s.kind != Kind::factors)
            {
                for (Index r = 0; r < R_; ++r)
                {
                    const Vec c = s.lag.col(r);
                    Index len = n;
                    while (len > 0 && std::abs(c(len - 1)) < 1e-11)
                        --len;
                    for (Index j = 0; j < n && len > 0; ++j)
                    {
                        const Index m = std::min(len, n - j);
                        out.segment(j, m) += Z(r, j) * c.head(m).array();
                    }
                }
            }
            else
            {
                const Mat e = s.inn * Z; // factors x steps
                Vec Y = Vec::Zero(s.decay.size());
                for (Index j = 0; j < n; ++j)
                {
                    Y = Y.cwiseProduct(s.decay);
                    if (s.rule.near)
                        out(j) = s.weight.dot(Y) + near_.dot(Z.col(j));
                    Y += e.col(j);
                    if (!s.rule.near)
                        out(j) = s.weight.dot(Y);
                }
            }
            out *= scale_;
        }

        std::vector<Scheme> schemes;

      private:
        std::vector<double> variance(const Scheme &s) const
        {
            std::vector<double> v(n_ + 1, 0.0);
            if (s.kind == Kind::hybrid_lib)
            {
                for (std::size_t m = 1; m <= n_; ++m)
                    v[m] = std::pow(static_cast<double>(m) * dt_, 2.0 * H_);
                return v;
            }
            const Mat t = lag_table(s);
            for (std::size_t m = 1; m <= n_; ++m)
                v[m] = v[m - 1] + scale_ * scale_ * t.row(static_cast<Index>(m - 1)).squaredNorm();
            return v;
        }

        double H_, dt_;
        std::size_t n_;
        double scale_, dropped_ = 0.0;
        Index R_ = 0;
        Vec near_;
    };

    // ---------------------------------------------------------------- pricing

    double norm_cdf(double x)
    {
        return 0.5 * std::erfc(-x * 0.70710678118654752440);
    }

    /// Out-of-the-money option on a lognormal of mean F and log-variance v.
    double otm(double F, double K, double v, bool call)
    {
        const double s = std::sqrt(v), d1 = std::log(F / K) / s + 0.5 * s, d2 = d1 - s;
        return call ? F * norm_cdf(d1) - K * norm_cdf(d2) : K * norm_cdf(-d2) - F * norm_cdf(-d1);
    }

    double vega(double K, double T, double vol)
    {
        const double s = vol * std::sqrt(T), d1 = -std::log(K) / s + 0.5 * s;
        return std::sqrt(T) * std::exp(-0.5 * d1 * d1) / std::sqrt(2.0 * kPi);
    }

    double implied(double price, double K, double T, bool call)
    {
        double lo = 1e-4, hi = 3.0;
        for (int i = 0; i < 80; ++i)
        {
            const double m = 0.5 * (lo + hi);
            (otm(1.0, K, m * m * T, call) < price ? lo : hi) = m;
        }
        return 0.5 * (lo + hi);
    }

    struct Stat
    {
        double n = 0, m = 0, s = 0;
        void add(double x)
        {
            n += 1.0;
            const double d = x - m;
            m += d / n;
            s += d * (x - m);
        }
        double var() const { return n > 1 ? s / (n - 1.0) : 0.0; }
        double se() const { return std::sqrt(var() / n); }
    };

    struct Quotes
    {
        std::array<std::array<double, kNz>, 4> K{};
        Quotes()
        {
            for (std::size_t m = 0; m < 4; ++m)
                for (std::size_t z = 0; z < kNz; ++z)
                    K[m][z] = std::exp(kZ[z] * std::sqrt(kXi0 * kWeeks[m] / 52.0));
        }
    };

    struct Params
    {
        double H, eta, rho;
    };

    /// sqrt(V) at the left end of each step for the path (+) and its mirror.
    void vol_paths(const Eigen::ArrayXd &I, const std::vector<double> &var, double eta, Eigen::ArrayXd &sp,
                   Eigen::ArrayXd &sm)
    {
        const Index n = I.size();
        sp.resize(n);
        sm.resize(n);
        const double s0 = std::sqrt(kXi0);
        Eigen::ArrayXd c(n);
        c(0) = s0;
        for (Index i = 1; i < n; ++i)
            c(i) = var[static_cast<std::size_t>(i)];
        c.tail(n - 1) = s0 * (-0.25 * eta * eta * c.tail(n - 1)).exp();
        Eigen::ArrayXd g = Eigen::ArrayXd::Ones(n);
        g.tail(n - 1) = (0.5 * eta * I.head(n - 1)).exp();
        sp = c * g;
        sm = c / g;
    }

    /// Conditional prices of the smile and E[X] = 1's sample X1, averaged over
    /// the path and its mirror, for the steps grouped by `stride`.
    void conditional_prices(const Eigen::ArrayXd &sp, const Eigen::ArrayXd &sm, const Eigen::ArrayXd &dW,
                            double dt, double rho, const Quotes &q, std::size_t stride, double *px, double *x1)
    {
        const std::size_t n = static_cast<std::size_t>(dW.size());
        std::fill(px, px + 4 * kNz, 0.0);
        std::fill(x1, x1 + 4, 0.0);
        for (int side = 0; side < 2; ++side)
        {
            const Eigen::ArrayXd &s = side == 0 ? sp : sm;
            const double sign = side == 0 ? 1.0 : -1.0, h = dt * static_cast<double>(stride);
            double A = 0.0, B = 0.0;
            std::size_t next = 0;
            for (std::size_t i = 0; i < n && next < 4; i += stride)
            {
                double dw = 0.0;
                for (std::size_t j = 0; j < stride; ++j)
                    dw += dW(static_cast<Index>(i + j));
                const double v = s(static_cast<Index>(i));
                A += v * dw;
                B += v * v * h;
                while (next < 4 && (i + stride) * 52 == static_cast<std::size_t>(kWeeks[next]) * n)
                {
                    const double F = std::exp(rho * sign * A - 0.5 * rho * rho * B), var = (1.0 - rho * rho) * B;
                    x1[next] += 0.5 * F;
                    for (std::size_t z = 0; z < kNz; ++z)
                        px[next * kNz + z] += 0.5 * otm(F, q.K[next][z], var, kZ[z] >= 0.0);
                    ++next;
                }
            }
        }
    }

    /// Up-and-out call struck at 1, barrier kBarrier on `every` steps.
    double up_and_out(const Eigen::ArrayXd &sp, const Eigen::ArrayXd &sm, const Eigen::ArrayXd &dW,
                      const Eigen::ArrayXd &dB, double dt, double rho, int every, double *vanilla)
    {
        const double rb = std::sqrt(1.0 - rho * rho), lb = std::log(kBarrier);
        double sum = 0.0;
        *vanilla = 0.0;
        for (int side = 0; side < 2; ++side)
        {
            const Eigen::ArrayXd &s = side == 0 ? sp : sm;
            const double sign = side == 0 ? 1.0 : -1.0;
            double x = 0.0;
            bool alive = true;
            for (Index i = 0; i < dW.size(); ++i)
            {
                x += sign * s(i) * (rho * dW(i) + rb * dB(i)) - 0.5 * s(i) * s(i) * dt;
                if ((i + 1) % every == 0 && x >= lb)
                    alive = false;
            }
            const double pay = std::max(std::exp(x) - 1.0, 0.0);
            *vanilla += 0.5 * pay;
            sum += alive ? 0.5 * pay : 0.0;
        }
        return sum;
    }

    void draw(std::uint64_t seed, std::uint64_t path, Mat &Z, Eigen::ArrayXd &extra)
    {
        quantModeling::PhiloxGaussianSource src(seed, path);
        for (Index j = 0; j < Z.cols(); ++j)
            for (Index r = 0; r < Z.rows(); ++r)
                Z(r, j) = src.next();
        for (Index j = 0; j < extra.size(); ++j)
            extra(j) = src.next();
    }

    // ---------------------------------------------------------------- modes

    void mode_kernel(double H, int per_year)
    {
        const double g = std::tgamma(H + 0.5), dt = 1.0 / per_year;
        const Quad full = singular_quadrature(1.0, H), far = log_quadrature(dt, 1.0);
        const double norm = 1.0 / std::sqrt(2.0 * H), norm1 = 1.0 / (H + 0.5);
        std::printf("\n### kernel H=%.3g T=1, far part on [1/%d, 1]\n", H, per_year);
        std::printf("L2 errors are of t^(H-1/2)/Gamma(H+1/2), as in arXiv 2108.05048 Tables 1-2; ||K||_2 = %.4f\n",
                    norm / g);
        if (std::abs(H - 0.1) < 1e-12)
        {
            const double thm[5] = {0.975001, 0.899764, 0.757286, 0.571030, 0.372303};
            const double est[5] = {0.697745, 0.389907, 0.211681, 0.098789, 0.041534};
            const double nd[5] = {2, 4, 8, 16, 32};
            std::printf("check against the paper: N, corollary 3.1 here/paper/bound, estimates here/paper\n");
            for (std::size_t i = 0; i < 5; ++i)
            {
                const int N = static_cast<int>(nd[i]);
                std::printf("%3d  %.6f %.6f %.6f   %.6f %.6f\n", N, l2_error(bb_corollary_rule(N), full, H) / g,
                            thm[i],
                            std::sqrt(33.6483 * std::pow(nd[i], 0.3178) * std::exp(-0.6502 * std::sqrt(nd[i]))),
                            l2_error(bb_rule(N, 1.0, H), full, H) / g, est[i]);
            }
        }
        const RuleSet s = make_rules(H, dt, 16, 10, 10);
        const double A = bb_a(H);
        std::printf("%-8s %5s %10s %10s %9s %10s %9s %8s\n", "rule", "nodes", "L2", "L2[dt,T]", "L1 rel", "log10 xmax",
                    "min w", "estimate");
        const auto line = [&](const Rule &r, double rate)
        {
            const double e = l2_error(r, full, H) / g, f = l2_error(r, far, H) / g;
            std::printf("%-8s %5zu %10.6f %10.3e %8.4f%% %10.2f %9.2e", r.name.c_str(), r.x.size(),
                        r.near ? f : e, f, r.near ? 100.0 * l1_error(r, far, H) / norm1 : 100.0 * l1_error(r, full, H) / norm1,
                        std::log10(r.max_node()), *std::min_element(r.w.begin(), r.w.end()));
            if (rate > 0.0)
                std::printf(" %8.4f", rate);
            std::printf("\n");
        };
        int N = 2;
        for (const Rule &r : s.bb)
        {
            line(r, std::exp(0.065 * std::pow(H, -1.1)) * std::exp(-1.8 / A * std::sqrt(static_cast<double>(N))));
            N *= 2;
        }
        for (const Rule &r : s.gg)
            line(r, 0.0);
        for (const Rule &r : s.ol2)
            line(r, 0.0);
        for (const Rule &r : s.bl2)
            line(r, 0.0);
        for (const Rule &r : s.ms)
            line(r, 0.0);
        // What a calibration pays when H moves: the four-node fit, warm.
        {
            const L2Fit f1(far, H + 0.01);
            Vec t(4);
            for (Index i = 0; i < 4; ++i)
                t(i) = std::log(s.ms[3].x[static_cast<std::size_t>(i)]);
            const double t0 = cpu_seconds();
            const double e = f1.optimise(t, 40.0);
            std::printf("MS-4 refitted at H + 0.01 from H's nodes: L2 %.6f in %.1f ms of CPU\n", e / std::tgamma(H + 0.51),
                        1e3 * (cpu_seconds() - t0));
        }
        std::printf("MS-4 nodes and weights:");
        for (std::size_t i = 0; i < 4; ++i)
            std::printf("  (%.4f, %.4f)", s.ms[3].x[i], s.ms[3].w[i]);
        std::printf("\n");
        // E[V_t] of the hybrid scheme with the library's compensator.
        std::printf("E[V_t]/xi0 - 1 of the library's hybrid scheme (compensator t^2H), eta 1.9; vol bp = 1e4 * 0.2 * half\n");
        for (const int py : {52, 104, 260, 400, 520})
        {
            const double h = 1.0 / py;
            const Noise nz(H, h, static_cast<std::size_t>(py), {}, false);
            const std::vector<double> &v = nz.schemes[0].var;
            std::printf("  steps/yr %4d:", py);
            for (const int w : kWeeks)
            {
                const auto m = static_cast<std::size_t>(std::max(1, py * w / 52));
                const double b = std::expm1(0.5 * 1.9 * 1.9 * (v[m] - std::pow(static_cast<double>(m) * h, 2.0 * H)));
                std::printf("  %2dw %+.2e (%+.2f bp)", w, b, 1e4 * 0.2 * 0.5 * b);
            }
            std::printf("\n");
        }
    }

    std::vector<Rule> smile_rules(double H, double dt)
    {
        const RuleSet s = make_rules(H, dt, 10, 10, 8);
        std::vector<Rule> r = s.bb;
        r.insert(r.end(), s.gg.begin() + 1, s.gg.end());
        for (const std::size_t N : {1, 2, 3, 4, 6, 8, 10})
            r.push_back(s.ol2[N - 1]);
        for (const std::size_t N : {1, 2, 3, 4, 5, 6, 8, 10})
            r.push_back(s.bl2[N - 1]);
        r.push_back(s.bl2[7]);
        r.back().two = true;
        r.back().name += "/2";
        for (const std::size_t N : {1, 2, 3, 4, 5, 6, 8})
            r.push_back(s.ms[N - 1]);
        r.push_back(s.ms[3]);
        r.back().two = false;
        return r;
    }

    void mode_smile(const Params &p, int per_year, long long pairs)
    {
        const double dt = 1.0 / per_year;
        const auto n = static_cast<std::size_t>(per_year);
        const Noise nz(p.H, dt, n, smile_rules(p.H, dt));
        const std::size_t S = nz.schemes.size();
        const Quotes q;
        std::printf("\n### smile H=%.3g eta=%.3g rho=%.3g xi0=%.3g steps/yr=%d pairs=%lld rank=%d dropped=%.1e\n", p.H,
                    p.eta, p.rho, kXi0, per_year, pairs, static_cast<int>(nz.rank()), nz.dropped());
        double worst = 0.0;
        for (std::size_t m = 1; m <= n; ++m)
            worst = std::max(worst, std::abs(nz.schemes[0].var[m] / std::pow(static_cast<double>(m) * dt, 2 * p.H) - 1.0));
        std::printf("exact scheme: worst relative error of Var[I_t] against t^2H = %.1e\n", worst);

        constexpr std::size_t nq = 4 * kNz;
        std::vector<std::array<double, nq>> px(S);
        std::vector<std::array<double, 4>> x1(S);
        std::vector<std::vector<Stat>> val(S, std::vector<Stat>(nq + 2)), dif = val, hyb = val;
        std::array<double, nq> beta{};
        std::array<double, nq> sxy{}, sy{};
        std::array<double, 4> sx{}, sxx{};
        Mat Z(nz.rank(), static_cast<Index>(n));
        Eigen::ArrayXd B(static_cast<Index>(n)), I, sp, sm;
        const long long pilot = 2000;
        const double t0 = cpu_seconds();
        for (long long path = -pilot; path < pairs; ++path)
        {
            draw(path < 0 ? 777 : 1, static_cast<std::uint64_t>(path + pilot), Z, B);
            const Eigen::ArrayXd dW = std::sqrt(dt) * Z.row(0).transpose().array();
            const Eigen::ArrayXd dB = std::sqrt(dt) * B;
            double uo0 = 0.0, van0 = 0.0;
            for (std::size_t s = 0; s < (path < 0 ? 1 : S); ++s)
            {
                nz.drive(nz.schemes[s], Z, I);
                vol_paths(I, nz.schemes[s].var, p.eta, sp, sm);
                conditional_prices(sp, sm, dW, dt, p.rho, q, 1, px[s].data(), x1[s].data());
                if (path < 0)
                    break;
                double van = 0.0;
                const double uo = up_and_out(sp, sm, dW, dB, dt, p.rho, std::max(1, per_year / 260), &van);
                for (std::size_t k = 0; k < nq; ++k)
                    px[s][k] -= beta[k] * (x1[s][k / kNz] - 1.0);
                for (std::size_t k = 0; k < nq; ++k)
                {
                    val[s][k].add(px[s][k]);
                    dif[s][k].add(px[s][k] - px[0][k]);
                    if (s > 0)
                        hyb[s][k].add(px[s][k] - px[1][k]);
                }
                if (s == 0)
                    uo0 = uo, van0 = van;
                val[s][nq].add(uo);
                dif[s][nq].add(uo - uo0);
                val[s][nq + 1].add(van);
                dif[s][nq + 1].add(van - van0);
            }
            if (path < 0)
            {
                for (std::size_t m = 0; m < 4; ++m)
                    sx[m] += x1[0][m] - 1.0, sxx[m] += (x1[0][m] - 1.0) * (x1[0][m] - 1.0);
                for (std::size_t k = 0; k < nq; ++k)
                    sy[k] += px[0][k], sxy[k] += px[0][k] * (x1[0][k / kNz] - 1.0);
                if (path == -1)
                    for (std::size_t k = 0; k < nq; ++k)
                    {
                        const double N = static_cast<double>(pilot), mx = sx[k / kNz] / N;
                        beta[k] = (sxy[k] / N - mx * sy[k] / N) / (sxx[k / kNz] / N - mx * mx);
                    }
            }
        }
        std::printf("cpu %.0f s\n", cpu_seconds() - t0);
        std::array<double, nq> iv{}, vg{};
        std::printf("exact law on this grid: implied vol %% (se bp), strikes at %s sd\n", "-2 -1 -.5 0 .5 1 2");
        for (std::size_t m = 0; m < 4; ++m)
        {
            std::printf("%-4s", kMatName[m]);
            for (std::size_t z = 0; z < kNz; ++z)
            {
                const std::size_t k = m * kNz + z;
                const double T = kWeeks[m] / 52.0;
                iv[k] = implied(val[0][k].m, q.K[m][z], T, kZ[z] >= 0.0);
                vg[k] = vega(q.K[m][z], T, iv[k]);
                std::printf(" %7.3f (%.1f)", 100.0 * iv[k], 1e4 * val[0][k].se() / vg[k]);
            }
            std::printf("\n");
        }
        std::printf("implied vol error in bp against the exact law, same Brownian path (max paired se in brackets)\n");
        std::printf("%-11s", "scheme");
        for (std::size_t m = 0; m < 4; ++m)
            std::printf(" | %-46s", (std::string(kMatName[m]) + ": -2sd .. +2sd").c_str());
        std::printf(" | max|e| all, to +1sd | against the hybrid: max to +1sd (se), +2sd (se) | up-and-out diff (bp of S0)\n");
        for (std::size_t s = 1; s < S; ++s)
        {
            std::printf("%-11s", nz.schemes[s].name.c_str());
            double mx = 0.0, mx1 = 0.0, h1 = 0.0, h2 = 0.0, hs1 = 0.0, hs2 = 0.0;
            for (std::size_t m = 0; m < 4; ++m)
            {
                std::printf(" |");
                double se = 0.0;
                for (std::size_t z = 0; z < kNz; ++z)
                {
                    const std::size_t k = m * kNz + z;
                    const double v = implied(val[s][k].m, q.K[m][z], kWeeks[m] / 52.0, kZ[z] >= 0.0);
                    const double e = 1e4 * (v - iv[k]);
                    if (val[s][k].m > 1e-3 * val[0][k].m)
                        std::printf(" %5.1f", e);
                    else
                        std::printf("   n/a"); // no time value left
                    const double vh = implied(val[1][k].m, q.K[m][z], kWeeks[m] / 52.0, kZ[z] >= 0.0);
                    const double eh = std::abs(1e4 * (v - vh)), sh = 1e4 * hyb[s][k].se() / vg[k];
                    if (kZ[z] < 1.5 && eh > h1)
                        h1 = eh, hs1 = sh;
                    if (kZ[z] >= 1.5 && eh > h2)
                        h2 = eh, hs2 = sh;
                    se = std::max(se, 1e4 * dif[s][k].se() / vg[k]);
                    mx = std::max(mx, std::abs(e));
                    if (kZ[z] < 1.5)
                        mx1 = std::max(mx1, std::abs(e));
                }
                std::printf(" (%.2f)", se);
            }
            std::printf(" | %6.2f %6.2f | %6.2f (%.2f) %6.2f (%.2f) | %+.3f +- %.3f\n", mx, mx1, h1, hs1, h2, hs2, 1e4 * dif[s][nq].m, 1e4 * dif[s][nq].se());
        }
        std::printf("up-and-out call K=1 B=%.2f daily, 1y: exact %.6f +- %.6f; vanilla by plain Monte Carlo %.6f +- "
                    "%.6f, conditional %.6f\n",
                    kBarrier, val[0][nq].m, val[0][nq].se(), val[0][nq + 1].m, val[0][nq + 1].se(),
                    val[0][3 * kNz + 3].m);
    }

    void mode_time(const Params &p, int finest, long long pairs, bool with_exact)
    {
        const double dt = 1.0 / finest;
        const auto n = static_cast<std::size_t>(finest);
        // MS-10f on the finest grid: the kernel exact over a finest step, ten
        // exponentials beyond (L2 error 1e-5), so sqrt(V) at every date has the
        // exact law to that error, at a cost linear in the steps.
        RuleSet rs = make_rules(p.H, dt, 1, 6, 10);
        rs.ms[9].two = false;
        const std::vector<Rule> rules{rs.ms[9], rs.bl2[2], rs.bl2[5]};
        const Noise nz(p.H, dt, n, rules, with_exact);
        std::vector<std::size_t> strides;
        for (const int k : {80, 40, 20, 10, 8, 5, 4, 2, 1})
            if (finest % k == 0 && finest / k >= 52 && (finest / k) % 52 == 0)
                strides.push_back(static_cast<std::size_t>(k));
        const Quotes q;
        constexpr std::size_t nq = 4 * kNz;
        const std::size_t L = strides.size();
        std::vector<std::size_t> use;
        for (std::size_t s = 0; s < nz.schemes.size(); ++s)
            if (nz.schemes[s].kind == Kind::exact || nz.schemes[s].kind == Kind::factors)
                use.push_back(s);
        std::printf("\n### time H=%.3g eta=%.3g rho=%.3g finest steps/yr=%d pairs=%lld rank=%d\n", p.H, p.eta, p.rho,
                    finest, pairs, static_cast<int>(nz.rank()));
        // [scheme][level]: value, difference to the finest, successive difference; plain payoff's too
        const auto table = [&]
        { return std::vector<std::vector<std::vector<Stat>>>(use.size(), std::vector<std::vector<Stat>>(L, std::vector<Stat>(nq + 1))); };
        auto val = table(), tof = table(), step = table();
        Mat Z(nz.rank(), static_cast<Index>(n));
        Eigen::ArrayXd B(static_cast<Index>(n)), I, sp, sm;
        std::vector<std::array<double, nq + 1>> px(L);
        std::array<double, nq> beta{}, syy{};
        std::array<double, 4> sxx{};
        const long long pilot = 1000;
        const double t0 = cpu_seconds();
        for (long long path = -pilot; path < pairs; ++path)
        {
            if (path == 0)
                for (std::size_t k = 0; k < nq; ++k)
                    beta[k] = syy[k] / sxx[k / kNz];
            draw(path < 0 ? 778 : 2, static_cast<std::uint64_t>(path + pilot), Z, B);
            const Eigen::ArrayXd dW = std::sqrt(dt) * Z.row(0).transpose().array();
            const Eigen::ArrayXd dB = std::sqrt(dt) * B;
            for (std::size_t u = 0; u < use.size(); ++u)
            {
                const Scheme &s = nz.schemes[use[u]];
                nz.drive(s, Z, I);
                vol_paths(I, s.var, p.eta, sp, sm);
                for (std::size_t l = 0; l < L; ++l)
                {
                    double x1[4];
                    conditional_prices(sp, sm, dW, dt, p.rho, q, strides[l], px[l].data(), x1);
                    if (path < 0)
                    {
                        if (l + 1 == L && u == 0)
                            for (std::size_t k = 0; k < nq; ++k)
                            {
                                const double c = x1[k / kNz] - 1.0;
                                syy[k] += (px[l][k] - otm(1.0, q.K[k / kNz][k % kNz], kXi0 * kWeeks[k / kNz] / 52.0, kZ[k % kNz] >= 0.0)) * c;
                                sxx[k / kNz] += k % kNz == 0 ? c * c : 0.0;
                            }
                        continue;
                    }
                    for (std::size_t k = 0; k < nq; ++k) // E[X1] = 1 at every step size
                        px[l][k] -= beta[k] * (x1[k / kNz] - 1.0);
                    // The plain one-year at-the-money call, one path, no mirror:
                    const double rb = std::sqrt(1.0 - p.rho * p.rho), h = dt * static_cast<double>(strides[l]);
                    double x = 0.0;
                    for (std::size_t i = 0; i < n; i += strides[l])
                    {
                        double w = 0.0, b = 0.0;
                        for (std::size_t j = 0; j < strides[l]; ++j)
                            w += dW(static_cast<Index>(i + j)), b += dB(static_cast<Index>(i + j));
                        const double v = sp(static_cast<Index>(i));
                        x += v * (p.rho * w + rb * b) - 0.5 * v * v * h;
                    }
                    px[l][nq] = std::max(std::exp(x) - 1.0, 0.0);
                }
                if (path < 0)
                    continue;
                for (std::size_t l = 0; l < L; ++l)
                    for (std::size_t k = 0; k <= nq; ++k)
                    {
                        val[u][l][k].add(px[l][k]);
                        tof[u][l][k].add(px[l][k] - px[L - 1][k]);
                        if (l > 0)
                            step[u][l][k].add(px[l][k] - px[l - 1][k]);
                    }
            }
        }
        std::printf("cpu %.0f s\n", cpu_seconds() - t0);
        for (std::size_t u = 0; u < use.size(); ++u)
        {
            const Scheme &s = nz.schemes[use[u]];
            std::printf("--- %s: implied vol at step h less at step 1/%d, bp (max paired se)\n", s.name.c_str(), finest);
            for (std::size_t l = 0; l + 1 < L; ++l)
            {
                std::printf("  1/%-5d", finest / static_cast<int>(strides[l]));
                for (std::size_t m = 0; m < 4; ++m)
                {
                    std::printf(" |");
                    double se = 0.0;
                    for (std::size_t z = 0; z < kNz; ++z)
                    {
                        const std::size_t k = m * kNz + z;
                        const double T = kWeeks[m] / 52.0;
                        const double v0 = implied(val[u][L - 1][k].m, q.K[m][z], T, kZ[z] >= 0.0);
                        const double v = implied(val[u][l][k].m, q.K[m][z], T, kZ[z] >= 0.0);
                        std::printf(" %5.1f", 1e4 * (v - v0));
                        se = std::max(se, 1e4 * tof[u][l][k].se() / vega(q.K[m][z], T, v0));
                    }
                    std::printf(" (%.1f)", se);
                }
                std::printf("\n");
            }
            std::printf("  multilevel, one-year at-the-money call: V_l = Var[P_l - P_{l-1}] (conditional+mirror), plain; "
                        "Var P: %.3e %.3e\n",
                        val[u][L - 1][3 * kNz + 3].var(), val[u][L - 1][nq].var());
            for (std::size_t l = 1; l < L; ++l)
            {
                const double r = std::log2(static_cast<double>(strides[l - 1]) / static_cast<double>(strides[l]));
                const Stat &c = step[u][l][3 * kNz + 3], &d = step[u][l][nq];
                std::printf("    1/%-5d->1/%-5d %.3e %.3e", finest / static_cast<int>(strides[l - 1]),
                            finest / static_cast<int>(strides[l]), c.var(), d.var());
                if (l > 1)
                {
                    const double r0 = std::log2(static_cast<double>(strides[l - 2]) / static_cast<double>(strides[l - 1]));
                    if (std::abs(r - r0) < 1e-9)
                        std::printf("   beta %.2f %.2f", std::log2(step[u][l - 1][3 * kNz + 3].var() / c.var()) / r,
                                    std::log2(step[u][l - 1][nq].var() / d.var()) / r);
                }
                std::printf("\n");
            }
        }
    }

    /// The joint covariance of (dW_1..n, I_1..n) by quadrature written
    /// independently of Noise, its Cholesky factor, and prices on its own seed.
    void mode_dense(const Params &p, long long pairs)
    {
        const int n = 52;
        const double dt = 1.0 / n, a = p.H - 0.5;
        Mat C = Mat::Zero(2 * n, 2 * n);
        const Quad sq = singular_quadrature(1.0, p.H);
        for (int i = 1; i <= n; ++i)
        {
            C(i - 1, i - 1) = dt;
            for (int j = 1; j <= n; ++j)
            {
                if (j <= i) // Cov[I_i, dW_j]
                {
                    const double c = std::sqrt(2 * p.H) * (std::pow((i - j + 1) * dt, a + 1) - std::pow((i - j) * dt, a + 1)) / (a + 1);
                    C(n + i - 1, j - 1) = C(j - 1, n + i - 1) = c;
                }
                // Cov[I_i, I_j] = 2H int_0^s (t-u)^a (s-u)^a du, s = min
                const double t = std::max(i, j) * dt, s = std::min(i, j) * dt;
                double v = 0.0;
                for (std::size_t k = 0; k < sq.x.size(); ++k)
                    v += sq.w[k] * s * std::pow(t - s + s * sq.x[k], a) * std::pow(s * sq.x[k], a);
                C(n + i - 1, n + j - 1) = 2 * p.H * v;
            }
        }
        const Eigen::LLT<Mat> llt(C);
        const Mat Lc = llt.matrixL();
        const Noise nz(p.H, dt, n, {}, true);
        // The low-rank construction's covariance, from its lag tables.
        const Scheme &ex = nz.schemes[0];
        double worst = 0.0;
        for (int i = 1; i <= n; ++i)
            for (int j = 1; j <= i; ++j)
            {
                double v = 0.0;
                for (int k = 0; k < j; ++k)
                    v += ex.lag.row(k).dot(ex.lag.row(k + i - j));
                worst = std::max(worst, std::abs(nz.scale() * nz.scale() * v - C(n + i - 1, n + j - 1)));
                worst = std::max(worst, std::abs(nz.scale() * std::sqrt(dt) * ex.lag(i - j, 0) - C(n + i - 1, j - 1)));
            }
        std::printf("\n### dense H=%.3g eta=%.3g rho=%.3g: %d steps of 1/%d, Cholesky of the %dx%d covariance (%s); worst "
                    "entry of the shared-noise covariance against it %.1e\n",
                    p.H, p.eta, p.rho, n, n, 2 * n, 2 * n, llt.info() == Eigen::Success ? "ok" : "FAILED", worst);
        const Quotes q;
        constexpr std::size_t nq = 4 * kNz;
        std::array<std::array<Stat, nq>, 2> st;
        std::array<double, nq> px{};
        double x1[4];
        Mat Z(nz.rank(), n), G(2 * n, 1);
        Eigen::ArrayXd none(0), I, sp, sm, dW;
        for (long long path = 0; path < pairs; ++path)
        {
            draw(3, static_cast<std::uint64_t>(path), Z, none);
            nz.drive(ex, Z, I);
            dW = std::sqrt(dt) * Z.row(0).transpose().array();
            vol_paths(I, ex.var, p.eta, sp, sm);
            conditional_prices(sp, sm, dW, dt, p.rho, q, 1, px.data(), x1);
            for (std::size_t k = 0; k < nq; ++k)
                st[0][k].add(px[k]);
            draw(4, static_cast<std::uint64_t>(path), G, none);
            const Vec y = Lc.triangularView<Eigen::Lower>() * G.col(0);
            dW = y.head(n).array();
            I = y.tail(n).array();
            std::vector<double> var(static_cast<std::size_t>(n) + 1);
            for (int i = 1; i <= n; ++i)
                var[static_cast<std::size_t>(i)] = C(n + i - 1, n + i - 1);
            vol_paths(I, var, p.eta, sp, sm);
            conditional_prices(sp, sm, dW, dt, p.rho, q, 1, px.data(), x1);
            for (std::size_t k = 0; k < nq; ++k)
                st[1][k].add(px[k]);
        }
        std::printf("price of shared-noise exact scheme, dense Cholesky, difference in combined se\n");
        for (std::size_t m = 1; m < 4; ++m)
            for (const std::size_t z : {0u, 3u, 5u})
            {
                const Stat &x = st[0][m * kNz + z], &y = st[1][m * kNz + z];
                std::printf("  %-3s %+.1f sd  %.6f  %.6f  %+.2f se (se %.1e)\n", kMatName[m], kZ[z], x.m, y.m,
                            (x.m - y.m) / std::hypot(x.se(), y.se()), std::hypot(x.se(), y.se()));
            }
    }

    void mode_calib(const Params &p, int per_year, long long pairs)
    {
        // Smiles up to 26 weeks as the calibration (MAX_TTM 0.5): here the
        // three first maturities and strikes -2 .. +1 sd.
        const double dt = 1.0 / per_year;
        const auto n = static_cast<std::size_t>(per_year / 4); // 13 weeks
        const Quotes q;
        std::vector<std::size_t> pick;
        for (std::size_t m = 0; m < 3; ++m)
            for (std::size_t z = 0; z < kNz; ++z)
                if (kZ[z] < 1.5)
                    pick.push_back(m * kNz + z);
        const std::array<double, 3> bump{0.005, 0.05, 0.01};
        // The exact law's smile at the parameters and at each bump.
        std::vector<std::vector<Stat>> exact(7, std::vector<Stat>(4 * kNz));
        const RuleSet rs = make_rules(p.H, dt, 1, 8, 6);
        const std::vector<Rule> rules{rs.bl2[2], rs.bl2[3], rs.bl2[4], rs.bl2[5], rs.bl2[7],
                                      rs.ms[1], rs.ms[2], rs.ms[3], rs.ms[4], rs.ms[5]};
        std::printf("\n### calib H=%.3g eta=%.3g rho=%.3g steps/yr=%d pairs=%lld\n", p.H, p.eta, p.rho, per_year, pairs);
        const auto prices = [&](const Noise &nz, const Scheme &s, const Mat &Z, double eta, double rho, double *px)
        {
            Eigen::ArrayXd I, sp, sm;
            nz.drive(s, Z, I);
            vol_paths(I, s.var, eta, sp, sm);
            const Eigen::ArrayXd dW = std::sqrt(dt) * Z.row(0).transpose().array();
            std::fill(px, px + 4 * kNz, 0.0);
            for (int side = 0; side < 2; ++side)
            {
                const Eigen::ArrayXd &v = side == 0 ? sp : sm;
                double A = 0.0, B = 0.0;
                std::size_t next = 0;
                for (std::size_t i = 0; i < n; ++i)
                {
                    const auto ii = static_cast<Index>(i);
                    A += (side == 0 ? 1.0 : -1.0) * v(ii) * dW(ii);
                    B += v(ii) * v(ii) * dt;
                    while (next < 3 && (i + 1) * 52 == static_cast<std::size_t>(kWeeks[next] * per_year))
                    {
                        const double F = std::exp(rho * A - 0.5 * rho * rho * B);
                        for (std::size_t z = 0; z < kNz; ++z)
                            px[next * kNz + z] += 0.5 * otm(F, q.K[next][z], (1 - rho * rho) * B, kZ[z] >= 0.0);
                        ++next;
                    }
                }
            }
        };
        const Noise base(p.H, dt, n, rules);
        const Noise up(p.H + bump[0], dt, n, {}), dn(p.H - bump[0], dt, n, {});
        // The bumped H's normals: the first two directions (dW, near) are the
        // same functionals; the others are close, enough for a Jacobian.
        std::vector<std::vector<Stat>> sch(base.schemes.size(), std::vector<Stat>(4 * kNz));
        const Index R = std::max({base.rank(), up.rank(), dn.rank()});
        Mat Zall(R, static_cast<Index>(n));
        Eigen::ArrayXd none(0);
        std::array<double, 4 * kNz> px{};
        for (long long path = 0; path < pairs; ++path)
        {
            draw(5, static_cast<std::uint64_t>(path), Zall, none);
            const auto store = [&](std::vector<Stat> &st)
            {
                for (std::size_t k = 0; k < px.size(); ++k)
                    st[k].add(px[k]);
            };
            const Mat Z = Zall.topRows(base.rank());
            for (std::size_t s = 0; s < sch.size(); ++s)
            {
                prices(base, base.schemes[s], Z, p.eta, p.rho, px.data());
                store(sch[s]);
            }
            // Bumps on the hybrid scheme, whose two normals are the same for every H.
            prices(up, up.schemes[1], Zall.topRows(up.rank()), p.eta, p.rho, px.data());
            store(exact[0]);
            prices(dn, dn.schemes[1], Zall.topRows(dn.rank()), p.eta, p.rho, px.data());
            store(exact[1]);
            const Scheme &h = base.schemes[1];
            prices(base, h, Z, p.eta + bump[1], p.rho, px.data());
            store(exact[2]);
            prices(base, h, Z, p.eta - bump[1], p.rho, px.data());
            store(exact[3]);
            prices(base, h, Z, p.eta, p.rho + bump[2], px.data());
            store(exact[4]);
            prices(base, h, Z, p.eta, p.rho - bump[2], px.data());
            store(exact[5]);
        }
        const auto iv = [&](const std::vector<Stat> &st, std::size_t k)
        { return implied(st[k].m, q.K[k / kNz][k % kNz], kWeeks[k / kNz] / 52.0, kZ[k % kNz] >= 0.0); };
        const auto M = static_cast<Index>(pick.size());
        Mat J(M, 3);
        for (Index i = 0; i < M; ++i)
            for (Index c = 0; c < 3; ++c)
            {
                const auto cc = static_cast<std::size_t>(c);
                const std::size_t k = pick[static_cast<std::size_t>(i)];
                J(i, c) = (iv(exact[2 * cc], k) - iv(exact[2 * cc + 1], k)) / (2 * bump[cc]);
            }
        std::printf("Jacobian of the smile (bp of vol): H +0.01, eta +0.1, rho +0.01: rms %.1f %.1f %.1f\n",
                    100.0 * J.col(0).norm() / std::sqrt(static_cast<double>(M)),
                    1000.0 * J.col(1).norm() / std::sqrt(static_cast<double>(M)),
                    100.0 * J.col(2).norm() / std::sqrt(static_cast<double>(M)));
        std::printf("scheme: rms / max smile error (bp), parameter shift that absorbs it, rms / max left (bp)\n");
        for (std::size_t s = 1; s < sch.size(); ++s)
        {
            Vec e(M);
            for (Index i = 0; i < M; ++i)
                e(i) = iv(sch[s], pick[static_cast<std::size_t>(i)]) - iv(sch[0], pick[static_cast<std::size_t>(i)]);
            const Vec d = J.colPivHouseholderQr().solve(-e);
            const Vec left = e + J * d;
            const double root = std::sqrt(static_cast<double>(M));
            std::printf("  %-11s %6.2f %6.2f   dH %+.4f  deta %+.4f  drho %+.4f   %6.2f %6.2f\n", base.schemes[s].name.c_str(),
                        1e4 * e.norm() / root, 1e4 * e.cwiseAbs().maxCoeff(), d(0), d(1), d(2), 1e4 * left.norm() / root,
                        1e4 * left.cwiseAbs().maxCoeff());
        }
    }

    // ------------------------------------------------- the plain loops, for cost

    constexpr std::size_t kLanes = 8; // paths carried together

    struct Loop
    {
        std::size_t n = 0;
        double dt = 0, l11 = 0, l21 = 0, l22 = 0, s2h = 0;
        std::vector<double> b;    ///< far-field weights, in dt^alpha
        std::vector<double> comp; ///< -eta^2 Var / 4 + log(sqrt(xi0))
    };

    /// One date's spot of kLanes paths, given every sqrt(V): the part common
    /// to both schemes (one exponential and the log-Euler step a date).
    void finish_step(const double *I, double half_eta, double comp, double *s)
    {
        for (std::size_t l = 0; l < kLanes; ++l)
            s[l] = std::exp(half_eta * I[l] + comp);
    }

    void mode_cost(const Params &p)
    {
        std::printf("\n### cost H=%.3g eta=%.3g rho=%.3g, one thread, CLOCK_THREAD_CPUTIME_ID, best of 7\n", p.H, p.eta,
                    p.rho);
        std::printf("%zu paths carried together; ns per path-step: normals (3 a step), history or factors alone, "
                    "whole path without the normals\n",
                    kLanes);
        const double rb = std::sqrt(1 - p.rho * p.rho);
        for (const int n_int : {52, 200, 260, 520, 1040})
        {
            const auto n = static_cast<std::size_t>(n_int);
            const double dt = 1.0 / n_int;
            const RuleSet rs = make_rules(p.H, dt, 1, 8, 8);
            std::vector<double> g(3 * n * kLanes), dW((n + 1) * kLanes), far((n + 1) * kLanes);
            const long long reps = 400000 / n_int;
            double sink = 0.0;
            const auto time = [&](const std::function<void()> &f)
            {
                double best = 1e9;
                for (int k = 0; k < 7; ++k)
                {
                    const double t0 = cpu_seconds();
                    for (long long r = 0; r < reps; ++r)
                        f();
                    best = std::min(best, cpu_seconds() - t0);
                }
                return 1e9 * best / static_cast<double>(reps) / static_cast<double>(n * kLanes);
            };
            std::uint64_t path = 0;
            const double t_norm = time(
                [&]
                {
                    for (std::size_t l = 0; l < kLanes; ++l)
                    {
                        quantModeling::PhiloxGaussianSource src(9, path++);
                        for (std::size_t i = 0; i < 3 * n; ++i)
                            g[i * kLanes + l] = src.next();
                    }
                });
            const Noise nz(p.H, dt, n, rs.ms, false);
            const Scheme &hyb = nz.schemes[0];
            const double c0 = nz.near()(0), c1 = nz.near()(1), sdt = std::sqrt(dt), he = 0.5 * p.eta;
            std::vector<double> bk(n + 1, 0.0), comp(n + 1);
            for (std::size_t k = 1; k < n; ++k)
                bk[k] = hyb.lag(static_cast<Index>(k), 0);
            const auto set_comp = [&](const Scheme &s)
            {
                for (std::size_t i = 0; i <= n; ++i)
                    comp[i] = 0.5 * std::log(kXi0) - 0.25 * p.eta * p.eta * s.var[i];
            };
            Stat price;
            const auto payoff = [&](const double *x)
            {
                for (std::size_t l = 0; l < kLanes; ++l)
                    price.add(std::max(std::exp(x[l]) - 1.0, 0.0));
            };
            // The hybrid scheme's history, summed directly over eight paths.
            // The increments are packed first, or the sum strides over the other normals.
            const auto convolution = [&]
            {
                for (std::size_t i = 0; i < n; ++i)
                    for (std::size_t l = 0; l < kLanes; ++l)
                        dW[i * kLanes + l] = g[3 * i * kLanes + l];
                for (std::size_t i = 0; i < n; ++i)
                {
                    double acc[kLanes] = {};
                    for (std::size_t k = 1; k <= i; ++k)
                    {
                        const double w = bk[k];
                        const double *z = &dW[(i - k) * kLanes];
                        for (std::size_t l = 0; l < kLanes; ++l)
                            acc[l] += w * z[l];
                    }
                    for (std::size_t l = 0; l < kLanes; ++l)
                        far[i * kLanes + l] = acc[l];
                }
                sink += far[(n - 1) * kLanes];
            };
            const auto euler = [&](std::size_t i, const double *s, double *x)
            {
                const double *z = &g[3 * i * kLanes];
                for (std::size_t l = 0; l < kLanes; ++l)
                    x[l] += s[l] * sdt * (p.rho * z[l] + rb * z[2 * kLanes + l]) - 0.5 * s[l] * s[l] * dt;
            };
            const double sc = nz.scale();
            const auto hybrid_path = [&]
            {
                convolution();
                double x[kLanes] = {}, s[kLanes], I[kLanes];
                std::fill(s, s + kLanes, std::sqrt(kXi0));
                for (std::size_t i = 0; i < n; ++i)
                {
                    euler(i, s, x);
                    const double *z = &g[3 * i * kLanes];
                    for (std::size_t l = 0; l < kLanes; ++l)
                        I[l] = sc * (c0 * z[l] + c1 * z[kLanes + l] + far[i * kLanes + l]);
                    finish_step(I, he, comp[i + 1], s);
                }
                payoff(x);
            };
            set_comp(hyb);
            const double t_conv = time(convolution);
            const double t_hyb = time(hybrid_path);
            // The same convolution by FFT (Eigen's kissfft, real input, one path at a time).
            std::size_t nf = 1;
            while (nf < 2 * n)
                nf *= 2;
            Eigen::FFT<double> fft;
            fft.SetFlag(Eigen::FFT<double>::HalfSpectrum);
            std::vector<double> in(nf, 0.0), back(nf);
            std::vector<std::complex<double>> fb, fz;
            for (std::size_t k = 1; k < n; ++k)
                in[k] = bk[k];
            fft.fwd(fb, in);
            const double t_fft = time(
                [&]
                {
                    for (std::size_t l = 0; l < kLanes; ++l)
                    {
                        std::fill(in.begin(), in.end(), 0.0);
                        for (std::size_t i = 0; i < n; ++i)
                            in[i] = g[3 * i * kLanes + l];
                        fft.fwd(fz, in);
                        for (std::size_t i = 0; i < fz.size(); ++i)
                            fz[i] *= fb[i];
                        fft.inv(back, fz, static_cast<Index>(nf));
                        for (std::size_t i = 0; i < n; ++i)
                            far[i * kLanes + l] = back[i];
                    }
                    sink += far[(n - 1) * kLanes];
                });
            std::printf("steps %5zu  normals %6.2f | hybrid: direct sum %7.2f, FFT %6.2f, path %7.2f; multiply-adds a "
                        "path-step %.1f; history %zu doubles a path\n",
                        n, t_norm, t_conv, t_fft, t_hyb, 0.5 * static_cast<double>(n - 1), n);
            for (std::size_t N = 2; N <= 8; ++N)
            {
                if (N == 7)
                    continue;
                const Scheme &s = nz.schemes[1 + N]; // hybrid, hybrid-lib, MS-1..
                std::vector<double> Y(N * kLanes), wd(N), d(N), a0(N), a1(N);
                for (std::size_t i = 0; i < N; ++i)
                {
                    const auto ii = static_cast<Index>(i);
                    d[i] = s.decay(ii);
                    wd[i] = s.weight(ii) * s.decay(ii);
                    a0[i] = s.inn(ii, 0);
                    a1[i] = s.inn(ii, 1);
                }
                set_comp(s);
                const auto advance = [&](std::size_t i, double *f)
                {
                    // f = sum w d Y, then Y = d Y + a0 z0 + a1 z1: 4 N multiply-adds
                    const double *z = &g[3 * i * kLanes];
                    std::fill(f, f + kLanes, 0.0);
                    for (std::size_t j = 0; j < N; ++j)
                    {
                        double *y = &Y[j * kLanes];
                        for (std::size_t l = 0; l < kLanes; ++l)
                        {
                            f[l] += wd[j] * y[l];
                            y[l] = d[j] * y[l] + a0[j] * z[l] + a1[j] * z[kLanes + l];
                        }
                    }
                };
                const double t_fac = time(
                    [&]
                    {
                        std::fill(Y.begin(), Y.end(), 0.0);
                        double f[kLanes];
                        for (std::size_t i = 0; i < n; ++i)
                        {
                            advance(i, f);
                            sink += f[0];
                        }
                    });
                const auto factor_path = [&]
                {
                    std::fill(Y.begin(), Y.end(), 0.0);
                    double x[kLanes] = {}, v[kLanes], I[kLanes], f[kLanes];
                    std::fill(v, v + kLanes, std::sqrt(kXi0));
                    for (std::size_t i = 0; i < n; ++i)
                    {
                        euler(i, v, x);
                        advance(i, f);
                        const double *z = &g[3 * i * kLanes];
                        for (std::size_t l = 0; l < kLanes; ++l)
                            I[l] = sc * (c0 * z[l] + c1 * z[kLanes + l] + f[l]);
                        finish_step(I, he, comp[i + 1], v);
                    }
                    payoff(x);
                };
                const double t_path = time(factor_path);
                std::printf("             MS-%zu: factors %6.2f, path %6.2f; %zu multiply-adds, %zu doubles a path; "
                            "hybrid/factors whole path with normals: direct x%.2f, FFT x%.2f; normals shared by a mirror path: direct x%.2f, FFT x%.2f\n",
                            N, t_fac, t_path, 4 * N, N, (t_norm + t_hyb) / (t_norm + t_path),
                            (t_norm + t_hyb - t_conv + t_fft) / (t_norm + t_path),
                            (0.5 * t_norm + t_hyb) / (0.5 * t_norm + t_path),
                            (0.5 * t_norm + t_hyb - t_conv + t_fft) / (0.5 * t_norm + t_path));
                // The loop is the scheme the smile mode prices: same path from the same normals.
                if (N == 4)
                {
                    Mat Z = Mat::Zero(nz.rank(), static_cast<Index>(n));
                    for (std::size_t i = 0; i < n; ++i)
                        for (std::size_t r = 0; r < 2; ++r)
                            Z(static_cast<Index>(r), static_cast<Index>(i)) = g[(3 * i + r) * kLanes];
                    Eigen::ArrayXd I;
                    std::fill(Y.begin(), Y.end(), 0.0);
                    double f[kLanes], worst = 0.0;
                    nz.drive(s, Z, I);
                    for (std::size_t i = 0; i < n; ++i)
                    {
                        advance(i, f);
                        worst = std::max(worst, std::abs(sc * (c0 * g[3 * i * kLanes] + c1 * g[(3 * i + 1) * kLanes] + f[0]) -
                                                         I(static_cast<Index>(i))));
                    }
                    set_comp(hyb);
                    nz.drive(hyb, Z, I);
                    convolution();
                    double worst_h = 0.0;
                    for (std::size_t i = 0; i < n; ++i)
                        worst_h = std::max(worst_h, std::abs(sc * (c0 * g[3 * i * kLanes] + c1 * g[(3 * i + 1) * kLanes] +
                                                                   far[i * kLanes]) -
                                                             I(static_cast<Index>(i))));
                    std::printf("             check: plain loop against the shared-noise path, worst |dI|: factors %.1e, "
                                "hybrid %.1e\n",
                                worst, worst_h);
                }
            }
            // The library's surface pricer on the same grid.
            quantModeling::ForwardVarianceCurve xi;
            xi.times = {1.0};
            xi.xi = {kXi0};
            quantModeling::RoughBergomiSurfaceSettings st;
            st.steps_per_year = n_int;
            st.max_threads = 1;
            // Its worker thread's CPU is not this thread's: the process clock.
            st.n_paths = 2 * static_cast<int>(std::max(256LL, 1000000LL / (n_int * (1 + n_int / 100))));
            timespec t0{}, t1{};
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t0);
            const auto sf = quantModeling::rough_bergomi_surface({p.H, p.eta, p.rho}, xi, {{1.0, 0.0}}, st);
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t1);
            const double el = static_cast<double>(t1.tv_sec - t0.tv_sec) + 1e-9 * static_cast<double>(t1.tv_nsec - t0.tv_nsec);
            std::printf("             library rough_bergomi_surface: %.2f ns a path-step, normals included (shared by the "
                        "mirror path); vol %.4f\n",
                        1e9 * el / (static_cast<double>(st.n_paths) * static_cast<double>(n)), sf.implied_vols[0]);
            if (sink == 1.234)
                std::printf("%g", sink);
        }
    }

    /// The library's surface pricer against the shared-noise hybrid scheme.
    void mode_library(const Params &p, int per_year, int paths)
    {
        quantModeling::ForwardVarianceCurve xi;
        xi.times = {1.0};
        xi.xi = {kXi0};
        quantModeling::RoughBergomiSurfaceSettings st;
        st.steps_per_year = per_year;
        st.max_threads = 1;
        st.n_paths = paths;
        st.seed = 11;
        std::vector<quantModeling::RoughBergomiQuote> qs;
        const Quotes q;
        for (std::size_t m = 0; m < 4; ++m)
            for (std::size_t z = 0; z < kNz; ++z)
                qs.push_back({kWeeks[m] / 52.0, std::log(q.K[m][z])});
        const auto sf = quantModeling::rough_bergomi_surface({p.H, p.eta, p.rho}, xi, qs, st);
        std::printf("\n### library rough_bergomi_surface H=%.3g eta=%.3g rho=%.3g steps/yr=%d paths=%d: vol %% (se bp)\n",
                    p.H, p.eta, p.rho, per_year, paths);
        for (std::size_t m = 0; m < 4; ++m)
        {
            std::printf("%-4s", kMatName[m]);
            for (std::size_t z = 0; z < kNz; ++z)
            {
                const std::size_t k = m * kNz + z;
                std::printf(" %7.3f (%.1f)", 100.0 * sf.implied_vols[k],
                            1e4 * sf.std_errors[k] / vega(q.K[m][z], kWeeks[m] / 52.0, sf.implied_vols[k]));
            }
            std::printf("\n");
        }
    }
} // namespace

int main(int argc, char **argv)
{
    const std::string mode = argc > 1 ? argv[1] : "";
    const auto num = [&](int i, double d)
    { return argc > i ? std::atof(argv[i]) : d; };
    const Params p{num(2, 0.1), num(3, 1.9), num(4, -0.9)};
    if (mode == "kernel")
        mode_kernel(num(2, 0.1), static_cast<int>(num(3, 520)));
    else if (mode == "smile")
        mode_smile(p, static_cast<int>(num(5, 520)), static_cast<long long>(num(6, 20000)));
    else if (mode == "time")
        mode_time(p, static_cast<int>(num(5, 1040)), static_cast<long long>(num(6, 10000)), num(7, 1) > 0);
    else if (mode == "dense")
        mode_dense(p, static_cast<long long>(num(5, 200000)));
    else if (mode == "calib")
        mode_calib(p, static_cast<int>(num(5, 416)), static_cast<long long>(num(6, 20000)));
    else if (mode == "cost")
        mode_cost(p);
    else if (mode == "library")
        mode_library(p, static_cast<int>(num(5, 520)), static_cast<int>(num(6, 100000)));
    else
    {
        std::printf("modes: kernel, smile, time, dense, calib, cost, library (see the header)\n");
        return 1;
    }
    return 0;
}
