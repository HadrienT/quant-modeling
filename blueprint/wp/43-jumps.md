# WP 43: Models with jumps, from the market to the page

| | |
|---|---|
| **Status** | *Done*: lot 1 delivers Bates, Merton and Kou on one underlying, calibrated to the stored surface, in the API and on the pages. Lot 2 delivers Bates on several underlyings, with common and individual jumps. Lot 3 measures the effect in the validation files. Nothing remains |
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
  set of jumps: least squares alone are ill-posed here (Cont and Tankov 2004, § 3). The penalty is their
  Tikhonov one (§ 3.2.1), a squared distance to a prior. They prefer the relative entropy for a whole Lévy
  measure, which has no natural distance; three or four parameters have one. Its weight is fixed, where they
  set it from the bid-ask of the quotes, which the smoothed surface does not carry;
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

## 5. Several underlyings (`MultiAssetBatesSimModel`, model `bates`)

Each underlying is fitted to its own chain and keeps that law whatever follows: a vanilla on one of them
has its single-name price (tested against COS). Merton and Kou stay on one underlying.

**Spots.** Brownians correlated by the historical correlation $R$. Each variance's is
$Z^v_i = \rho_i Z^S_i + \sqrt{1 - \rho_i^2}\,\varepsilon_i$ with independent $\varepsilon_i$, so the joint matrix is
always a correlation matrix, and two variances are correlated through their spots only
(Dimitroff, Lorenz and Szimayer, Assumption 2.1 of the 2009 version, exactly; Kebaier and Lelong, arXiv
1510.03590, § 5.5; arXiv 2309.14784, eq. 3.1).

**Jumps.** A Poisson clock common to all, of intensity $\lambda_c = s \min_i \lambda_i$, and one of their own
each, of intensity $\lambda_i - \lambda_c$: a common Poisson shock model (Lindskog and McNeil 2003, whose § 5.5
moves the common share with every individual intensity held, as the two ends below do; Xu and Zheng 2009 with
jumps of a fixed size), with the systematic and individual jumps of Bae, Kang and Kim (2011,
§ 2.1.1), here of one size law per underlying so that its own fit is kept. At a common jump the log-sizes
are jointly normal, as theirs and as Boen and in 't Hout's (arXiv 1901.03839, § 2); their correlation is a
parameter of its own there, and is $R$ here for want of data.

**The common share $s$ is an assumption.** Options on single names say nothing of it, nor of the sizes'
correlation. It is 0.5 when the request does not say, it is editable
(`model_overrides.common_jumps.share`), and the response gives the price at both ends. Those two runs are
capped in paths as the greeks run is, so that a long request keeps its time; under the cap they are the
price's own paths.
Library products at their default terms, synthetic fits (jump intensities 1, 0.5 and 0.8 a year, mean
-10 %), correlation 0.6, 20,000 paths:

| | $s = 0$ | $s = 0.5$ | $s = 1$ |
|---|---|---|---|
| Worst-of call | 26.3 | 30.0 | 33.6 |
| Worst-of autocall | 940.8 | 944.5 | 947.4 |
| Best-of call | 205.3 | 200.2 | 194.4 |
| Dispersion swap | 188.0 | 155.6 | 124.3 |

Part of that is correlation: $R$ is that of the diffusions, and common jumps add to the correlation of the
returns. The historical matrix is measured on returns that hold jumps, so it is not split between the
two; the page names it "of the diffusions". Dimitroff, Lorenz and Szimayer correct it for the variances'
own randomness (§ 2.3: the correlation of returns is not that of the Brownians); doing so here, jumps
included, is the natural next step if someone needs it.

**Simulation.** The variance does not see the jumps and only the dates' spots are read, so the jumps are
drawn once per date (`BrownianLayout::tail`), not once per step. The variance steps by QE for the price at
64 steps a year, by Euler for the adjoint at 252 (504 on one underlying), on paths capped in proportion to
the number of underlyings. The risks to an asset's variance parameters are withheld where its fit breaks
Feller: bumping them would take ten pricings each.

**Time.** On two cores, 20,000 paths, three or four underlyings, with greeks: 2 to 10 s for the twelve
products of the library. The first pricing of a day also calibrates each underlying, several seconds each:
it can end in a 408, and the next one starts from the fits already stored.

Needed: a stored chain for every underlying, in the payment currency and on one date, as local vol.

## 6. What the jumps are worth

Measured by `validation/jumps.py` on the Heston and autocall files' market, Bates fitted to the same vols as
Heston, then with the jumps held or imposed: `docs/validation/heston.md` § 7.1 and `autocall-slv.md` § 7.1.
Read there: the two autocalls do not move beyond the noise; the capped cliquet and the daily-watched put do,
and the cliquet's sign depends on which jumps the fit is given, which the vanillas do not settle.

On that market the site's last forward is at 2.1 years, so its fit misses by less than § 3's table, which goes
to 4 years, and the gain over Heston is as small.

Not planned: jumps under local or stochastic-local vol (the Dupire equation gains an integral term),
and a GPU kernel, until someone needs the speed.

## 7. Sources

In the knowledge base: Bates (1996), Merton (1976), Kou (2002), Kou and Wang (2004), Bakshi, Cao and
Chen (1997), Lewis (2001), Andersen (2008), Broadie, Chernov and Johannes (2009), Bae, Kang and
Kim (2011), Boen and in 't Hout (2019), Kebaier and Lelong (2015). Added on 2027-01-01 and read since: Cont
and Tankov, "Non-parametric calibration of jump-diffusion option pricing models" (2004) and *Financial
Modelling with Jump Processes* (2004); Dimitroff, Lorenz and Szimayer, "A parsimonious multi-asset Heston
model" (working paper of 2009, published 2011); Lindskog and McNeil, "Common Poisson shock models" (2003); Xu
and Zheng, "Approximate basket options valuation for a jump-diffusion model" (2009).
