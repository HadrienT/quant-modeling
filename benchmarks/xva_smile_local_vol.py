"""The share that one-year options see in the xVA engine (SmileMap, issue
#173) against a local-volatility simulation of the same smile: quantiles of
the share and of its moves over 0.04 year, before the expiry. Rates are zero.

The map is the exact quantile function here (no pieces), so this measures
the model, not the library, which tests/testSmileOptions.cpp does.

    python benchmarks/xva_smile_local_vol.py   # numpy and scipy, 20 s
"""

import numpy as np
from scipy.stats import norm

PATHS, STEPS = 40_000, 500
#: a, b, rho, m, s of the raw SVI of benchmarks/xva_smile_options.cpp, in
#: ln(K / F) / sqrt(T).
SMILES = {
    "index": (0.0040, 0.110, -0.70, 0.03, 0.045),
    "stock": (0.0550, 0.180, -0.45, 0.02, 0.060),
}


def total_variance(k, T, smile):
    a, b, rho, m, s = smile
    x = k / np.sqrt(T) - m
    return T * (a + b * (rho * x + np.sqrt(x * x + s)))


def local_volatility(k, T, smile):
    """Dupire's formula in total variance (Gatheral 2006, eq. 1.10)."""
    h, dt = 1e-3, 1e-4 * T
    up, w, down = (total_variance(k + e, T, smile) for e in (h, 0.0, -h))
    slope, bend = (up - down) / (2 * h), (up - 2 * w + down) / h**2
    in_time = (total_variance(k, T + dt, smile) - total_variance(k, T - dt, smile)) / (
        2 * dt
    )
    g = (1 - k * slope / (2 * w)) ** 2 - slope**2 / 4 * (1 / w + 0.25) + bend / 2
    return np.sqrt(np.clip(in_time / g, 1e-4, 9.0))


def quantile_map(smile):
    """G on the normal driver: strikes and the quantiles they are at."""
    k = np.linspace(-3.0, 1.5, 4000)
    h = 1e-4
    sd = np.sqrt(total_variance(k, 1.0, smile))
    skew = np.sqrt(total_variance(k + h, 1.0, smile))
    skew = (skew - np.sqrt(total_variance(k - h, 1.0, smile))) / (2 * h)
    d2 = -k / sd - sd / 2
    below = norm.cdf(-d2) + norm.pdf(d2) * skew
    kept = (below > 1e-7) & (below < 1 - 1e-7)
    return norm.ppf(below[kept]), np.exp(k[kept])


def main():
    rng = np.random.default_rng(1)
    nodes, weights = np.polynomial.hermite_e.hermegauss(40)
    weights = weights / weights.sum()
    for name, smile in SMILES.items():
        x, local = np.zeros(PATHS), {}
        for i in range(STEPS):
            t = max((i + 0.5) / STEPS, 0.004)
            s = local_volatility(np.clip(x, -2.5, 1.5), t, smile)
            x += -0.5 * s * s / STEPS + s * rng.standard_normal(PATHS) / STEPS**0.5
            local[i + 1] = np.exp(x)
        z, strikes = quantile_map(smile)
        w, mapped = np.zeros(PATHS), {}
        for i in range(0, STEPS, 20):
            w += rng.standard_normal(PATHS) * np.sqrt(20 / STEPS)
            left = np.sqrt(1.0 - (i + 20) / STEPS)
            mapped[i + 20] = sum(
                q * np.interp(w + left * y, z, strikes) for q, y in zip(weights, nodes)
            )
        for step in (100, 260, 400, 480, 500):
            for label, share in (("local volatility", local), ("map", mapped)):
                level = np.quantile(share[step], [0.01, 0.025, 0.5, 0.975])
                move = np.quantile(
                    share[step] - share[step - 20], [0.01, 0.025, 0.975, 0.99]
                )
                print(
                    f"{name} t={step / STEPS:.2f} {label:17s}"
                    f" mean {share[step].mean():.3f}"
                    f"  level 1/2.5/50/97.5 % {np.round(level, 3)}"
                    f"  move 1/2.5/97.5/99 % {np.round(move, 3)}"
                )


if __name__ == "__main__":
    main()
