"""Issue #478: cost of 50 -> 200 time columns on the CPU (no GPU)."""

import os, sys, time

sys.path.insert(0, os.path.dirname(__file__))
import dupire_grid_478 as g

qm, ms = g.qm, g.ms


def best(f, n=3):
    ts = []
    for _ in range(n):
        t = time.perf_counter()
        r = f()
        ts.append(time.perf_counter() - t)
    return min(ts), r


for size in [(100, 50), (100, 200)]:
    m = g.market(*size)  # warms the chain read
    ms.N_STRIKES, ms.N_MATURITIES = size

    def surf():
        ms._surfaces = ms.KeyedCache(32)
        return g.market(*size)

    t_surf, m = best(surf)
    kw = m.curve_kwargs()
    t_pde, _ = best(
        lambda: qm.pde_local_vol_calls(
            m.spot,
            m.rate,
            m.dividend,
            m.K_grid,
            m.T_grid,
            m.sigma_loc_flat,
            [0.25, 1.0],
            [m.spot * x for x in (0.9, 1.0, 1.1)],
            **kw,
        )
    )
    heston = dict(v0=0.02, kappa=2.0, theta=0.04, xi=0.6, rho=-0.7)
    t_lev, lev = best(
        lambda: qm.calibrate_slv_leverage(
            m.spot,
            m.rate,
            m.dividend,
            heston,
            m.K_grid,
            m.T_grid,
            m.sigma_loc_flat,
            n_particles=50_000,
            seed=1,
            max_dt=1 / 504,
            device="cpu",
            threads=16,
            **kw,
        ),
        n=2,
    )
    print(
        f"grid {size}: surface+grid build {t_surf:.3f} s | PDE local vol (2 mat x 3 strikes) {t_pde:.3f} s "
        f"| SLV leverage CPU 16 threads {t_lev:.2f} s (T cols {len(lev['T_grid'])})",
        flush=True,
    )
