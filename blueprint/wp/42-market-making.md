# WP 42: The market making page

| | |
|---|---|
| **Status** | *In progress*: lot 1 (#1051) delivers the page and its routes. Lot 2, the live book and a γ slider, is #1052 |
| **Depends on** | The model and its session, `quant-microstructure` (ADR-014, ADR-017); the service that runs it every minute, `data-ingest` (`docs/paper-maker.md`); WP 28 (place in the navigation), WP 35 (look) |

## 1. What it is for

A market maker on paper quotes both sides of a real order book. The page says whether it earns or
loses, and on what: the spread it captures, the price moves on what it holds, the fees. The expected
answer is a loss, and the page exists to show why.

## 2. Who computes what

| Step | Where |
|---|---|
| Order book recorded, order by order | `data-ingest`, the capture |
| Parameters measured on each day | `quant-microstructure`, scheduled by `data-ingest` (`microstructure.daily_calibration`) |
| Quotes, simulated fills, account | `quant-microstructure`, run by the service `paper-maker` of `data-ingest` (`microstructure.paper_maker_*`) |
| Routes and page | here |

No quote and no fill is computed here. `api/app/market_making.py` adds stored figures up, gives the
error of the mean markouts and applies the fee schedule.

## 3. Choices

- **Before and after fees, on two charts.** The quotes ignore the fees; the page deducts them. They
  are about four times the loss before them on the first day of an account, and about its size once the
  volume is there: on one axis, they would hide the lines of the spread and of the inventory.
- **Fees by the exchange's schedule, step by step** (maintainer's choice, 2026-12-31). The service charges a
  flat 0.30 %; its account trades some $0.5 million a day and would not stay at that rate. The amount
  traded is its fees over its rate; the fee of a day is what the schedule costs between the volume of the
  29 days before and that volume plus the day's. A new series is a new account, at 0.30 %. The schedule is
  a constant of the code (`FEE_SCHEDULE`), with the date it was read: **to be checked when the exchange
  changes it**. Applied here and not in the service because no quote depends on it: nothing has to be
  replayed.
- **No market price leaves the API.** No mid, no quote, no price of a fill: a fill is given by its
  distance to the mid. The page publishes results. The account is given in whole dollars and
  hundredths of a coin, and the markouts of a single fill in whole dollars: to the cent, fees over size
  gave the price of a fill and the P&L over the position every move of the mid. What can still be worked
  out is the rough size of a large move (a dollar on 0.05 BTC held is a move of $20). Tests hold the
  answers to it. The live book of #1052 is a separate decision.
- **The state is said, never left to be guessed**: running, late (three minutes without a row, as the
  service's own health check), not quoting and why, not started. Late wins over the others: old rows
  say nothing of now. The service writes the minutes of an interruption too, with the account frozen: the
  API leaves them out, and they are a gap in the line.
- **The interval of a markout is clustered by hour** (Cameron & Miller 2015): the fills of an hour
  share one market, and a fill counts for its size, as in the study. Student's quantile, as a day has 24
  hours at most. A test checks the coverage on 5, 10 and 48 hours with a common shock. With fewer than
  five hours, the mean is given alone.
- **The assumptions are on the page**, not behind a disclosure: simulated fills, nobody reacts,
  latency, fees, one market, a flat start each day.
- **The law and the measures share one chart**, log-log: the exponential the quotes assume falls
  below the measured rates from about $10, and that is where it shows. They are those the quotes of the
  day shown used, measured on the day before it.
- **One series at a time.** Other settings are another `config_id`; the page shows the one being
  written, and its days start again.
- The page is in the *Market* space. An administrator can hide it (`site_pages.py`).

## 4. Cost

A visitor reads one status every 30 s, and a day once a minute while the tab is visible. The routes
keep an answer 15 s; a range is bounded (90 days of results, 14 days of fills), and every read goes
through the primary key.
