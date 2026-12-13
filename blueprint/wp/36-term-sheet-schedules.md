# WP 36 — One term sheet per product: schedules by dates or by interval, started now, later or already

| | |
|---|---|
| **Status** | *Done* (2026-12-12): design written; Q1, Q2 and Q3 answered by the maintainer the same day (D3, D4, D7, §7). Lots 1 to 6 delivered (schedules by dates or by interval; start later, already started, settled; the Analytic and PDE coverage tables and the greyed selector; the portfolio on term sheets only; the API cleaned of its hand-written payoff routes; the C++ `script_builders` and their Monte-Carlo routes removed, the C++ tests pricing the rendered templates; §4). Set aside in lot 6, by the maintainer's choice: the Monte Carlo of products with no template (the puts of the Asian, lookback, basket, rainbow and quanto, the other single barriers and rebates, the geometric Asian, short-rate caps, caplets and bond options), with its tests. The types those routes alone used (instruments, inputs, their Python classes) are deleted too (#586). Tracking issue: #574. |
| **Depends on** | WP 16 (the scripting language, `schedule()`, `ScriptedProduct`'s historical fixings), issue 313 (closed: every product of the site is a script of the library), WP 33 (the PDE's product table, `pde_library.py`), WP 31 / WP 32 (the market read on the valuation date) |
| **Unlocks** | any product of the library priced or marked at any point of its life, with the same terms on the Pricing page and in the portfolio; #573 (seasoned variance, volatility and dispersion swaps) |

## 1. Why

The maintainer's requirement (2026-12-12):

- a derivative is priced **either on explicit dates or on a regular interval**;
- it is priced **whether it starts now, starts later, or has already started** and is being repriced;
- **one clean path, no divergence**: the same product has one definition of its payoff and its dates, whatever page or method prices it;
- **the method stays the user's choice** (Analytic, PDE or Monte Carlo): no automatic detection that picks it, and no silent fallback to another method.

The discussion that led here started from #540: the Monte Carlo of the variance swap turned a past observation date into a simulated one-hour return, and the portfolio marks such a swap mid-life on its booking terms, without the variance already realised (#573).

## 2. What exists today

Issue 313 already removed most of the divergence from the site. The Pricing page has no hand-written form left: its 57 products are the scripts of the library (`api/app/product_library/*.qms`), priced through `/price/scripted-product`, with the method chosen by the user. What remains is listed below.

