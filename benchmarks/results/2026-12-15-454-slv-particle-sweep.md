# #454: the SLV calibration's particle count against its seed noise and its bias

Measured on 2026-12-15 (main at abe3d2e9, `build-cuda` with QM_BUILD_CLI=ON) with
`benchmarks/slv_heston_exotics.cpp`, `benchmarks/slv_repricing.cpp` and the summary of
`benchmarks/slv_particle_sweep.py` (its docstring has the exact command lines). Particle
counts 50k / 200k / 1M × calibration seeds 1..8 (1..4 on the flat case), against the forward
Fokker-Planck PDE calibration (`calibrate_slv_leverage_pde`, WP 33 P4) at its default (80
steps a year, square-root time change) and at 200 steps a year. Production's settings
otherwise: calibration and pricing on the same step, 1/504; QE variance; Muguruza's
estimator, Tikhonov tau 0.5. All runs of one table share their pricing draws, so the rows
differ by the calibration only.

## Conclusion

- **The seed noise falls as 1/√N; the bias does not move.** The seed-to-seed standard
  deviation of the ATM call (exotics bench, % of the Heston price) goes 0.165 → 0.081 → 0.038
  from 50k to 200k to 1M (ratios 2.0 and 2.1, against √4 = 2 and √5 = 2.2); on SPY's
  vanillas the rms seed sd goes 3.8 → 2.1 → 1.1 implied-vol bp. The mean over seeds does
  not converge to zero: at 1M particles the up-and-out sits at **−0.48 % ± 0.02** of Heston
  (8 seeds), the call at −0.08 ± 0.01, the down-and-in at −0.10 ± 0.02, the forward-start at
  +0.08 ± 0.01. On SPY's vanillas beyond 1.1 years the particles leave a +4 to +5 bp signed
  bias at every count (rms of the seed mean 6.8 / 7.8 / 8.7 bp at 50k / 200k / 1M).
- **The PDE at 200 steps a year is the most accurate calibration measured**, with no seed:
  up-and-out +0.10 %, call +0.03, down-and-in −0.01, forward-start −0.11, cliquet +0.09; SPY's
  vanillas 1.7 bp rms between 0.5 and 1.1 years and 1.6 bp beyond (particles at 1M: 3.0 and
  8.7). At 80 steps (its default) the up-and-out is +0.68 % and the flat case's one-year wing
  −17 bp: 200 steps is the setting to use if the site switches.
