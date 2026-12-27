# WP 20 — Crédit : courbes, CDS, modèle structurel, page `/credit`

| | |
|---|---|
| **Status** | Done. Issuer curves from traded CDS added on 2026-12-27 (last section): a library function, on no page and in no xVA yet. |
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

**Not connected to the site.** The xVA page keeps its rating proxies: using these
curves would change its figures, which is a decision of its own.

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
