# WP 40: an exotic desk, replayed day by day

| | |
|---|---|
| **Status** | *In progress* (2026-12-27): lot 1 delivered, the daily P&L explain of a book of vanilla options, tested on a simulated market only. The same test on real closes is written (section 7, `scripts/pnl_explain_real.py`) and **not yet run**: it needs the database. The later lots wait for its result (#929) |
| **Depends on** | [`docs/book_valuation.md`](../../docs/book_valuation.md) (`value_book`, #566) for every price and greek; `quant-backtest` (B7, `pla_test`) for the two metrics |
| **Unlocks** | lot 2: a ladder of autocallables sold, hedged and marked every day |
| **Reference** | Basel Framework, MAR32, "Internal models approach: backtesting and P&L attribution test requirements". The metrics and thresholds are those `quant-backtest` checked against that text (its companion, §12.3) |

## 1. Why

A desk is judged each morning on its P&L by cause: so much from the spot, so
much from the vol, so much from time, and what nobody can explain. The last
number is the one to watch. Exotic products have no market price, so if the
explain does not hold on vanillas, whose marks can be observed, nothing it says
about an autocallable can be trusted. Hence the order: vanillas first, and go on
only if they pass.

## 2. What is computed

`explain_pnl` (`include/quantModeling/pricers/pnl_explain.hpp`), in Python
`qm.explain_book`. The book is held still from one close, "the open", to the
next, "the close".

| Quantity | Definition |
|---|---|
| Actual | the value at the close less the value at the open, each position revalued in full at **its own mark** on both dates |
| Explained | the greeks of the open times the moves of the **risk factors** |
| Unexplained | actual less explained; shown, never spread over the other lines |

The actual P&L is the hypothetical one of MAR32: no trade of the day, no fee, no
funding of the premiums.

**Risk factors** of an underlying: its spot, the zero rate to each expiry, the
dividend yield, and its vol surface reduced to three numbers per pillar maturity
(`market/smile_factors.hpp`): $\sigma(K) = \text{level} + \text{skew}\,x +
\text{curvature}\,x^2$, with $x = \ln(K/F)/\sqrt{T}$, fitted by least squares on
the quotes of each expiry and read at constant maturities (1, 3, 6, 12 and
24 months in the study).

**Terms**, with $dS$ the move of the spot plus the cash dividends that went ex,
and $d\sigma$ the move of the vol at the position's strike as the factors see it:

| Term | Formula |
|---|---|
| theta | $\Theta\,dt$, at fixed spot, vol and rates |
| delta, gamma | $\Delta\,dS$, $\tfrac12\Gamma\,dS^2$ |
| vega: roll, level, skew, curvature | $\mathcal V\,d\sigma$, cut in four: the strike sliding along the open's smile as spot and time move, then the move of each factor |
| vanna, volga | $V_{S\sigma}\,dS\,d\sigma$, $\tfrac12 V_{\sigma\sigma}\,d\sigma^2$ |
| rate, dividend | $\rho\,dr$; $\partial_q V\,dq$, plus the change of value at the open of a cash dividend announced or revised in between |

**Two sources of unexplained** are told apart. `unexplained_marks` is what the
factors do not see of the position's own mark: the vega, vanna and volga terms at
the move of its own implied vol, less the same at the move of the factors. The
rest is what the expansion leaves out: third order, and the cross terms of time and
rates. Beyond the strikes the factors were fitted on, their vol is a parabola
extrapolated; far enough it means nothing, and the gap shows in
`unexplained_marks`.

**Cash dividends.** One due by the close counts as paid. If it was postponed
instead, the dividend term cancels what delta shows, less exactly. **An American
option marked at its exercise value** has no implied vol to speak of, and no vol
terms.

**Refused**: two books that differ in anything but time, a position that expires
by the close (its settlement is not a mark: to be added with lot 2), an
underlying with options and no factors. Cash dividends and American options go
through, by `value_book`'s own methods.

## 3. The test

Two metrics over 250 days, between the actual and the explained P&L of the book:
Spearman's rank correlation, and the Kolmogorov-Smirnov distance between the two
distributions. Green zone: correlation above 0.80 **and** distance below 0.09. Both
come from `quantbacktest.pla_test`.

`scripts/pnl_explain_study.py` simulates the market, holds the book and prints
every table of section 4.

- **The market is not the explain's model**, otherwise the test would prove
  nothing. Marks are Heston prices whose five parameters all move every day, with
  four jumps a year in the spot and the variance. The explain sees only quoted
  vols. The parameters are orders of magnitude of an equity index, **not a
  calibration**.
- **Every quote is wrong by an independent draw every day**, 10 bp of vol in
  standard deviation at the baseline. This is an assumption, not a measurement, and
  section 4 shows how much rests on it.
- **The book**: 30 lines of 5 to 50 contracts of 100, 70 % of them sold, strikes from
  80 % to 115 % of the spot, one month to two years, replaced ten days before
  expiry. Three versions: unhedged; hedged in delta each evening with a future;
  hedged in delta and vega with a three-month option as well.
- **The criterion is read on the delta-hedged book.** An unhedged one passes on its
  delta alone.
- The market, the books, the baseline and the criterion were committed before the
  first run (`6623737`). Two changes followed, because the run stopped on contracts
  so far from the money that they have no implied vol: such a strike is not
  quoted, and a position there is marked at the nearest vol quoted.

## 4. Results

100 simulated years, `python scripts/pnl_explain_study.py` (three minutes on
four cores).

| Book | Rank correlation, median | lowest | Distance, median | highest | Unexplained / actual (sd) | Green years (95 % interval) |
|---|---|---|---|---|---|---|
| unhedged | 0.995 | 0.920 | 0.030 | 0.072 | 7 % | 100 of 100 (96 to 100 %) |
| **delta-hedged** | **0.983** | 0.719 | **0.040** | 0.120 | 15 % | **96 of 100 (90 to 98 %)** |
| delta- and vega-hedged | 0.899 | 0.668 | 0.064 | 0.132 | 35 % | 80 of 100 (71 to 87 %) |

**The criterion is met in the median year and in 96 years of 100, not in all.** The
four others are amber. In those four the hedged book moved little: a daily sd of
$126,000 to $246,000, against $312,000 for the median year, with an unexplained of
the usual size ($36,000 to $56,000, median $44,000). That goes with failing without
being enough for it: of the 32 years with an sd of $246,000 or less, 28 are green.
Over the 100 years the correlation of the test follows the size of the actual P&L
(rank correlation 0.81) more than that of the unexplained (0.30).

**The vega-hedged book passes only 80 times**, for two reasons. Its unexplained is
larger (median sd of $81,000 against $44,000), as it holds a large position in one
more option, with that option's own mark error; and its actual P&L is smaller
($226,000 against $312,000).

**What the test catches**, on the delta-hedged book:

| Explain | Rank correlation, median | Distance, median | Unexplained / actual (sd) | Green years |
|---|---|---|---|---|
| full | 0.983 | 0.040 | 15 % | 96 of 100 |
| without the vol terms | 0.157 | 0.348 | 98 % | 0 of 100 |
| with vols a day late | -0.086 | 0.072 | 172 % | 0 of 100 |
| with no smile (level only, for every strike) | 0.895 | 0.072 | 52 % | 83 of 100 |
| without gamma | 0.959 | 0.070 | 27 % | 84 of 100 |
| without theta | 0.978 | 0.066 | 16 % | 87 of 100 |
| without the daily moves of skew and curvature | 0.982 | 0.040 | 15 % | 98 of 100 |

- **A green zone is not a proof.** An explain that ignores the smile leaves half of
  the P&L unexplained and is still green in 83 years of 100. The unexplained has to
  be read beside the zone.
- Vols a day late leave the distance green in the median year: two series with the
  same distribution on different days. Only the correlation sees it.
- The smile matters because strikes slide along it as the spot moves. Its own daily
  moves of skew and curvature add nothing here. Real surfaces may differ.

**The error of the marks decides** (20 years each):

| Error of each quote | Delta-hedged: correlation, distance, green years | Delta- and vega-hedged |
|---|---|---|
| 0 bp of vol | 0.989, 0.032, 20 of 20 | 0.941, 0.058, 17 of 20 |
| 10 bp | 0.975, 0.040, 19 of 20 | 0.892, 0.068, 13 of 20 |
| 20 bp | 0.948, 0.056, 16 of 20 | 0.789, 0.084, 9 of 20 |
| 40 bp | 0.844, 0.072, 11 of 20 | 0.604, 0.122, 0 of 20 |
| 80 bp | 0.675, 0.114, 3 of 20 | 0.393, 0.184, 0 of 20 |

Nearly all the unexplained comes from the marks the factors do not see, not from
the expansion: 0.153 of the actual P&L's sd for `unexplained_marks`, 0.148 for the
whole. With no error at all, 12 % is left, which is the price of reducing a surface
to three numbers per pillar. More greeks would not help; better marks would.

## 5. What this does not show

- **Nothing on real data.** The real test needs the closes of `data-ingest`, which
  this lot did not read. Its marks carry errors that last several days, bid-ask
  spreads that widen in a crisis and missing strikes, none of which is simulated.
- The factors are fitted on quotes that include some of the book's own contracts, as
  they would be at a desk. Leaving them out hardly changes the unexplained (0.186
  of the actual P&L's sd against 0.177, 12 years, delta-hedged; measured once by
  the review, not by the script).
- The market has one flat rate and one dividend yield, the marks move only at the
  close, and no position is traded during the day.
- The explain is not on the site and records no audit event.

## 6. Next

1. Run the test of section 7 on the real closes of S&P 500 options, year by year,
   2018, 2020 and 2022 included. **If it fails, repair the marks before anything
   exotic.**
2. Then the ladder of autocallables: their events (coupon, recall, expiry) as lines
   of the explain, the same marking model for every hedge, and each hedge
   judged on the cash paid by the end.
3. The report on the site every evening, with the unexplained in full view.

## 7. The test on real closes: what is fixed before the run

`scripts/pnl_explain_real.py` (#929) puts section 3's question to the stored closes:
the monthly SPX options of `options.chain_history_iv`, one source a year (OptionsDX
2010 to 2023, ThetaData 2024 on). The books, the hedges, the explain, the broken
explains and the thresholds are section 3's, imported from its script. This section was
written before any run on the database.

```
PGHOST=... nice -n 15 python scripts/pnl_explain_real.py --json out.json
```

Read only, four connections at most, aggregates only in the output.

**Criterion.** Twenty books a year, delta-hedged, over the last 250 days of the year
(MAR32's sample; all of them when fewer are stored): the year meets it when their median
rank correlation is above 0.80 **and** their median distance is below 0.09. The books
of a year share its market, so their spread says how much the choice of the book
matters, not how sure the year's figure is. A year with under 200 days is shown, not
judged. Simulated, 4 years of 100 failed with sound
marks: one real year that fails is not yet a verdict on the marks, so the error of the
marks is read beside it.

**What real quotes force, and what it hides**

| Choice | Why | What to watch |
|---|---|---|
| Each expiry has its own rate and dividend yield, its forward and discount being the stored ones | one flat yield would misprice every other expiry, and the marks with it | the noise of parity is then *explained*, under `dividend`. The variant "no dividend moves" takes it out |
| The spot is the median of F x DF within 45 days | ThetaData's quotes are of 17:15 New York, not of the 16:00 close | a few points of dividends are missing from it. The yields make up for them exactly |
| A contract without a usable quote is marked between its neighbours in strike | the P&L of a day needs a mark at both closes | the share of such marks, printed: they are smoother than quotes, so they flatter the explain |
| A line whose expiry is not usable at a close (rejected, or under five quotes) is left out of the day, on both sides | no forward, no mark | the share, printed, and the dates missing altogether: a storm that is missing flatters its year |
| A day's vol factors are drawn from the expiries usable at both closes | an expiry rejected at one of them would move the pillars it feeds, with no move of the market | |

**The error of the marks**, on the contracts the books can hold (80 % to 115 % of the
spot, up to two years) **whose neighbours are close enough** to fit a parabola: the
share covered is printed, by vega squared, and apart beyond six months. A low share
means the figure says little about the long expiries, which carry most of the vega. For each quote, its vol less a parabola through its three
neighbours on each side, scaled so that independent errors give their own standard
deviation. The figure to set beside section 4's table is `Daily error`: the root mean
square of its change from one close to the next, over $\sqrt 2$, weighted by vega squared
as the P&L is. An error shared by neighbouring strikes moves the parabola too, and one that
lasts for days does not change: **neither is seen**. On made-up closes it finds 0, 10 and 40 bp to within 6 %
(`api/tests/test_pnl_explain_real.py`).

**Checked on every run**: at the open, a contract with a quote of its own type (call or
put) valued at its stored vol gives its stored mid, to a cent plus 0.01 %, or its year
fails, and says so. Times, forwards and discounts are thus those the vols were computed
with.

**Not covered**: weeklies (root SPXW), and expiries within ten days, which the book rolls
out of.
