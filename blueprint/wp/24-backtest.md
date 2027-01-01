# WP 24 — Backtest : la moitié de quant-modeling

| | |
|---|---|
| **Status** | Done (lot B8, issue #166): the wheel, the point-in-time reads, the router, the `backtest.run` event and its replay, the strategy tab, the hedging tab with its tasks, the trials journal, the S&P 500 universe at date, the stress tests and VaR of the trade ledger (#292), the risk-model tab, the strategy report of quant-backtest B14 (`POST /api/backtest/report`, the Full report tab and its HTML export, issue #624; shown only when the installed wheel has `strategy_report()`: the pin at quant-backtest ebba5aa (2026-12-17) has it), the trial ledger and its research families (§ #623; the page's family selector, issue #736; a trial is an explicit run only, issue #764), the validation's deflated Sharpe ratio counted from the family's ledger (§ #737), the option backtests recorded in it (§ #1045), the covered calls on a stock and the option scripts run from the Script section (§ #1079), the strategy assistant and the script runs of quant-backtest B11 (the Script section, issue #622, § #622 below), with French's factors, the filings' fundamentals and the sectors at the time handed to scripts (§ #734; futures curves and short selling still refused), and the promotion of a family's report to quant-trading (`POST /api/backtest/families/{id}/trials/{trial}/promotion`, the package `quant-trading.promotion.v1`, issue #625; its criteria are ADR-012 of `blueprint/decisions.md`, status Accepted (2026-12-18); the Promote panel of the Full report, on a run recorded in a family). Set aside: risk parity and the validation grid on the S&P 500 universe (minutes on some 500 names); a vol-surface shift for products under stochastic-local or local volatility in the stress tests (listed as not revalued). |
| **Dépend de** | le dépôt `~/quant-backtest` ([GitHub](https://github.com/HadrienT/quant-backtest)) et ses lots B2 à B7 ; la piste d'audit et le replay ([WP 18](18-observability.md)) ; le portefeuille et sa VaR ([WP 09](09-portfolio-risk.md)) ; le dépôt `~/data-ingest` (lot B1) |
| **Débloque** | une page `/backtest` dont chaque chiffre est défendable |
| **Branches** | `feat/backtest-b8-…`, une par tranche |

Le backtest ne vit pas dans ce dépôt. Le moteur est une lib C++ à part,
`~/quant-backtest`, livrée comme un wheel pybind11 `quantbacktest` : décision
du mainteneur du 11 octobre 2026, pour la performance et pour ne pas charger
le dépôt de pricing. Ce lot ne décrit que ce qui reste ici, comme le
[WP 18](18-observability.md) ne décrit que la moitié « producteur » de
`quant-platform`.

Tout le reste est là-bas, et y est canonique :

| Sujet | Où |
|---|---|
| Ce qu'un desk appelle backtest, formules et références ; les quinze constats sur l'ancienne page ; l'architecture ; les lots B0 à B8 ; les tests de propriété ; l'état des données | `~/quant-backtest/docs/companion.md` |
| Qui possède quoi entre les deux dépôts, forme de l'interface, épinglage des versions | `~/quant-backtest/docs/contract.md` |
| Décisions et alternatives écartées (dépôt séparé, C++, wheel plutôt que service, repartir de zéro) | `~/quant-backtest/blueprint/decisions.md` |

## 1. État

- **L'onglet stratégie est en ligne** (12 octobre 2026). La page `/backtest`
  est revenue dans le menu, l'accueil et le sitemap. L'ancien routeur
  (`POST /api/backtest/run`) et l'ancienne page ont été supprimés, sans rien
  en reprendre.
- **Fait** : lectures point-in-time (`db.py`, `backtest/market.py`), routeur
  (`GET /api/backtest/universe`, `POST /api/backtest/strategy`,
  `POST /api/backtest/validation`), événement `backtest.run` et son replay
  (`backtest/record.py`, `POST /api/admin/replay/{id}`), page avec cinq
  volets : performance, coûts, significativité, surapprentissage, données et
  conventions.
- **The hedging tab is done** (2026-11-17), and with it the "Task" slice: an
  option bought and delta-hedged in a simulated world (Black-Scholes, Heston
  typed, or Heston calibrated on a ticker's stored chain by
  `stochastic_vol.py`), up to five hedges on the same paths, the
  minimum-variance delta fitted on another seed. A Heston world prices the
  option on every path at every date (about 60 s for 20 000 paths and the
  true model's delta on four threads of the development server), so the run
  is a task: `POST /api/backtest/hedging` returns its id, `GET
  /api/backtest/tasks/{id}` its progress then its result, `DELETE` cancels
  it (`api/app/tasks.py`: one worker, the server has two CPUs; at most four
  tasks queued or running; a finished task readable for an hour). The run is
  a `backtest.run` event of kind `hedging`, replayed like the others. The
  strategy runs stay synchronous: two seconds.
- **The hedging tab answers a decision** (2027-01-01): the option is sold or bought, and the page opens on
  the price to quote, the fair price plus or minus a margin (break-even, a chosen probability of loss,
  expected shortfall). One method, the `focus`, is run again at 10, 25, 50, 100 and 200 rebalancings on the
  same paths (`frequency_study`): its risk falls as 1/√N (Derman and Kamal 1999), its costs rise as √N
  (Leland 1985), and the page names the fewest rebalancings whose margin cannot be told from the lowest.
  `vega_hedge` adds a second option, sized at each date to bring the vega to zero. The worlds of Merton and
  Bates add jumps, with the parameter names of the pricing page (`jump_intensity`, `jump_mean`,
  `jump_vol`). All of it is computed by the engine (quant-backtest ADR-032).
- **The hedging tab takes seconds** (2027-01-01): one engine call for the hedges and one for the
  frequencies (`hedging_backtests`, quant-backtest ADR-033), on shared paths and prices. The default form
  goes from 9 s to 1.5 s on four cores, and the cap of paths from 10,000 to 20,000 (Heston, Bates) and
  50,000 (Merton). A run recorded before replays to about 1e-6 of the P&L of a path, not to the bit.
- **The trials journal is done** (2026-11-17). The deflated Sharpe ratio
  counts, beside the request's grid, every other configuration recorded on
  the same universe and period: the strategy and validation `backtest.run`
  events of the audit trail, read with the `audit_reader` role
  (`audit/store.py`, `backtest_requests`; the same tickers in any order, the
  same start and end). Their configurations are run again by the wheel on the
  request's days, cost and timing (at most 96, the most recent), and only the
  deflated ratio sees them: the walk-forward, the purged cross-validation and
  the overfitting probability judge the request's grid. A configuration the
  engine refuses on these data is not a trial, and the text says so. The set
  counted is fingerprinted (`journal`): a replay after more trials reports
  drifted inputs, not a different figure. Without the audit database (the
  development server, CI) only the request counts, and the page says why.
- **The S&P 500 universe at date is done** (2026-11-17). `universe: "sp500"`
  takes every member of the window that has prices and hands the engine the
  membership table (`prices.sp500_membership`, latest snapshot): a name is
  held only from the day it joins to the day it leaves, with no look-ahead in
  the composition. Survivorship remains (a delisted company has no prices:
  271 of the 499 members of January 2010 have one), and the page says so.
  A company that has prices and stops trading inside the window is delisted
  (#799, 2026-12-21): `market._delistings` reads `prices.sp500_delistings`,
  dates the exit the day after the last quote and takes its kind from the
  Form 25 reason, and the engine closes a position still held at the last
  close, minus 30 % for a delisting for performance (quant-backtest B17,
  ADR-021).
  Risk parity (107 s on 532 names over fourteen years) and the validation
  grid are refused there; equal weights, minimum variance and maximum Sharpe
  take 13 to 22 s end to end on the development server. The holdings chart
  shows the twelve largest names and the others summed.
- **The ledger's stress tests and VaR are done** (#292, 2026-11-17), in the
  Risk tab of the Portfolio page: `portfolio_risk.py`, `POST
  /api/portfolio-valuation/stress` and `/var` (a task: its first run
  revalues every derivative on each day of the year, 81 s for the
  options-overlay demo on the development server, then the stored marks
  serve). The legacy routes on the position model stay, deprecated, API only.
- **The risk-model tab is done** (2026-11-17): any portfolio (the demos,
  the visitor's own), each of the last 250 business days the VaR announced
  the evening before (`portfolio_risk.var_history`: the holdings of the day
  before, the window before it, the historical simulation of the Risk tab)
  against the day's hypothetical P&L, then `var_backtest` (Kupiec,
  Christoffersen, the Basel traffic light). A task, a `backtest.run` event
  of kind `risk_model`, replayed like the others. Tested: the VaR announced
  for a day is `value_at_risk` of the day before, to the cent.
- **Lectures « as-of »** : `macro.fred_series` et `factors.french_daily` ne
  sont versionnées que depuis leur chargement (septembre et octobre 2026). Le
  backtest lit le **premier millésime stocké** de chaque date : ce que la base
  a de plus proche de la valeur connue ce jour-là, et qu'une révision
  ultérieure ne déplace pas sous un replay.
- **Ce qui reste du calcul ici**, et rien d'autre (`backtest/engine.py`) :
  changements d'unité (points de base, pourcents), rendements
  `value[t] / value[t-1] - 1`, rendement moins taux sans risque, indices de
  ligne en dates. Côté page : l'indice de référence rebasé sur le capital
  initial pour être tracé à côté des livres.
- **Tranche « Wheel » faite.** Le moteur est épinglé par son commit dans
  `api/quantbacktest.pin`, seul endroit où l'épinglage vit : un commit plutôt
  qu'une version, parce qu'en `0.x` une signature peut changer sans que la
  version bouge. `scripts/install_quantbacktest.sh` le lit, et à travers lui
  `web/Dockerfile.prod`, `api/Dockerfile`, `scripts/run_api.sh` et le job CI
  `pytest` ; le commit est passé au build (`-DQB_GIT_SHA`), si bien que
  `build_info()["git_sha"]` le rend dans l'image aussi.
  `api/tests/test_quantbacktest_pin.py` échoue si le wheel installé n'est pas
  ce commit.

## § #623 — The trial ledger

**Status:** Done (issue #623, quant-backtest ADR-014, on the API side; the
page's family selector and default family in issue #736, below).

- **Where.** This repository's state lives on its data volume
  (`QM_DATA_DIR`, JSON files through `storage.py`), which cannot refuse an
  overwrite. The ledger is a SQLite file beside it,
  `<QM_DATA_DIR>/backtest/trial_ledger.sqlite3` (`QM_TRIAL_LEDGER` to move
  it), migrated on open by `PRAGMA user_version` (`backtest/ledger.py`). It
  never touches the data-ingest Postgres.
- **Append-only, twice.** The module has no update and no delete; in the
  storage, triggers refuse every `UPDATE`, `DELETE` and overwriting
  `INSERT OR REPLACE` on every table, and a trial of a closed family. Each
  trial row carries the SHA-256 of the row before it and of itself, so an
  edit made around the triggers (file rewritten, table rebuilt) is found by
  `TrialLedger.verify()`; series are content-addressed by the engine's
  `fingerprint()` and checked too, a missing one included. An edit that
  computes the chain again is found by the statements sent outside
  (§ #856, below).
- **Families.** `POST /api/backtest/families` (name, question), list, get,
  `GET …/{id}/trials`, `POST …/{id}/close`: closing is a row of
  `family_closures`, never a deletion, and a closed family keeps counting its
  trials. A family belongs to an account through a random owner key kept in
  the account's store; the ledger never holds a username. Deleting the
  account deletes the key: the rows stay (ADR-014) and name nobody (GDPR
  art. 17); the account export carries the families and their rows (art. 15),
  and the privacy page says so.
- **One row per run**, failed runs included: `POST /api/backtest/strategy`,
  `/script` (§ #737), `/options` (§ #1045), `/report` and `/validation` take `?family=<id>` (sign-in required, checked
  before the run: 401, 404, 409 when closed). A row holds the kind, the status,
  the strategy fingerprint, the script it was computed from, the request and
  its hash, the requested window, the series digest (or the error), the
  owner key and the time. A validation grid adds one row per configuration.
- **The strategy fingerprint.** The routes take a configuration, not a
  script; `family.script()` writes the B11 script of that configuration and
  the wheel's `validate_strategy()` fingerprints it. A script whose portfolio
  is a built-in method runs as `run_allocation`, bit for bit (B11 §7): the
  test checks it on the four methods, both universes
  (`universe sp500_members` with the membership mask).
- **The trial's name (issue #765).** A script on `universe all` does not say
  which tickers it ran on, so two baskets under one configuration have the
  same strategy fingerprint. That fingerprint stays the wheel's, since
  quant-trading recomputes it when a strategy is registered; a trial is named
  by it *and* the request's tickers, sorted
  (`backtest/identity.trial_fingerprint`, returned with the tickers for each
  row). It is computed from two columns the row's hash already covers: no
  migration, rows recorded before have it too, and `verify()` is unchanged.
  The table of trials never relied on the fingerprint: two runs are one
  column only when their returns are equal to the bit, so N did not change.
- **The report's table.** `strategy_report(..., trials=, chosen_trial=)`
  receives every completed trial of the family whose series covers every
  period of the run, cut to those periods; a trial on a window that does not
  cover them, a failed run and a column equal to the bit to another (the same
  request run twice, or through `/strategy` then `/report`) stay out and are
  counted in the response (`family`: `recorded`, `failed`, `not_aligned`,
  `duplicates`, `columns`, and a sentence). The distinct series of the runs
  on another window (`other_trials`) go to `strategy_report(other_trials=)`:
  they raise N in the validation section (expected maximum Sharpe ratio,
  deflated Sharpe ratios, minimum backtest length), not V (issue #739). With
  one column, the engine omits
  the validation figures and the page says the run is the only trial. The
  table's fingerprint enters the data fingerprint; the replay of a report
  reads the ledger up to the report's own row, so later trials do not move it.
- **What N counts (issue #767, maintainer decisions of 2026-12-18).**
  *Failed runs* are not in N: no Sharpe ratio was observed, so nothing could
  be selected; the report and the validation show how many there were. *The
  same strategy on another window* is one more trial, choosing the window
  being a selection. That holds also when the two runs are equal to the bit
  on the report's periods (one start date, a later end): one column, so V
  does not count one Sharpe ratio twice, and one more in `other_trials`, so N
  does not depend on which of the two windows the report is on. *The
  effective number of trials* (ONC) stays on the columns and the note under
  the counts says so: it clusters the correlation matrix of the trials'
  returns (López de Prado and Lewis 2019, §8.1), which needs common dates.
  *The Harvey-Liu haircut* takes the same N as the deflated Sharpe ratio in
  the engine: `report.py` already hands it `other_trials`, so it follows the
  pin of the wheel that uses them.
- **A trial is an explicit run (issue #764).** The ledger is evidence of a
  search, so it grows with decisions, not with page activity.
  `POST …/strategy` and `…/report` take `?record=false` beside `?family=`
  (default true: an API client's run is a trial, as before): the ledger is
  read and not written, failures included, and a closed family can be read
  against. The response names the row an earlier identical run left (same
  strategy, request and returns to the bit; `trial_ids`, `added: false`) or
  none. A report in that mode is that trial's, on **every row recorded up to
  now**, not up to its own: N is the search as it stands. `family.up_to` is
  the last row read; the event carries it (`ledger_up_to`, with
  `chosen_trial_id`) and the replay reads the same rows. Without such a
  trial the report is made outside the family: a correction that did not
  count the run would look corrected. The promotion takes the same pair (the
  trial and `?up_to=`), and refuses when a row came after.
  On the page: *Run backtest*, the Overfitting tab's button and a confirmed
  script record; a load, a family switch, a tab and the Full report do not.
- **The strategy in a report (issue #768).** `identity.script` holds the
  configuration's script, its fingerprint and the engine's read-back
  (`identity.strategy_document`), so a frozen report and the package that
  carries it name the strategy as quant-trading does. The audit event of a
  promotion is in § #856.
- **Audit.** `backtest.run` carries `family_id` and `trial_ids`, the rows the
  run added (optional fields of the producer's payload, version 1). A failed run has a ledger row
  and no `backtest.run`; every row has a `backtest.trial` (§ #856), which the
  platform compares with these events (HadrienT/quant-platform#24).

- **The page's family (issue #736).** A signed-in account always runs in a
  family: `POST /api/backtest/families/default` returns the account's
  default family, opening it on the first call and again after the user
  closed it, the same one otherwise. It is a POST because it may open a
  family; the listing never opens one (a GET stays safe, and listing still
  creates no owner key). Which family is the default is a pointer kept
  beside the owner key in the account's store (`backtest/ledger_owners/`),
  not a ledger column: the pointer moves when a closed default is replaced,
  and the ledger takes no update (ADR-014); deleting the account deletes it
  with the key. A per-process lock makes the check-then-open atomic. Every
  family the API returns says whether it is the default (`default`). The
  `/backtest` page's "Research family" panel (signed-in only, strategy,
  script and options sections) picks an open family, opens a new one, closes the
  current one with a reason, and lists a family's rows; the runs wait for
  the family before they start, so that the page can say whether what it
  shows is a trial of it (§ above, issue #764). The Full report's validation section shows the `family`
  counts. A visitor's runs stay outside any family.

## § #856 — The ledger's rows and the promotions, stated to the audit trail

**Status:** Done (issue #856), on this side of quant-platform's ADR-023 and
ADR-024. Its contract (§7 and §2) is canonical for both payloads.

- **`backtest.trial`** (`backtest/statements.py`): the hash of each row, sent
  after the ledger's commit from inside `TrialLedger.record()`, so that no
  caller can forget it; and the last row again (`reason: head`) at each start of
  the API and every 12 hours, with what `verify()` answers. The contract asks
  for 24: one missed pass does not break it. A row's hash covers all the rows
  before it, so a ledger rewritten with its chain contradicts what was stated.
- **It names nobody.** `username`, `request_id` and `trace_id` are null
  (`emit(anonymous=True)`), a failed row states no family, and the owner key,
  the script, the request and the error stay in the ledger.
- **`verify()`** names the first row that does not hold, a deleted series
  included (deleting a damaged one used to make it pass). It reads rows and
  series one at a time and runs in a thread.
- **The ledger is its own outbox.** `trial_ledger.stated.json`, beside it,
  holds the last row up to which every statement is acknowledged by Kafka or in
  the spool. Each start states the rows after it (`reason: resent`), so a crash
  delays a statement and does not lose it. Deleting that file is harmless: the
  next start states the last row only, which commits to the others. The
  ledger's schema did not change.
- **What can still be lost**: a spool file written just before a power cut, or
  damaged. `python -m api.app.backtest.resend` states given rows again
  (`deploy/RUNBOOK.md` §9.3).
- **`backtest.promotion`** (`backtest/promotion.py`): one event for each
  request on a family of the account that holds the trial: `granted`,
  `refused`, or `not_judged` (`run_failed`, `not_promotable`). None before that
  point, so the trail never holds a family beside an account that does not own
  it. A grant states `report_sha256`, the field quant-trading copies.
- **Neither can fail a request**: they are handed to the transport after the
  work is done, outside the ledger's transaction, and a failure is logged. They
  take a little of its time: a run states its rows in its own thread, one run
  after the other (1.3 ms for one row, 12 ms for a grid of 48). The first run
  after a crash also states what the crash left, if the start has not yet:
  1.3 s was measured for 5,000 rows going to the spool.
- **Development never reaches the platform's Kafka**: `QM_AUDIT_SINK=kafka`
  needs `QM_AUDIT_KAFKA_ALLOWED=1`, which only `docker-compose.prod.yml` sets.

## § #737 — The validation's deflated Sharpe ratio counts the family

**Status:** Done (issue #737). The audit-trail journal stays for a
validation run outside a family: since issue #736 a signed-in page always
runs in one, but a visitor's run still has no family.

- **What is counted.** Bailey and López de Prado (2014, eq. 2; kbase
  `bailey-lopezdeprado-2014-deflated-sharpe-ratio`) deflate the best Sharpe
  ratio by SR₀ = √V[{SR_n}] ((1 − γ) Z⁻¹[1 − 1/N] + γ Z⁻¹[1 − 1/(Ne)]): N the
  number of trials, V the variance of their Sharpe ratios, both on the
  selected strategy's sample. The engine's `deflated_sharpe(table)` takes
  them from the table, one column per trial (ADR-014: it computes no count).
  In a family (`POST /api/backtest/validation?family=`), the table is
  `family.validation_trials()`: the grid's columns, just recorded, and every
  earlier completed trial of the family whose series covers the grid's dates,
  cut to them, as the report's table (§ #623). The journal is not read, so
  the audit database reader is not needed, nothing is run again, and nothing
  is bounded at 96 configurations.
- **What is counted apart.** A failed run is a row of the family (ADR-014)
  without returns: no Sharpe ratio was seen, so none was selected and none
  spreads V; it has no column, is not in N and is counted in `deflated_sharpe.ledger`
  (`failed`). So are runs on a window that does not cover the grid's dates
  (`not_aligned`: their Sharpe ratios are on another sample) and runs equal
  to the bit to another column (`duplicates`: the same test twice; a grid run
  again leaves N unchanged). Since issue #739 a run on another window, which
  was still a trial of the selection, adds to N but not to V: its distinct
  series (`other_trials`) go to the engine's
  `deflated_sharpe(table, other_trials=)`, and V stays that of the columns,
  one sample, so that it does not mix the sampling noise of windows of other
  lengths (maintainer decision on the issue). The engine's `effective_trials` (B15, in the
  report) goes further, by clustering correlated trials.
- **The response.** `deflated_sharpe.source` is `family` or `journal`;
  `grid_trials`, `family_trials`, `journal_trials` and `other_trials` add up
  to `trials`, N; `variance_trials` is the number of columns V is estimated
  on;
  `journal` says in a sentence what was counted and from where, in both
  cases. The table's fingerprint enters the data fingerprints (`trials`, in
  place of `journal`). A best column that is an earlier trial has `best`
  null and is named by its script's title and its ledger row.
- **Replay.** The `backtest.run` event carries the grid's `trial_ids`;
  the replay reads the ledger up to the last of them (append-only, so the
  same rows), records nothing, and reproduces the figures after later trials
  and after the family is closed. An event recorded before issue #739 has the
  N of the columns alone: its replay differs, and `explanation` in the replay's
  answer says that N went from x to y and why (issue #767).
- **Script runs.** `POST /api/backtest/script?family=` (issue #622's route)
  records one trial, named by the engine's fingerprint of the script
  (`validate_strategy`); a configuration's script has the same fingerprint,
  and the same returns to the bit (B11 §7), so the validation counts the two
  runs once. A script that does not parse names no strategy and is not
  recorded; a valid script that fails afterwards is a failed trial.
- **Tests.** `api/tests/test_backtest_validation_family.py`: the ledger's
  counts against a table rebuilt from the ledger and handed to the engine
  (equal to the bit), SR₀ against eq. 2 (4.4e-16 relative measured, bound
  1e-14), failed and misaligned runs, a grid run twice, a closed family, the
  replay, a script run.

## § #1045 — Option backtests are trials of the family

**Status:** Done (issue #1045, maintainer decision of 2026-12-31). What
remains is in issue #1047.

- **What is recorded.** `POST /api/backtest/options?family=` records one trial,
  as `/script` does, with the same answers (401, 404, 409) before anything is
  queued. The run is a task, so its row is written when the task ends: its daily
  returns, or its error. Trying many option strategies then raises N in the
  report of any run of the family and in its Overfitting tab, by the rules
  above: a column when the run covers the periods, one more in `other_trials`
  when it does not.
- **What is a trial.** A run that fails, and a run cancelled half-way (ADR-014:
  abandoned variants count), are failed rows. A script that does not parse, and
  a task cancelled while it was queued, ran nothing and leave none. Neither does
  a run lost to a restart of the API: nobody saw its result. A family closed
  while the task waits or runs refuses the trial, and the run with it.
- **Its name.** The engine's fingerprint of the script, and the root it traded:
  a script says `underlying SPX` for SPX and for SPXW, so the row's `tickers` is
  the root (`identity.universe_tickers`), and the two are two experiments.
- **Its returns** (`family.option_returns`). One per close after the first, from
  the equity; the first is measured from the initial equity, because a position
  opened on the first close has already paid its costs there. Compounded, they
  are the run's. A short book can lose more than it has: from the first close at
  or below zero the return is -100 %, then zero. Such a trial spreads V, the
  variance of the trials' Sharpe ratios, and lowers the others' deflated ones.
- **Audit and replay.** `backtest.run` carries `family_id` and `trial_ids`, and
  the ledger states the row (`backtest.trial`, kind `options`): no change of the
  contract. The replay runs outside the family and records nothing. An option
  trial cannot be promoted.
- **Page.** The Options section shows the Research family panel and says which
  trial a run is. The page, not the section, follows the task
  (`useOptionsRun`), so opening another section loses neither the result nor
  the new counts; leaving the page does, and the trial is recorded all the same.
  It shows no Sharpe ratio of the option run, corrected or not.
- **A limit.** The deflated Sharpe ratio is computed on total returns. An option
  book holds its collateral in cash, whose interest has almost no variance, so a
  small book's Sharpe ratio is mostly the interest rate. On a window it shares
  with a grid or a report, such a trial can be named the best and distort the
  deflated Sharpe ratio of the others (issue #1047). A separate family keeps
  option strategies and allocations apart until that is decided.
- **Tests.** `api/tests/test_backtest_options_family.py`,
  `web/src/features/backtest/options/family.integration.test.tsx`.

## § #1079 — Options from the Script section, covered calls on a stock

**Status:** In progress (issue #1079). Delivered: what follows. Waiting: the option history of MSFT
(HadrienT/data-ingest#171), which the page offers by itself once it is stored.

A covered call on MSFT could not be run: the Script section took every script for one over a universe of
assets, and answered a script over options that `the universe "None"` was not read.

- **One grammar, two runs.** A script with an `underlying` line has no universe. The Script section sends it
  to the same task as the Options section (`POST /api/backtest/options`), a trial of the family like it.
- **What can run is read, not listed in code**: `GET /api/backtest/options/history` gives each root
  and the first and last day whose forwards are stored (`options.chain_history_iv_loads`). A ticker that
  data-ingest starts to collect is offered without a change here. Both the prompt and the check of a draft
  read the same list.
- **The period**: the page takes the days of the period asked that are stored and shows them before the run
  (one history whatever the source, next section). At most two years for SPX, SPXW, SPY, QQQ and IWM, whose
  chains are dense, and five for a stock.
- **Covered calls** hold the underlying, so its dividends are read: those of the stock, or, for the index, what
  takes the S&P 500 to its total return. On a stock or an ETF the options are American and settled by
  delivery (quant-backtest ADR-034), and only covered calls run.
- **A split since the start refuses the run**: stored closes are restated for it and the strikes are not.
- **Monthly options dated on a Saturday** (until February 2015) end on their last session, as they traded.
- **The assistant** asks all it misses in one message (up to four questions), and each can be handed back
  ("You choose"). The half-spread of a fill is a value the user must give, like a paper's parameter. What
  the page said of a draft or of a run goes back to it in the conversation, so that it can explain or sum up
  a failure.

## § One option history, whatever the source

**Status:** Done. The page asked which vendor's chains to run on, ThetaData or OptionsDX: a question about our
storage, whose only visible effect was to close half of the dates. The sources are now one history.

- **Each day has one source**, the preferred one that stores it (`options.joined`): ThetaData from June 2023,
  the GitHub mirror before it on the ETFs, OptionsDX before it on the index. The choice reads the days stored,
  never the quotes, so nothing is picked because it suits a run. It is not a fallback either: a day its source
  lacks stays a day without data.
- **A run may cross a change.** A contract is the same one in every source (expiry, strike, type), and its
  settlement is read from the index's or the stock's value, so the change moves the mark of one day and leaves
  nothing once the contract expires. An option closed or sold after the change trades at a quote that existed.
- **The sources quote at different times**: OptionsDX at 16:00 New York, ThetaData at 17:15. The first
  interval after the change is then one hour and a quarter longer than a day.
- **The effect is measured, not assumed**: on the day of the change both sources store the chain, and
  `data.sources[].mark_change` is what the contract held is worth on the new one less the old one, same day.
- **Measured on the live site (2027-01-01)**: the page's put-write on SPX, 1,000,000 USD, 2023-06-01 to
  2023-12-29, once on each source. The same seven contracts, and a final equity of 1,035,537 USD on both, less
  than 1 USD apart: the premiums and the half-spreads differ and happen to cancel. Day by day the value of the
  option held differs by 110 USD in the median (1 bp of the equity) and by 2,060 USD at most (21 bp, on
  2023-10-19). One strategy and seven months: an order of magnitude, not a bound.
- **Checked on the real chains** (2027-01-01, June 2022 to May 2024): SPX and SPY are equal to the older source
  alone up to the change, bit for bit, and the equity moves that day by the `mark_change` announced. Afterwards
  the run is that of ThetaData alone started on the same roll day: no contract differs, 0.1 bp at most.
- **Parity of American quotes at their own spot**: the SPY run listed 118 unusable days, mostly quotes held
  against the 16:00 close. `terms.parity_forward` gives the engine the spot they imply (quant-backtest ADR-034).
- **The API still takes a `source`**, to compare two of them and to replay the runs recorded with one.

## § Dependence on the first day of an option run

**Status:** Done: `POST /api/backtest/options/starts` (`api/app/backtest/option_starts.py`) and the panel under the
equity of an option run, on demand. Its duration on the real chains was not measured before the merge.

- **Why**: a strategy that renews an option at its expiry trades on the days its first day leads to. A covered call on
  SPY, June 2022 to May 2024, started on each of 25 consecutive closes: growth over the same closes from 20.2 % to
  29.4 %, median 27.6 % (2027-01-01, real chains). One run does not tell two settings apart by less than that.
- **The starts are the closes of one cycle**, the median number of closes between two openings of the run asked, 25 at
  most spread over it: past a cycle, a start falls back on a calendar already run. Every growth is measured from the
  last start to the end, so the market's move before it is in none.
- **Each start is exactly the run asked from that day** (tested to the bit); the chain is read once. A period of fewer
  than four cycles is refused.
- **Not a confidence interval**: the runs overlap and share one market. The page says so.
- **Not trials of the research family**: nothing is chosen among the starts. The `backtest.run` event is emitted
  (kind `option_starts`) and replays.

## 2. Ce que ce dépôt doit faire (lot B8)

Règle de partage : **tout calcul là-bas, toute entrée-sortie ici**.

| Tranche | Contenu |
|---|---|
| Wheel | `quantbacktest` épinglé à une version exacte, dans `web/Dockerfile.prod`, `scripts/run_api.sh` et le job CI `pytest` |
| Lecture | Requêtes point-in-time sur la base de `data-ingest` : prix bruts, dividendes et divisions, univers à date, taux court à date, facteurs. Une donnée absente est une erreur explicite. La clé de cache contient les dates (constat 1) |
| Routeur | `api/app/routers/backtest.py` réécrit : il valide la requête, lit, appelle le wheel, rend le résultat. Aucun calcul |
| Tâche | Un run long est une tâche avec progression et annulation, ce que le [WP 11 §2](11-backtest.md) demandait déjà |
| Audit | Événement `backtest.run` par `api/app/audit/` (`emit()`) : requête entière, empreinte des données lues, version du wheel et SHA du pricing qu'il embarque ; `POST /api/admin/replay/{id}` le rejoue (constat 15). Le journal des essais du Sharpe déflaté se compte dans ces événements |
| VaR | Série de P&L hypothétique quotidien et de VaR annoncée du [WP 09](09-portfolio-risk.md), passée aux tests de Kupiec et Christoffersen du wheel |
| Page | `/backtest` refaite et remise en ligne : onglets stratégie / couverture / modèle de risque, brut et net, intervalle sur chaque tuile, points de comparaison, rapport de qualité des données, marche en avant visible sur la courbe. En anglais, une source savante par notion, fichiers sous 230 lignes |

Les tranches se livrent une par une : un onglet dès que le lot du moteur qui le
nourrit est fait.

## 3. Critères d'acceptation

- Deux requêtes successives avec des dates de début différentes ne partagent
  pas leurs prix.
- Un run rejoué par `replay` redonne les mêmes chiffres.
- Aucun chiffre affiché sans convention ni incertitude.
- Les critères du [WP 11](11-backtest.md) restent tenus.
- Aucun calcul de backtest dans `api/app/` ni dans `include/` et `src/` : la
  lib de pricing ne sait pas ce qu'est un backtest.

## 4. Ce que la lib de pricing doit à l'autre dépôt

`quant-backtest` consomme `quantModeling` comme sous-projet CMake, à un commit
épinglé, pour son seul module de couverture. Les tests, bindings et benchmarks
sont déjà derrière des options éteintes par défaut ; le lot B0 de l'autre dépôt
vérifie que cela suffit. Si la lib ne se configure pas hors de la racine, ou
n'expose pas de cible utilisable, la correction se fait ici, par une issue
référencée des deux côtés.

## § #622 — The strategy assistant and the script runs

**Status: done** (issue #622). Factors and fundamentals are handed to scripts
since § #734; groups, futures curves and short selling remain refused (#734).

A researcher describes a strategy in a sentence, in the **Script** section of
`/backtest`; the assistant writes it in quant-backtest's strategy language
(B11, `~/quant-backtest/blueprint/wp/B11-strategy-language.md`), the engine
checks it and reads it back, and the user runs it once they agree with the
read-back. The model is outside the deterministic boundary (B11 §2): it writes
text, never weights, and never runs anything.

| Piece | Where |
|---|---|
| Loop: draft, check, repair (three drafts at most), or ask | `api/app/assistant/strategy/agent.py` |
| Prompt: the grammar and the catalogue read from `strategy_grammar()`, the rules, eleven examples | `api/app/assistant/strategy/prompt.py` |
| Route `POST /api/assistant/strategy/chat` (SSE), sharing the scripting assistant's model, configuration, status, slots and visitors' daily allowance | `api/app/routers/assistant.py` |
| Run `POST /api/backtest/script`: the strategy route's response plus the script, its fingerprint, canonical form, read-back and warm-up; a `backtest.run` event of kind `script`, replayed like the others | `api/app/backtest/script.py` |
| Page: chat, question options, script with the engine's read-back, a confirmation box before **Run**, then the Performance, Costs, Significance and Data tabs | `web/src/features/backtest/assistant/` |

**The checks, all deterministic.** A script the model writes is shown only
after (1) `validate_strategy` with this page's account (no short selling, no
borrowing), every error located by line and column and fed back to the model;
(2) `script.page_support`: a universe this page reads (`sp500_members`, the
S&P 500 membership at each date, or `all`, the Strategy section's tickers) and
no table it does not read (groups, futures curves, named universes: § #734); (3) **provenance**, ADR-013 made checkable: the `universe` line and
every call of an operator with a parameter that has no default and a `paper`
in the registry (`momentum`'s lookback and skip, `reversal`'s horizon, ...)
carry a `# user: name="..."` comment quoting the user's own words, found in what
they wrote. A value the model cannot quote is one it chose: the repair message
tells it to ask instead. Comments do not move the fingerprint (B11 §5).

**Ambiguity is a question**, a `question` event with up to four options (the
paper's choices for a named signal), answered with one tap. The read-back
shown under the script is `describe_strategy`'s, never the model's.

**The period is the page's, not the script's.** The language has no date, so the
fingerprint says nothing of the days a script ran on. The Script section has its
own Start and End fields, kept in the URL with the Strategy section's. The
assistant may fill them when the user asks for other dates, with a ```` ```period ````
block checked by `check_period` (inside the data, in order, each date quoting
the user's words) and sent as a `period` event; a market episode named without
dates is a question. Nothing runs by itself: **Run again on this period** reruns
the script on screen, and in a research family that is one more trial.

**Equivalence measured.** The Strategy section's default-shaped request
(minimum variance, 120 days, monthly, cap 50%, 5 bp) written as a script gives
the same book, comparison points and weights to the bit
(`api/tests/test_backtest_script.py`), as B11 §7 promises.

**Tests.** `api/tests/test_strategy_assistant.py` (fake model, the real
engine): every prompt example validates, is runnable here and quotes its
sentence; the catalogue in the prompt is the engine's; happy path; retry with
located errors; bounded retries; question on ambiguity; a defaulted paper value
sent back to ask; the shared visitor allowance; metadata-only audit event.
`web/src/features/backtest/assistant/strategyAssistant.integration.test.tsx`:
nothing runs before the read-back is confirmed. The Anthropic API is never
called in tests.


## § #734 — The tables a script may read

**Status: in progress** (issue #734). Delivered: factor returns,
fundamentals and sectors. Still refused, each for a reason the refusal states:
futures curves for `carry()` (settlements exist, margins do not:
data-ingest#64), and short selling and borrowing (decision of 2026-12-17: a
real borrow-fee source first, data-ingest#91). Without short legs the overlay
`neutral(sector, by=sector)` is refused by the engine ("a long leg alone cannot
be neutral"); `rank`, `demean` and the other operators `within` a group, and
`neutralize(x, by=...)`, run.

| Table | Read from | Point in time | Names in a script |
|---|---|---|---|
| Factor returns | `factors.french_daily`, every vintage, percent → decimal (`market.factor_series`) | each value from the day it became available (below) | `mkt_rf`, `smb`, `hml`, `rf` (three-factor), `umd`, `smb_ff5`, `hml_ff5`, `rmw`, `cma` (five-factor) |
| Fundamentals | `fundamentals.items`, filings made by the run's end (`market.fundamentals`) | each value from its `filed` date, as `(asset, filing date, value)` triplets; the engine reads the latest filing on or before the day | `book_equity`, `shares_outstanding` (every 10-K and 10-Q), `gross_profit`, `total_assets` (annual reports) — B12 §3 |
| Groups (sectors) | `prices.sp500_sectors` (data-ingest#89, PR data-ingest#105), the spells of the run's tickers (`market.groups`) | a table dates × assets (quant-backtest#69): the group in force at each day's close, `valid_from <= d < valid_to`; -1 where the sector is unknown or the stock outside the S&P 500 that day, nothing carried back | `sector` and `gics` (scheme `gics`, the GICS sector), `ff12` and `ff49` (scheme `sic`: Fama-French 12 sectors, 49 industries of the SIC code of each 10-K) |

Only the tables a script names are read (`script.named_tables`, from the
canonical form, so a comment cannot hide a call); each gets a fingerprint in
`data.fingerprints` (`script_factors`, `fundamentals`, `groups`), so the
`backtest.run` replay names a revised table, and a convention in the response.

**Sectors** (`conventions.groups`). `sector` is GICS because it is what the
index uses and what "within each sector" means to a reader; the SIC schemes
are reachable as `ff12` and `ff49`, names a reader of French's library
recognises, and any other group name is refused before the run with the list.
What the convention states, from data-ingest's docstring: GICS (11 sectors, 10
before 2016-09-19) is known from 2007-03-06 and read from the history of
Wikipedia's list of S&P 500 companies, so a change is dated late by days or
weeks, never early, except the three revisions of the structure (2016-09-19,
2018-09-24, 2023-03-20), dated the day the index applied them; GICS belongs to
MSCI and S&P Dow Jones Indices and stays on the server, so the page never shows
a stock's sector, only the results of the run. SIC is in force from the day of
its 10-K, coarse, and unknown before a change of registrant. The convention
gives the share of the days and stocks the run may hold whose group is known.
The table covers S&P 500 stays only: on `universe all` a ticker is in no group
on the days it is not a member.

**The factors' publication lag** (issue #783, decided on 2026-12-19). French
rebuilds his library about once a month, one to two months behind. A factor is
handed to the engine with the day each value became available
(quant-backtest#68), and a decision only reads what was available on its day:

- **from the second vintage stored on**, the day it was stored (`observed_at`);
  a revised day keeps both values, each read from its own day;
- **for the first load** (2026-10-11, with the history since 1926), the end of
  the value's month plus 43 days, an **assumption**: the longest lag of the
  three vintages stored (41, 31 and 43 days), so that no value is read early on
  what was seen. Three vintages are a thin basis: measure it again as more come
  (`market.FACTOR_PUBLICATION_LAG_DAYS`).

A run no longer stops on the last factor day: later decisions reuse the last
window, and `conventions.factors` says from when. The script is read 74 days
earlier than its warm-up, since a window ends that much before the decision. A
trading day French has no value for is still named as missing data: the engine
would otherwise leave it out of the regressions unseen. Runs recorded before
this change with a regression in the script replay differently.

Measured on live data (10 large caps, 3 held, monthly, 2012-01-03 to
2026-10-30), each value read on its own day, then from its publication:

| Script | Sharpe ratio | Annual return | Decisions moved |
|---|---|---|---|
| lowest beta to `mkt_rf`, 126 days | 0.93 → 0.82 | 15.3 % → 13.6 % | 76 of 178 |
| lowest idiosyncratic volatility, 63 days | 0.77 → 0.69 | 14.4 % → 12.5 % | 148 of 178 |

**Which figure a filing gives** (`market.filing_values`, selection only): the
row of its latest period end (a filing reports comparatives); for
`gross_profit` and `total_assets`, annual reports only and, for the flow, a
fiscal year (350 to 380 days; Novy-Marx 2013, gross profits over assets,
`novymarx-2013-other-side-value-gross`); a later filing of an older period (a
10-K/A restating an earlier year after the next 10-Q) is passed over; two
filings of one day keep the later period (Apple filed a 10-Q and a 10-K/A on
2010-01-25, which the engine refused as two values of one day before this
rule). The filings start in 2009 and cover today's S&P 500 members only
(data-ingest#60), and `gross_profit` exists for about 63% of them
(data-ingest#90; Exxon has none): both are stated in `conventions.fundamentals`.

**Measured** (live database, 10 large caps, 2012 to 2026): low beta to
`mkt_rf` 0.9 s, low idiosyncratic volatility to the three factors 0.6 s,
profitability 1.0 s; on the S&P 500 universe since 2015, reading the two
profitability tables takes 3.5 s of a 23 s run (12-1 momentum on the same
universe: 25 s).

**Tests** (`api/tests/test_backtest_script.py`, fake stores): a run goes
past the last factor day and says so; a factor value cannot move a decision
taken before its publication, assumed or stored, and does move a later one; a
day without a factor is named; a fundamental script holds the most profitable stock of the latest
10-K; a filing cannot move a decision before its filing date, and does after;
the selection rules of a filing; unknown factor, fundamental and group names
refused; the groups table's shape and a sector change on its day (Alphabet's
2018-09-24 case), a sector change cannot move a decision before its day and
moves a later one, an absent classification is an explicit error, and every
corpus script of the engine with a group runs or is refused by the engine
(short leg);
an optional run against data-ingest, skipped without `PGHOST`.
`api/tests/test_strategy_assistant.py`: the prompt's paragraph on what the page
runs is written from `script.NEEDS` and the `market.SCRIPT_*` tables, and two new examples (low idiosyncratic volatility to the three
factors, gross profitability) validate and run here.
