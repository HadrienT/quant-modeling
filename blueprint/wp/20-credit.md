# WP 20 — Crédit : courbes, CDS, modèle structurel, page `/credit`

| | |
|---|---|
| **Status** | Done. Issuer curves from traded CDS added on 2026-12-27 (last section): a library function; the xVA can take these curves since 2026-12-28, turned off (`QM_XVA_CDS`), and they are on no page. |
| **Dépend de** | chantier 0 de la [roadmap](../../etc/roadmap.md) (bootstrap de courbe), [08](08-market-data.md) (page market, onglet rates) |
| **Débloque** | chantier 4c–4d (exposition, CVA) : la courbe de survie de la contrepartie |
| **Branches** | `feat/credit-curves` (ici), `feat/credit-and-sec-fundamentals` (`~/data-ingest`) |

## Ce qui est fait

**Données (`~/data-ingest`).**
- `fred-macro` : OAS ICE BofA par notation (AAA → CCC), OAS investment grade
  par maturité (1-3Y → 15Y+), rendements Moody's Aaa / Baa.
- `sec-fundamentals` → `fundamentals.sec_facts` : ~60 concepts XBRL de chaque
  10-K / 10-Q du S&P 500 (EDGAR, `companyfacts`), stockés bruts, une ligne par
  fait **et** par dépôt (point-in-time). `sec-filings` → `fundamentals.sec_filings` :
  l'index des dépôts avec l'URL du document, le nom et le SIC. Une société à
  plusieurs classes (GOOG / GOOGL) est une seule clé CIK, `tickers` les liste.
  `SEC_USER_AGENT` obligatoire (403 sinon).

**C++.**
- `market/credit_curve.hpp` : hazard rate constant par morceaux, survie.
- `instruments/credit/cds.hpp`, `models/credit/intensity.hpp`,
  `engines/analytic/cds.hpp` : CDS (jambe de prime avec couru au défaut, jambe
  de protection), intégrales exactes entre les nœuds (ISDA Standard Model,
  O'Kane 2008 ch. 6). Moteur branché sur le visiteur (`CdsAnalyticEngine`).
- `market/credit_bootstrap.hpp` : bootstrap depuis des spreads par ; une courbe
  qui décroît trop vite est une erreur explicite, jamais un plancher.
- `models/credit/merton_structural.hpp` : Merton 1974, calibration (V, σ_V)
  par Newton sur (E, σ_E).
- Tests de propriété (`testCredit.cpp`, `testMertonStructural.cpp`) : triangle
  de crédit exact à taux nul, erreur d'ordre 1 en Δ sinon (rapport 13 entre
  trimestriel et hebdomadaire), jambe de protection = quadrature, repricing au
  pair, E + B = V, s = −ln(1 − PD·LGD)/T, aller-retour de calibration.

**API** (`api/app/credit.py`, `fundamentals.py`, `routers/credit.py`, sous
`/api/credit/*`) et **page** `/credit` (onglets *Credit curves* et *Companies*),
méthodologie servie avec les données.

## Ce qui manque, et pourquoi

- **Cotations CDS single-name** : aucune source gratuite (Markit, ICE,
  Bloomberg). Traded CDS are public, though: see the last section. La page montre des spreads obligataires, avec la base CDS–obligation
  et la prime de liquidité dites dans la méthodologie. Le moteur accepte de
  vraies cotations CDS dès qu'une source existe.
- **Placement des buckets de maturité** : milieux de bucket, 15Y+ à 20 ans —
  la maturité moyenne ICE par bucket n'est pas gratuite. Convention affichée.
- **Dette hors concepts us-gaap standard** (Ford, extensions XBRL propres) : pas
  de point de défaut, la page le dit.
- **Suite** : chantier 4a (swaps, swaptions, multi-courbe), puis l'exposition
  (4c) qui consommera `CreditCurve` pour la CVA ; sensibilités aux spreads par
  AAD (les jambes sont différentiables, pas encore templatées sur `aad::Number`).

## Issuer curves from traded CDS (2026-12-27)

