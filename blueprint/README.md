# Blueprint — réécriture du front `web/`

Spécification du chantier en cours. Un fichier par **lot de travail** (WP) dans
[`wp/`](wp/), le graphe de dépendances ci-dessous, la matrice détaillée dans
[`dependencies.md`](dependencies.md), et les arbitrages techniques avec leurs
alternatives rejetées dans [`decisions.md`](decisions.md).

> **Portée.** Ce blueprint couvre le front et ce que l'API doit changer pour le
> servir. Il ne couvre pas la roadmap quant (Heston, AAD, CUDA, xVA) qui vit
> dans [`../etc/roadmap.md`](../etc/roadmap.md) — sauf pour deux points : le
> lot [15](wp/15-future-quant-surfaces.md) définit les emplacements que le
> nouveau front doit réserver pour ces sujets, afin de ne pas avoir à le
> re-découper dans six mois ; et les lots [16](wp/16-scripting.md),
> [17](wp/17-aad.md) et [19](wp/19-gpu.md) sont de gros morceaux de conception du **cœur C++** — ils
> sont ici parce que la convention du projet veut que ceux-là vivent dans
> `blueprint/wp/`.

---

## 1. Pourquoi on réécrit

Le front actuel fait ~9 600 lignes et il marche. Ce n'est pas le sujet : il est
**structurellement** en dessous du reste du projet, et c'est la seule couche
qu'un lecteur extérieur voit en premier.

| Constat | Où | Conséquence |
|---|---|---|
| Aucune couche de données : `fetch` à la main, la construction des en-têtes est réécrite à l'identique dans 6 fonctions alors que le helper `headers()` existe juste au-dessus | [`web/src/api/client.ts`](../web/src/api/client.ts) | Pas de cache, pas de retry, pas d'annulation, pas d'états de chargement cohérents |
| Types du client écrits à la main, jamais confrontés aux modèles Pydantic | idem | Dérive silencieuse dès qu'un champ change côté API |
| `styles.css` monolithique de 1 413 lignes, portée globale, aucun token de composant | [`web/src/styles.css`](../web/src/styles.css) | Toute modification est un risque de régression à distance |
| Bundle unique de **5,3 Mo** (1,6 Mo gzip), aucun code-splitting | build Vite | Premier rendu lent, Plotly chargé même sur les pages sans graphique |
| État de page géant : `usePricing.ts` 654 lignes, `Backtest.tsx` 762 lignes | `web/src/pages/` | Intestable, impossible à faire évoluer sans tout relire |
| **Zéro test** dans `web/` | — | Le seul filet est le typecheck |
| Erreurs eslint déjà présentes (`react-hooks/set-state-in-effect`, setters inutilisés) | `Market.tsx`, `usePricing.ts` | Le lint n'est pas bloquant, donc il ne protège rien |
| Accessibilité absente : la modale d'auth est un `<div>` avec `createPortal`, sans piège de focus, sans `aria-modal`, sans restitution du focus | [`web/src/App.tsx`](../web/src/App.tsx) | Inutilisable au clavier |
| La marque de nav fait `window.location.reload()` au lieu de naviguer | idem | Rechargement complet en guise de navigation |
| **`VITE_API_KEY` est inliné dans le bundle** | `docker-compose.yml` → `client.ts` | La clé d'API part dans le JavaScript du navigateur (voir §3) |

Rien de tout ça ne se répare fichier par fichier : c'est le socle qui manque.
D'où le choix **greenfield dans `web/`** (voir [`decisions.md`](decisions.md#adr-004--greenfield-dans-web-pas-de-dossier-parallèle)).

## 2. Ce qu'on vise

Un poste de travail de pricing, pas un site vitrine. Trois qualités
non négociables, dans cet ordre :

1. **Densité et lisibilité numérique.** Chiffres en chasse fixe tabulaire,
   incertitude Monte-Carlo affichée à côté de la valeur qu'elle qualifie,
   jamais un prix sans son erreur standard. Un desk lit des tableaux, pas des
   cartes décoratives.
2. **Vérité sur l'état.** Chaque donnée affichée dit d'où elle vient (marché
   réel / saisie manuelle), quand elle a été calculée, et si elle est périmée.
   Un chiffre gris et daté vaut mieux qu'un chiffre faux et confiant.