- **Under half a year the rms is alike (12-14 bp on SPY) but the errors are not.** The
  particles leave SPY's at-the-money options (z = 0) 15 to 24 bp low up to 0.2 years and
  still 7-9 bp low at 0.46, the same at 50k and 1M: a bias, where the PDE at 200 steps is
  within ±2 bp after 0.1 years. Every calibrator, PDE included, shares a dip at z = +0.5
  (−28 to −35 bp at three to four weeks, −4 to −8 at 0.46 years) and the PDE has +25 to
  +35 bp on the z = −2 wing before 0.1 years (table below, mean over seeds, SLV minus LV, bp;
  the shared dip is #645).

| T | particles 50k, z=0 | particles 1M, z=0 | PDE 200, z=0 | particles 1M, z=+0.5 | PDE 200, z=+0.5 | particles 1M, z=−2 | PDE 200, z=−2 |
|---|---|---|---|---|---|---|---|
| 0.052 | −15.3 | −16.0 | +9.5 | −27.7 | −28.2 | +13.1 | +26.6 |
| 0.066 | −16.8 | −17.8 | +8.9 | −35.4 | −34.5 | +14.1 | +34.7 |
| 0.085 | −22.3 | −22.8 | +5.4 | −34.1 | −29.2 | +7.8 | +28.9 |
| 0.114 | −23.0 | −23.7 | +1.8 | −24.8 | −19.9 | +1.1 | +8.3 |
| 0.153 | −18.6 | −18.9 | +1.9 | −22.2 | −18.1 | +0.7 | +7.4 |
| 0.210 | −17.8 | −16.7 | −0.2 | −16.3 | −12.9 | −1.2 | +4.9 |
| 0.287 | −11.9 | −10.4 | +1.5 | −9.0 | −6.7 | −2.4 | +2.9 |
| 0.364 | −10.6 | −8.2 | +1.1 | −7.1 | −5.8 | −4.1 | +0.8 |
| 0.459 | −8.7 | −6.5 | +0.6 | −5.0 | −3.8 | −2.3 | +1.5 |

- **#380's "systematic bias" is a step mismatch, not the particle count.** Its bench
  calibrated the particles at max_dt 0.02 (the library's default) and priced at 1/252. With
  those settings (second table below) the particles reproduce #380's figures: SPY at one year
  −15 to −27 bp from z = −2 to 0, the flat case −42 to −68 bp from z = −0.5 to 0.5, identical at
  50k and 1M particles. Calibrated and priced at 1/504, as production does
  (`api/app/stochastic_vol.py`, `SLV_STEPS_PER_YEAR`), the same one-year options are within
  −2.5 to +6 bp (SPY) and ±9 bp (flat). The PDE's leverage has no particle step, so it holds at
  either pricing step.

## Calibration time

One V100 (GPU 0), nothing else running on it at the start of the pass (other resident
processes held memory only; GPU 0 was busy with someone else's job right after); the PDE on
one CPU thread, the machine's load average 22-49 from other builds.

| calibrator | SPY Heston, grid to 1.1 y (exotics bench), median of 8 seeds | SPY 2026-12-04 fixture, grid to 4 y, 3 seeds |
|---|---|---|
| particles 50k (GPU) | 0.41 s | 0.88 s |
| particles 200k (GPU) | 0.55 s | 1.27 s |
| particles 1M (GPU) | 1.18 s | 3.45 s |
| PDE 80 steps/y (CPU) | – | 1.33 s |
| PDE 200 steps/y (CPU) | – | 3.56 s |

## Production settings: calibrated and priced at 1/504

### Exotics, SLV minus Heston (case spy), % of the Heston price

#### call

| calibrator | seeds | mean % | seed sd % | se of mean % | min % | max % | pricing se % |
|---|---|---|---|---|---|---|---|
| particles 50k | 8 | -0.033 | +0.165 | +0.058 | -0.211 | +0.250 | +0.004 |
| particles 200k | 8 | -0.096 | +0.081 | +0.029 | -0.189 | +0.060 | +0.004 |
| particles 1000k | 8 | -0.078 | +0.038 | +0.014 | -0.142 | -0.005 | +0.003 |
| PDE 80 steps/y | 1 | +0.097 | – | – | +0.097 | +0.097 | +0.006 |
| PDE 200 steps/y | 1 | +0.031 | – | – | +0.031 | +0.031 | +0.004 |

#### uo-call

| calibrator | seeds | mean % | seed sd % | se of mean % | min % | max % | pricing se % |
|---|---|---|---|---|---|---|---|
| particles 50k | 8 | -0.284 | +0.228 | +0.081 | -0.565 | +0.035 | +0.020 |
| particles 200k | 8 | -0.458 | +0.144 | +0.051 | -0.702 | -0.304 | +0.019 |
| particles 1000k | 8 | -0.478 | +0.050 | +0.018 | -0.547 | -0.408 | +0.019 |
| PDE 80 steps/y | 1 | +0.679 | – | – | +0.679 | +0.679 | +0.022 |
| PDE 200 steps/y | 1 | +0.097 | – | – | +0.097 | +0.097 | +0.007 |

#### di-put

| calibrator | seeds | mean % | seed sd % | se of mean % | min % | max % | pricing se % |
|---|---|---|---|---|---|---|---|
| particles 50k | 8 | -0.034 | +0.242 | +0.086 | -0.419 | +0.301 | +0.010 |
| particles 200k | 8 | -0.116 | +0.142 | +0.050 | -0.258 | +0.115 | +0.009 |
| particles 1000k | 8 | -0.096 | +0.049 | +0.017 | -0.151 | +0.013 | +0.007 |
| PDE 80 steps/y | 1 | +0.007 | – | – | +0.007 | +0.007 | +0.012 |
| PDE 200 steps/y | 1 | -0.012 | – | – | -0.012 | -0.012 | +0.012 |

#### fwd-start

| calibrator | seeds | mean % | seed sd % | se of mean % | min % | max % | pricing se % |
|---|---|---|---|---|---|---|---|
| particles 50k | 8 | +0.074 | +0.209 | +0.074 | -0.162 | +0.501 | +0.004 |
| particles 200k | 8 | +0.042 | +0.132 | +0.047 | -0.142 | +0.289 | +0.002 |
| particles 1000k | 8 | +0.084 | +0.039 | +0.014 | +0.030 | +0.141 | +0.001 |
| PDE 80 steps/y | 1 | -0.054 | – | – | -0.054 | -0.054 | +0.006 |
| PDE 200 steps/y | 1 | -0.108 | – | – | -0.108 | -0.108 | +0.006 |

#### cliquet

| calibrator | seeds | mean % | seed sd % | se of mean % | min % | max % | pricing se % |
|---|---|---|---|---|---|---|---|
| particles 50k | 8 | +0.036 | +0.056 | +0.020 | -0.034 | +0.128 | +0.001 |
| particles 200k | 8 | +0.027 | +0.042 | +0.015 | -0.014 | +0.110 | +0.000 |
| particles 1000k | 8 | +0.036 | +0.018 | +0.006 | +0.017 | +0.069 | +0.000 |
| PDE 80 steps/y | 1 | +0.157 | – | – | +0.157 | +0.157 | +0.001 |
| PDE 200 steps/y | 1 | +0.092 | – | – | +0.092 | +0.092 | +0.001 |

ATM call in implied-vol bp (vega 0.396 a vol point): particles 50k: mean -0.6, seed sd 2.9, particles 200k: mean -1.7, seed sd 1.4, particles 1000k: mean -1.4, seed sd 0.7, PDE 80 steps/y: mean +1.7, seed sd 0.0, PDE 200 steps/y: mean +0.5, seed sd 0.0

### Vanillas, SPY 2026-12-04: SLV minus LV (the calibration's error), implied-vol bp

Per calibrator, over the options: `rms of mean` is the bias left after averaging the seeds, `mean |mean|` its size per option, `mean signed` its direction, `rms seed sd` the seed-to-seed noise of one calibration, `rms one seed` what a single calibration shows (bias and noise), `rms pricing se` the Monte Carlo's own error on SLV - LV, the same draws for every row.

| calibrator | T | options | mean signed | mean |mean| | rms of mean | rms seed sd | rms one seed | rms pricing se |
|---|---|---|---|---|---|---|---|---|
| particles 50k | (0, 0.5] | 63 | -6.1 | 9.1 | 12.2 | 3.5 | 12.6 | 1.4 |
| particles 50k | (0.5, 1.1] | 21 | -0.9 | 2.7 | 3.2 | 3.9 | 4.7 | 1.6 |
| particles 50k | (1.1, ∞] | 23 | 3.9 | 4.1 | 6.8 | 4.3 | 7.6 | 1.5 |
| particles 50k | all | 107 | -3.0 | 6.8 | 10.0 | 3.8 | 10.5 | 1.5 |
| particles 200k | (0, 0.5] | 63 | -6.7 | 9.2 | 12.3 | 1.7 | 12.4 | 1.4 |
| particles 200k | (0.5, 1.1] | 21 | -0.5 | 2.5 | 3.0 | 2.5 | 3.7 | 1.6 |
| particles 200k | (1.1, ∞] | 23 | 3.9 | 4.3 | 7.8 | 2.6 | 8.0 | 1.5 |
| particles 200k | all | 107 | -3.2 | 6.8 | 10.2 | 2.1 | 10.4 | 1.5 |
| particles 1000k | (0, 0.5] | 63 | -6.3 | 9.0 | 12.0 | 1.2 | 12.1 | 1.4 |
| particles 1000k | (0.5, 1.1] | 21 | 0.2 | 2.3 | 3.0 | 1.0 | 3.2 | 1.6 |
| particles 1000k | (1.1, ∞] | 23 | 5.0 | 5.1 | 8.7 | 0.8 | 8.8 | 1.5 |
| particles 1000k | all | 107 | -2.6 | 6.9 | 10.2 | 1.1 | 10.2 | 1.5 |
| PDE 80 steps/y | (0, 0.5] | 63 | -2.3 | 9.2 | 13.7 | – | 13.7 | 1.4 |
| PDE 80 steps/y | (0.5, 1.1] | 21 | -0.5 | 1.9 | 2.3 | – | 2.3 | 1.6 |
| PDE 80 steps/y | (1.1, ∞] | 23 | -0.9 | 1.7 | 2.0 | – | 2.0 | 1.5 |
| PDE 80 steps/y | all | 107 | -1.7 | 6.2 | 10.6 | – | 10.6 | 1.5 |
| PDE 200 steps/y | (0, 0.5] | 63 | 1.3 | 9.0 | 13.5 | – | 13.5 | 1.4 |
| PDE 200 steps/y | (0.5, 1.1] | 21 | 1.0 | 1.5 | 1.7 | – | 1.7 | 1.6 |
| PDE 200 steps/y | (1.1, ∞] | 23 | -0.4 | 1.3 | 1.6 | – | 1.6 | 1.5 |
| PDE 200 steps/y | all | 107 | 0.9 | 5.8 | 10.4 | – | 10.4 | 1.5 |

T = 1.035, SLV minus LV per strike, mean over seeds (seed sd), bp:

| z | particles 50k | particles 200k | particles 1000k | PDE 80 steps/y | PDE 200 steps/y |
|---|---|---|---|---|---|
| -2.0 | +2.2 (6.4) | +3.5 (2.4) | +4.6 (1.4) | -4.8 | -1.7 |
| -1.5 | -1.4 (4.9) | -0.5 (2.3) | +0.2 (1.0) | -3.6 | -1.2 |
| -1.0 | -2.1 (3.5) | -1.9 (2.6) | -1.1 (0.9) | -1.6 | -0.1 |
| -0.5 | -2.3 (2.8) | -2.5 (2.6) | -1.5 (0.8) | +0.1 | +0.6 |
| 0.0 | -0.5 (2.8) | -0.5 (2.2) | +0.4 (0.9) | +3.7 | +3.3 |
| 0.5 | +0.5 (2.0) | +0.5 (2.0) | +1.3 (0.8) | +2.8 | +2.3 |
| 1.0 | +5.3 (4.2) | +5.6 (2.6) | +6.1 (0.6) | +0.2 | +1.9 |

### Vanillas, flat 25 %, Feller 0.17: SLV minus LV (the calibration's error), implied-vol bp

Per calibrator, over the options: `rms of mean` is the bias left after averaging the seeds, `mean |mean|` its size per option, `mean signed` its direction, `rms seed sd` the seed-to-seed noise of one calibration, `rms one seed` what a single calibration shows (bias and noise), `rms pricing se` the Monte Carlo's own error on SLV - LV, the same draws for every row.

| calibrator | T | options | mean signed | mean |mean| | rms of mean | rms seed sd | rms one seed | rms pricing se |
|---|---|---|---|---|---|---|---|---|
| particles 50k | (0, 0.5] | 14 | 2.9 | 13.8 | 15.0 | 3.5 | 15.3 | 1.2 |
| particles 50k | (0.5, 1.1] | 7 | 1.7 | 5.9 | 6.7 | 3.8 | 7.3 | 1.4 |
| particles 50k | (1.1, ∞] | 0 | – | – | – | – | – | – |
| particles 50k | all | 21 | 2.5 | 11.2 | 12.9 | 3.6 | 13.2 | 1.3 |
| particles 200k | (0, 0.5] | 14 | 3.9 | 12.3 | 13.3 | 2.9 | 13.6 | 1.2 |
| particles 200k | (0.5, 1.1] | 7 | 1.1 | 4.9 | 5.3 | 3.2 | 5.8 | 1.4 |
| particles 200k | (1.1, ∞] | 0 | – | – | – | – | – | – |
| particles 200k | all | 21 | 3.0 | 9.8 | 11.3 | 3.0 | 11.6 | 1.3 |
| particles 1000k | (0, 0.5] | 14 | 4.0 | 11.7 | 12.8 | 1.3 | 12.9 | 1.2 |
| particles 1000k | (0.5, 1.1] | 7 | 0.9 | 4.5 | 5.0 | 0.7 | 5.0 | 1.4 |
| particles 1000k | (1.1, ∞] | 0 | – | – | – | – | – | – |
| particles 1000k | all | 21 | 3.0 | 9.3 | 10.9 | 1.1 | 10.9 | 1.3 |
| PDE 80 steps/y | (0, 0.5] | 14 | -7.5 | 7.5 | 8.4 | – | 8.4 | 1.2 |
| PDE 80 steps/y | (0.5, 1.1] | 7 | -7.8 | 7.8 | 9.8 | – | 9.8 | 1.4 |
| PDE 80 steps/y | (1.1, ∞] | 0 | – | – | – | – | – | – |
| PDE 80 steps/y | all | 21 | -7.6 | 7.6 | 8.9 | – | 8.9 | 1.3 |
| PDE 200 steps/y | (0, 0.5] | 14 | 6.2 | 6.2 | 7.2 | – | 7.2 | 1.2 |
| PDE 200 steps/y | (0.5, 1.1] | 7 | 0.7 | 2.3 | 2.5 | – | 2.5 | 1.4 |
| PDE 200 steps/y | (1.1, ∞] | 0 | – | – | – | – | – | – |
| PDE 200 steps/y | all | 21 | 4.4 | 4.9 | 6.0 | – | 6.0 | 1.3 |

T = 1.000, SLV minus LV per strike, mean over seeds (seed sd), bp:

| z | particles 50k | particles 200k | particles 1000k | PDE 80 steps/y | PDE 200 steps/y |
|---|---|---|---|---|---|
| -2.0 | +9.2 (2.2) | +6.6 (1.1) | +7.1 (0.5) | -16.6 | -3.4 |
| -1.5 | +9.2 (3.4) | +7.6 (3.6) | +7.0 (0.4) | -15.3 | -2.2 |
| -1.0 | +5.1 (3.8) | +5.0 (3.8) | +4.4 (0.6) | -10.6 | +0.2 |
| -0.5 | +3.0 (4.7) | +1.5 (3.3) | +0.1 (0.5) | -4.9 | +2.4 |
| 0.0 | -0.3 (4.3) | -2.0 (2.6) | -3.2 (0.3) | -1.1 | +3.6 |
| 0.5 | -5.0 (4.5) | -5.1 (3.0) | -5.1 (0.7) | -1.5 | +2.8 |
| 1.0 | -9.2 (2.9) | -6.2 (4.0) | -4.4 (1.3) | -4.9 | +1.3 |


## #380's settings: particles calibrated at 0.02, priced at 1/252 (PDE 200 priced at 1/252)

4 seeds; the LV baseline priced at 1/252 too.

### Vanillas, SPY 2026-12-04: SLV minus LV (the calibration's error), implied-vol bp

Per calibrator, over the options: `rms of mean` is the bias left after averaging the seeds, `mean |mean|` its size per option, `mean signed` its direction, `rms seed sd` the seed-to-seed noise of one calibration, `rms one seed` what a single calibration shows (bias and noise), `rms pricing se` the Monte Carlo's own error on SLV - LV, the same draws for every row.

| calibrator | T | options | mean signed | mean |mean| | rms of mean | rms seed sd | rms one seed | rms pricing se |
|---|---|---|---|---|---|---|---|---|
| particles 50k | (0, 0.5] | 63 | -55.6 | 61.4 | 67.5 | 4.7 | 67.6 | 1.4 |
| particles 50k | (0.5, 1.1] | 21 | -18.6 | 29.2 | 31.2 | 3.8 | 31.3 | 1.5 |
| particles 50k | (1.1, ∞] | 23 | -0.6 | 8.6 | 11.0 | 2.2 | 11.2 | 1.5 |
| particles 50k | all | 107 | -36.5 | 43.7 | 53.9 | 4.1 | 53.9 | 1.4 |
| particles 1000k | (0, 0.5] | 63 | -55.8 | 62.2 | 68.1 | 0.9 | 68.1 | 1.4 |
| particles 1000k | (0.5, 1.1] | 21 | -19.6 | 30.3 | 32.4 | 1.0 | 32.4 | 1.5 |
| particles 1000k | (1.1, ∞] | 23 | -1.5 | 8.7 | 11.1 | 1.1 | 11.1 | 1.5 |
| particles 1000k | all | 107 | -37.0 | 44.5 | 54.4 | 1.0 | 54.4 | 1.4 |
| PDE 200 steps/y | (0, 0.5] | 63 | 0.9 | 13.3 | 20.2 | – | 20.2 | 1.4 |
| PDE 200 steps/y | (0.5, 1.1] | 21 | 0.2 | 1.5 | 1.7 | – | 1.7 | 1.5 |
| PDE 200 steps/y | (1.1, ∞] | 23 | -0.7 | 1.3 | 1.6 | – | 1.6 | 1.5 |
| PDE 200 steps/y | all | 107 | 0.4 | 8.4 | 15.5 | – | 15.5 | 1.4 |

T = 1.035, SLV minus LV per strike, mean over seeds (seed sd), bp:

| z | particles 50k | particles 1000k | PDE 200 steps/y |
|---|---|---|---|
| -2.0 | -24.4 (5.1) | -24.4 (1.5) | -1.4 |
| -1.5 | -26.6 (5.1) | -27.3 (1.3) | -1.3 |
| -1.0 | -26.5 (4.8) | -27.2 (1.2) | -1.3 |
| -0.5 | -23.9 (4.3) | -24.6 (1.0) | -1.0 |
| 0.0 | -14.9 (2.9) | -15.9 (0.9) | +1.9 |
| 0.5 | +0.8 (2.6) | -1.8 (0.8) | +0.7 |
| 1.0 | +36.7 (3.3) | +34.5 (1.2) | +1.7 |

### Vanillas, flat 25 %, Feller 0.17: SLV minus LV (the calibration's error), implied-vol bp

Per calibrator, over the options: `rms of mean` is the bias left after averaging the seeds, `mean |mean|` its size per option, `mean signed` its direction, `rms seed sd` the seed-to-seed noise of one calibration, `rms one seed` what a single calibration shows (bias and noise), `rms pricing se` the Monte Carlo's own error on SLV - LV, the same draws for every row.

| calibrator | T | options | mean signed | mean |mean| | rms of mean | rms seed sd | rms one seed | rms pricing se |
|---|---|---|---|---|---|---|---|---|
| particles 50k | (0, 0.5] | 14 | -57.1 | 68.8 | 82.9 | 5.8 | 83.0 | 1.2 |
| particles 50k | (0.5, 1.1] | 7 | -28.8 | 40.8 | 46.1 | 5.7 | 46.3 | 1.4 |
| particles 50k | (1.1, ∞] | 0 | – | – | – | – | – | – |
| particles 50k | all | 21 | -47.7 | 59.5 | 72.7 | 5.8 | 72.8 | 1.3 |
| particles 1000k | (0, 0.5] | 14 | -56.4 | 67.0 | 81.0 | 1.1 | 81.0 | 1.2 |
| particles 1000k | (0.5, 1.1] | 7 | -28.0 | 37.3 | 42.4 | 1.7 | 42.4 | 1.4 |
| particles 1000k | (1.1, ∞] | 0 | – | – | – | – | – | – |
| particles 1000k | all | 21 | -47.0 | 57.1 | 70.5 | 1.3 | 70.5 | 1.3 |
| PDE 200 steps/y | (0, 0.5] | 14 | 21.8 | 21.8 | 22.9 | – | 22.9 | 1.2 |
| PDE 200 steps/y | (0.5, 1.1] | 7 | 8.4 | 8.4 | 8.8 | – | 8.8 | 1.4 |
| PDE 200 steps/y | (1.1, ∞] | 0 | – | – | – | – | – | – |
| PDE 200 steps/y | all | 21 | 17.3 | 17.3 | 19.4 | – | 19.4 | 1.3 |

T = 1.000, SLV minus LV per strike, mean over seeds (seed sd), bp:

| z | particles 50k | particles 1000k | PDE 200 steps/y |
|---|---|---|---|
| -2.0 | +28.2 (3.9) | +22.5 (2.0) | +3.7 |
| -1.5 | +14.0 (4.3) | +10.0 (1.6) | +5.4 |
| -1.0 | -12.1 (4.6) | -13.9 (1.1) | +8.2 |
| -0.5 | -42.2 (4.5) | -42.4 (0.4) | +11.2 |
| 0.0 | -62.2 (4.6) | -60.2 (0.7) | +11.7 |
| 0.5 | -68.0 (7.3) | -62.3 (1.8) | +10.3 |
| 1.0 | -59.1 (8.7) | -50.0 (2.8) | +8.3 |