`api/app/issuer_credit.py` turns the single-name CDS trades DTCC publishes
(`credit.dtcc_cds_trades`, data-ingest#140 and #144) into one hazard curve per
issuer, the `(times, hazards)` that `qm.xva_netting_set` takes for a counterparty. Its
docstring gives the rules. The bindings `qm.bootstrap_standard_cds_curve`,
`value_standard_cds`, `standard_cds_quoted_spread` and
`standard_cds_points_upfront` expose the dated contracts the library already had.

**Not on the site.** The xVA page keeps its rating proxies: using these
curves would change its figures, which is a decision of its own. The version that
uses them exists, turned off: "In the xVA" below.

DTCC publishes an amount without its sign, so a trade says "69 bp or 131 bp". It
is used only when its own published spread, the absence of a second reading, the
issuer's neighbouring trades, or a spread given by the caller settles it.
Otherwise it is left out and counted. Baskets are the other trap: they are
reported name by name, each leg at the basket's price, and mostly not flagged as
packages. The same price on five issuers or more in a day is taken for one.

Measured on the public files, without the database
(`benchmarks/issuer_cds_public_files.py`). The rules on the side of the coupon were
set on November and December only; the one on baskets was added after a review
that had looked at both periods.

| Senior corporate USD CDS | 2 Nov to 25 Dec 2026 | 1 Sep to 30 Oct 2026 |
|---|---|---|
| Trades with a spread and an amount that agree | 1,126 of 1,174 | 1,848 of 1,871 |
| Median gap between the published spread and the one the amount gives | 0.06 bp | 0.06 bp |
| Same trades, spread hidden: right side / left out / wrong side | 812 / 314 / 0 | 1,610 / 223 / 15 |
| Trades without a spread, against those published within five days: more than 10 % / 25 % away | 139 / 6 of 2,630 | 258 / 10 of 4,271 |
| Issuers with a curve on some of the last ten weekdays | 135 of 372 | 136 of 388 |

Every curve gives its input contracts back to less than 1e-9 bp. That checks the
bootstrap, not the inputs: a quote is the median of a few trades. The gap to the
published spreads also holds the market's moves over the five days.

The six large US banks have a curve on 5 to 10 of the ten days in December, on
all ten in October.

What to know before using them:

- **Thin.** Most curves rest on one or two maturities. With one, the hazard rate
  is flat; past the last one it is held flat too.
- **European banks have no curve on their own.** They publish no spread, and
  nothing settles the side of the coupon. With an assumed `reference` of 60 bp, five
  or six of the seven had one on some of the ten days. On the US banks, where it
  can be checked, that reference was right on every trade it settled (299, with
  42 left out). Where the reference should come from is not decided.
- **"Senior" mixes** preferred and non-preferred debt for a European bank.
- **Corporate issuers, in USD and EUR.** Sovereigns are refused: emerging ones are
  converted at a 25 % recovery, not 40 %, and the files do not say which. The calendars
  of other currencies are not written.
- Distressed names are poorly served: a spread above 5,000 bp is refused.

### In the xVA, turned off (#928, 2026-12-28)

**Decided by the maintainer on 2026-12-28, on the table below: the page keeps the
ratings.** Three of the thirteen banks had a curve on each of the ten days.

With `QM_XVA_CDS=1` on the server, a request may name the counterparty or the bank
(`counterparty_issuer`, `own_issuer`, and `issuer` of a portfolio's counterparty)
among the thirteen banks of `api/app/xva/issuers.py`. Off, the default, a request
that names one is refused and no figure changes. The front end does not offer it.

- The simulation takes the curve; the sensitivities take its par spreads at 6
  months, 1, 3, 5 and 10 years. The rating still sets the regulatory parameters.
- An issuer without a curve that reaches four years keeps its rating's spread, and
  the response says why (`not_cds`). **All seven European banks are there**
  (Barclays, BNP Paribas, Crédit Agricole, Deutsche Bank, HSBC, Société Générale,
  UBS), for want of a `reference`. The rating's spread, the only candidate in the
  store, does not serve: at 80 bp it is too near the 100 bp coupon to choose a side,
  and gave no curve in USD on any of ten days.
- The audit event holds both curves when an issuer is named, and a replay runs on them.
- To settle before turning it on: the response gives the curve and the median spread at
  each maturity, and DTCC's terms do not clearly allow publishing its prices.
- The sensitivities build the curve again from five tenors: their CVA was 0.2 to 0.3 %
  from the full run's on usual curves, 2 % on the steeper one of the tests.

**After the last quote the spread is held flat**, not the last hazard rate. Measured on
the ten weekdays up to 24 December 2026, on the CVA of a ten-year swap against the
one of an A rating: held at the last hazard rate, Goldman Sachs went from +14 % to
-13 % in a day with a five-year spread that moved by a basis point, because the trades
at 1 and 4.5 years left the window; held at the mean, from -8 % to -13 %. The level is then
too low for a long netting set. Eleven curves, of a few issuers, that also had a quote
past six and a half years: the flat spread was below it by 16 to 29 % (medians by
number of quotes).

**Against the ratings** (`benchmarks/xva_issuer_curves.py`, the page's default terms, an A
for every bank, public files, not the production database):

| CVA of the page's ten-year swap, 24 Dec 2026 | Change from the A rating | Same, over the ten weekdays to that day | Days without a usable curve |
|---|---|---|---|
| JPMorgan Chase | -38 % | -40 to -37 % | 0 |
| Goldman Sachs | -12 % | -13 to -8 % | 0 |
| Citigroup | -6 % | -10 to -6 % | 0 |
| Bank of America | on its rating | -11 % | 3 |
| Morgan Stanley | on its rating | -10 to -5 % | 1 |
| Wells Fargo | on its rating | -17 to -15 % | 4 |
| The seven European banks | on their rating | none | 10 |

The DVA moves by the same shares when the bank is the named one. Two banks of one rating
then differ by their method first: a US bank that loses its curve for a day sees its
CVA jump by the amount above, and a European bank stays dearer than a US one because
a bond spread holds a liquidity premium. Not tried: the table as stored in production,
and a rating other than A.
