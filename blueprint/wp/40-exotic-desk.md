# WP 40: an exotic desk, replayed day by day

| | |
|---|---|
| **Status** | *In progress* (2026-12-29): lot 1 delivered, the daily P&L explain of a book of vanilla options, tested on a simulated market, then **on the real closes of S&P 500 options** (section 8): the criterion fixed beforehand is met in 17 years of 17 for the delta-hedged book. The vega-hedged one, which was not judged, meets it in 3. Its unexplained is quote errors and moves of the surface both, mostly between the strikes (section 10). Seven vols a maturity instead of three factors take that book from 3 years of 17 to 14, one short of the rule fixed beforehand (section 12); the maintainer chose to go on with them, and they are in the library. The ladder of autocallables is designed (section 13) and coded, the note, its explain and the replay under five hedges tested on a simulated market; its first run on the real closes was not usable, some hedges having been sized on wrong vegas (section 14). The third (section 15) tells no hedge with options apart from the forward alone once the costs are paid (#929). The daily report on the site is written (2027-01-02, section 16); it waits for its installation on the server, where Airflow starts it, and no report on real closes was read yet |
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

Since section 12, the vol surface may be reduced to seven vols a maturity instead (`market/smile_nodes.hpp`,
`qm.smile_node_curve`), at the fixed $x$ of section 11, joined by a natural cubic spline and read in between in total
variance. Both dates take the same kind; the three factors stay, for the results already published. On nodes the
terms keep their names: level is the move of the vol at the forward, skew that of the slope there times $x$, and
curvature all the rest of the smile. The library fits every quote it is given: a book whose contracts are among
them leaves their quotes out itself if it wants section 11's safeguard. Checked: the
library gives the vols and the vol terms of `pnl_smile_nodes_real.py`, and a parabola has the same terms on many nodes as on
its own three factors.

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

- **Nothing on real data**: that is section 8. Real marks carry errors that last several days, bid-ask
  spreads that widen in a crisis and missing strikes, none of which is simulated.
- The factors are fitted on quotes that include some of the book's own contracts, as
  they would be at a desk. Leaving them out hardly changes the unexplained (0.186
  of the actual P&L's sd against 0.177, 12 years, delta-hedged; measured once by
  the review, not by the script).
- The market has one flat rate and one dividend yield, the marks move only at the
  close, and no position is traded during the day.
- The explain is not on the site and records no audit event.

## 6. Next

1. ~~Run the test of section 7 on the real closes of S&P 500 options, year by year,
   2018, 2020 and 2022 included. **If it fails, repair the marks before anything
   exotic.**~~ Done on 2026-12-28, passed: section 8.
2. ~~Tell what the unexplained is made of, quote errors or moves of the surface.~~ Done on 2026-12-28: both,
   section 10.
3. ~~Follow the shape of the smile with a few more factors.~~ Done on 2026-12-28: a large gain, the rule missed by one
   year, section 12. The maintainer chose the same day to start the ladder on them, the unexplained always
   shown (about 43 % of the actual P&L's sd on the vega-hedged book); they are in the library (section 2).
4. ~~The ladder of autocallables~~ Done on 2026-12-29 (sections 13 to 15): their events (coupon, recall, expiry) as lines
   of the explain, the same marking model for every hedge, and each hedge
   judged on the cash paid by the end.
5. The report on the site after every session, with the unexplained in full view: written, section 16. Left: install its Airflow access, read the
   first report on real closes, then decide whether visitors see the page.
6. Not started: an 18-month ladder, and the claim that the hedged book loses 1 to 3 bp a day in carry while the index sits between
   80 % and 105 % of the recall level.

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

## 8. Results on the real closes

One run, on 2026-12-28, with nothing changed in section 7 or in the script
(`benchmarks/results/2026-12-28-929-pnl-explain-real.txt`). 17 years, 2010 to 2026,
234 to 250 days each, 20 books a year. No year failed the check of its stored vols.

**The criterion is met in 17 years of 17.** The tightest is 2024: median correlation
0.817 for a threshold of 0.80, median distance 0.076 for 0.09. Then 2019, 0.833 and
0.065. The three years asked for:

| Delta-hedged | Rank correlation, median | Distance, median | Unexplained / actual (sd) | Green books |
|---|---|---|---|---|
| 2018 | 0.905 | 0.068 | 28 % | 17 of 20 |
| 2020 | 0.941 | 0.045 | 20 % | 19 of 20 |
| 2022 | 0.913 | 0.052 | 38 % | 18 of 20 |
| the 17 years, their 340 books | 0.905 | 0.053 | 33 % | 286 of 340 |
| simulated (section 4) | 0.983 | 0.040 | 15 % | 96 years of 100 |

**What the pass does not say**

- **One book in six is not green** (54 of 340). The criterion is on the median book of a
  year; a desk has one book.
- **A third of the P&L's standard deviation is unexplained**, twice the simulated share.
- **The delta- and vega-hedged book meets the same thresholds in 3 years of 17** (2010, 2011,
  2022), with 49 green books of 340 and 44 % to 86 % of its P&L's sd unexplained. It was
  shown, not judged. An exotic desk hedges its vega, so this is the figure that
  matters for the ladder of section 6.
- **The noise of parity helps.** With the dividend yields held for the day, the criterion
  is met in 11 years of 17: part of what is "explained" is the move of each expiry's
  forward, some of which is quote noise.

**The error of the marks is small and does not explain the rest.** Its daily figure is
1.1 to 8.8 bp of vol, under the 10 bp of section 4, where the simulated correlation is
0.975. The real ones run from 0.82 to 0.98, and the years with the smallest errors (ThetaData, 1.1 and
1.2 bp) are among the weakest: the rank correlation, over the years, of the median correlation with the
error is +0.53, the wrong sign for a cause. Nearly all the unexplained is the
move of the marks away from the factors, not the expansion. So it is either an error neighbouring
strikes share, which the measure does not see, or a real move of the surface that level, skew and
curvature at a few pillars do not follow. **The run does not tell the two apart.**

**The broken explains**, on the same books:

| Explain | Rank correlation, median | Distance, median | Unexplained / actual (sd) | Years met | Green books |
|---|---|---|---|---|---|
| full | 0.905 | 0.053 | 33 % | 17 of 17 | 286 of 340 |
| without the vol terms | 0.290 | 0.256 | 90 % | 0 | 0 |
| with vols a day late | -0.128 | 0.181 | 244 % | 0 | 0 |
| with no smile | 0.715 | 0.178 | 105 % | 0 | 0 |
| without gamma | 0.871 | 0.082 | 46 % | 13 | 181 |
| without theta | 0.878 | 0.163 | 37 % | 0 | 4 |
| without the daily moves of skew and curvature | 0.916 | 0.052 | 33 % | 17 | 301 |
| without the moves of the dividend yields | 0.818 | 0.072 | 49 % | 11 | 177 |

The test is sharper than on the simulated market: no smile and no theta now fail every year,
where 83 and 87 simulated years were green. The daily moves of skew and curvature bring
nothing here either, and the explain is slightly better without them (15 more green books): as they
are fitted, they add noise.

**The data.** Closes are missing in 14 years of 17, mostly by runs of three: 18 in
2010, 17 in 2021, 15 in 2019, 13 in 2011. No close is missing in February and March 2020, nor in 2018; three days of August 2011 and nine of May and June 2022 are missing, and what they
would have given is unknown. 12 % of the lines are left out in 2015 and 7 % in 2020, for an
expiry not usable at one of the two closes (the output does not say in which weeks); 1 % to 10 % of the marks are taken between
neighbours, which flatters the explain.

## 9. The unexplained: what is fixed before the run

Section 8 leaves one question: is the unexplained an error of the quotes, or a move of the
surface that the factors do not follow? The first calls for better marks, the second for better
factors, and the ladder of section 6 waits for the answer (decided by the maintainer on 2026-12-28).
`scripts/pnl_unexplained_real.py` answers on the same closes, filters and books. This section was
written before it met the database.

**The measure.** Let u be a contract's vol less the vol the factors give it, and U the sum of
vega × u over the book. An error drawn afresh at each close is gone the next day; a move stays. With
V(h) the mean square of the change of U over h days, contracts and weights held:

    transitory share = (h V(1) − V(h)) / ((h − 1) V(1))

It is 1 for errors and 0 for moves that stay. It also sees an error that neighbouring strikes, or
a whole expiry, share, which the error of section 7 does not.

**Where the gap is**, in three parts that sum to it, each with its share of the variance and its
transitory share: `maturity` (five constant maturities against each expiry's own parabola), `strike` (the
parabola against a smoothed smile), `local` (the smoothed smile against the contract's own vol).

**Would it repair the explain?** The test of section 7 again, explained with each expiry's parabola,
then with the smoothed smile, and with the contracts marked on the smoothed smile.

**The reading**, on the delta- and vega-hedged book (the one that fails), median book of each year, median of the
17 years, over two days:

- transitory share of 2/3 or more: **mostly errors of the quotes**; the marks are repaired first;
- 1/3 or less: **mostly real moves**; factors are added, in the part with the largest share;
- between the two: **both**, and the parts say which goes where.

The same share by ranks (no single day weighs on it) and over five days is read the same way. If
one of them falls in another band, the answer is called fragile, whatever it is. The delta-hedged book is
shown, not judged. "Repaired" means that the thresholds of section 7 are met by the median book in a majority of the
years.

**What it cannot tell.** An error that lasts weeks looks like a move, and a real move undone the next day
like an error. Only contracts quoted at every close of the window are followed; the output gives their
share of the vega. One year alone is imprecise: with independent days, the share over two days has a standard error of
0.09 (errors) to 0.13 (moves), so the years are read together. Marking on a smoothed smile removes
part of the actual P&L as well as part of the unexplained: it shows what the marks are worth, not that the
smoothed ones are right.

**Checked on markets made for it** (`api/tests/test_pnl_unexplained_real.py`): independent errors on every
quote, errors an expiry shares, and lasting moves of each expiry are each named correctly, in the right part, on both
books and on all three figures; the explain on the study's own factors gives back the figures of
`pnl_explain_real.py`.

## 10. What the unexplained is made of

One run, on 2026-12-28, with nothing changed in section 9 or in the script
(`benchmarks/results/2026-12-28-929-pnl-unexplained-real.txt`): 17 years, 20 books each, no year failed.

**The reading is "both", and it is not fragile**: on the delta- and vega-hedged book the transitory share is 0.58 over
two days, 0.60 by ranks, 0.51 over five days, all three between 1/3 and 2/3. On the delta-hedged book, shown and not
judged, it is 0.77, 0.66 and 0.76.

- **The balance moved.** The median year is at 0.81 from 2010 to 2016 and 0.47 from 2017 to 2026; 2022 alone, at
  0.17, reads as moves. The source of the closes changes in 2024 only (section 7), so it is not the
  cause of the shift; better quotes or a surface that moves more are both possible, and the run does not say which.
- **It is mostly between the strikes.** What a parabola misses of the smile is 72 % of the variance of the gap
  (median year), and is itself mixed (0.56). A contract's distance from the smoothed smile is 21 % and almost all
  transitory (0.93): that part is quote error. The five constant maturities cost 8 %.

**What would repair the vega-hedged book:**

| Explain | Rank correlation, median | Unexplained / actual (sd) | Years met | Green books |
|---|---|---|---|---|
| base (level, skew, curvature at five maturities) | 0.704 | 70 % | 3 of 17 | 49 of 340 |
| each expiry's own parabola | 0.665 | 74 % | 3 of 17 | 46 of 340 |
| the smoothed smile | 0.912 | 26 % | **17 of 17** | 314 of 340 |
| base, contracts marked on the smoothed smile | 0.739 | 61 % | 3 of 17 | 73 of 340 |
| each expiry's own parabola, same marks | 0.713 | 68 % | 3 of 17 | 60 of 340 |

So cleaning the marks does not repair the explain, and more maturities do not either. A better description of the smile across the
strikes can.

**What this does not show**

- The smoothed smile follows nearly every quote: its pass is partly by construction. It is a ceiling, not a set
  of factors a desk could follow. Whether a few more factors come close is not known.
- In 2021 the smoothed smile leaves more unexplained than the factors do (sd of 1.76 times the actual P&L against 0.86 on
  the vega-hedged book), with good ranks (0.826): two days weigh on it (section 12).
- A part of the transitory share between the strikes may come from the fit rather than from the quotes: the
  parabola is drawn through the 17 nearest strikes of each day, which change. The run does not separate the two.
- What section 9 says it cannot tell stays true: an error that lasts weeks counts as a move.

## 11. More factors across the strikes: what is fixed before the run

The maintainer chose on 2026-12-28 to follow the shape of the smile better before the ladder.
`scripts/pnl_smile_nodes_real.py` asks how many factors that takes, on the same closes, filters, books and
hedges. This section was written before it met the database.

**The factors.** At each of the five constant maturities, the vols of the smile at a few fixed $x = \ln(K/F)/\sqrt T$,
joined by a natural cubic spline, straight outside. The candidates, from the fewest to the most:

| Candidate | Nodes in x |
|---|---|
| 3, all | none: level, skew and curvature as today, through every quote of the range instead of 17 strikes |
| 5 nodes | −0.8, −0.4, −0.15, 0.05, 0.3 |
| 7 nodes | −1, −0.6, −0.35, −0.15, 0, 0.15, 0.35 |
| 9 nodes | −1.2, −0.8, −0.55, −0.35, −0.2, −0.08, 0.04, 0.17, 0.35 |

**A contract never explains itself**: the vol it is given at each close is drawn from the other quotes, its own left
out of the fit. An independent error on every quote is then left unexplained, whatever the number of nodes; section
10's smoothed smile did not have that safeguard. It is run again with it, as the most to hope for.

**The rule**, on the delta- and vega-hedged book, with section 7's thresholds on the median book of each year (years under 200
days are shown, not judged):

1. on the odd years (2011 to 2025), the candidate with the fewest factors that misses one year at most is chosen;
2. on the even years (2010 to 2026), it must again miss one year at most. No other candidate is tried;
3. the delta-hedged book must still meet the thresholds every year with it.

The three together: **repaired**, and those factors go into the library, then the ladder starts on them. Otherwise:
not repaired, and the question goes back to the maintainer. The candidates and the rule come from sections 8 to 10,
read on these same years: the two halves protect the choice between candidates, not the idea itself.

**2021.** Section 10 left it unexplained. The output gives, for each year, the share of the unexplained's sum of
squares that the five worst days make, and their dates.

**Checked on markets made for it** (`api/tests/test_pnl_smile_nodes_real.py`): humps that come and go between the
strikes are followed, independent errors are not, leaving a quote out is the fit without it, the base explain is that of
`pnl_explain_real.py`, and the vol terms are the library's.

## 12. More factors: the rule is not met, by one year

One run, on 2026-12-28, with nothing changed in section 11 or in the script
(`benchmarks/results/2026-12-28-929-pnl-smile-nodes-real.txt`; the count of green books was wrong in the first print
and is computed again from the run's figures).

**Verdict: not repaired.** The rule chose 7 nodes on the odd years (one missed, 2015). On the even years they miss two, 2014 and
2020, where one was allowed. The delta- and vega-hedged book:

| Explain | Rank correlation, median | Unexplained / actual (sd) | Years met, odd | even | Green books |
|---|---|---|---|---|---|
| base | 0.704 | 70 % | 1 of 8 | 2 of 9 | 49 of 340 |
| 3, all | 0.767 | 57 % | 2 of 8 | 3 of 9 | 87 of 340 |
| 5 nodes | 0.813 | 54 % | 4 of 8 | 5 of 9 | 149 of 340 |
| **7 nodes** | 0.853 | 43 % | 7 of 8 | 7 of 9 | 242 of 340 |
| 9 nodes | 0.876 | 36 % | 7 of 8 | 8 of 9 | 268 of 340 |
| smooth | 0.883 | 38 % | 7 of 8 | 8 of 9 | 289 of 340 |

On the delta-hedged book, 7 nodes bring the unexplained from 31 % to 14 % and every year passes, with 336 green books
of 340 against 286.

**What it says**
- The shape of the smile between the strikes was a large part of the unexplained, and a few factors follow it: with a
  contract's own quote left out, so not by construction.
- 9 nodes would have passed on the even years. Taking them now would be choosing on the years meant to judge: a lead for data
  not seen yet, not a result.
- In 2014 and 2015 the smoothed smile fails as well, so more nodes are not the answer there. In 2014 section 10's
  transitory share is the highest of all years (1.06): errors of the quotes. 2015 is mixed (0.66).
- In 2020 7 nodes miss by little (0.777 and 0.086); their worst days are those of March.

**2021.** The factors have no problem there. It is the smoothed smile that breaks down, on 26 and 29 November 2021:
99 % of its unexplained's sum of squares, and 19,000 % of the actual P&L's sd. A likely cause is a hole in the quotes: the local parabola then
reaches a strike from one side only, which on made-up closes puts it several vol points off. Not
verified on those two days. Section 10 reads `smooth` through medians over the years, which one year hardly moves, but its
row for 2021 is worth nothing where `smooth` is concerned.

## 13. The ladder of autocallables: design, fixed before any run on real closes

Two questions, on the closes of sections 7 to 12 (S&P 500 options, 2010 to 2026):

1. how much of the ladder's daily P&L is explained, event days included;
2. which hedge leaves the least uncertain **cash** once each note is over.

### The note

One is sold on the first stored session of each month, for a notional of 100, and lives two years at most. Two years because the closes are
read to 2.6 years: longer would be priced on extrapolated vols.

| Term | Choice |
|---|---|
| Observations | every 6 months, at the close; a date without a stored close moves to the next one stored |
| Recall | spot at or above 100 % of the initial level: pays 100 plus the coupon times the number of periods elapsed |
| End, not recalled | 100 if the spot is at or above 70 % of the initial level, else 100 times the spot over that level |
| Coupon | solved on the day of issue, so that the marking model gives 100: no margin, so the expected final cash is zero under the model |

At most 24 notes live at once. Left out: the issuer's funding and credit, and any margin.

### The marking model, one for every hedge

- **Surface**: the seven vols at the five pillars (section 12). A note reads nothing else of the smile.
- **Dynamics**: the local vol that reprices this surface, by the Andreasen-Huge fit (`market/andreasen_huge.hpp`),
  12 levels an expiry: positive by construction, where Dupire's quotient on a spline can fail.
- **Value**: the 1D PDE (`engines/pde`), whose knock-out takes one rebate per date: the recall.
- **Curve**: the forwards and discounts stored for the listed expiries.

First measures, on made-up smiles, with the fit as it was then (section 14 changed it; see there): vanillas priced on the fitted local vol come back within 5 bp of the surface's vols, 10 bp at
one month when the vol is as low as 11 %; a fit takes 0.1 s and a note 6 ms on 400 x 200 cells, whose price is,
under a flat vol, within 0.01 of 100 of the closed form, and within 0.17 the day before an observation, at 1 % of the recall level. The vegas to a level
or to a tilt of one pillar move by 1 to 2 % when the local vol has twice the levels; those to a single node do not settle (-0.68
or -0.40), so no hedge uses them. The replay prints the fit's error on the real surfaces.

A local vol is known to flatten the forward smile, on which recalls depend. It marks every hedge the same way, so it cannot
favour one through the marks, and the final cash does not depend on it except through the hedge ratios. A stochastic local vol is a later question.

### The explain of a note

The terms of section 2, with the same names, so that notes and hedges add up. The value is a function of the spot, the nodes, the
curve and time; the derivatives are differences of the whole chain, fit included, on one grid a spot: with a grid laid
anew for each bump, the vega to the level was off by 14 %.

| Term | For a note |
|---|---|
| delta, gamma | at a fixed vol per strike, as for the options: the derivative at fixed nodes, plus what the smile's slope adds when nodes slide with the forward |
| vega: roll, level, skew, curvature | the derivative along the day's own move of the nodes, cut as in section 2 |
| vanna, volga | the cross and second derivatives along that same move |
| theta, rate, dividend | as in section 2 |
| **event** | on an observation day only: the value at the closing spot, the vols per strike and the rates as the open saw them, less the open's value, theta, delta and gamma. For a note that ends, less the other terms too: they have no object left |

The event line says how much the coupon, the recall or the repayment moved the P&L beyond the greeks of the day before. It is a
full revaluation where the others are expansions, so the unexplained and the attribution test are printed with it and
**without** it. A recall by itself creates no jump of value: at the date, the value just before is the amount paid.

A hedge option is sold before its last month, so none expires in the book: `explain_book` keeps refusing an expiring position, since
the settlement price of an AM-settled option is not stored.

### The hedges

Each note has its own account and its own hedge, in listed contracts, traded at the close.

| Hedge | Holds | Rebalanced |
|---|---|---|
| none | nothing | |
| spot | the forward: the note's delta | every session |
| vega | + one option near the money, the expiry nearest the note's vega-weighted maturity: the vega to a parallel move | options monthly and on observation days, delta every session |
| term | + options near the money at up to three expiries: the vega of each group of pillars (to 6 months, 1 year, 2 years) | same |
| skew | vega, + a put near 85 % of the forward: also the vega to a tilt of the smile | same |

Costs: the stored half-spread of each option traded, 0.25 bp of the notional traded for the forward. Results with
and without them.

### How the hedges are judged

**On the final cash of each note**: the 100 received, less what the note paid, plus everything the hedge earned and cost, each amount
carried to the note's end at the stored discount. By then every hedge is sold, so no model price is left in it. In percent
of the notional, over the notes that ended by the last close; the others are counted apart, not marked.

- **The measure** is the standard deviation of the final cash after costs. The mean, the median distance to the median, the
  worst note and the mean of the worst tenth are printed beside it.
- **Three comparisons**, fixed here: vega, term and skew, each against spot. A hedge is said to do better, or worse, when the
  interval of the ratio of the two standard deviations leaves out 1. Otherwise: not told apart.
- **The interval** is a bootstrap by blocks of 24 months of issue, since neighbouring notes live through the same markets; at
  96.7 % each, 90 % for the three together.
- About 200 notes, but only some 8 stretches of two years that do not overlap: wide intervals are expected, and "not told apart" is a
  likely answer.

**The explain is shown, not judged**: per year, for the ladder under each hedge, the unexplained over the actual P&L (standard
deviations), the zone of MAR32, and the five worst days. Section 12 leaves about 43 % unexplained on vega-hedged vanillas:
that is the level to compare with.

### Before the real closes

Checked on a market made for it, a spot at a constant vol of 20 % under a flat and still surface, where the spot hedge is
the right one: 59 notes over six years, the same path hedged at three frequencies, before costs. In % of the notional:

| Rebalanced every | sd of the final cash | median distance to zero | mean |
|---|---|---|---|
| 20 sessions | 3.99 | 1.44 | −0.17 |
| 10 sessions | 3.40 | 0.96 | −0.96 |
| 5 sessions | 2.85 | 0.61 | −0.30 |

The error shrinks as it should: by about the square root of the step for the typical note, and slowly for the standard
deviation, which a few notes make. Those stand within 1 or 2 % of the recall level on their last date, where a
move across it is worth the four coupons at once, 25 of 100, and no hedge in the spot follows: up to 13 of error, at every
frequency. **The same will happen on the real closes, so the standard deviation may tell little apart.** The measure stays
the one fixed above, since it is the risk a desk bears; the median distance is there to read it. No remedy is
tried here (a desk prices the recall as a spread, which smooths it).

Also tested: a note ends as its terms say, the final cash is the sum of the days, each hedge cancels the vegas it looks at, and what cannot be
used is skipped and counted. The script is then run once on the server.

### Rules added after a review, still before any run on real closes

An independent reading of the pull request (#992) ran the script on closes made dirty on purpose. Four rules came out of it:

- **A local vol that misses its surface by more than 100 bp somewhere is not used.** One such day in a hundred was enough to make a
  year read "2471 % unexplained". At the open, the hedge keeps the ratios of the day before and no note is issued; at either end, the
  day leaves the attribution. Made-up steep or crisis smiles reach about 80 bp, hence the limit. The days left out are counted and dated.
- **The replay follows the chain that keeps the most sessions**, where it took each session from the last one kept: a single poor close could
  then drop everything after it (115 sessions of 126, on a made-up case). The longest hole is printed.
- **The zone of MAR32 is read off its two thresholds**, green or not: the engine names it on exactly 250 days, which a year seldom has.
- **A second standard deviation, on the notes whose two years are over by the last close.** Those issued in the last two years are over
  only if they were recalled early, so counting them picks notes by their outcome. The verdict stays on the measure fixed above.

Near the recall level, the grid's error on a note reaches 0.015 of 100 with six months to go and 0.10 the day before an observation
(at 0.01 % of the level): noise in the daily P&L of those days, none in the final cash.

### Order of the work

1. ~~One rebate per date in the PDE's knock-out, and the note's pricer, checked against the Athena script.~~ Done
   (`pricers/autocall_note.hpp`, `qm.value_notes`).
2. ~~The note's greeks and explain.~~ Done (`qm.explain_notes`).
3. ~~The replay, on a simulated market.~~ Done (`scripts/pnl_autocall_ladder_real.py`).
4. ~~The run on the real closes.~~ Done: the first one was not usable (section 14), the third gives the results (section 15).

## 14. The ladder's first run on real closes: not usable, and the fix

Run on 2026-12-29 at 72a2ea83, on the rules of section 13: 4,205 days, 133 notes issued, 71 not, 126 over
(`benchmarks/results/2026-12-29-929-ladder-first-run.txt`). Final cash after costs, % of the notional:

| Hedge | sd | median distance to the median | worst note |
|---|---|---|---|
| none | 4.07 | 1.53 | −21.34 |
| spot | 3.13 | 0.76 | −18.86 |
| vega | 96.69 | 0.82 | −323.67 |
| term | 98.40 | 0.90 | −393.64 |
| skew | 196.64 | 1.54 | −864.07 |

A note of 100 cannot lose 864 on a hedge of the right size, while the typical note is hedged as expected. **These figures say nothing on the
hedges, and no verdict is drawn from them.** The local vol was more than 100 bp off its surface on 1,143 days, mostly from 2010 to 2015 and in 2018.

**The defect, reproduced on made-up surfaces.** Where the quoted calls stop near the money, the last nodes are a straight line past the last quote, down
to vols that no local vol gives. The fit read every strike with the same weight, worthless ones included, and chased those vols;
with a light smoothing, it had several solutions, and 10 bp on one node were enough to go from one to another. The vega, a difference
between two fits, was then up to 180 times what it is, and the hedge was sized on it. The limit of 100 bp could not see it: it
looked at the base fit only, not at the 35 bumped ones.

**The fix**, in `NoteModel`:

- a strike weighs by its vega, so that a worthless option has no say;
- the smoothing is the library's (0.2, #917), where the note had its own (0.02). The value of a note moves by less than 0.01 of 100, its vega to a level or a
  tilt by 1 % or so, to a tilt of the two-year pillar by 4 to 5 %;
- a vol extrapolated below 1 % is read as 1 %, where the note was refused.

| On the same 100 made-up surfaces, calls quoted to 0.05 to 0.35 in ln(K/F)/√T (`scripts/autocall_fit_stability.py`) | before | after |
|---|---|---|
| notes refused | 3 | 0 |
| vega more than 20 % off the clean surface's | 24 % | 0 |
| the same, where the fit is within 100 bp | 18 % | 0 |
| worst gap of vega (the right one is about 40) | 7,163 | 2.7 |

The weights do most of the work: on 21 of these surfaces, the vega is off on 9 as it was, on 2 with the smoothing alone, on none with the weights alone. Two
others are known where the weights alone are not enough (a vega of 391 for 42 on one); the C++ tests keep surfaces of each kind. The price is a looser fit where vols are low: the worst
quote of a surface comes back within 10 to 30 bp, 38 to 48 at a vol of 11 %, where section 13 said 5 to 10; weighted by vega, the error is 3 to 4 bp. (The figures of this
paragraph, and the 4 to 5 % above, come from single runs during the work and the review, whose outputs are not kept.)

A hundred others after the fix: none off either, 4.4 at worst (`benchmarks/results/2026-12-29-929-fit-stability.txt`).

**Two checks added to the replay**, written before the second run but after the first was read, so not blind: at the open, a note's vegas to the nodes must
add up to the vega to a move of every vol together, within 20 % (or 2); at either end, the values with every vol 10 bp lower, as it is and 10 bp higher must
be on a line within 0.05 % of the notional. A note that fails is treated that day as if the fit missed its surface. `--unchecked` turns these checks
and the limit of 100 bp off, and the results are to be shown both ways. The error of the fit now weighs each strike by its vega too, so the
limit does not compare with the first run's.

**Confirmed on the real notes** (2026-12-29, `benchmarks/results/2026-12-29-929-far-notes.txt`): the first run's furthest notes were valued again on every day their
options were traded, and the vega that sized the hedge compared with the vega to a move of all vols together.

| Days whose vega was off by more than 20 % | before | after |
|---|---|---|
| the 14 notes furthest from the median (vega and skew hedges) | 99 of 142 | 1 of 142 |
| 19 typical notes | 7 of 165 | 8 of 165 |

The ten furthest notes carried 92 % of the squared distances under the vega hedge, 84 % under the skew one. The largest vega of these was 1,408 times the note's usual one, 2.3 after.

**The nine days left are most likely the check's own error, not the vega's** (seen on made-up notes, not on these). The two valuations it compared were each on a grid of their own, laid
from the local vol: now and then a point moves to the next cell and a value jumps by 0.01 to 0.1 of 100, hence a vega off by 5 to 50, more often near the recall level. The nodes' vegas are taken on
one frozen grid.

**The check was rewritten for that** (`qm.note_vol_shift`), after an independent reading of the pull request (#1024) and after the results of the second run were known: every value it compares is on the one grid of
the nodes' vegas. On 1,152 made-up notes partway through their life, on surfaces fitted within 100 bp (`scripts/autocall_fit_stability.py --check`), the first version refused 26, 7 of them within 3 % of the recall level; this
one refuses 4, none there. Those looked at have a small vega made of large ones that cancel out, where one-sided differences of 10 bp add up to a gap of 3 to 5. The same reading found two more faults in the replay, corrected with it:

- one note that failed took the whole ladder's day out, and now only itself;
- a note could be issued on a day the check then refused, with no ratio of an earlier day to fall back on: it started without a hedge. A note now has to pass the check to be issued, and the
  days without a hedge are counted. Where the model refuses the close only, the hedge now takes the open's own ratios, so they no longer
  depend on the next close. The expiries in use still do: a contract is read, and traded, only if its expiry is quoted at both closes, since the replay has to mark it at the second.

Notes are never left out for their result. The results, with and without the checks, are in section 15.

## 15. The ladder on the real closes: results

Run on 2026-12-29 at 56a16e7a, once with the checks of section 14 and once without (`benchmarks/results/2026-12-29-929-ladder.txt`, `-ladder-unchecked.txt`,
`-ladder-common-notes.txt`). It is the third run: the first was not usable, the second had the first version of the checks (`-ladder-second-run.txt`).
4,205 days from January 2010 to December 2026. With the checks: 180 notes issued, 24 not, 173 over, of which 135 recalled at six months; none ended below its
protection level.

**No hedge with options is told apart from the forward alone.** Final cash after costs, % of the notional, by the rule fixed in section 13:

| Hedge | sd | typical | mean | costs | worst note | sd over the spot hedge's | verdict | without the checks |
|---|---|---|---|---|---|---|---|---|
| none | 3.87 | 1.59 | −6.47 | 0.00 | −21.34 | | | |
| spot | 1.85 | 0.77 | −1.18 | 0.02 | −6.79 | | | |
| vega | 1.50 | 0.61 | −1.94 | 1.12 | −9.72 | 0.66 to 1.16 | not told apart | 0.59 to 1.09, not told apart |
| term | 1.50 | 0.63 | −1.96 | 1.26 | −8.99 | 0.66 to 1.12 | not told apart | 0.60 to 1.06, not told apart |
| skew | 2.75 | 0.68 | −2.50 | 1.76 | −14.79 | 0.96 to 2.23 | not told apart | 0.95 to 2.11, not told apart |

- **The verdict on skew changed with the check.** The second run gave 1.04 to 2.18, worse; the corrected check gives 0.96 to 2.23. The standard deviation hardly moved (2.77, then 2.75):
  the interval lies at the edge of 1, so read it as "probably no better", not as a result. The runs without the checks, before and after the correction, agree to the figures shown.
- **The options take out risk, and their spreads put part of it back.** Before costs, the three hedges with options have a sd of 1.14, 1.12 and 1.07, against 1.85 for the forward. The costs give back about half of
  that gain for vega and term, and more than all of it for skew. The mean is lower too, by 0.8 of notional for vega and term and 1.3 for skew. That is a
  description: section 13 judges after costs, and no interval was planned before them.
- **The worst notes are worse with options.** The mean of the worst tenth is −3.82 for spot, −5.07 for vega, −5.02 for term and −9.62 for skew: further down than the means alone
  would put them.
- The options are traded every month at the stored half-spread, crossed in full. A desk that nets its notes would trade less; this was not tried.
- On the 156 notes whose two years are over, the standard deviations are 1.90, 1.57, 1.56 and 2.85 (spot, vega, term, skew): the same picture.

**The fix is what changed the figures, not the checks.** On the 123 notes over in every run, sd after costs:

| Hedge | first run | second | third, with the checks | third, without |
|---|---|---|---|---|
| spot | 3.16 | 1.95 | 2.02 | 2.03 |
| vega | 97.17 | 1.50 | 1.49 | 1.49 |
| term | 98.85 | 1.52 | 1.53 | 1.52 |
| skew | 185.26 | 2.88 | 2.85 | 2.84 |

On these notes alone, the ratio of vega to spot is 0.74 (0.63 to 1.00) with the checks and 0.73 (0.62 to 0.99) without: that last interval leaves out 1. It does not count as a result. The
sample was chosen after the runs, by what the first one could use, and the rule is on all the notes over. The 50 other notes of the third run, with the checks, point the other way: 1.26 (0.84 to 1.44) for
vega, 1.17 (0.72 to 1.35) for term, 2.04 (1.15 to 2.34) for skew.

**The explain of the ladder's daily P&L** (shown, not judged): the unexplained over the actual P&L, the median of 17 years, and the years within the two thresholds of MAR32.

| Hedge | with the checks | without |
|---|---|---|
| none | 2 %, 16 of 17 | 6 %, 17 of 17 |
| spot | 10 %, 17 of 17 | 17 %, 17 of 17 |
| vega | 21 %, 16 of 17 | 24 %, 17 of 17 |
| term | 21 %, 16 of 17 | 24 %, 17 of 17 |
| skew | 23 %, 16 of 17 | 29 %, 17 of 17 |

Section 12 left about 43 % on vega-hedged vanillas. The year missed with the checks is 2017, which keeps 29 days: nothing is to be read of it.

**To keep in mind**
- **The explain with the checks is that of the days the model fits**, not of every day. 483 days of 4,205 are left out for a fit over 100 bp off, 181 of them in 2017, when vols were lowest, and the others mostly from 2014 to 2016.
  On 183 other days, 525 notes are left out for a fit that jumps, mostly in 2019 and 2023, and the ladder's P&L is then that of its other notes. Without the checks, the vega hedge reads 185 % in 2016, 149 % in 2017, 70 % in 2024 and
  67 % in 2019, and these years are still green: the two thresholds look at ranks and at distributions, not at the size of the gap.
- **The final cash counts every day.** But on 2,377 of the 29,024 days of a note (8 %) the hedge ran on the ratios of an earlier day, its own being refused. That is an average: the refused days are
  bunched, in 2017 first of all, so some notes probably ran on old ratios for weeks; how old was not recorded. None ran without a hedge.
- The fit's error is 19 bp at the median day, 6,761 at the worst. It was 13 before the fix, which gives up some of the far strikes; the two are not weighted alike (section 14).
- 66 sessions are skipped for want of quotes in common with their neighbours.
- 104 of the 180 notes were issued on quotes shorter than their two years: their last part is priced on extrapolated vols.
- The notes overlap: 173 of them, but some 8 stretches of two years that do not. The intervals are wide for that reason.
- The checks, the fix and the correction of the checks came after results were read. The hedges, the measure, the interval and the rule of the verdict did not change since section 13.

## 16. The report after every session

`scripts/desk_report.py` replays the ladder of section 13 up to the last stored close and writes the report the `/desk` page shows
(`api/app/desk.py`, `GET /api/desk/report`). Rules, marks and checks are those of the replay, imported from it.

| Choice | Why |
|---|---|
| The ladder starts in January 2024 | ThetaData's first whole year: one source marks it throughout. It is full from January 2026 |
| Two hedges: the forward alone, the forward with one option | section 15 tells no hedge with options apart from the forward alone. The one with an option is shown first, because it leaves the larger share unexplained |
| Notes of $1,000,000, in whole dollars | readable, and no quote can be worked out of them. The lines are rounded first, then added: a day adds up exactly |
| The last 250 sessions | the sample of MAR32, whose two figures are beside the unexplained share |
| A session without a P&L stays empty, with its reason | the checks of section 14 leave out days and notes, often the harder ones: the page counts them next to the share |
| Costs beside the P&L | the explain holds the position still: no trade is in it |

**"Every evening" is the morning after.** ThetaData's quotes of a session reach the database at 06:30 New York the next day, and the
report follows. Yahoo's quotes of the evening are another series; mixing the two would make a P&L out of the change of source.

**Two things changed in the replay**, neither of which moves a result of section 15 except on its very last day:

- The last close now passes the check of a fit that jumps. It had been left out of it, so a day could be shown one evening and
  taken out the next.
- With a calendar, an observation to come is set at its session's close, where the replay used the calendar date: otherwise
  the terms of a note would change when the session comes, and its past P&L with them. The stored calendar goes a year ahead and a
  note two: past it, a weekday is taken for a session, and a holiday among them still moves the terms once.
- Of two ways through the closes that keep as many, the one that ends later is taken.

**What is kept between runs.** Explaining a day for a full ladder takes 20 s of one core (25 notes, made-up closes, measured here), so each day is kept under a
fingerprint of what it was computed from. A reloaded close is computed again. Every run also computes the last day kept again, and the last
one with an observation: if the library no longer gives the same figures, all the days are done again.

**Not seen yet**: the report on real closes. The tests run on made-up ones (`api/tests/test_desk_report.py`), with notes of six months on
three pillars.