3. **Une pièce spectaculaire assumée : la surface 3D.** Rendu WebGL temps réel
   (three.js / R3F), éclairage, colormap en shader, coupes interactives. C'est
   la démonstration visuelle du projet — voir [WP 05](wp/05-viz-3d.md).

## 3. Le point de sécurité à traiter avant tout le reste

`docker-compose.yml` passe `VITE_API_KEY=${API_KEY}` au service web. Vite
**inline les variables `VITE_*` à la compilation** : la clé se retrouve en
clair dans le JavaScript servi au navigateur. En production
(`web/Dockerfile.prod`) la variable n'est pas transmise, donc l'en-tête
`X-API-KEY` n'est jamais envoyé et nginx ne l'injecte pas non plus — les routes
portant `Depends(require_api_key)` (market, backtest) répondraient 401 dès que
`API_KEY` est défini côté API.

Autrement dit la clé **fuit en dev et ne protège rien en prod**. Le mécanisme
est à remplacer, pas à déplacer : c'est le préalable du
[WP 02](wp/02-api-layer.md) et du [WP 14](wp/14-deploy-selfhost.md).

## 4. Les lots de travail

| WP | Titre | Résumé |
|---|---|---|
| [00](wp/00-foundations.md) | Fondations & outillage | Vite/React 19/TS strict, Tailwind v4 + shadcn/ui, arborescence `app/ features/ shared/`, eslint bloquant, CI front |
| [01](wp/01-design-system.md) | Design system | Tokens, thème sombre par défaut, typographie financière, primitives de densité (`Metric`, `NumberCell`, `Uncertainty`) |
| [02](wp/02-api-layer.md) | Couche API & données | Types générés depuis l'OpenAPI FastAPI, test de dérive, client typé, TanStack Query, normalisation des erreurs |
| [03](wp/03-app-shell.md) | Shell applicatif | Routage typé, layout, palette de commandes ⌘K, thème, toasts, error boundaries, squelettes |
| [04](wp/04-auth-session.md) | Auth & session | Dialog accessible, expiration, routes protégées, portefeuilles locaux anonymes, sortie de `localStorage` |
| [05](wp/05-viz-3d.md) | Visualisation 3D | Moteur de surface WebGL : colormap en shader, coupes, survol, arêtes, dégradation gracieuse |
| [06](wp/06-viz-2d.md) | Visualisation 2D | Séries temporelles (lightweight-charts) et graphiques analytiques (visx) sur les mêmes tokens |
| [07](wp/07-pricing-workbench.md) | Atelier de pricing | Catalogue en données, formulaires zod, matrice produit × engine, comparaison A/B, URL partageable, fiches produit KaTeX |
| [08](wp/08-market-data.md) | Données de marché | Price tape, surface IV brute / nettoyée / local vol, courbes de taux, panneau de qualité des données |
| [09](wp/09-portfolio-risk.md) | Portefeuille & risque | Table virtualisée, pricing par lot, agrégats de risque, stress, VaR/ES, import-export |
| [10](wp/10-strategy-visualizer.md) | Stratégies | Constructeur multi-legs, payoff et P&L, profils de greeks, édition des strikes au graphique |
| [11](wp/11-backtest.md) | Backtest | Formulaire, courbe d'equity vs S&P, drawdown, allocation, métriques, comparaison de runs |
| [12](wp/12-quality-testing.md) | Qualité & tests | Vitest, RTL, MSW, Playwright, axe, régression visuelle, tests de discipline |
| [13](wp/13-perf-budget.md) | Performance & budgets | Découpage par route, budgets de bundle, Web Vitals, budget d'images 3D |
| [14](wp/14-deploy-selfhost.md) | Déploiement auto-hébergé | Config runtime (fin du `VITE_*` inliné), compose de prod, en-têtes de sécurité, TLS |
| [15](wp/15-future-quant-surfaces.md) | Surfaces quant à venir | Emplacements réservés : calibration, AAD vs bump, bench GPU, profils xVA, validation |
| [16](wp/16-scripting.md) | Scripting de payoffs *(cœur C++)* | Langage de payoff façon Andreasen & Savine : lexer, AST, visiteurs, logique floue, un seul moteur MC pour tout produit |
| [17](wp/17-aad.md) | AAD *(cœur C++)* | Différentiation adjointe façon Savine : tape en blocs, `Number`, check-pointing, AAD parallèle, multi-adjoints, expression templates, risques à travers la calibration |
| [18](wp/18-observability.md) | Observabilité & piste d'audit *(transverse, Kafka)* | Événements métier dans Kafka, base d'audit append-only, replis tracés (`record_fallback`), télémétrie OpenTelemetry + Grafana, reproductibilité et replay des valorisations. Infra dans un dépôt séparé [`quant-platform`](https://github.com/HadrienT/quant-platform) |
| [19](wp/19-gpu.md) | Monte-Carlo GPU *(cœur C++, CUDA)* | Les deux V100 : Sobol et Philox adressables, pont brownien dans le moteur générique, réduction de variance à la Glasserman, scripts en bytecode, AAD par duaux et adjoint par chemin, reproductibilité bit à bit sur 1 ou 2 GPU, benchmark en temps pour une erreur donnée |
| [20](wp/20-credit.md) | Crédit *(cœur C++, données, page)* | Courbe de hazard, CDS ISDA, bootstrap depuis des spreads, Merton calibré ; spreads ICE BofA et 10-K / 10-Q SEC ; page `/credit` |
| [21](wp/21-rates.md) | Taux *(cœur C++, page)* | Multi-courbe OIS / projection, swaps, swaptions (Bachelier, Black, SABR), Hull-White calibré, bermudan ; swap et swaption dans Pricing, courbe traitée dans Market |
| [22](wp/22-rough-bergomi.md) | Rough Bergomi calibré *(cœur C++)* | ξ0 répliqué sur le variance swap, (H, η, ρ) par Levenberg-Marquardt, pricer de surface sur chemins communs, modèle de script `rough_bergomi` |
| [23](wp/23-xva.md) | xVA *(cœur C++, capstone)* | Exposition (EE, PFE, EEPE), netting, collatéral et MPoR, marge initiale (grille, SIMM, DIM), CVA / DVA / FVA / MVA / KVA, SA-CCR, IRB, BA-CVA / SA-CVA, wrong-way risk, moteur sur GPU, sensibilités CVA par AAD — compagnon de lecture de Gregory |
| [24](wp/24-backtest.md) | Backtest *(API, page ; moteur dans `~/quant-backtest`)* | La moitié de ce dépôt : page `/backtest` masquée en attendant, puis wheel `quantbacktest`, lecture point-in-time, routeur mince, tâche annulable, audit et replay, page refaite. Le moteur C++, le compagnon de lecture et les lots B0 à B8 sont dans le dépôt `quant-backtest` |
| [25](wp/25-ml.md) | Machine learning *(cœur C++)* | Differential ML (réseau jumeau et régression différentielle comme proxy de valeur future du moteur xVA), calibration neuronale du rough Bergomi, deep hedging sous coûts de transaction ; entraînement en PyTorch (`ml/qmml/`), évaluation en C++ (`ml::Mlp`) vérifiée contre PyTorch et contre la tape, chaque résultat comparé à sa référence classique — compagnon de lecture de Huge & Savine, Horvath et al., Buehler et al. |
| [26](wp/26-performance.md) | Performance *(C++ core, CUDA)* | From teaching library to fast library, in place (tag `v1-pedagogical`): time-to-error baseline and hand-written reference kernels, batched interpreter on the CPU and scripts compiled with NVRTC on the GPU, model-aware language primitives, catalogue Monte-Carlo products as scripts (hand-written engines retired), multilevel Monte-Carlo (Milstein), multilevel QMC with Owen-scrambled Sobol, multilevel on the GPU. Depends on 16, 17, 19 |
| [27](wp/27-ir-ad.md) | IR and source-transformation AD *(C++ core, CUDA)* | Scripts and model steps lowered to an SSA IR of our own; derivatives as IR transformations (tangent, adjoint, tangent over adjoint) compiled with NVRTC, replacing the GPU's hand-written adjoints; pathwise regularity (conditional expectations, C¹ smoothing, Vibrato, bump on the adjoint); second-order greeks in the API and on the front end. The CPU tape stays the oracle. Depends on 16, 17, 19, 26 |
| [28](wp/28-information-architecture.md) | Information architecture and user journeys *(front end)* | The 11 flat pages grouped into four spaces (Market, Price, Risk, Learn) with tabs per space; bridges between pages through pre-filled URLs; diagnostics folded away in the workbench; an underlying shared by the pages; front end / API drift. Depends on 03, 07, 08, 09 |
| [29](wp/29-simulation-diagnostics.md) | The simulation page as a model diagnostic *(C++ engine, API, front end)* | The law of the spot (quantile bands, histogram at any date), the instantaneous vol, the martingale check, the model smile against the market smile and density, the forward smile and a barrier price; local vol against stochastic vol on one ticker. Every statistic on the pricing models, with its standard error. Depends on 08, 16, 28 |
| [30](wp/30-vol-surface.md) | Implied-vol surface free of static arbitrage *(C++ core, API)* | Extended SSVI slice by slice under Gatheral-Jacquier butterfly and Hendriks-Martini calendar conditions, a smoothed at-the-money term structure, arbitrage-free interpolation, Dupire on analytic derivatives: a local-vol grid with no hole. Depends on 08, 16 |
| [31](wp/31-option-data.md) | Clean option data at ingestion *(`data-ingest`, API, C++ cleaning)* | Our own implied vols computed in `data-ingest` (Black-76 on the bid/ask mid, Jäckel's inversion), OTM quotes only, forwards and discounts from parity on European options (SPX, XSP) and from the rate curve and dividends on American ones (SPY, stocks) with tree de-Americanization; the raw chain kept, a derived `options.chain_iv`; the current filters reviewed against the literature. Depends on 08, 30 |
| [32](wp/32-forward-curve.md) | A forward curve in the core *(C++ core, GPU, API)* | One `ForwardCurve` (F(t)/S0 and DF(t)) every model reads, flat as a special case: CPU simulation models, script discounting, AAD risks per pillar, GPU and JIT kernels, analytic engines; the market's forwards from WP 31 reach multi-date products. Depends on 17, 19, 27, 31 |
| [33](wp/33-pde.md) | Finite-difference PDE engines *(C++ core, API)* | A generic 1D core (non-uniform grid, Crank-Nicolson with Rannacher restarts and TR-BDF2, product-agnostic boundaries, an error estimate) fed by a `PdeProblem` per product; vanillas, Americans, barriers and discrete dividends under Black-Scholes and Dupire, the site's default under local vol; forward Dupire over the whole surface; Heston by ADI; SLV pricing and leverage calibration by the forward Fokker-Planck equation as the exact adjoint of the backward scheme. GPU at the 2D phases. Depends on 17, 30, 31, 32 |
| [34](wp/34-literature-corpus.md) | Literature reference corpus *(C++ tests, CI)* | The papers the closed-form survey selected, used as tests: published values pinned with their provenance (kbase `doc_key`, table or equation, status) in `tests/literature/`, run by CI through a data-driven GoogleTest; identities from the same papers (put-call symmetries, mixing, Gyöngy, Jamshidian, Brigo-Masetti) as property tests; one domain per lot. No dependency |
| [35](wp/35-visual-identity.md) | Visual identity, direction A "desk terminal" *(front end)* | The look chosen on 2026-12-10 from three mockups: near-black surfaces, IBM Plex Sans and Mono, one amber accent for the interface, the validated series palette for data; the workbench form pattern (Contract, Market, one engine panel per engine); the rules in the `web-design` skill so later changes keep it; then `shared/ui`, home, Pricing, Scripting and the other pages by lots. Depends on 01, 03 |
| [36](wp/36-term-sheet-schedules.md) | One term sheet per product *(API, front end, portfolio)* | A product is a library template with its terms and schedules, given by explicit dates or by a regular interval, started now, later or already (past events replayed on the database's closes); the Pricing page and the portfolio price that one term sheet; the method stays the user's choice, Analytic and PDE being tables of templates that declare what they cover and are cross-tested against the Monte Carlo of the same script; one payoff writer. Depends on 16, 31, 32, 33 |
| [37](wp/37-frtb-sa.md) | Market risk capital, FRTB standardised approach *(C++ core, bindings, API, front end)* | Lot 1: the sensitivities-based method (delta, vega, curvature, three correlation scenarios) from given sensitivities, for five risk classes, under Basel MAR21 and the CRR with its 2026 relief, the parameters being data; checked by a second implementation written from the texts and on the 386 portfolios whose results the EBA publishes. Lot 2: the sensitivities and curvature losses of vanilla trades by the adjoint, compared with the banks on 54 of the EBA's instruments; lot 6 adds 40 (inflation, basis, commodities, notes, index options). Lot 3: the default risk charge of non-securitisations and the residual risk add-on. Lot 5: the UK (PRA2026/1) and US (final rule of 10 December 2026) rule sets, read twice from the texts, then the route, the audit event with its replay and the page, hidden from visitors. Later: securitisations and look-through. Lot 2 depends on 17 |
| [38](wp/38-simm.md) | ISDA SIMM for every risk class *(C++ core)* | The margin of a whole portfolio from a list of sensitivities: six risk classes, delta, vega, curvature, base correlation, concentration, product classes and add-ons, at version 2.9+2606 beside the 2.8+2512 the site shows; parameters per version so that past margins are replayed; checked against an independent implementation written from the public document; then the back-test per netting set with the zones of the EBA's final draft. Depends on 23 |
| [39](wp/39-rates-smile.md) | Rates with a smile *(C++ core)* | Lot 1: the one-factor Cheyette (quasi-Gaussian) model at a constant volatility, with a Monte-Carlo engine for European and Bermudan swaptions on any model of the curve; checked path by path against the Hull-White hybrid, and against Hull-White's closed form and lattice. Lot 2: a stochastic volatility, its swaption smile by transform and its calibration, checked against the figures of arXiv 2608.29423. Lot 3: one Bermudan under Hull-White and under Cheyette, fitted to the same nine Europeans with a smile read off DTCC's trades: 1 % to 6 % apart, and why. Later: one day's quotes, the forward market model. Depends on 16, 21 |
| [40](wp/40-exotic-desk.md) | An exotic desk, replayed day by day *(C++ core, bindings)* | Lot 1: the daily P&L explain of a book of vanilla options, by greek and by risk factor (spot, rate, dividend yield, level, skew and curvature of the vol per pillar), with the unexplained shown, put to the P&L attribution test of MAR32 on a simulated market, then on the real closes of S&P 500 options (passed for the delta-hedged book, 2026-12-28). Then a ladder of autocallables sold, hedged and marked every day: coded, on seven vols a maturity; on the real closes, no hedge with options is shown to do better than the forward alone once the costs are paid (section 15). Its report after every session is the `/desk` page, hidden until a first report on real closes is read (section 16) |
| [41](wp/41-beyond-multilevel.md) | Beyond multilevel RQMC *(study, C++ benches)* | The leads of issue #374 after numerical smoothing (WP 26), each with the measurement that decides: Richardson weights, nested multilevel for a CVA, randomised levels, FP32 paths corrected in FP64, Chebyshev interpolants, Markovian rough volatility, a smoother SLV leverage. Of these, only Markovian rough volatility entered production (#949); five issues come out of it (#946 to #950), of which #950 (a coarser level 0) is measured and not adopted, and #949 (rough Bergomi on the card) measured, then ported with six factors. Depends on 22, 23, 26, 27, 33 |
| [42](wp/42-market-making.md) | Market making page | `/market-making`: the account of the paper market maker that `data-ingest` runs every minute on the recorded order book, before and after fees, its markouts, and the fitted arrival law against the measures (#1051). Reads only; the live book and a γ slider are #1052 |
| [43](wp/43-jumps.md) | Models with jumps *(C++ core, API, pages)* | Bates, Merton and Kou calibrated to the stored surface and offered on the pages, with how firmly the market sets the jumps; then several underlyings and the measured effect. Depends on 16, 17, 32, 33 |

## 5. Graphe de dépendances

```mermaid
graph TD
    WP00[00 · Fondations]
    WP01[01 · Design system]
    WP02[02 · Couche API]
    WP03[03 · Shell]
    WP04[04 · Auth]
    WP05[05 · Viz 3D]
    WP06[06 · Viz 2D]
    WP07[07 · Pricing]
    WP08[08 · Marché]
    WP09[09 · Portefeuille]
    WP10[10 · Stratégies]
    WP11[11 · Backtest]
    WP12[12 · Qualité]
    WP13[13 · Perf]
    WP14[14 · Déploiement]
    WP15[15 · Surfaces futures]
    WP99[99 · Travail perdu]

    WP00 --> WP01
    WP00 --> WP02
    WP00 --> WP12
    WP01 --> WP03
    WP02 --> WP03
    WP01 --> WP05
    WP01 --> WP06
    WP03 --> WP04
    WP03 --> WP07
    WP03 --> WP08
    WP03 --> WP09
    WP03 --> WP10
    WP03 --> WP11
    WP02 --> WP07
    WP02 --> WP08
    WP02 --> WP09
    WP02 --> WP11
    WP05 --> WP08
    WP06 --> WP08
    WP06 --> WP10
    WP06 --> WP11
    WP06 --> WP09
    WP04 --> WP09
    WP07 --> WP09
    WP07 --> WP10
    WP99 --> WP07
    WP12 --> WP13
    WP13 --> WP14
    WP02 --> WP14
    WP05 --> WP15
    WP09 --> WP15

    classDef socle fill:#1f3a5f,stroke:#5b9bd5,color:#fff
    classDef feat fill:#2d4a3e,stroke:#6ab08c,color:#fff
    classDef trans fill:#4a3a2d,stroke:#c9a06a,color:#fff
    class WP00,WP01,WP02,WP03 socle
    class WP05,WP06,WP07,WP08,WP09,WP10,WP11,WP99 feat
    class WP12,WP13,WP14,WP15,WP04 trans
```

**Lecture rapide :** `00 → {01, 02} → 03` est le **chemin critique**, tout le
reste en dépend. `01` et `02` sont parallélisables (l'un est visuel, l'autre est
réseau). Une fois `03` livré, les cinq pages (`07`–`11`) sont indépendantes
entre elles à une exception près : `09` réutilise les formulaires produit de
`07`, et `10` réutilise son moteur de payoff.

## 6. Séquencement proposé

| Phase | Lots | Livrable vérifiable |
|---|---|---|
| 1 — Socle | 00, 01, 02 | Une page blanche stylée qui appelle `/health` avec des types générés, et une CI front qui casse sur un lint |
| 2 — Coquille | 03, 04, 12 (amorce) | Navigation, thème, ⌘K, connexion accessible au clavier, premiers tests |
| 3 — Vitrine | 05, 06, 08 | Surface IV en WebGL, price tape, courbes de taux — c'est la capture d'écran du README |
| 4 — Métier | 07, 99, 10 | Atelier de pricing complet avec fiches produit, visualiseur de stratégies |
| 5 — Risque | 09, 11 | Portefeuille, stress, VaR, backtest |
| 6 — Industrialisation | 12 (complet), 13, 14 | Tests e2e sur la stack compose, budgets tenus, déploiement auto-hébergé |
| 7 — Extension | 15 | Écrans branchés au fur et à mesure que la roadmap quant avance |

L'ordre 3 avant 4 est délibéré : la surface 3D est la pièce qui donne envie de
continuer, et elle valide le socle sur le cas le plus exigeant (gros volume de
données, rendu continu, interaction) avant d'écrire cinq formulaires.

## 7. Règles qui s'appliquent à tous les lots

- Un lot n'est **pas** terminé tant que ses critères d'acceptation ne sont pas
  vérifiables par une commande. « Ça a l'air bien » n'est pas un critère.
- L'ancien code est **supprimé** au fur et à mesure, jamais laissé en doublon.
  Chaque lot liste les fichiers qu'il tue.
- Chaque lot est une branche et au moins une issue GitHub (voir
  [`../CLAUDE.md`](../CLAUDE.md)). L'issue référence son fichier de lot.
- Prose de ce dossier en français ; code, identifiants et interface en anglais.
