"""The candidates' implied-vol error (bp) against the recorded Monte Carlo of
benchmarks/results/2026-12-17-664-h2-hw.txt, on the cases of #746 item 1.

  H1        H1-HW (sqrt v -> E sqrt v), re-implemented (affine.py)
  lin       #714's linear stand-in, risk-neutral regression (affine.py)
  linT      candidate C: the same stand-in, T-forward regression (tforward_regression.py)
  FFD M     candidate E: partial Fourier + finite differences in v (fourier_fd.py),
            power-4 grid on [0, 8], M cells, Heston control, 20 time steps graded towards tau = 0
  FFD-R     Richardson of FFD50 and FFD100, (4 p_100 - p_50) / 3: the setting a C++ port would ship
  FFD ref   M = 800, Nt = 320 (within ~0.01 bp of the limit, see convergence.py)

usage: table.py > results/table.txt
"""

import sys

sys.path.insert(0, __file__.rsplit("/", 1)[0])

from affine import affine_phi, regression_tables  # noqa: E402
from fourier_fd import fourier_fd_phi  # noqa: E402
from hhw_common import CASES, cos_call_prices, iv_bp_error, mc_iv_se_bp  # noqa: E402
from tforward_regression import tforward_regression_tables  # noqa: E402


def errs(c, prices):
    return [
        iv_bp_error(prices[k], c.mc_call[k], c.F, c.strikes[k], c.T, c.P)
        for k in range(len(c.strikes))
    ]


def main():
    print(
        "# case, K, MC iv s.e. (bp), errors in bp against the recorded MC; 'rec' = recorded C++ linear"
    )
    print(
        f"{'case':28s} {'K':>8s} {'se':>5s} {'rec':>7s} {'H1':>8s} {'lin':>7s} {'linT':>7s} "
        f"{'FFD50':>7s} {'FFD100':>7s} {'FFD-R':>7s} {'FFDref':>7s}"
    )
    for c in CASES:
        tab = regression_tables(c)
        tabT = tforward_regression_tables(c)
        res = {}
        res["H1"] = errs(
            c, cos_call_prices(lambda u: affine_phi(u, c, "h1", tables=tab), c)
        )
        res["lin"] = errs(
            c, cos_call_prices(lambda u: affine_phi(u, c, "linear", tables=tab), c)
        )
        res["linT"] = errs(
            c, cos_call_prices(lambda u: affine_phi(u, c, "linear", tables=tabT), c)
        )
        prices = {}
        for M, Nt in ((50, 20), (100, 20), (800, 320)):
            prices[M] = cos_call_prices(
                lambda u: fourier_fd_phi(
                    u, c, M=M, Nt=Nt, control="heston", tables=tab, power=4, vmax=8.0
                ),
                c,
                N=160,
            )
            res[f"FFD{M}"] = errs(c, prices[M])
        res["FFDR"] = errs(c, (4 * prices[100] - prices[50]) / 3)
        for k in range(len(c.strikes)):
            print(
                f"{c.name:28s} {c.strikes[k]:8.3f} {mc_iv_se_bp(c, k):5.2f} {c.lin_bp[k]:+7.2f} "
                f"{res['H1'][k]:+8.2f} {res['lin'][k]:+7.2f} {res['linT'][k]:+7.2f} "
                f"{res['FFD50'][k]:+7.2f} {res['FFD100'][k]:+7.2f} {res['FFDR'][k]:+7.2f} {res['FFD800'][k]:+7.2f}"
            )
        sys.stdout.flush()


if __name__ == "__main__":
    main()