| Path | Where | Dates | Starts now | Starts later | Already started |
|---|---|---|---|---|---|
| **Pricing page** | `/price/scripted-product`: a library template + terms; `engine` = `mc`, `analytic` (by slug: European and digital calls and puts, the forward), `pde` (by slug: the 11 products of `pde_library.py`) | the template's own dates, moved so that the first falls on the valuation date (`_start_today`) and stretched to the requested `maturity` in years | yes | only as a separate product (`forward-start-call`); a template cannot be started at a future date | no: the valuation date is today (or the last market date), and the first date is forced onto it |
| **Scripting page** | `/price/scripted`: any script text | calendar dates written in the script, `schedule()` with calendars | yes | yes | yes in the engine (`ScriptedProduct` replays events on or before the valuation date against `historical_fixings`), but the page supplies no fixings |
| **Portfolio, script positions** | `ScriptSpec`, `portfolio_scripts.py` | the template rendered once on the trade date, dates kept for life | yes | — | yes: past events replayed on the stored closes; multi-underlying and quanto scripts are refused at booking (no correlated history) |
| **Portfolio, legacy positions** | `DerivativeSpec`, `portfolio_valuation._mark_derivative` | the hand-written request in years: `maturity` replaced by the time left, `observation_dates` **not re-based** | yes | no | **no**: European products are right (nothing to replay); path-dependent ones without a script conversion (autocall, mountain, variance, volatility and dispersion swaps) are wrong once started |
| **Hand-written API routes** | 29 `*Request` schemas, `/price/option/vanilla` … `/price/volatility/dispersion-swap`; still called by the legacy portfolio positions, `valuation.py` (recording and replay), `kernel_warmup.py` | years from today | yes | no | no (refused since #504 / #540 where the dates fall outside (0, T]) |

**Payoffs written more than once.** The same product is written:
- in the library templates (`.qms`), which the site prices;
- in C++ `script_builders.cpp` (European, American, barrier, Asian, lookback, rainbow, basket, mountain, autocall, realised-variance swaps, dispersion, bond option, caplets), which the hand-written Monte-Carlo routes build in memory from years;
- in Python `scripted_payoffs.py` (Asian, lookback, barrier), which converts legacy portfolio positions;
- as hand-written closed forms and engines in C++, which are independent oracles and stay.

The first three can drift apart, and nothing checks that they agree.

## 3. Decisions

**D1. The product is the library template.** A product is a template of `product_library/` with its terms and its schedule (§D2): a *term sheet*. The Pricing page, the portfolio and the API price that term sheet and nothing else. The hand-written C++ pricers stay in the library as oracles for the tests (WP 34), not as a second definition of the product.

**D2. A schedule is given by explicit dates or by a regular interval.** Each template names the dates its payoff uses by role: the start (strike fixing), the observation dates, the exercise or call dates, the payment. A term sheet gives each schedule either:
- as **explicit dates**; or
- as a **regular interval**: start, end (or a tenor), frequency, calendar, business-day convention, stub side. The scripting language's `schedule()` already generates it, so no new date arithmetic is written.

The tenor in years that the Pricing form offers today ("1 year") becomes a shorthand for a regular interval starting on the chosen start date: an input convenience, not a separate path. `product_templates.render` remains the one place where a term sheet becomes a dated script.

**D3. Start now, later or already: one mechanism, no special case.** The term sheet carries a start date, and the valuation date places it:
- **start = valuation date**: the start fixing is the day's spot, as today;
- **start after the valuation date**: a forward start. Levels in % of the initial level are fixed at the start date by the script itself; nothing is moved;
- **start before the valuation date**: a seasoned product. Every event on or before the valuation date is replayed by `ScriptedProduct` on the **historical fixings read from the `data-ingest` database** (the closes the portfolio already reads). A missing close is an explicit error naming the date and the ticker, with no substitute (CLAUDE.md, market data). **A product already expired is answered with its settlement** (the maintainer, 2026-12-12, Q3). Every date is past, so nothing is priced: the response lists each flow the fixings determined, at its payment date and not compounded (the portfolio's convention for paid flows), labelled "settled", with no greeks and no method. It is never presented as a price. The method selector is then disabled with that reason.

`_start_today`, which moves the first date onto the valuation date, disappears: the start date is the term sheet's.

**D4. The method is the user's choice.** The Pricing page keeps the Analytic / PDE / Monte Carlo selector. A method that cannot price the (product, model, start case) triple is shown greyed out with its reason ("Analytic: no closed form for an autocall", "PDE: seasoned Asians not covered"). If a request asks for a method outside its coverage, the API answers with an explicit error. **It never prices with another method in its place.** When a product opens, the page **preselects the PDE when the PDE's table covers it, Monte Carlo otherwise** (the maintainer, 2026-12-12, Q1). The Analytic method is never preselected; the user picks it. So the European call, today opened on its closed form (`DEFAULT_PRODUCT_KEY`), opens on the PDE.

**D5. Analytic and PDE are tables of templates, declaring their coverage.** Monte Carlo prices any script. A closed form or the 1D PDE prices a template it recognises, which is what `pde_library.py` and the `analytic` branch of `/price/scripted-product` already do by slug. Each entry of these tables declares:
- the models it covers;
- the start cases it covers (now, later, already);
- for "already", a **state from fixings** function: what the past has fixed, as constants of the remaining problem. For example: a vanilla needs nothing; a barrier is already knocked or not; an Asian has an accumulated average; a variance swap has a realised sum of ln² and a last fixing (#573);
- for "later", the forward-start form where one exists (Rubinstein 1991 for the vanilla); otherwise the case is not covered.

The selector's greyed-out states (D4) are read from these declarations, not written in the front end.

**D6. Every table entry is checked against the Monte Carlo of the same script.** For each (template, method) entry and each start case it declares, a test prices the same term sheet by that method and by Monte Carlo, within the Monte Carlo's error. Because both read one term sheet, a disagreement can only come from the method, never from two versions of the terms.

**D7. One payoff writer.** The `.qms` templates are the only definition of a payoff on the API side. `scripted_payoffs.py` is deleted once the portfolio's legacy positions are migrated (lot 4). **The API is cleaned** (the maintainer, 2026-12-12, Q2): the 29 hand-written routes and their `*Request` schemas leave it, with the C++ `script_builders` adapters they call. The hand-written C++ engines stay, as oracles for the tests. Valuation replay (`valuation.py`, `replay.py`) then replays an event recorded through a retired route by converting its request into the equivalent term sheet, with the same mapping as lot 4's migration. A request with no equivalent is answered "not replayable: route retired on <date>", with the recorded result shown, and is never priced by another path.

## 4. Lots

Each lot is one PR; the maintainer reviews it before the next starts.

**Lot 1 — Schedules by dates or by interval.** Each template declares its date roles in its header. `ScriptedProductRequest` gains `start` (a date) and, per date role, `dates` or `interval` (start, end or tenor, frequency, calendar, convention). `maturity` in years stays as the interval's shorthand. `render` builds the dated script from them. Tests: for every template, the regular form of its default schedule renders exactly the template's dates; explicit dates are kept as given; an inconsistent schedule (dates out of order, end before start) gives a 422.

*Delivered (2026-12-12), with three departures from the text above:*
- *The date roles are read from the script, not declared in a header.* `api/app/term_schedule.py` reads them from the template's own lines: its `schedule()` calls are the observation schedules, its other dated events the event dates. A header would be a second description of what the script already says, and could drift from it. The catalog (`scripted.gen.json`) carries what was read, so the form offers only what the product has.
- *The request fields are flat:* `end` (or `maturity`, not both), `observation_frequency` (a tenor such as `1M`, replacing every `schedule()`'s tenor) or `observation_dates` (replacing the product's one observation schedule), and `event_dates` (one for one with the written dates, strictly increasing). Calendar and convention stay the template's. Observation dates are a set: they are sorted and deduplicated, not refused.
- *A schedule() is kept on its grid.* The C++ generates a schedule's dates backward from its last date, then adds the first. A new length (stretched in proportion) or a new frequency left the first date off that grid, so the product observed twice a few days apart: on `main`, a three-year worst-of autocall was observed on two consecutive days, a two-year Napoleon too. `term_schedule.snap` moves such a first date onto the nearest grid date when the first period is shorter than 80 % of a tenor; a tested scan over every equity template, 19 lengths and four frequencies finds no stub left.
- *`start` comes with lot 2.* When a schedule is given, the product starts on the valuation date and every date given is absolute; a date on or before the valuation date gives an error. `_start_today` then moves only the first date, through a context variable that lot 2 removes with it.

**Lot 2 — Start later and already started, by Monte Carlo.** The scripted route takes the start from the term sheet (`_start_today` removed). Past events read their fixings from the database through one function, which the portfolio's `ScriptSpec` marks then also use. The Pricing form gets a start date and a schedule mode. Tests:
- a forward-start European priced through `european-call` started later equals the `forward-start-call` template;
- a seasoned product on recorded closes equals the same script priced with the fixings passed by hand;
- a missing close gives an explicit error;
- an expired product returns its settled flows (a European: `max(S_T - K, 0)` on the stored close; an autocall called early: its coupons and its redemption at their dates), with no price and no greeks;
- a product priced on its start date is unchanged against today's price (the page's numbers do not move for the default case).

*Delivered (2026-12-12):*
- `ScriptedProductRequest.start` places the term sheet (`pricing_service.place_term_sheet`). Not dated (no start, no schedule), the product starts on the valuation date as before, its dates moving with it, so the page's default numbers do not move (tested: a start on the valuation date prices to the same bits). Dated, the dates stay where the term sheet puts them; the events before the valuation date are fixed on the ticker's stored closes, the valuation date on the day's spot.
- One fixing rule, `api/app/fixings.py`, for the Pricing page and the portfolio's marks: the last close on or before each date (a date with none before it is a `MissingFixing` naming the ticker and the date; a close taken from an earlier day is reported as stale).
- `ScriptRequest.historical_fixings` lets any script be priced seasoned with fixings typed by hand; the test that a seasoned term sheet equals its script with hand-given fixings uses it.
- Every date past: `PricingResponse.settlement` lists each flow at its date (`ScriptedProduct::historical_flows`, new in the C++, exposed by `validate_script`), not compounded; `npv` is their sum and no greek is given. A last date on the valuation date waits for that day's close. The front shows a settlement panel in place of the price ("not a price · no method"); greying the method tabs is lot 3's.
- Analytic and PDE refuse a start other than the valuation date with an explicit error naming Monte Carlo (lot 3 adds their coverage); a rates product refuses `start`; a multi-underlying product or a quanto refuses a past start (no correlated history, §6).
- `_start_today` and the lot 1 context variable are gone (`_fix_past`). Found on the way: the market horizon (`_market_horizon`, `precision.horizon_years`) ignored a term sheet's start and end; it now runs from the market date to the last date.

**Lot 3 — Coverage of the Analytic and PDE tables.** Coverage declarations (D5), the API errors (D4), the greyed-out selector, the state-from-fixings functions:
- vanilla: now, later (Rubinstein), already;
- digital: now, already;
- the PDE's barriers and one-touch: knocked or not;
- variance swap: the realised part, for the Analytic engine.

The cross-tests of D6 run for every entry and every start case it declares.

*Delivered* (lot 3):
- `api/app/method_coverage.py` holds both tables, each entry with its start cases and the cases it covers on typed inputs only; `refusal()` gives the reason the API raises and the catalog's `methods` carries (method → case → market / typed), with `defaultMethod` (the PDE when it covers the product started today, else Monte Carlo). The front shows the three methods always, a greyed one struck through with its reason under the tabs; the old front lists `ANALYTIC_SCRIPTED` / `PDE_SCRIPTED` are gone, so the page opens the European call on the PDE.
- Analytic: already started, the strike k of the start's close; later, Rubinstein's forward start under a flat vol, typed only (a market would need the forward smile); the variance swap's closed form with its realised part, typed only (on a market its fair variance is the smile's log-contract). A variance swap already started needs a ticker's closes, and a typed request has none: that case stays with Monte Carlo.
- PDE: already started, strike and barriers on the start's close; a knock-out crossed on a past close is worth 0, a knock-in or a one-touch touched loses its barrier; an American's past dates are rights not used.
- D6: `api/tests/test_method_coverage.py` prices each entry in each declared case by its method and by the Monte Carlo of the same script (60 cases), the started ones on a synthetic smile and close history.
- Found on the way: the PDE priced every date a day late (it moved the script a day on to keep its first date in the future); its T and monitoring times now run from the valuation date, which moves the double no-touch reference from 15.114 to 15.331 (exact simulation on the script's dates). The Black-Scholes Monte Carlo of a dated product read its vol at the product's whole length instead of its remaining life; fixed in `_atm_implied_vol`.

**Lot 4 — The portfolio on term sheets only.** First, count the legacy `DerivativeSpec` positions in production portfolios. Then migrate every one to a `ScriptSpec` rendered from its template, with the booking date as start. This covers autocall, mountain, variance, volatility and dispersion swaps, basket and rainbow. The re-basing fallback of `_mark_derivative` and `scripted_payoffs.py` are then removed. This closes the portfolio side of #573. Tests: a migrated position marks on its booking date as the legacy pricer did; mid-life, its mark moves with the realised path.

*Delivered* (lot 4):
- Counted on 2026-12-12: production held 2 portfolios, 3 hand-written positions (vanilla calls and puts on AAPL, SPY and ALL), all migrated by the new read (checked on a copy against the database: each became the library's European, one already expired and said so).
- `portfolio_scripts.to_term_sheet` rewrites a hand-written position as the library product of the same payoff, started on its first trade and ending on its expiry, its levels in fractions of that day's stored close: vanilla, American, digital and forward, the arithmetic Asian call, the fixed and floating lookback calls, the up-and-out call and the down-and-in put without rebate (observed every close, as they were). `portfolio_ledger.migrate` (version 4) applies it on reading, also to the version-3 scripts that kept their hand-written terms (`closed_form`), and the portfolio is written back once migrated; when the store cannot be read it is left as it was, to be migrated on a later read. `book()` takes the term sheet's `end` and observation frequency.
- What the library has no term sheet for (a quanto, a geometric Asian, a barrier with a rebate, a position on no listed underlying), or whose first close is not stored, stays as it was and is **not marked**, its note saying why (`not_converted`): the catalog-pricer fallback at the realised vol, the quanto and American desk pricers, `with_contract_starts` and `scripted_payoffs.py` are gone. The demos book the library's Europeans. The xVA reads a library European as the equity option its first close struck (`struck_option`).
- The library's puts and put digitals are now marked by their closed form, like the calls (`FIXED_STRIKE`); the mark store's method is bumped (5).
- #573, portfolio side: a single-underlying variance, volatility or corridor variance swap held in a portfolio is marked by its script with its realised part replayed from the closes; the dispersion swap, on several underlyings, still cannot be held (no correlated history, §6).
- #573, library side: the analytic engines take a seasoned swap's realised part as inputs (`realised_sum_sq`, `last_fixing`, `annualisation` on `VarianceSwap`, `VolatilitySwap` and their inputs), the volatility swap's as an offset inside the root of the transform; the API's variance swap closed form takes its price from that engine. The Monte Carlo needs nothing: the templates replay their past on the fixings. `testSeasonedVarianceSwap` checks a mid-life swap against its conditional expectation and against its template priced with hand-given fixings.
- Lot 5 note: a script position's closed-form views (`portfolio_scripts._fixed_strike_view`) still call the hand-written vanilla, digital and forward pricers through `valuation.PRODUCTS`; lot 5 keeps those three functions or points the views at `pricing_service`'s closed forms.

**Lot 5 — Cleaning the API** (D7). The hand-written routes, their schemas, their `valuation.PRODUCTS` entries and the C++ `script_builders` adapters are removed; `web/openapi.json` and `schema.gen.ts` are regenerated. Replay converts old events to term sheets (D7). `kernel_warmup.py` then warms only what the site prices. Tests: every event type recorded in the replay fixtures either replays to its recorded value through a term sheet or is reported as not replayable; no test or caller still reaches a removed route.

*Delivered* (lot 5):
- The 22 hand-written payoff routes (`/price/option/vanilla` … `/price/option/rainbow`, the bonds, the structured notes, the volatility, FX and commodity products) and their 14 `/convergence` siblings are gone, with their `*Request` schemas and enums, their `valuation.PRODUCTS` entries and their `pricing_service` pricers. `valuation.PRODUCTS` holds the script, the term sheet (`scripted_product`) and the two rates routes the Rates page prices on its own quotes (swap, swaption), which have no hand-written payoff. `greeks_fallback.py` (the bumped greeks of those routes) and `timings.greeks_ms` went with them.
- The version-1 portfolio routes (`/positions`, the batch `/{id}/price` over the hand-written pricers) are gone; their positions are still read, as the source of the ledger's migration.
- Replay (`replay.py`): an event of a retired route is replayed as the library term sheet of the same payoff on the same typed market and by the same method (`replayed_as`): a European vanilla by its closed form, its PDE or its Monte Carlo; an American by the PDE or the Monte Carlo; a cash-or-nothing digital and a forward by their closed form. Anything else (a tree, an asset-or-nothing digital, every path-dependent and multi-asset route) is answered "not replayable: route retired on 2026-12-12" with its recorded price, never priced by another method.
- The portfolio's fixed-strike views read `pricing_service._black_scholes`, the term sheet's own closed form, and the tests check them against Black-Scholes written in the test.
- `kernel_warmup.py` warms the page's requests and the library's scripts only: the hand-written catalogue's GPU seeds are gone.
- Front: the home page's textbook call is the library's European call (Monte Carlo with adjoint greeks; the theta column is gone, the Monte Carlo has none), the `/dated-asian` preview page is removed, and the FX and commodity reference sheets carry no route. `web/openapi.json` and `schema.gen.ts` are regenerated.
- Kept until lot 6: the C++ `script_builders` and the registry adapters they serve, which eight C++ literature and parity tests used as oracles (#584).

**Lot 6 — One payoff writer in C++ too** (D7, #584; option 1 of the maintainer, 2026-12-12). The C++ tests price the templates the site prices, rendered by the site's own renderer; then `script_builders`, the Monte-Carlo routes it fed and their bindings are deleted. The maintainer chose to delete, not to rewrite, the Monte Carlo of products that have no template, with its tests: the site never priced them; their analytic, tree and PDE engines stay, with their tests.

- `scripts/gen_library_cases.py` renders the term sheets of `tests/library_cases/cases.json` with `product_templates.render` (started on the valuation date, `lead_days = 0`) into `tests/library_cases/rendered.json`; `api/tests/test_library_cases.py` fails until it is current. JSON, not YAML: the API's environment has no YAML parser and the C++ tests read JSON with yaml-cpp.
- `tests/support/library_product.hpp` reads a rendered case and prices it as the site does: its first event, on the valuation date, is a historical fixing on the model's spot(s) (`pricing_service._fix_past`), so the bumped runs move the paths and not the strike. Either by the generic engine (`simulate_script`) or on the script route.
- `ScriptRoute` gains `historical_fixings` and `calendar_days` (its dates are calendar days, ACT/365F, theta's bump one day): the route's days were hours (ACT/8760), the builders' grid, which a term sheet's dates are not.
- Converted onto templates: the multi-asset tests (worst-of and best-of against Stulz, the quanto against its closed form), Heston (the European under QE and Euler), the Asian against Večeř's discrete oracle on the template's own fixings, local vol (flat surface, a skew against the hand-written Euler, parity, vega, the bias estimate, the barrier), the American by Longstaff-Schwartz (between the European and the tree, and Table 1 of Longstaff & Schwartz), the lookbacks (against the discrete oracle on 52 equal weekly dates), the variance and volatility swaps (BS and Broadie-Jain's Heston), the up-and-out call and down-and-in put (against the PDE on the same closes, price and delta), the basket, the PDE local-vol barrier.
- Two measurements made on the way: a daily-monitored up-and-out call under a skewed local vol is 0.014 (0.3 %) low by log-Euler at one step a day (first order: 5.0246 at one step, 5.0364 at four, the PDE 5.0391), so the test reads the route's bias estimate; and a template started today keeps its fixing when the spot is bumped, so the lookback's delta is checked against a bump with the fixing held, not Euler's identity (which moves the running maximum too).
- Deleted: `script_builders.{hpp,cpp}`, the adapters `equity_vanilla_lv`, `equity_asian_lookback_script`, `equity_multi_asset_script`, `equity_realised_variance_script`, `rates_short_rate_script` and the headers of the routes they served; the Monte-Carlo branches of the quanto, American, Asian and barrier adapters; 19 Monte-Carlo registrations (`src/pricers/registry.cpp`); the 17 Python bindings `price_*_mc` but the vanilla's; `GET /api/local-vol/price`, a hand-written European route left out of lot 5, with `LocalVolResponse`. The literature corpus prices Hull's nine barriers by the closed form (to 1e-10, the expected values being that closed form) and loses its two lookback and two LSM cases, whose engines went (the tests above hold their contracts). `benchmarks/perf_matrix.py` keeps the vanilla's hand-written route and the scripts.
- Model tests that are not products keep their own short scripts (a European on the route's hours for the short-rate Euler bias, the parity scripts of the scripting language).

## 5. Acceptance

- Any template of the library is priced on the Pricing page with explicit dates or a regular interval, started now, later or already. The same term sheet booked in the portfolio marks to the same number on the same date.
- The method selector offers Analytic, PDE and Monte Carlo. Each method is enabled or greyed out with a reason from its table's declaration. No request is priced by a method other than the one asked for.
- Every (template, method, start case) entry has its cross-test against the Monte Carlo of the same script.
- No payoff is written in two places on the API side. The hand-written C++ engines remain, as oracles only.

## 6. Out of scope

- Seasoned multi-underlying scripts and quantos in the portfolio: no correlated history is stored (existing limitation of `portfolio_scripts.py`). They stay refused at booking, and the Pricing page refuses them for a past start with the same reason.
- A past **valuation** date on the Pricing page, meaning the market as it was on that day. Pricing a started product uses today's market and the past fixings. The backtest's point-in-time reads (WP 24) could provide it later.
- Compiling arbitrary scripts to the PDE (WP 33, D1). The PDE stays a table of recognised templates here.

## 7. Open questions for the maintainer

- **Q1. Preselected method.** *Answered (2026-12-12)*: the PDE when it covers the product, Monte Carlo otherwise (D4).
- **Q2. The hand-written API routes.** *Answered (2026-12-12)*: clean the API; replay goes through term sheets (D7, lot 5).
- **Q3. Expired products.** *Answered (2026-12-12)*: show the settlement, each flow at its payment date, not compounded (D3, lot 2).
