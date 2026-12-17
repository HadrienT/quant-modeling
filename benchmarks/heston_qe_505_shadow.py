"""#505 batch 16: a shadow copy of path_steps.hpp whose qe_variance_step dispatches on a global
variant, for benchmarks/heston_qe_505_b16.cpp only (never the library). Variants (QE505_VARIANT):
0 Andersen's trapezoid (the library's step); 1 batch 15's dt^3 variance term; 2 that term with the
gamma split matching the third cumulant at dt^3 (asymptotic); 3 as 2, the split in the quadratic
branch only; 4 kappa2 and kappa3 matched exactly given V (Riccati moments, both branches); 5 as 4 in
the quadratic branch, 1 in the exponential one. QE505_DMAX bounds the split (default 1/2).

    python benchmarks/heston_qe_505_shadow.py include/quantModeling/models/equity/path_steps.hpp \
        <dir>/quantModeling/models/equity/path_steps.hpp
    then compile the bench with -I<dir> first and -DQM_QE505_SHADOW (WP 34 § #505 batch 16).
"""

import pathlib
import sys

src = pathlib.Path(sys.argv[1]).read_text()
out = pathlib.Path(sys.argv[2])
old = """        const double K0s = corrected ? -log_mgf - (K1 + 0.5 * K3) * v : K0;
        const double var = K3 * v + K4 * v_next;
        mean = (r - q) * dt + K0s + K1 * v + K2 * v_next;"""
assert old in src
new = """        // ---- #505 bench variants (qe505_variant) ----
        double K3x = K3, K4x = K4, extra = 0.0;
        const bool exact505 = qe505_variant == 4 || (qe505_variant == 5 && psi <= qe_psi_c());
        if (qe505_variant != 0 && !exact505 && k * dt <= 0.5)
        {
            const double u_ = L * xi - 4.0 * k * rho;
            const double a2 = (u_ * u_ - 4.0 * k * k) / 48.0;
            const double b2c = k * (L * rho * xi - 3.0 * k * rho * rho + k) / 12.0;
            const double dt3 = dt * dt * dt;
            const double gap2 = dt3 * L * L * (a2 * v + b2c * th);
            double delta = 0.0;
            if ((qe505_variant == 2 || qe505_variant == 3) && (qe505_variant != 3 || psi <= qe_psi_c()))
            {
                // kappa3 gap at dt^3 (sympy, #505 batch 16)
                const double P = 2.0 * L * rho * rho * xi - L * xi - 6.0 * k * rho * rho * rho + 4.0 * k * rho;
                const double Q = 6.0 * k * rho * rho * rho - 2.0 * k * rho;
                const double g3 = dt3 * L * L * L * xi / 8.0 * (v * P + th * Q - rho * rho * rho * xi * xi);
                const double unit = dt * L * L * (1.0 - rho * rho); // K3 + K4
                const double denom = 3.0 * K2 * unit * s2;
                if (denom != 0.0)
                    delta = g3 / denom;
                const double dmax = qe505_delta_max;
                delta = delta > dmax ? dmax : (delta < -dmax ? -dmax : delta);
                K3x = (0.5 - delta) * unit;
                K4x = (0.5 + delta) * unit;
            }
            extra = gap2 - (K4x - K4) * (m - v);
            const double fl = -K3x * v;
            if (extra < fl)
                extra = fl;
        }
        if (exact505 && k * dt <= 0.5)
        {
            // exact matching of kappa2 and kappa3 given V (Riccati moments, cached per dt)
            double al2, be2, al3, be3;
            qe505_exact_moments(k, th, xi, rho, L, dt, al2, be2, al3, be3);
            const double ex2 = al2 + be2 * v, ex3 = al3 + be3 * v;
            double k3v;
            if (psi <= qe_psi_c())
            {
                const double inv = 1.0 / psi;
                const double b2_ = 2.0 * inv - 1.0 + sqrt(2.0 * inv) * sqrt(2.0 * inv - 1.0);
                const double a_ = m / (1.0 + b2_);
                k3v = 8.0 * a_ * a_ * a_ * (1.0 + 3.0 * b2_);
            }
            else
            {
                const double p_ = (psi - 1.0) / (psi + 1.0);
                const double beta_ = (1.0 - p_) / m;
                const double m1 = (1.0 - p_) / beta_, m2 = 2.0 * (1.0 - p_) / (beta_ * beta_),
                             m3 = 6.0 * (1.0 - p_) / (beta_ * beta_ * beta_);
                k3v = m3 - 3.0 * m2 * m1 + 2.0 * m1 * m1 * m1;
            }
            const double unit = dt * L * L * (1.0 - rho * rho);
            const double sch3 = K2 * K2 * K2 * k3v + 3.0 * K2 * K4 * s2;
            double delta = 0.0;
            const double denom = 3.0 * K2 * unit * s2;
            if (denom != 0.0)
                delta = (ex3 - sch3) / denom;
            const double dmax = qe505_delta_max;
            delta = delta > dmax ? dmax : (delta < -dmax ? -dmax : delta);
            K3x = (0.5 - delta) * unit;
            K4x = (0.5 + delta) * unit;
            extra = ex2 - (K2 * K2 * s2 + K3x * v + K4x * m);
            const double fl = -K3x * v;
            if (extra < fl)
                extra = fl;
        }
        const double Ax = K2 + 0.5 * K4x;
        if (Ax != A)
        {
            // recompute the martingale correction with the new A
            if (psi <= qe_psi_c())
            {
                const double inv = 1.0 / psi;
                const double b2 = 2.0 * inv - 1.0 + sqrt(2.0 * inv) * sqrt(2.0 * inv - 1.0);
                const double a = m / (1.0 + b2);
                corrected = Ax < 1.0 / (2.0 * a);
                if (corrected)
                {
                    const double one_m2Aa = 1.0 - 2.0 * Ax * a;
                    log_mgf = Ax * b2 * a / one_m2Aa - 0.5 * log(one_m2Aa);
                }
            }
            else
            {
                const double p = (psi - 1.0) / (psi + 1.0);
                const double beta = (1.0 - p) / m;
                corrected = Ax < beta;
                if (corrected)
                    log_mgf = log(p + beta * (1.0 - p) / (beta - Ax));
            }
        }
        const double K0s = corrected ? -log_mgf - (K1 + 0.5 * K3x) * v - 0.5 * extra : K0;
        const double var = K3x * v + K4x * v_next + extra;
        mean = (r - q) * dt + K0s + K1 * v + K2 * v_next;"""
src = src.replace(old, new)
hook = "namespace quantModeling::mc\n{"
assert hook in src
src = src.replace(
    hook,
    hook
    + """
    extern int qe505_variant;
    extern double qe505_delta_max;
    void qe505_exact_moments(double k, double th, double xi, double rho, double L, double dt, double &al2,
                             double &be2, double &al3, double &be3);
""",
    1,
)
out.parent.mkdir(parents=True, exist_ok=True)
out.write_text(src)
