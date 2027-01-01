# WP 43: Models with jumps, from the market to the page

| | |
|---|---|
| **Status** | *In progress*: lot 1 delivers Bates, Merton and Kou on one underlying, calibrated to the stored surface, in the API and on the pages. Lot 2 (several underlyings, common and individual jumps) and lot 3 (the effect measured in the validation files) remain |
| **Depends on** | WP 16 (scripts), WP 17 (adjoint), WP 32 (forward curve), WP 33 (surface) |

## 1. What was missing

The library had Merton, Kou and Bates as simulation models since WP 17, and no page could price
with them: nothing calibrated the jumps, the script factory did not know them, and Merton and Kou
did not step on the market's forward curve.

## 2. The models

| Model | Between jumps | A jump's log-size | Source |
|---|---|---|---|
| `bates` | Heston | normal, mean $\mu$, spread $\delta$ | Bates (1996), eq. 1 |
| `merton` | one vol $\sigma$ | normal, mean $\mu$, spread $\delta$ | Merton (1976) |
| `kou` | one vol $\sigma$ | up with probability $p$, exponential of mean $1/\eta_1$; down, of mean $1/\eta_2$ | Kou (2002) |

Jumps arrive at $\lambda$ a year and the drift is compensated, so the forward is the market's. This is
a risk-neutral law fitted to option prices: its $\lambda$ includes the premium paid against crashes
and is not a frequency to expect in the stock's history.

## 3. Calibration (`market/jump_calibration.hpp`)

Prices by the COS method (Fang and Oosterlee 2008) on each model's characteristic function, residuals
in implied vol, Levenberg-Marquardt from several starts; Bates also starts from the Heston fit. The
targets are Heston's (the SVI slices, `stochastic_vol.heston_targets`) from one week instead of 18
days, since jumps show at the short end.

SPY, 2026-12-04, 107 points from 0.03 to 4 years (`validation/autocall_slv/market.txt`), RMSE in vol
points:

| | Heston | Bates | Merton | Kou |
|---|---|---|---|---|
| All maturities | 0.466 | 0.442 | 1.82 | 1.69 |
| Up to 1.1 years (84 points) | 0.315 | 0.314 | 1.60 | 1.48 |

**The vanillas hardly settle the jumps.** Bates with $\lambda$ held at 0.1, 0.3, 1 and 3 a year fits all
maturities to 0.451, 0.439, 0.459 and 0.454. Two consequences:

- each jump parameter is held near a published estimate by a penalty worth 10 bp of vol one prior
  width away (Bakshi, Cao and Chen 1997 for the normal jumps, Kou 2002 § 5.2 for the exponential
  ones). Without it the fit drifts along a flat valley and a small change of the quotes gives another
  set of jumps. The usual reference on regularising this problem, Cont and Tankov (2004), was not at
  hand: the penalty is our choice, not theirs;
- the response carries the **profile**, the fits with $\lambda$ held, and the page shows it: a product
  whose price moves from one line to the next has a price the vanillas do not give.

Merton and Kou fit an index about four times worse than Bates: a constant vol plus jumps has a
smile that flattens like $1/T$, faster than the market's. They stay under the 4-point limit past
which a fit is refused. Kou's fit asks for no up-jumps on SPY ($p = 0$, its bound): accepted.

## 4. Simulation

- `bates` steps the variance by QE at 64 steps a year for the price, and by Euler at 504 for the
  adjoint, as Heston (#888); its adjoint run is capped at 11.5 million path-steps, since it runs on
  the CPU alone. `merton` and `kou` are exact between the script's dates.
- A step with jumps is a mixture of lognormal laws. `lastStep*()` is then the simulated spot's own
  payoff, and a knock-out its threshold (`product_templates.JUMP_MODELS`): the price is unbiased,
  and the library's products take their greeks from the smoothed run.
- The risk to $\lambda$ is the path's score, the other jump risks are pathwise.
- CPU only: no GPU kernel, so no second-order greeks and no kernel warm-up. On two cores, one year
  and 50,000 paths with greeks: a call takes 4 s under Bates, under 1 s under Merton and Kou; an
  American put, the slowest product tried, 16 s under Bates against a 20 s limit.
- `auto` never picks them: what they change is a choice to look at, not the simplest model that fits.

## 5. Later lots

2. **Several underlyings.** Each name keeps its own fit; a common Poisson clock of intensity at most
   the smallest of theirs, plus each name's own. The split between common and individual jumps is not
   in single-name options: it is an input, to be shown at both ends.
3. **Measured effect** in `docs/validation/heston.md` and `autocall-slv.md`, which say "not
   measured", priced along the profile.

Not planned: jumps under local or stochastic-local vol (the Dupire equation gains an integral term),
and a GPU kernel, until someone needs the speed.

## 6. Sources

In the knowledge base: Bates (1996), Merton (1976), Kou (2002), Kou and Wang (2004), Bakshi, Cao and
Chen (1997), Lewis (2001), Andersen (2008), Broadie, Chernov and Johannes (2009). Missing from it, and
wanted: Cont and Tankov, "Non-parametric calibration of jump-diffusion option pricing models" (2004)
and *Financial Modelling with Jump Processes*; Dimitroff, Lorenz and Szimayer, "A parsimonious
multi-asset Heston model" (2011); Lindskog and McNeil, "Common Poisson shock models" (2003); Xu and
Zheng (2009), basket options with common and individual jumps.
