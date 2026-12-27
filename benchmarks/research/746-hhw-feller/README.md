# #746 item 1: Heston-Hull-White past the Feller bound (research prototypes)

Issue #746 item 1: on BENCHOP-SLV problem 3 (Feller ratio 2 kappa theta / xi^2 = 0.04,
sigma_r = 9 %, T = 10), #714's linear stand-in (sqrt(v) ~ a(t) + b(t) v) is still 7 to 31 bp
of implied vol off the Monte Carlo. This folder looks for a better route. Python and numpy
only, nothing in `src/` or `include/`; the conclusions and the table are in
`blueprint/wp/34-literature-corpus.md`, section "§ #746 item 1".

## The finding in one paragraph

Under the T-forward measure, (ln F, v) is a two-dimensional Markov diffusion whose
coefficients depend on (t, v) only: the short rate drops out of the forward
(Grzelak & Oosterlee 2012, kbase `grzelak-oosterlee-2012-cross-currency-models-stochastic`,
§2.2 Lemma 2.2), only s(t) = sigma_r B(t, T) is left. So the exact characteristic function
phi(u) = E^T[e^{iu ln(F_T/F_0)}] is g(T, v0) for the solution of a one-dimensional complex
parabolic PDE in v (the partial Fourier transform of the Kolmogorov equation in ln F, as
Leung & Lorig 2026, `arxiv-2602.00858` §7, do for their short-rate-dependent volatility).
No sqrt(v) is approximated. Solved by finite differences in v on a grid clustered at 0,
written as Heston's closed-form function times a smooth correction h, it prices every case
within 3.3 bp of the recorded Monte Carlo (inside #714's 1 s.e. + 5 bp on every cell), and
within 0.85 bp of an independent fine-step Monte Carlo (whose own Euler bias at dt = 1/800 is
of that order). In C++ it would cost ~6 ms per maturity on one core, about twice the linear
stand-in.

## Files

| File | What |
|---|---|
| `hhw_common.py` | the cases and their recorded Monte Carlo (from `benchmarks/results/2026-12-17-664-h2-hw.txt`), the T-forward dynamics, Heston's function, COS, Black |
| `affine.py` | H1-HW and #714's linear stand-in, re-implemented (RK4 on the Riccati system); reproduces the recorded errors (see "Anomalies") |
| `tforward_regression.py` | candidate C: the linear stand-in regressed under the T-forward law of v instead of the risk-neutral one |
| `fourier_fd.py` | candidate E: partial Fourier in ln F, Crank-Nicolson finite differences in v, affine control |
| `mc_forward.py` | the independent reference: conditional (Romano-Touzi mixing; Broadie-Kaya's conditioning as Choi & Kwok 2023, kbase `arxiv-2301.02800` §2.1, restate it) Monte Carlo under the T-forward measure, full-truncation Euler in v, control variate on the forward's martingale property |
| `mc_summary.py` | sets that Monte Carlo against candidate E and against the recorded one |
| `convergence.py`, `cos_terms.py` | candidate E's grid, time-step and COS-term convergence |
| `ffd_kernel_bench.cpp` | candidate E's inner loop in stand-alone C++, for the cost estimate |
| `linear_reference_check.py` | #770: why `affine.py` and the C++ linear stand-in differ on BENCHOP's mirror case (this folder's COS interval, L = 10, is too short there; the C++ is converged) |
| `results/` | raw outputs; `qe_step_rao_blackwell.txt` is `benchmarks/heston_hull_white_order.cpp`'s |

Run from this folder with the repository's venv (`numpy`, `scipy`), e.g.
`OMP_NUM_THREADS=1 nice -n 15 ../../.venv/bin/python table.py`.
`mc_forward.py case steps_per_year log2_paths seed [0.0]` (the trailing `0.0` sets
sigma_r = 0: pure Heston, to measure the Euler scheme's own bias against the closed form).
The 23 Monte-Carlo runs of `results/mc_*.txt` took ~25 min on 8 cores (2^21 paths each,
dt down to 1/800).

## Candidate E, the method

With s = sigma_r B, the PDE for g(tau, v), tau = T - t, g(0, v) = 1:

    g_tau = 1/2 xi^2 v g_vv
          + [kappa theta - kappa v - rho_vr xi s sqrt(v) + iu xi (rho_sv v + rho_vr s sqrt(v))] g_v
          + 1/2 iu (iu - 1) (v + 2 rho_sr s sqrt(v) + s^2) g.

Writing g = exp(A_c + C_c v) h with (A_c, C_c) Heston's closed form (plus the deterministic
s^2 term), everything affine cancels and

    h_tau = 1/2 xi^2 v h_vv + [D(v) + xi^2 v C_c] h_v
          + s sqrt(v) [rho_vr xi (iu - 1) C_c + iu (iu - 1) rho_sr] h,      h(0, v) = 1.

Any affine stand-in works as the control (the linear one too: same limit, slower in time).
v = 0: the PDE itself, its diffusion and every sqrt(v) term gone (in 't Hout & Toivanen
2015, `arxiv-1504.01022` §2.2: the Heston PDE is fulfilled at v = 0, Feller violated or not;
Lucic 2008, SSRN 1191962 §2: the origin is then instantaneously reflecting;
Haentjens & in 't Hout 2011, `arxiv-1111.4087`, on the full 3D HHW PDE with Feller
violated), one-sided second-order difference. v_max = 8, power-4 grid v_j = 8 (j/M)^4
(in 't Hout & Foulon's sinh grid, `arxiv-0811.3427`, converged slower here: the sqrt(v)
coefficients need the extra clustering), 20 Crank-Nicolson steps graded towards tau = 0,
Richardson on M = 50 and 100. Checks: on pure Heston (sigma_r = 0, g itself on the grid)
it converges at second order to the closed form (0.005 bp at M = 800); the Heston and
linear controls converge to the same prices; Richardson 50/100 is within 0.2 bp of
M = 800.

## Candidates not retained

- **(a) Broadie-Kaya conditioning inside the COS density.** Given the variance path, ln F_T
  is Gaussian, but its mean and variance need (v_T, int v, int s sqrt(v) dt, int s dW_v)
  jointly; Broadie & Kaya's transform covers (v_T, int v) for a CIR process only (Choi &
  Kwok 2023, `arxiv-2301.02800` §2.1: "the challenge ... lies in sampling the conditional
  integrated variance"), and under Q^T the variance is not CIR (drift - rho_vr xi s sqrt(v)). So the
  conditioning needs an inner Monte Carlo: `mc_forward.py` is exactly that estimator. It is
  the independent reference here, not a calibration route: 70 to 650 s per maturity in numpy
  at 2^21 paths, and its Euler bias at Feller 0.04 needs dt <= 1/400.
- **(b) a piecewise basis for sqrt(v).** The exponential-affine form needs drift and
  covariance affine on the whole state space (Duffie, Pan & Singleton 2000, as Grzelak &
  Oosterlee 2011 §3.2 use it). A stand-in affine only piecewise in v breaks it: the
  transform then needs a numerical solve in v, which is candidate E without the
  approximation. A different weighting of the {1, v} projection is candidate C.
- **C, the T-forward regression.** Measured: closes BENCHOP-SLV 3 at (rho_sr, rho_vr) =
  (-0.5, +0.5) (+2.6 to +5.9 bp) and breaks the mirror case (+63 to +71 bp). The linear
  family's price is very sensitive to the intercept a(t) (a shift of 0.01 to 0.02 in a moves
  prices by 50 bp), so no choice of measure for the projection is robust.
- **D, a first-order Duhamel correction around the linear stand-in.** Needs
  E[sqrt(v_t) e^{iu x_t + C v_t}] under the stand-in, i.e. the Laplace representation of
  sqrt (an s-integral) over a t-integral of Riccati solves: ~600 Riccati solves per u, more
  than candidate E's whole PDE, and still first order. Not implemented.
- **H2-HW** (Gaussian sqrt(v), §9): already -320 to -157 bp here.
