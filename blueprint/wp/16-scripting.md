# WP 16 — Scripting de payoffs (Andreasen & Savine)

| | |
|---|---|
| **Status** | Done. Continued by WP 26 (bytecode, batched interpreter) and WP 27 (the IR). `vol()` added 2026-12-19 (§16, #691); the rule under a stochastic volatility fitted with a control, by a regression cut in blocks, 2026-12-21; its paths hedged and its boundary fitted again, 2026-12-27 (§16, #782: the rule loses 0.02 to 0.04 at the money against the 2D PDE's, 0.06 to 0.15 before). |
| **Dépend de** | l'architecture timeline / scénario et la couche dates, livrées sur `feature/dated-mc` — voir [§0](#0-lacquis-sur-lequel-on-branche) |
| **Bloque** | l'AAD sur payoff quelconque, le moteur d'exposition xVA ([`etc/roadmap.md`](../../etc/roadmap.md) §4c) |
| **Branche** | `core/scripting` |
| **Référence** | Andreasen & Savine, *Modern Computational Finance: Scripting for Derivatives and xVA*, Wiley 2021 |

> **Premier lot du blueprint qui porte sur le cœur C++ et non sur `web/`.** Il y
> est parce que c'est un gros morceau de conception et que la convention du
> projet ([`CLAUDE.md`](../../CLAUDE.md)) veut que ceux-là vivent dans
> `blueprint/wp/`. La partie front de ce lot (§8.4) est volontairement mince.

## Objectif

Décrire un produit **en texte** plutôt qu'en C++, et le pricer avec le moteur
Monte-Carlo générique déjà en place. Un script est une suite d'**événements**
`(date, instructions)` ; le moteur ne connaît aucun type de produit.

L'objectif déclaré est une implémentation **fidèle au livre de Savine** :
même découpage (nœuds / visiteurs / évaluateur), mêmes noms là où ils sont
parlants, même mécanique de logique floue. Les écarts sont explicités en
[§12](#12-décisions) — ils viennent tous de l'adaptation à l'architecture déjà
présente ici, pas d'une préférence de style.

## Pourquoi ce n'est pas un 25ᵉ produit

La règle de la roadmap est d'**arrêter d'ajouter des produits**. Le scripting va
dans l'autre sens : il en **retire**.

| | Aujourd'hui | Après |
|---|---|---|
| Autocall | `instruments/equity/autocall.hpp` + `engines/mc/autocall.cpp` (163 l.) | un script |
| Cliquet, TARN, barrière discrète, worst-of à coupons… | un couple instrument + engine chacun | un script chacun |
| Nouveau structuré | ~300 lignes de C++, un test, une entrée de registry, un binding, un schéma Pydantic | un `POST` avec un texte |

Et surtout : l'évaluateur est **templé sur le type numérique**. Le jour où la
tape AAD existe, `Evaluator<Number>` donne **toutes les sensibilités de
n'importe quel payoff scripté** sans écrire une ligne d'engine. C'est le
chaînage `scripting → AAD → xVA` du livre, et c'est ce qui justifie l'effort.

---

## 0. L'acquis sur lequel on branche

Rien de ce qui suit n'est à écrire : c'est livré et testé sur `feature/dated-mc`.

| Brique | Fichier | Ce que le scripting en fait |
|---|---|---|
| `TimeLine`, `merge_timelines`, `add_monitoring_steps`, `event_indices` | [`core/timegrid.hpp`](../../include/quantModeling/core/timegrid.hpp) | la timeline du script, fusionnée avec les pas du modèle |
| `SampleDef`, `Sample<T>`, `Scenario<T>` | [`core/sample.hpp`](../../include/quantModeling/core/sample.hpp) | ce que l'évaluateur lit |
| `ISimulatableProduct<T>` | [`instruments/simulatable.hpp`](../../include/quantModeling/instruments/simulatable.hpp) | **l'interface que `ScriptedProduct` implémente** |
| `ISimulationModel<T>`, `BlackScholesSimModel<T>` | [`models/simulation_model.hpp`](../../include/quantModeling/models/simulation_model.hpp) | inchangés — le modèle ignore qu'il price un script |
| `simulate()` | [`engines/mc/simulation_engine.hpp`](../../include/quantModeling/engines/mc/simulation_engine.hpp) | inchangé — c'est le seul moteur |
| `Date`, `DayCounter`, `Calendar`, `Schedule`, `ValuationContext` | [`core/date.hpp`](../../include/quantModeling/core/date.hpp), [`market/`](../../include/quantModeling/market/) | résolution des dates du script en year-fractions |
| `SimulatableAsian<T>` | [`instruments/equity/simulatable_asian.hpp`](../../include/quantModeling/instruments/equity/simulatable_asian.hpp) | le patron à imiter, et le témoin des tests de parité |

**Le point d'ancrage tient en une phrase : `ScriptedProduct<T>` est un
`ISimulatableProduct<T>` de plus.** Aucun moteur, aucun modèle, aucun sampler
n'est modifié.

---

## 1. Le langage

### 1.1 Un exemple qui tient debout

Un autocall à quatre observations, mémoire de coupon, knock-in terminal :

```
2025-06-16
    spot0 = spot()
    ki = 0

2025-09-15  2025-12-15  2026-03-16
    if spot() < 0.70 * spot0 then ki = 1 endIf
    if spot() >= spot0 then
        pays 1000 * (1 + 0.02 * period)
        alive = 0
    else
        period = period + 1
    endIf

2026-06-15
    if alive = 1 then
        if ki = 1 and spot() < spot0 then
            pays 1000 * spot() / spot0
        else
            pays 1000
        endIf
    endIf
```

Trois choses à voir. Une **ligne de dates partagée** applique le même bloc à
plusieurs dates. Les **variables persistent d'un événement au suivant** (`ki`,
`period`, `alive`) — c'est ce qui rend le path-dependency exprimable. `pays`
inscrit un flux **à la date de l'événement courant**, déflaté par le numéraire
de cette date.

### 1.2 Grammaire (v1)

```ebnf
script      = { event } ;
event       = date { date } NEWLINE INDENT { statement } DEDENT ;
date        = "YYYY-MM-DD" ;

statement   = assign | pays | ifStmt ;
assign      = IDENT "=" expr ;
pays        = "pays" expr ;
ifStmt      = "if" cond "then" { statement }
              [ "else" { statement } ] "endIf" ;

cond        = condOr ;
condOr      = condAnd { "or" condAnd } ;
condAnd     = condElem { "and" condElem } ;
condElem    = "not" condElem | "(" cond ")" | comparison ;
comparison  = expr ( "=" | "!=" | "<" | "<=" | ">" | ">=" ) expr ;

expr        = term { ("+" | "-") term } ;
term        = factor { ("*" | "/") factor } ;
factor      = unary [ "^" factor ] ;                (* associatif à droite *)
unary       = [ "+" | "-" ] atom ;
atom        = NUMBER | IDENT | funcCall | "(" expr ")" ;
funcCall    = ("min"|"max"|"log"|"exp"|"sqrt"|"abs"|"smooth") "(" args ")"
            | "spot" "(" ")" ;
args        = expr { "," expr } ;
```

### 1.3 Périmètre

| | v1 (ce lot) | v2 (plus tard) |
|---|---|---|
| Marché | `spot()` — un seul sous-jacent | `spot(i)`, `df(T)`, `libor(T1,T2)`, `fwd(T)` |
| Dates | dates ISO littérales | `schedule(start, end, 3M, TARGET, MF)` généré par [`Schedule`](../../include/quantModeling/market/schedule.hpp) |
| Instructions | `=`, `pays`, `if/then/else/endIf` | boucles bornées, `assert` |
| Fonctions | `min max log exp sqrt abs smooth` | `pow`, `normcdf` |
| Conditions | comparaisons, `and or not` | — |
| Types | réel unique | booléens comme valeurs |

Pas de boucles, pas de récursion, pas de fonctions utilisateur : un script se
déroule en un nombre d'opérations connu à la compilation. C'est ce qui garantit
qu'on peut le dérouler sur une tape AAD sans exploser la mémoire.

---

## 2. L'AST

`include/quantModeling/scripting/node.hpp`

```cpp
struct Node;
using ExprTree = std::unique_ptr<Node>;      // possession simple, jamais shared_ptr

struct Node
{
    virtual ~Node() = default;
    std::vector<ExprTree> arguments;
    virtual void accept(ConstVisitor &) const = 0;
};
```

La hiérarchie suit celle du livre :

| Famille | Nœuds |
|---|---|
| Feuilles | `NodeConst` (valeur), `NodeVar` (nom + `index` rempli par le `VarIndexer`), `NodeSpot` |
| Arithmétique | `NodeAdd`, `NodeSub`, `NodeMult`, `NodeDiv`, `NodePow`, `NodeUplus`, `NodeUminus` |
| Fonctions | `NodeMin`, `NodeMax`, `NodeLog`, `NodeExp`, `NodeSqrt`, `NodeAbs`, `NodeSmooth` |
| Booléens | `NodeEqual`, `NodeNotEqual`, `NodeSuperior`, `NodeSupEqual`, `NodeInferior`, `NodeInfEqual`, `NodeAnd`, `NodeOr`, `NodeNot` |
| Instructions | `NodeAssign`, `NodePays`, `NodeIf` |
| Racine | `NodeCollect` — sommet d'une instruction, comme dans le livre |

Les nœuds de condition portent les champs que les passes remplissent :

```cpp
struct NodeComparison : Node        // base de =, !=, <, <=, >, >=
{
    double  eps       = 0.0;   // demi-largeur de lissage — DomainProcessor
    bool    discrete  = false; // l'expression ne prend que des valeurs isolées
    bool    alwaysTrue = false, alwaysFalse = false;  // ConstCondProcessor
};

struct NodeIf : Node
{
    std::size_t firstElse = 0;              // index du 1er argument de la branche else
    std::vector<std::size_t> affectedVars;  // slots écrits par l'une des branches
};
```

**L'AST n'est pas templé.** Il décrit la structure ; c'est l'évaluateur qui
porte le type numérique. C'est ce qui permet de parser une fois et d'évaluer en
`double` puis en `Number` sans reconstruire quoi que ce soit.

---

## 3. Lexer et parser

`include/quantModeling/scripting/{token,lexer,parser}.hpp` · `src/scripting/`

**Écrit à la main, sans dépendance** (voir [ADR-S1](#12-décisions)).

- **Lexer** : flux de `Token { Kind, lexeme, line, col }`. Reconnaît nombres,
  identifiants, mots-clés, opérateurs, dates ISO, et l'indentation (les blocs
  d'événement). Insensible à la casse pour les mots-clés.
- **Parser** : descente récursive, une fonction par niveau de la grammaire
  (`parseExpr` → `parseTerm` → `parseFactor` → `parseUnary` → `parseAtom`),
  précédence par la structure des appels — la méthode du livre. `^` associatif
  à droite via la récursion sur `parseFactor`.
- **Erreurs** : `ScriptError` (dérivé de `PricingError`, cohérent avec
  [`core/types.hpp`](../../include/quantModeling/core/types.hpp)) portant
  ligne, colonne et un extrait pointé. Un script mal formé est une erreur
  utilisateur, elle doit remonter jusqu'à l'API telle quelle.

Sortie : `std::vector<Event>` avec `Event { Date date; std::vector<ExprTree> statements; }`.

---

## 4. Les passes de pré-traitement

Toutes sont des **visiteurs**, exécutés **une fois** à la construction du
produit, jamais dans la boucle de chemins.

| Passe | Fichier | Rôle |
|---|---|---|
| `Debugger` | `visitors/debugger.hpp` | dump textuel indenté de l'AST — le premier harnais de test du parser |
| `VarIndexer` | `visitors/var_indexer.hpp` | `nom → slot` ; remplit `NodeVar::index`, produit `variableNames` |
| `ConstCondProcessor` | `visitors/const_cond.hpp` | replie les conditions constantes (`alwaysTrue` / `alwaysFalse`) et élimine la branche morte |
| `IfProcessor` | `visitors/if_processor.hpp` | remplit `NodeIf::affectedVars` — les slots écrits par l'une ou l'autre branche |
| `DomainProcessor` | `visitors/domain_processor.hpp` | propage les domaines, dérive `eps` et `discrete` pour chaque condition |
| `DeflineBuilder` | `visitors/defline_builder.hpp` | **spécifique au repo** : construit `std::vector<SampleDef>` |

### 4.1 `IfProcessor` — pourquoi il est indispensable

`NodeIf::affectedVars` sert deux fois. En évaluation dure, la branche `else`
doit pouvoir **restaurer** les variables que la branche `then` n'a pas écrites.
En évaluation floue (§5.2), c'est **la liste exacte des variables à mélanger**
entre les deux branches. Sans cette passe, le flou est faux ou coûte une copie
de tout l'état.

### 4.2 `DomainProcessor` — le cœur du flou

C'est la passe la plus subtile du livre. Elle propage à travers l'arbre un
`Domain` : un ensemble d'intervalles et de singletons décrivant **les valeurs
que l'expression peut prendre**.

```cpp
struct Bound   { double value; bool infinite; bool plusInf; };
struct Interval{ Bound left, right; bool isSingleton() const; };
class  Domain  { std::set<Interval> intervals; /* union, +, *, min, max, … */ };
```

Elle en tire, pour chaque condition `expr ⋈ 0` :

- **`discrete`** — le domaine de `expr` est un ensemble fini de points isolés
  (typiquement un drapeau `ki = 1`). Alors le lissage n'a **aucun sens** : la
  condition reste dure. C'est ce qui évite de lisser des tests logiques.
  **Departure from the book (2026-11-18, WP 26 §5, #226 follow-up).** In fuzzy
  mode a discrete condition is no longer hard: it interpolates linearly
  between the two values of its domain that straddle the boundary
  (`NodeComparison::discrete_eps`, `discrete_shift`), which gives exactly 0
  and 1 on those values.
  - Why: a fuzzy `if` blends the variables it assigns, so a 0/1 flag holds
    0.97 near a barrier. The hard `alive = 1` then read false and dropped the
    payoff of every path near the barrier.
  - Measured effect of the old behaviour: prices biased by tens to hundreds
    of standard errors (worst-of autocall, phoenix, himalaya), and an adjoint
    delta of zero on a one-touch under local vol.
  - Hard mode is unchanged, and so is fuzzy mode wherever a flag is crisp.
- **`eps`** — sinon, la demi-largeur de lissage, dérivée de la distance entre le
  domaine et zéro et d'un `defaultEps` de configuration.
- **`alwaysTrue` / `alwaysFalse`** — le domaine est entièrement d'un côté de
  zéro : la condition disparaît (via `ConstCondProcessor`).

C'est **exactement la brique qui rend le pathwise applicable aux digitales et
aux barrières** — le sujet déjà défriché dans
[`tests/testSmoothing.cpp`](../../tests/testSmoothing.cpp). Le scripting le
généralise à tout payoff au lieu de le coder produit par produit.

### 4.3 `DeflineBuilder` — l'adaptation à ce repo

Savine construit une `defline` à partir des accesseurs marché du script. Ici la
cible est le `SampleDef` déjà défini :

```cpp
struct SampleDef {
    bool numeraire = true;
    std::vector<Time> discount_mats;
    std::vector<Time> forward_mats;
};
```

La passe parcourt les instructions **événement par événement** et note :
`spot()` → l'événement a besoin de `spots[0]` ; `pays` → besoin du `numeraire` ;
(v2) `df(T)` → `discount_mats.push_back(t(T))`. Le résultat est le
`std::vector<SampleDef>` que `ISimulatableProduct::defline()` renvoie, donc ce
que le modèle lit dans `init()` pour dimensionner ses sorties. **Un script qui
ne regarde pas le spot à une date ne le fait pas simuler.**

---

## 5. L'évaluateur

`include/quantModeling/scripting/evaluator.hpp`

### 5.1 `Evaluator<T>` — le chemin chaud

```cpp
template <class T = Real>
class Evaluator : public ConstVisitor
{
    std::vector<T>            variables_;   // dimensionné par le VarIndexer
    std::vector<T>            stack_;       // pile d'évaluation, capacité fixée
    const Scenario<T>*        scenario_ = nullptr;
    std::size_t               eventIndex_ = 0;
    T                         payoff_{};    // accumulateur déflaté
public:
    void initialize();                       // remet variables_ et payoff_ à 0
    void setScenario(const Scenario<T>&, std::size_t eventIdx);
    T    payoff() const { return payoff_; }
};
```

Trois exigences, toutes tenues comme dans le livre :

1. **Parcours post-ordre avec une pile explicite**, pas de retour de fonction —
   les visiteurs poussent et dépilent. Pas de `std::function`, pas de
   `shared_ptr`, aucune allocation dans la boucle.
2. **Aucune allocation par chemin.** `variables_` et `stack_` sont dimensionnés
   une fois ; `initialize()` ne fait que réécrire des `T`.
3. **`NodePays`** dépile la valeur et fait
   `payoff_ += value / scenario_->at(eventIndex_).numeraire;` — la déflation est
   là et nulle part ailleurs, ce qui satisfait le contrat de
   `ISimulatableProduct::payoffs()` (« valeurs déjà divisées par le numéraire »).

### 5.2 `FuzzyEvaluator<T>` — la logique floue

Sous-classe qui remplace les booléens durs par un **degré de vérité** dans
`[0,1]`, empilé sur une pile de `double` séparée (les degrés ne sont jamais des
`Number` : ils ne portent pas de dérivée).

- `visit(NodeComparison)` : si `discrete`, comparaison dure (0 ou 1) ; sinon
  `callSpread(value, eps)` — une rampe linéaire, ou `NodeSmooth` si le script
  l'a demandé explicitement.
- `visit(NodeIf)` : soit `dt` le degré. Si `dt == 0` ou `dt == 1`, on n'évalue
  qu'une branche (le cas courant : **aucun surcoût sur les chemins loin de la
  frontière**). Sinon on évalue `then`, on sauvegarde `affectedVars`, on
  restaure, on évalue `else`, et on mélange
  `v = dt·v_then + (1−dt)·v_else` **sur `affectedVars` uniquement**.
- `and` / `or` / `not` : `min`, `max`, `1−x`.

Le résultat : un payoff **continu et dérivable presque partout** en les entrées
du chemin, donc un delta pathwise correct sur une barrière ou une digitale.

### 5.3 Le dispatch

Le point de performance du sous-système : l'évaluateur visite un nœud par
opération, par événement, **par chemin**. Sur 10⁶ chemins × 5 événements × 30
nœuds, c'est 1,5·10⁸ dispatches.

Retenu : **CRTP** (`template <class V> struct Visitor`) comme dans le livre, qui
supprime la table virtuelle sur le chemin chaud tout en gardant le visiteur
virtuel classique pour les passes froides (§4), où la lisibilité prime.
Alternative examinée en [ADR-S2](#12-décisions).

### 5.4 Thread-safety

L'AST est **const et partagé** ; l'`Evaluator` porte tout l'état mutable. Donc :
**un évaluateur par thread**, l'AST par référence. C'est le même contrat que
`ISimulationModel::clone()` et ça se parallélise sans verrou.

---

## 6. `ScriptedProduct<T>`

`include/quantModeling/instruments/scripted_product.hpp`

```cpp
template <class T = Real>
class ScriptedProduct final : public ISimulatableProduct<T>
{
public:
    ScriptedProduct(const std::string& script, const ValuationContext& ctx,
                    const ScriptSettings& settings);

    const TimeLine&                 timeline() const override;
    const std::vector<SampleDef>&   defline()  const override;
    const std::vector<std::string>& payoff_labels() const override;
    std::size_t                     n_underlyings() const override { return 1; }
    void payoffs(const Scenario<T>&, std::vector<T>& out) const override;
private:
    std::vector<Event>       events_;      // AST, const après construction
    TimeLine                 timeline_;
    std::vector<SampleDef>   defline_;
    mutable Evaluator<T>     evaluator_;   // état de chemin — voir §5.4
};
```

Le constructeur enchaîne : lexer → parser → `VarIndexer` → `ConstCondProcessor`
→ `IfProcessor` → `DomainProcessor` → `DeflineBuilder`, puis résout les `Date`
en `Time` via le `ValuationContext` et appelle `canonical_timeline`.

`ScriptSettings { bool fuzzy = false; double defaultEps = 0.01; }` choisit
l'évaluateur.

---

## 7. Les dates

Le script porte des **dates calendaires**, l'architecture de simulation ne
connaît que `Time`. La couture est déjà écrite :

```
texte du script ──► parser ──► Event{Date} ──► ValuationContext::t() ──► TimeLine
                                                                          │
                                              évaluateur & modèle ────────┘
```

Conséquences pratiques :

- Les événements **au passé strict** (date ≤ date de valorisation) sont retirés
  de la timeline et leurs `spot()` remplacés par des **fixings historiques**
  fournis en entrée. Sans ça, un autocall vivant depuis six mois n'est pas
  priçable. C'est un point de conception à traiter dès la v1, pas après.
- Deux événements séparés de moins de `TIMELINE_EPS` sont fusionnés par
  `canonical_timeline` — leurs instructions sont concaténées dans l'ordre.
- Le générateur de `Schedule` (v2) produit une liste de `Date` que le parser
  consomme comme si elles étaient littérales : **aucun impact sur l'AST**.

---

## 8. Intégration dans la chaîne

### 8.1 Registry et adapters

Nouveau `InstrumentKind::Scripted`. Mais le `ScriptedProduct` passe par
`simulate()`, pas par un `EngineBase` visiteur : l'adapter est direct, sans
entrée dans le `std::variant` de [`pricers/inputs.hpp`](../../include/quantModeling/pricers/inputs.hpp)
(un script est une `std::string`, pas une structure de paramètres).

### 8.2 Bindings

`price_script(script, valuation_date, spot, rate, dividend, vol, day_count,
fuzzy, default_eps, n_paths, seed, sampler)` — même patron que
`price_dated_asian` dans [`src/module.cpp`](../../src/module.cpp), retour par
`pricing_result_to_dict`.

### 8.3 API

`POST /price/scripted` avec `ScriptRequest` (le script en `str`, les paramètres
de marché, les réglages MC). Les erreurs de parsing remontent en **422** avec
ligne et colonne, via le handler `RequestValidationError` existant de
[`api/app/main.py`](../../api/app/main.py).

### 8.4 Front

Une page `/scripting` : éditeur CodeMirror avec coloration du langage,
bibliothèque de scripts d'exemple (autocall, cliquet, barrière), panneau de
résultats réutilisant `Uncertainty` / `EngineTag` de
[WP 01](01-design-system.md). Les erreurs de parsing sont soulignées dans
l'éditeur à partir de la ligne/colonne renvoyées.

**Attention à la route** : ne pas la placer sous `/price/*`, le proxy Vite y
renvoie tout vers l'API (leçon du lot précédent).

### 8.5 Le choix du modèle — et ce qui prévient qu'il est inadapté

Un script décrit un payoff, **jamais** la dynamique dont son prix dépend : le
modèle est un choix distinct, fait à l'appel. Le produit ne transmet au modèle
que trois choses — les dates d'événements, le nombre de sous-jacents
(`spot(i)`) et les `df()` demandés — rien sur la vol, les sauts ou le smile.

`price_script(…, model=…)` sélectionne le modèle ([`script_model_factory.hpp`](../../include/quantModeling/scripting/script_model_factory.hpp)) :

| `model` | Dynamique | Entrées |
|---|---|---|
| `auto` (défaut de l'API) | le modèle que le script exige, voir [§8.6](#86-choix-automatique-du-modèle) | `ticker`, ou `spot` + `vol` sans marché |
| `black_scholes` | une vol plate ; avec `spot(1)`… : Black-Scholes multi-actifs corrélé (`MultiAssetBSSimModel`), une vol plate par actif | `spot`, `vol` ; ou `underlyings` (tickers, ou spot/vol saisis + `correlation`) |
| `local_vol` | surface de Dupire (Euler, `steps_per_year`) ; avec `spot(1)`… : une surface par actif, moteurs corrélés (`MultiAssetLocalVolSimModel`) | `ticker` : la chaîne d'options **stockée** est calibrée (`calibrate_vol_surface`) ; spot et dividende viennent aussi de la base ; ou `underlyings` (tickers ayant chacun une chaîne stockée) |
| `heston` | Heston calibré sur la surface SVI (simulation Bates sans sauts, Euler à troncature complète) | `ticker` |
| `slv` | vol stochastique-locale : le Heston calibré × un levier L(S,t) qui reproduit les marginales de Dupire | `ticker` |

**Les données viennent de la base, jamais de Yahoo.** [`market_snapshot.py`](../../api/app/market_snapshot.py)
lit ce que `~/data-ingest` a stocké (snapshot d'options, clôtures, rendements de
dividende) et n'importe pas `yfinance` du tout — propriété structurelle, testée.
Une donnée absente ou trop ancienne est une erreur qui dit quoi rafraîchir
(`ingest run …`), pas un repli en direct. Un snapshot est une **date de marché** :
l'axe des maturités de la surface part du jour de capture, donc le script est
valorisé au dernier snapshot antérieur ou égal à `valuation_date` (au plus 4 jours
avant : week-end + férié), et la réponse le signale (`market_date_shifted`). Un
cours en retard sur la chaîne est accepté jusqu'à 7 jours mais signalé
(`stale_spot`) : spot et surface décriraient alors deux jours différents. Une
ligne de dividende absente veut dire « jamais ingéré » (un non-payeur est stocké
à 0,0), pas « zéro ».

**Le garde-fou.** Une passe d'analyse lit sur l'arbre ce dont le prix dépend
([`script_analyzer.hpp`](../../include/quantModeling/scripting/visitors/script_analyzer.hpp)) — des faits
**structurels**, jamais une estimation numérique :

- `nonlinear_in_spot` : `max`/`min`/`abs`/comparaison appliqués à une valeur
  dérivée du spot → le prix dépend de la loi de spot, donc du smile ;
- `spot_threshold_test` : comparaison d'une valeur dérivée du spot (hors drapeau
  discret) à un niveau — forme d'une barrière, d'une digitale, d'un déclencheur
  d'autocall, les plus sensibles au skew ;
- `path_dependent` : une variable dérivée du spot est affectée à un événement et
  lue à un événement ultérieur (somme courante, niveau de référence, drapeau de
  knock-in) → dépendance à la loi jointe, donc au smile forward.

La « teinte » « dérivé du spot » se propage aux variables, **y compris par le
flot de contrôle** : `if spot() < 70 then ki = 1` teinte `ki` alors que la
valeur affectée est une constante — c'est précisément ainsi qu'un drapeau
enregistre le chemin.

[`advise()`](../../include/quantModeling/scripting/model_advice.hpp) croise ces
drapeaux avec le modèle choisi et renvoie des `warnings` (`code`, `severity`,
`message`) : `flat_vol_smile` (vol plate face à un payoff non linéaire),
`forward_smile` (info : le forward smile de la vol locale est plus plat que
l'observé), `surface_extrapolated` (événements au-delà de la dernière maturité
calibrée). `validate_script` expose l'analyse avant tout pricing.

`spot(i)` (multi-sous-jacents) n'a pas de modèle côté API : `price_script` le
refuse explicitement au lieu de laisser l'évaluateur échouer.

### 8.6 Choix automatique du modèle

La même analyse sert à **choisir** le modèle, pas seulement à avertir
([ADR-S8](#adr-s8--le-modèle-est-choisi-pour-lutilisateur-et-annoncé)) :
[`recommend()`](../../include/quantModeling/scripting/model_advice.hpp) renvoie le
modèle le plus simple qui capture ce dont le prix dépend, parmi ceux que
l'appelant peut calibrer :

| Le script… | Modèle | Pourquoi |
|---|---|---|
| sans `ticker` (pas de surface stockée) | `black_scholes` | seul modèle disponible ; `flat_vol_smile` avertit si le payoff y est sensible |
| linéaire en spot | `local_vol` | tout modèle calé sur les forwards donne le même prix ; la surface fournit spot et dividende |
| dépend du spot de chaque date **séparément** (vanille, digitale, somme d'européennes) | `local_vol` | seules les marginales comptent, que Dupire reproduit exactement ; un modèle stochastique ajouterait du coût, pas de précision |
| porte un **état** d'une date à l'autre (barrière, moyenne, knock-in) | `slv` | le prix dépend du smile forward ; la SLV garde les marginales exactes et y ajoute une dynamique de vol |
| idem, mais la calibration stochastique échoue | `local_vol` | repli annoncé (`stochastic_calibration_failed`) |

Un script qui mêle une vanille et une barrière reçoit **un seul** modèle, celui
de sa partie la plus exigeante : on ne price pas deux morceaux d'un même payoff
sous deux lois du spot, et le modèle calibré reprice de toute façon la partie
vanille. `heston` seul n'est **jamais** recommandé — il ne reprice les vanilles
qu'à son erreur de calibration près — mais reste disponible à la main.

La page `/scripting` a `auto` par défaut ; la réponse porte `model_choice`
(modèle demandé, retenu, raison, calibration : paramètres Heston, erreur du fit
en points de vol, étendue du levier et part de la grille bloquée à ses bornes).
L'événement d'audit `pricing.valuation` enregistre le modèle **retenu** et ses
paramètres (`ModelSpec.params`, `calibration_id = ticker:snapshot`).

**Calibration** ([`stochastic_vol.py`](../../api/app/stochastic_vol.py)), une fois
par (ticker, snapshot, taux) : en cache dans le process, et **stockée**
(`storage.py`, volume `qm_data`) sous un condensé de tout ce qu'elle lit
(tranches SVI, grille de Dupire, taux, `METHOD`) — un redémarrage ne
recalibre pas, une surface révisée ou une méthode changée ne sert jamais
l'ancien résultat. La surface SVI/Dupire elle-même est en cache sur un
condensé de la chaîne lue. Un fil de fond
([`calibration_warmup.py`](../../api/app/calibration_warmup.py),
`QM_CALIBRATION_WARMUP=1` en prod) calibre au démarrage puis toutes les
30 minutes le dernier snapshot de chaque ticker suivi, aux taux auxquels il a
été demandé en dernier (issue #90) ; un ticker jamais pricé en Heston ou SLV
n'a pas de taux et n'est pas préchauffé. Sur SPY, barrière up-and-out en SLV :
2,9 s à froid, 0,7 s une fois préchauffé.

1. **Heston** ([`heston_calibration.hpp`](../../include/quantModeling/market/heston_calibration.hpp))
   sur la surface SVI déjà nettoyée, lue à k = z·σ_ATM·√T pour
   z ∈ {−2 … +1,5} et T ≥ 0,05 an. Levenberg-Marquardt sur les prix COS des
   options hors de la monnaie, résidus divisés par la vega de marché — l'écart
   de vol implicite au premier ordre, sans inversion par résidu ; l'erreur
   **exacte** en vol implicite est mesurée à la fin. Huit points de départ en
   parallèle (la vallée κ/ξ est plate). Le pricer COS est vectorisé par
   maturité : la fonction caractéristique ne dépend pas du strike.
2. **Levier SLV** ([`slv_calibration.hpp`](../../include/quantModeling/market/slv_calibration.hpp),
   méthode particulaire de Guyon & Henry-Labordère) sur la grille de Dupire de
   la même surface : 50 000 particules, graine fixe (un replay reproduit le prix).

**Limites connues, affichées plutôt que masquées.** Sur SPX/SPY, Heston ne suit
pas la pente de skew du court terme (≈ 2 points de vol de RMSE, κ souvent à sa
borne basse) : c'est la dynamique qu'on lui emprunte, les marginales viennent du
levier. La SLV est appliquée sans *mixing fraction* (vol de vol pleine) : la
calibrer demanderait des cotations d'exotiques qui ne sont pas stockées. Enfin la
SLV n'est exacte que là où la grille de Dupire l'est.

**La grille de Dupire** ([`vol_surface_pipeline.hpp`](../../include/quantModeling/market/vol_surface_pipeline.hpp),
issue #82). Trois règles, mesurées sur la chaîne SPY stockée :

- *Plage de strikes.* Les tranches de moins de 0,05 an restent hors de la
  surface (calibrées et affichées, mais `in_surface = false`), et une tranche
  ne borne la plage que dans sa **portée**, 3 écarts-types de log(S_T/F_T),
  soit 3·√w(0) : au-delà, les chemins n'y vont pas et son aile SVI est
  extrapolée. La grille passe de ±7 % (fixée par la tranche d'un jour) à une
  moneyness de 0,71 à 1,18.
- *Maturités retenues.* Des SVI calibrés tranche par tranche ne sont pas
  cohérents en calendrier (sur SPY, la variance totale ATM des tranches
  longues monte et descend d'un tiers). `select_surface_slices` garde la plus
  longue chaîne (en tranches, puis en cotations) de tranches deux à deux sans
  arbitrage calendaire et espacées d'au moins 25 % en T ; ∂w/∂T ≥ 0 partout.
  Sur SPY : 8 piliers sur 20, cellules sous 5 % de vol locale 3,1 % → 0,9 %.
- *Colonnes en T.* La variance totale part de zéro avant la première tranche
  (w = T/T₁·w₁), et la grille a une colonne de part et d'autre de chaque
  tranche (`local_vol_maturities`) : ∂w/∂T saute aux piliers, et
  l'interpolation linéaire de la grille porte le saut au lieu de le diluer.
  Un call 1 an sur SPY avait, au superbucket, des vegas alternées de −2,8 à
  +3,4 par point sur des tranches voisines (0,76 an : −2,84 ; 0,98 an :
  +3,35) ; toutes celles qui n'encadrent pas l'échéance sont maintenant
  sous 0,12 en valeur absolue, les deux piliers qui l'encadrent portant
  3,07 des 2,89 du total.

Effet sur les prix (SPY, 2026-09-25, 50 000 chemins) : variance swap de
strike 20 % en vol locale −179,4 → −102,0 (Heston −115,7, Black-Scholes ATM
−172,8) — l'aile put, que la grille laissait dehors, est entrée ; put
down-and-in barrière 85 % 23,6 → 25,2.

**Levier SLV** (issue #113). La calibration moyennait la variance brute v par
case de strike ; le schéma d'Euler à troncature complète la laisse devenir
négative, et le spot diffuse avec max(v, plancher). Là où la condition de
Feller échoue (SPY : 2κθ = 0,13 contre ξ² = 0,54), E[v|S] était sous-estimé,
le levier trop grand, et la SLV portait plus de variance que la surface : call
3 mois 105 % à 6,17 contre 4,92 en vol locale, variance swap −73,8 contre
−102,0. Avec la variance plancher : 4,91 et −98,1. Ce qui reste est l'ordre
un du levier tenu à la colonne j−1 sur (T_{j−1}, T_j] : sur une surface plate
avec ξ = 0,9, l'erreur d'un call 115 % passe de −11,5 % à des colonnes de
0,05 an à −2,1 % à 0,0125 an (test de convergence) ; sur la grille SPY
(≈ 0,044 an), quelques pourcents dans les ailes. La part de levier borné est
aussi donnée **en masse de particules** (`clamped_mass`) et non plus
seulement en points de grille, dont la plupart sont dans des queues qu'aucune
particule n'atteint : SPY, 2,7 % de la grille, 2,2 % des particules.

---

### 8.7 Multi-sous-jacents et bibliothèque de produits

**Plusieurs sous-jacents.** Un script qui lit `spot(1)`, `spot(2)`… (jusqu'à 8)
est pricé en **vol locale multi-actifs** quand chaque ticker a une chaîne
d'options stockée, toutes du même jour, dans la devise de paiement (issue #86,
[`multi_asset_local_vol_sim_model.hpp`](../../include/quantModeling/models/equity/multi_asset_local_vol_sim_model.hpp)) :
chaque actif sur la surface de Dupire de sa propre chaîne — il reprice ses
vanilles et garde son skew — et leurs moteurs browniens corrélés par la matrice
historique, faute de produit de corrélation stocké pour l'impliquer (une
corrélation locale demanderait des options sur panier ou sur indice).
`recommend()` le choisit (`multi_asset_local_vol`) ; sinon Black-Scholes
multi-actifs corrélé (`multi_asset`, la raison dit ce qui manque) et `advise()`
signale la vol plate par actif (`flat_vol_smile`). La corrélation reste une
hypothèse dans les deux cas (`correlation`). Tests de propriété : sur des
surfaces plates, l'option d'échange vaut la formule de Margrabe ; chaque actif
garde sa marginale quelle que soit la corrélation ; l'adjoint d'un payoff sur
un actif par rapport à la surface d'un autre est exactement nul. CPU seulement
(le GPU le décline, et le dit). Entrées ([`multi_asset_market.py`](../../api/app/multi_asset_market.py)),
toutes lues en base et enregistrées pour l'audit : clôture et rendement de
dividende par actif ; vol implicite **à la monnaie** du smile SVI de l'actif à
la dernière date du script, ou à défaut vol réalisée 63 jours (`vol_proxied`) ;
corrélation historique des rendements entre clôtures communes sur un an
(semi-définie positive par construction), avec un avertissement
`correlation_sparse_history` quand l'historique stocké a des trous de plus de
5 jours. Ou bien spot, vol, dividende et corrélation saisis.

**Quantos et composites** (issue #86, [`multi_asset_market.py`](../../api/app/multi_asset_market.py)).
Un sous-jacent peut être un **taux de change** (`{"fx": "EUR"}`, `FX:EUR` sur la
page : une unité de la devise dans la devise de paiement, fixings BCE), et la
requête peut fixer la **devise de paiement** (`currency`, par défaut celle du
premier ticker ; `rate` est son taux). Tout est simulé sous la mesure de la
devise de paiement (Reiner 1992 ; Hull, « Quantos ») : un change dérive à
r_d − r_f, un actif coté dans la devise f à r_f − q − ρσ_Sσ_X. Aucun modèle
nouveau : `MultiAssetBSSimModel` reçoit r_d et, par actif, q + ajustement
(r_f pour un change, r_d − r_f + ρσ_Sσ_X pour un actif étranger), affiché à
part (`drift_adjustment`) pour que la colonne « dividende » reste le vrai
rendement. Le script dit le produit : f(spot(i)) payé tel quel est un
**quanto**, f(spot(i) × spot(j)) avec spot(j) le change un **composite**.
r_f : zéro-coupon de la courbe stockée de f à l'horizon du script ; σ_X : vol
réalisée 63 jours des fixings (aucune option de change stockée,
`fx_vol_proxied`) ; ρ : corrélation historique. Des séries de places
différentes ne sont pas observées au même instant, et corréler leurs
rendements quotidiens biaise l'estimation vers zéro (effet Epps, `fx.py`) :
une matrice qui mêle des devises prend les rendements **hebdomadaires sur
trois ans**. Vérifié contre les formules fermées (`test_script_quanto.py`) :
un call composite est Black-Scholes sur S·X à la vol combinée, un forward
quanto croît à r_f − q − ρσ_Sσ_X. Sur la base réelle, forward SPY payé en EUR
783,99 ± 0,38 (784,1 attendu), call composite SPY × USD/EUR 53,62 ± 0,16
(53,7 attendu). Limite de données, pas de code : `prices.dividend_yields` ne
couvre que dix tickers américains, donc une action européenne ou japonaise
est refusée faute de dividende (à ingérer dans `~/data-ingest`).

**Bibliothèque.** Les produits structurés de Bouzoubaa & Osseiran (*Exotic
Options and Hybrids*, Wiley 2010) sont écrits **en scripts**, sans une ligne de
payoff C++ — c'est ce qui les rend compatibles avec la règle de la roadmap
« arrêter d'ajouter des produits » : le catalogue codé ne grossit pas.
42 scripts lisibles et commentés dans
[`web/src/features/pricing/scripting/library/`](../../web/src/features/pricing/scripting/library/),
un fichier par produit, avec un en-tête (titre, famille, nombre de
sous-jacents, sources, résumé) : vanilles et digitales, barrières et options à
toucher, asiatiques, lookbacks et ladders, cliquets (plafonné, à plancher global,
reverse, Napoléon), notes structurées (reverse convertible, barrière, discount,
bonus, twin-win, capital garanti, Phoenix, Athena, accumulateur, range accrual),
volatilité (variance, vol, corridor) et multi-actifs (basket, worst-of, best-of,
outperformance, rainbow, worst-of reverse convertible et autocall, Himalaya,
Everest, Atlas, Altiplano). Niveaux relatifs (`s0 = spot()` à la date de
strike) pour valoir sur n'importe quel ticker ; la page décale les dates par
semaines entières pour que le produit démarre une semaine après la date de
valorisation. [`test_script_library.py`](../../api/tests/test_script_library.py)
parse et price chaque fichier et vérifie des relations d'ordre (worst-of <
basket < best-of, barrière < vanille, variance swap ≈ écart de variance).

**Hors d'atteinte des scripts, et pourquoi** : les hybrides actions-taux (pas de
modèle de taux stochastique branché). Les produits rappelables par l'émetteur,
les bermudéens et les choosers s'écrivent depuis le §14 (`exercise()`,
`call()`, LSMC) ; la bibliothèque reste gelée, ils sont dans les exemples de
l'assistant.

### 8.8 Du term sheet au script : le catalogue, la comparaison de modèles, le profil de risque

**Source unique.** Les 42 scripts vivent dans
[`api/app/product_library/`](../../api/app/product_library/) : l'API les possède,
le front les lit par `web/src/shared/products/scripted.gen.json`
(`scripts/gen_product_library.py`, commité, dérive vérifiée par la CI comme
`openapi.json`). Chaque script déclare ses **termes**
(`# param: barrier = 0.60 | percent | Knock-in barrier`) et les assigne au
premier événement ; [`product_templates.py`](../../api/app/product_templates.py)
ne remplace que ces nombres, et décale les dates par semaines entières. Le
fichier reste un script lisible, identique sur la page de scripting.

**Pricing.** `POST /price/scripted-product` (produit + termes + les entrées de
pricing communes à `ScriptRequest`) rend le script et le price ; la réponse
porte le script pricé, et l'audit l'enregistre comme toute valorisation. Sur la
page pricing, 42 entrées de catalogue générées (familles « Scripts · … »), dont
les quatre fiches documentaires désormais pricées (forward-start, cliquet,
Napoléon, corridor). Le modèle de dynamique est un champ du formulaire : `auto`
par défaut, les quatre au choix.

**Comparer les dynamiques.** « Compare the dynamics » price les mêmes termes
sous Black-Scholes, vol locale, Heston et SLV, même graine, même marché :
Black-Scholes sur un ticker prend la vol implicite à la monnaie du smile stocké
à la maturité du script. Un écart n'est affiché comme tel qu'au-delà de deux
erreurs standard combinées. Sur SPY (24/09/2026), un up-and-out call
(barrière 120 %) vaut 19,4 en vol plate, 29,1 en vol locale, 34,4 en SLV.

**Long ou short quoi.** La page produits porte, pour chaque produit, le tableau
de Bouzoubaa & Osseiran : le porteur est-il long ou short chaque paramètre de
marché. **Calculé**, pas affirmé ([`risk_profile.py`](../../api/app/risk_profile.py),
`POST /price/risk-profile`) : marché de référence affiché (spot 100, vol
25 %, taux 3 %, dividende 1 %, corrélation 50 %), niveaux figés à la date de
trade (la date de strike est un fixing passé), choc de chaque paramètre et
signe de la variation ; spot (delta), convexité (gamma), vol, taux,
dividendes, corrélation, et sur un sous-jacent le **skew** (vol locale qui
décroît avec le strike contre une surface plate, même moteur) et la **vol de
vol** (ξ de Heston). Erreurs **appariées** : 8 lots de tirages communs, l'erreur
d'une variation est la dispersion de ses 8 différences ; en deçà de deux
erreurs, « not significant », en deçà de 0,01 % du prix, « negligible ». Les
produits du catalogue écrit à la main sont chiffrés de même, par leur propre
pricer.

**Simulation.** La page simulation ajoute vol locale, Heston et SLV, simulés
par les modèles mêmes du pricer (`simulate_model_paths`,
`engines/mc/path_simulation.hpp`) et calibrés sur la chaîne **stockée**
uniquement (Black-Scholes et SABR gardent leur ancien chemin, repli compris).

## 9. Tests

Conformément à [`CLAUDE.md`](../../CLAUDE.md) : des tests de **propriété**, pas
des égalités numériques.

| Test | Fichier | Propriété |
|---|---|---|
| Round-trip parser | `testScriptParser.cpp` | `parse → Debugger → parse` est un point fixe ; précédence et associativité de `^`, `-`, `and`/`or` |
| Erreurs | `testScriptParser.cpp` | script mal formé → `ScriptError` avec la bonne ligne |
| Variables | `testScriptEval.cpp` | une variable écrite à l'événement *i* est lue à *j > i* ; `else` restaure ce que `then` n'a pas écrit |
| **Parité vanille** | `testScriptParity.cpp` | script « call européen » = `bs_call` fermé à < 3 σ |
| **Parité asiatique** | `testScriptParity.cpp` | script = `SimulatableAsian` à < 3 σ, **même graine** |
| **Parité autocall** | `testScriptParity.cpp` | script = `BSAutocallMCEngine` à < 3 σ — le test qui valide vraiment le langage |
| Domaines | `testScriptDomain.cpp` | `DomainProcessor` détecte `discrete` sur un drapeau 0/1 ; `alwaysTrue` sur `1 > 0` |
| Convergence du flou | `testScriptFuzzy.cpp` | `price(eps) → price(0)` quand `eps → 0`, **monotone** ; ordre mesuré |
| Lissage du delta | `testScriptFuzzy.cpp` | sur une digitale, `delta` par différences finies est **borné** en flou et explose en dur |
| Déterminisme | `testScriptEval.cpp` | même graine, même script → bit-à-bit identique |

Les trois tests de parité sont le critère d'acceptation du lot : **si un script
reproduit `BSAutocallMCEngine` à la précision Monte-Carlo près, le langage
fait son travail.**

---

## 10. Séquencement

| Lot | Contenu | Critère d'acceptation |
|---|---|---|
| **16a** | Token, lexer, AST, parser, `Debugger` | round-trip vert sur un corpus de 20 scripts ; aucune dépendance ajoutée |
| **16b** | `VarIndexer`, `IfProcessor`, `ConstCondProcessor`, `DeflineBuilder`, `Evaluator<Real>` **dur**, `ScriptedProduct` | **parités vanille + asiatique + autocall** vertes |
| **16c** | `DomainProcessor`, `FuzzyEvaluator<T>` | convergence en `eps` et lissage du delta verts |
| **16d** | Registry, binding, route API, page front | un autocall priçable depuis le navigateur |
| **16e** | v2 du langage : `spot(i)`, `df`, `schedule`, fixings historiques | un script multi-sous-jacent price contre `BSMountainMCEngine` |

**16a et 16b constituent le livrable défendable minimal** : « j'ai un langage de
payoff, un parser, un évaluateur visiteur, et un seul moteur MC qui price
n'importe quel script — validé contre mes engines dédiés. »

---

## 11. Hors périmètre v1

- **Exercice optimal / LSMC.** Hors de la v1 ; fait depuis, voir le §14.
- **Taux et crédit.** `libor()`, `df()` et les courbes multiples attendent le
  chantier taux. La `SampleDef` a déjà les champs, ils resteront vides.
- **AAD.** Le lot livre `Evaluator<T>` templé et instancié en `Real` seulement.
  L'instanciation `Number` vient avec le [lot 17](17-aad.md) — et c'est grâce à
  [ADR-S3](#adr-s3--last-nest-pas-templé-sur-le-type-numérique) qu'elle ne
  demandera aucune modification de l'AST.
- **Suppression des engines dédiés.** Ils restent comme témoins de test. On ne
  les retire qu'après plusieurs mois de parité verte.

---

## 12. Décisions

### ADR-S1 — Lexer et parser écrits à la main

**Décision.** Aucune dépendance de parsing (ni ANTLR, ni Boost.Spirit, ni
Bison).

**Pourquoi.** La grammaire fait trente règles et le parser du livre tient en
~400 lignes lisibles. Une dépendance de génération apporterait une étape de
build, un langage de spécification à apprendre, et des messages d'erreur qu'on
ne contrôle pas — alors que la qualité des messages d'erreur est un critère du
lot. Le projet a par ailleurs une politique de dépendances minimales.

**Écarté.** *Boost.Spirit* : temps de compilation, erreurs template illisibles.
*ANTLR* : runtime C++ à vendorer, générateur Java au build.

### ADR-S2 — CRTP pour l'évaluateur, visiteur virtuel pour les passes

**Décision.** Deux mécanismes de visite : `Visitor<V>` en CRTP pour
l'évaluateur, `ConstVisitor` virtuel classique pour les passes de
pré-traitement.

**Pourquoi.** 1,5·10⁸ dispatches par pricing sur le chemin chaud contre une
poignée sur le chemin froid. Le CRTP y supprime l'indirection virtuelle et
autorise l'inlining ; sur les passes, le visiteur virtuel est plus court et
plus lisible, et son coût est nul.

**Écarté.** *`std::variant` + `std::visit`* : plus moderne, dispatch par table
de saut, mais impose un jeu de nœuds fermé dans un seul en-tête et s'éloigne du
livre — or la fidélité au livre est un objectif déclaré. À reconsidérer si le
CRTP se révèle pénible à faire évoluer.

### ADR-S3 — L'AST n'est pas templé sur le type numérique

**Décision.** `Node` et sa hiérarchie manipulent des `double` littéraux ; seul
l'`Evaluator<T>` porte `T`.

**Pourquoi.** Un script est parsé une fois et évalué des millions de fois,
potentiellement en deux types (`double` pour le prix, `Number` pour l'AAD).
Templer l'AST obligerait à reparser par type et doublerait le code généré pour
rien : la structure de l'arbre ne dépend pas du type numérique.

### ADR-S4 — `unique_ptr` pour la possession des nœuds

**Décision.** `using ExprTree = std::unique_ptr<Node>`, jamais `shared_ptr`.

**Pourquoi.** Un arbre a un propriétaire unique et une durée de vie statique
après construction. Le comptage atomique du `shared_ptr` n'apporte rien et
coûterait sur un arbre parcouru en boucle. Cohérent avec la convention
d'ownership du cœur C++.

### ADR-S5 — Le script porte des dates calendaires, pas des year-fractions

**Décision.** La syntaxe n'accepte que des dates ISO ; la conversion en `Time`
se fait à la construction du `ScriptedProduct`, via `ValuationContext`.

**Pourquoi.** C'est la raison d'être de la couche dates livrée juste avant : un
autocall se décrit par « le 15 décembre », pas par « 0,4548 ». Et ça rend le
script **indépendant de la date de valorisation** — le même texte se reprice le
lendemain sans réécriture.

### ADR-S6 — `DomainProcessor` insensible au flot en v1

**Décision.** Le domaine d'une variable est l'**union de tous** ses membres
droits d'affectation dans le script (une variable jamais affectée vaut `{0}`,
comme l'initialisation de l'évaluateur). Une condition voit ce domaine global,
pas celui qui l'atteint réellement.

**Pourquoi.** Le livre propage les domaines instruction par instruction et
unionne les branches d'un `if`. La version globale est une **sur-approximation
conservatrice** : elle peut lisser là où une analyse fine replierait
(`alwaysTrue` / `alwaysFalse`), jamais l'inverse — elle ne rend jamais `discrete`
une condition qui ne l'est pas. Suffisant pour les scripts réels, où les
drapeaux ne reçoivent que des littéraux. La version sensible au flot est un
raffinement ultérieur.

### ADR-S7 — Call spread centré, pas de widening d'intervalle

**Décision.** Le lissage d'une comparaison est le call spread centré
`clamp((x + eps)/(2 eps), 0, 1)` (ordre 2), pas la rampe unilatérale (ordre 1,
monotone). Le `Domain` n'a pas de widening : `x^y` et les formes non modélisées
retombent sur la droite réelle.

**Pourquoi.** Le call spread centré est celui du livre et converge plus vite ;
sa convergence n'est pas monotone terme à terme (l'erreur passe sous un plancher
de bruit Monte-Carlo), donc le test de [§9](#9-tests) mesure l'**ordre** dans le
régime où le biais domine plutôt qu'une décroissance stricte. Le widening
d'intervalle (abstraction de `total = total + x`) n'apporte rien tant qu'aucune
condition ne porte sur une variable accumulée.

### ADR-S8 — Le modèle est choisi pour l'utilisateur, et annoncé

**Décision.** L'API accepte `model="auto"` et en fait son défaut : le modèle est
choisi par `recommend()` à partir de l'analyse structurelle du script, annoncé
dans la réponse (`model_choice`) et enregistré dans l'audit. Les quatre modèles
restent sélectionnables à la main.

**Écart au livre.** Andreasen & Savine laissent le modèle entièrement à
l'appelant : le script décrit le produit, le modèle est fourni par ailleurs. Ce
découplage est conservé tel quel dans le cœur (`ScriptedProduct` ne sait rien du
modèle, `make_script_model` ne sait rien du script) ; le choix automatique est
une **politique** posée au-dessus, dans `model_advice.hpp` à côté de `advise()`,
qui lit la même analyse. La version précédente de ce lot écrivait « le choix
reste humain, l'outil le rend explicite » : le mainteneur a tranché pour un
choix par défaut, toujours explicite.

**Pourquoi.** Un utilisateur qui ne connaît pas les produits structurés ne sait
pas qu'une barrière dépend du smile forward et une vanille non. La règle d'un
desk — le modèle le plus simple qui capture ce dont le prix dépend, un seul
modèle par produit — se lit sur l'arbre, sans estimation numérique.

---

## 13. Bibliographie

| Sujet | Référence |
|---|---|
| Scripting, logique floue, xVA | Andreasen & Savine, *Modern Computational Finance: Scripting for Derivatives and xVA*, Wiley 2021 |
| Architecture de simulation, AAD | Savine, *Modern Computational Finance: AAD and Parallel Simulations*, Wiley 2018 |
| Le scripting en salle de marché | Andreasen & Huge, « Random Grids », *Risk*, 2011 |
| Lissage et pathwise | Glasserman, *Monte Carlo Methods in Financial Engineering*, §7.2–7.3 |
| Heston | Heston, « A Closed-Form Solution for Options with Stochastic Volatility », *RFS* 6(2), 1993 |
| Pricing COS | Fang & Oosterlee, « A Novel Pricing Method for European Options Based on Fourier-Cosine Series Expansions », *SIAM J. Sci. Comput.* 31, 2008 |
| Calibration SLV | Guyon & Henry-Labordère, « Being Particular About Calibration », *Risk*, janvier 2012 |

---

## 14. Exercice anticipé : `exercise()` et `call()` (LSMC)

**Syntaxe.** Deux conditions : `exercise(r1, …, rn)` (droit du porteur :
bermudéen, américain discrétisé, note putable, chooser) et `call(r1, …, rn)`
(droit de l'émetteur : note rappelable). Elles ne s'écrivent qu'en condition
(`if exercise(max(100 - spot(), 0), spot()) then … endIf`) ; le bloc `then`
décrit ce qui se passe à l'exercice, et le script pose lui-même un drapeau
pour ne plus rien payer ensuite. Les arguments sont les **régresseurs** de la
décision ; sans argument, les spots de la date. Un droit s'exerce une fois par
chemin (ensuite `exercise()` vaut faux), une décision au plus par date, un seul
côté par script, le même nombre de régresseurs partout.

**Algorithme** (`engines/mc/lsm.hpp`, `scripting/exercise.hpp`) — Longstaff &
Schwartz (2001) en deux passes :

1. *Pilote* sur des chemins indépendants de ceux du prix (Philox, graine
   complémentaire). Par chemin : le script sans exercice, puis une branche par
   date d'exercice atteinte, exercée à cette date. Chaque branche repart de
   l'état de l'évaluateur au début de sa date (instantané pris pendant la
   passe sans exercice), pas du début du chemin.
2. *Induction arrière* : `Y` part de la valeur sans exercice ; à chaque date,
   de la dernière à la première, régression du gain `V_ex − Y` sur un
   polynôme de degré total 3 (1 ou 2 régresseurs) ou 2 (au-delà) des
   régresseurs standardisés, QR à pivot ; là où la règle exerce (gain > 0 pour
   le porteur, < 0 pour l'émetteur), `Y = V_ex`.
3. *Prix* : le moteur générique inchangé, sur ses propres chemins, avec la
   règle figée. Tous les échantillonneurs et contrôles s'appliquent. Borne
   basse pour le porteur, sans biais d'anticipation.

Les valeurs portent tout ce que le script paie sur le chemin ; les flux
antérieurs à la date sont communs aux branches et s'annulent dans le gain.

*Later change (issues #228, #639).* At each date the regression runs only on
the pilot paths where exercising (or calling) changes the path's value, the
script-generic form of Longstaff & Schwartz's "in the money", and the rule
decides only inside the box of those paths' regressors. #228 did it for the
holder; #639 for the issuer, whose rule, fitted on every path, sat 0.08 to
0.33 (32 to 101 s.e.) above minus the exact Bermudan put on five rows of LS
Table 1. Both sides are now within 1.8 s.e. of the exact value, and the
issuer's side of a negated script is the holder's price negated.

**Mesures** (`tests/testLsm.cpp`) : put bermudéen de Longstaff-Schwartz
(S = 36, K = 40, 26 dates) à 0,8 cent sous l'arbre binomial avec le payoff en
régresseur — 5 cents avec `spot()` seul, d'où le conseil (celui de l'article)
de donner la valeur d'exercice comme régresseur ; chooser égal à la formule
de Rubinstein ; call américain sans dividende égal à l'européen ; note
rappelable < note simple < note putable.

**AAD.** La règle est ajustée une fois en double, puis la passe adjointe
différentie le prix à décision figée (argument d'enveloppe : à la frontière
optimale, la sensibilité de la décision s'annule).

**Limites.** *(The bytecode and the GPU price it since 2026-11-17, WP 26 §15
and §16.)* Pas de borne haute (Andersen-Broadie). Le pilote coûte
O(chemins × dates²) évaluations d'événements.

### ADR-S7 — Exercice anticipé comme condition du langage

- **Choix** : deux conditions `exercise()` / `call()` évaluées par une règle
  ajustée hors du script, régresseurs donnés par le script.
- **Rejeté** : un mot-clé de bloc (`callable … endCallable`) — il aurait fallu
  une seconde forme de contrôle dans l'AST pour la même sémantique qu'un `if` ;
  la régression sur les seuls spots imposée — mesurée 6 fois moins précise
  sur le put de référence ; la restriction de Longstaff-Schwartz aux chemins
  dans la monnaie — elle suppose de connaître la valeur d'exercice immédiate
  au moment de décider, ce qu'un script générique ne dit pas (d'où le
  régresseur recommandé à la place).
- **Écart au livre** : la v1 du langage (§1.2) n'a pas d'exercice ; c'est une
  extension propre au dépôt, qui ne touche ni l'AST existant ni les visiteurs
  hors du nouveau nœud `NodeExercise`.


## 15. Dividends and rates: `fwd()`, `yf()`, `fwdRate()` (2026-11-18)

The maintainer's request: the language must see dividends and rates, so that
products whose value depends on them -- an American call on a dividend payer,
a floating leg, a coupon's accrual -- are written as scripts (issue #313, the
catalog made of scripts). Three functions, each with literal dates on or
after the event date, as `df()`:

| Function | Value at the current event t | How |
|---|---|---|
| `fwd(DATE)` | the forward of the underlying for delivery on T: S e^((r - q)(T - t)) under a flat rate, S e^(-q (T - t)) / P(t, T) under stochastic rates | `NodeFwd`, a slot in the event's `SampleDef::forward_mats` / `Sample::forwards`, resolved by `ForwardLookupResolver` (`discount_lookup_resolver.hpp`); every single-asset model already filled the forwards |
| `yf(START, END)` | the year fraction by the script's day count | `NodeYf`, a constant once `DiscountLookupResolver` has set it; the bytecode and the IR see a number |
| `fwdRate(START, END)` | (df(START) / df(END) - 1) / yf(START, END) | rewritten by the parser into `df()` and `yf()`: every evaluator, the bytecode, the IR, the GPU and the adjoints already had it |

`fwd()` is how a script reads the dividend yield without a new market input:
holding the stock to T is worth fwd(T) df(T) now. The American call of the
library (`american-call.qms`) uses it for the bound that keeps an estimated
exercise rule above the European: exercising is optimal only where the payoff
beats (fwd(T) - K) df(T). Under Black-Scholes, against a 4,000-step tree: equal
to the European without dividend, 8.0935 ± 0.0054 against a European of 8.0920
at q = 4 % (the rule without the bound priced under it), 0.35 % under the tree
at q = 8 %.

Where it runs: everywhere a script runs. The tree evaluator and the bytecode
(`Op::Fwd`) read the model's forwards; the IR (`ir::Op::Fwd`, each event's
maturities in `Script::event_fwd_mats`) is bound to the path as
spot(0) e^((r - q) tau) (`ir_path.cpp`), tau in the date's data columns after
`df()`'s: the price kernels tabulate e^((r - q) tau) with the device's exp, the
risk kernels read tau and take the rate and the dividend from the thetas, so
the adjoint and the tangent differentiate them (issue #315). The interpreted
GPU kernels do not read forwards: with compilation off (`QM_SCRIPT_JIT=0`)
the GPU refuses the script and device `auto` prices it on the CPU, saying
why. In a script on several underlyings `fwd()` is the forward of spot(0),
as `spot()` is spot(0); the multi-asset models fill it, and now fill `df()`
at their flat rate too -- before this change they resized the slots without
filling them, so a multi-asset script reading `df()` read 0 on the CPU while
the GPU computed the factor. The American call of the library: 8.0935171484
on the CPU and on the GPU, the same digits.

Tests: `tests/testScriptForward.cpp` -- the forward against S0 e^(-qT), the
bytecode against the tree bit for bit, the tape's dividend and spot risks
through the forward, yf against the day count, fwdRate against
(e^(r tau) - 1) / tau, a forward-rate agreement under curve-fitted Hull-White
against P(0, S) - P(0, E)(1 + K yf) (the curve alone prices it), the American
call above the European, the refusals; `tests/gpu/testGpuForward.cpp` -- price on the GPU against the CPU
under Black-Scholes, local vol, Heston, SLV and three assets, the adjoint's
risks against the tape (the dividend risk among them), the interpreter's
refusal. The assistant's prompt documents the
three functions with two examples its tests validate against the parser.

## 16. The volatility as a regressor: `vol()` (2026-12-19, issue #691)

**The problem.** The library's American put regressed on `spot() / s0` alone.
Under a stochastic volatility the value of waiting depends on the volatility
as much as on the spot. On SPY's put under the page's Heston that rule kept
half of the early-exercise premium of weekly dates and a third of that of
daily ones, so the daily Bermudan was worth *less* than the weekly one it
contains.

**The function** (maintainer's decision, 2026-12-18). `vol()` is the model's
instantaneous volatility of the underlying at the event, on the path's state;
the product passes it explicitly: `exercise(spot() / s0, vol())`.

| Model | `vol()` |
|---|---|
| Black-Scholes; Merton, Kou | the constant sigma (the diffusion's, jumps aside) |
| local vol | sigma(S, t), the grid the next step reads |
| Heston, Bates, Heston-Hull-White | sqrt(v+) |
| SLV | L(S, t) sqrt(v+) |
| SABR | alpha F^(beta - 1) |
| rough Bergomi | sqrt(v) |
| equity with Hull-White rates | the spot's own sigma |
| several underlyings (Black-Scholes, local vol) | asset 0's, as `spot()` is `spot(0)` |
| short rates, Schwartz-Smith, the exposure engine | refused, with an error |

A historical event refuses it: no model gave the volatility of a past date. A
variable named `vol` stays a variable; only `vol(` is the function.

- **A constant regressor.** Under Black-Scholes the standardised column is
  zero and the column-pivoting QR drops it (rank threshold 1e-10): the rule and
  the price are those of the spot alone
  (`ScriptVol.AConstantVolLeavesTheRegressionAsItWas`).
- **The adjoint.** A payoff that reads `vol()` differentiates it like any other
  value (the tape on the CPU, the IR's own rules on the GPU). As a regressor it
  carries no derivative: the decision is a comparison, held fixed in the greeks
  (`ScriptVol.TheExerciseDecisionCarriesNoDerivative`).
- **Where it runs.** Tree evaluator, bytecode, IR, generated GPU kernels. The
  interpreted GPU kernels refuse it, as they refuse `fwd()` and `exercise()`.
  A script that does not call it generates the same kernel source and keeps its
  bits.

**Degree and pilot.** Feng & Oosterlee (2014, arXiv 1412.3623, §4.1) regress on
the total-degree polynomials of log-spot and variance, cross terms included,
the basis used here. A richer basis lowers the projection's error and raises
the regression's noise (their §3.3), so degree and pilot go together. Measured
with `qm_lsm_vol_bench` (1,048,576 Sobol paths, SPY's put of the issue, premium
over the European on the same points, +- 0.03 a run; means of three seeds), against the 2D PDE (400 x 200 x 400): 3.044 weekly, 3.061 daily.

| Rule | Pilot paths | Weekly | Daily |
|---|---|---|---|
| spot, degree 3 (before) | 20,000 | 1.50 | 0.93 |
| spot and `vol()`, degree 3 | 20,000 | 2.76 | 2.72 |
| | 50,000 | 2.82 | 2.81 |
| | 100,000 | 2.83 | 2.83 |
| spot and `vol()`, degree 4 | 20,000 | 2.74 | 2.72 |
| | **50,000** | **2.85** | **2.84** |
| | 100,000 | 2.87 | 2.91 |

Degree 2 stays at 2.6 whatever the pilot; degrees 5 and 6 at 200,000 paths add
nothing to degree 4 (2.94 to 2.95 weekly, 2.96 to 2.97 daily, one seed). Kept:
degree 4 on 50,000 paths, for a rule that reads `vol()` where the volatility is
a state of its own (`ISimulationModel::stochastic_vol`); every other rule keeps
degree 3 and 20,000. The daily pilot costs 9 CPU seconds against 3.5 for degree
3 on 20,000, and 18 on 100,000; a page request with greeks fitted two (the QE price
run's and the Euler risk run's) until the rule was shared, below.

**One rule for the price and its greeks** (2026-12-19). Under SLV (504 steps a
year) the two fits took a request with greeks over the 15 s engine budget. The
adjoint run now prices under the rule the price run fitted: the greeks are
those of the price shown, and the fit runs once. A run asked for its greeks
alone (`greeks_only`) fits that same rule, under QE. SPY's daily American put
of the page, 50,000 paths, two pinned cores, warm:

| | Two fits | One fit |
|---|---|---|
| SLV with greeks | 18.2 s | 10.1 s |
| Heston with greeks | 9.4 s | 5.0 s |

The price is the same to the bit. The greeks move with the rule's noise and
not on average (mean of seeds 1 to 11 and its error, against the 2D PDE
400 x 200 x 800 on the request's market):

| Delta | Two fits | One fit | Paired difference | PDE |
|---|---|---|---|---|
| SLV | -0.2881 +- 0.0009 | -0.2877 +- 0.0009 | 0.0004 +- 0.0015 | -0.2893 |
| Heston | -0.2895 +- 0.0013 | -0.2896 +- 0.0008 | -0.0001 +- 0.0012 | -0.2900 |

Set aside: factorising the dates' regressions in parallel (they do not depend
on each other), same bits, gains 4 % of a fit on two cores. A fit is 60 % paths
and script, 17 % packing, 14 % factorisations (SLV at 252 steps a year, two cores).

**The rule's noise in the greeks' errors** (2026-12-19, issue #790). The
pathwise greeks are computed with the rule held fixed, and so was their error.
But the rule is estimated too. The price is flat around the best rule, the
pathwise delta is not. SPY's daily put of the page, standard deviation of the
delta over ten seeds:

| | Pricing seeds, one rule | Ten rules, one pricing seed | Both (the page) | Error shown before |
|---|---|---|---|---|
| SLV | 0.0008 | 0.0030 | 0.0027 | 0.0012 |
| Heston | 0.0009 | 0.0025 | 0.0030 | 0.0011 |

The rule is now also fitted on eight disjoint parts of the same pilot, and the
risks computed under each on an eighth of the paths, common to all. A rule
fitted on eight times as many paths has an eighth of the variance, so the
rule's part is the groups' variance over eight, added to the pricing's
(`add_exercise_rule_error`). The price, its error and every risk keep their
values. Ten other seeds, root mean square of the error shown:

| Delta | Spread over seeds | Shown, rule held | Shown, rule counted |
|---|---|---|---|
| SLV | 0.0030 | 0.0013 | 0.0029 |
| Heston | 0.0025 | 0.0010 | 0.0029 |

Over the 52 Heston risks, the median ratio of the spread to the error goes
from 5.4 to 0.9. The one-year pillars' error is now 1.6 to 2.6 times too
large (an eighth of the pilot bends their last dates' rules more than
in proportion). One request's estimate rests on eight groups and is itself
known to about 27 %. On a weekly Bermudan put under Black-Scholes, where 400
seeds are cheap, the ratio is 1.09, 1.08 and 0.97 at 8,000, 20,000 and 50,000
paths, against 1.66, 1.72 and 1.58 with the rule held. The variance parameters' risks below Feller come from
bumped prices, whose error already agreed with their spread: unchanged.

Cost, warm, two pinned cores: SLV 10.7 to 12.7 s, Heston 5.1 to 6.0 s. This
reports the noise; it does not lower it. A larger pilot would (#782).

**What remains.** The price stays about 0.2 under the PDE (0.20 weekly, 0.22 daily),
0.4 % of it, more than the simulation's error: the bias of an estimated rule, always low. It is
the size Herrera & Paulot (2014, arXiv 1404.1180, §4.2) report for
Longstaff-Schwartz against finite differences. Before, it was 1.5 weekly and 2.1 daily. Weekly and daily are now equal within the noise;
the PDE puts 0.02 between them, less than one run's error.

On SPY's page request itself (50,000 paths, market of 2026-12-18, the page's
forward curve, daily dates; mean of seeds 1 to 3, about +- 0.09; the 2D PDE
400 x 200 x 400 on the same curve, dates and leverage):

| | Weekly, spot | Daily, spot | Weekly, `vol()` | Daily, `vol()` | PDE weekly | PDE daily |
|---|---|---|---|---|---|---|
| Heston | 41.92 | 41.26 | 43.37 | 43.46 | 43.71 | 43.75 |
| SLV | 41.77 | 41.09 | 43.25 | 43.32 | 43.67 | 43.72 |

Each seed-1 request is within two of its standard errors (0.11 to 0.18) of the
PDE; the mean of three shows the bias, 0.3 to 0.4.

Tests: `tests/testScriptVol.cpp`, `tests/gpu/testGpuVol.cpp`,
`api/tests/test_shared_exercise_rule.py`, `tests/testLsm.cpp` (`LsmRuleError`).

**Where the pilot's time goes, and two regressors tried** (2026-12-21, issue #782).
`qm_lsm_vol_bench`, the issue's put, 50,000 pilot paths, degree 4, four
threads (timers around each stage, removed after):

| Dates | Paths generated (thread-s) | Script's pilot (thread-s) | Regression (wall s, one thread) |
|---|---|---|---|
| weekly, `S, vol()` | 1.66 | 0.48 | 0.52 |
| daily, `S, vol()` | 2.44 | 2.15 | 2.65 |

The paths are a quarter of the daily pilot's CPU time, the regression's
backward induction (a pivoted QR per date, one thread) is the largest share of
its wall time on two cores. Moving the paths alone to the GPU, the issue's first
lead, would save at most ~1.2 s of the ~5 s wall on production's two cores.

A third regressor, the log-moneyness over the volatility (`log(spot()/s0)/vol()`,
the variable the Black-Scholes boundary is nearly flat in), or the European's
value `eu` (below), degree 3 (20 monomials, against 15 at degree 4 on two) or 2,
1,048,576 pricing paths, mean of seeds 1 to 3 (each +-0.03), premium over the
European:

| | Weekly | Daily |
|---|---|---|
| `S, vol()`, degree 4 | 2.849 | 2.843 |
| `S, vol(), log(S)/vol()`, degree 3 | 2.866 | 2.889 |
| `S, vol(), log(S)/vol()`, degree 2 | 2.730 | 2.786 |
| `S, vol(), eu`, degree 2 | 2.893 | 2.855 |
| `S, vol(), eu`, degree 3 | 2.808 | 2.829 |
| PDE 200 x 100 x 200 / 400 x 200 x 400 | 3.022 / 3.044 | 3.045 / 3.061 |

`eu` is the European's value as a regressor, the remedy Glasserman (2003,
§8.6.1, Tables 8.1-8.2) reports for the low estimator's bias in two dimensions
(Andersen & Broadie get nearly exact prices with it): a Black-Scholes put at the
Heston expected average variance over the remaining life, theta + (v - theta)(1
- e^{-kappa tau})/(kappa tau), written in the script with Bowling et al.'s
logistic approximation of N (a regressor need not be exact: the price stays the
value of the rule it gives). Neither regressor closes the gap: 0.01 to 0.05 of
0.2, within two errors of the mean of three seeds, for up to 2.5 times the pilot's
time with the longer script; not adopted. The PDE's own refinement moves its
premium up, not down, so the gap is the rule's, and the basis is not what limits
it at 50,000 pilot paths. The dual bound (Andersen & Broadie 2004, `lsm_dual_bound`, its control
variates on) of the `S, vol()` rule at degree 4, 2,000 outer paths x 2,000
sub-paths, seed 1, 16 threads:

| | Duality gap | Price + gap (upper bound) | PDE | Time |
|---|---|---|---|---|
| Weekly | 0.313 +- 0.019 | 47.88 | 47.76 | 184 s |
| Daily | 0.471 +- 0.028 | 48.03 | 47.78 | 1,359 s |

(price: the European 44.72 plus the premium of the table above.) The bound
brackets the PDE, and the gap is larger than the 0.2 the price misses: the
deficit is the rule's sub-optimality, within what the dual allows, not a defect
of the simulation. The gap itself is loose (the sub-simulations' noise, which
the maximum picks up, inflates it), and at 3 to 23 minutes it is a check, not a
page figure. What is left is a better rule from a larger pilot, whose cost is
the regression's backward induction as much as the paths.
`qm_lsm_vol_bench` takes the second rule's regressors as its seventh argument,
`QM_LSM_PRELUDE` statements run on each exercise date before the decision (';'
for a new line), `QM_LSM_PDE_SCALE` scales the PDE grid and
`QM_LSM_DUAL=outer,inner,threads` prints the dual bound instead of the table.

**The regression by blocks, a control, a higher degree** (2026-12-21, issue
#782). Three changes, all in `engines/mc/lsm.hpp` and
`scripting::BlockedExerciseRegression`. The rule was already fitted once for a
request's price and greeks (above): nothing to add there.

1. *The per-date regression is a TSQR* (Demmel, Grigori, Hoemmen & Langou 2012,
   SIAM J. Sci. Comput. 34(1)). Fixed blocks of 2,048 pilot paths are reduced
   to triangles by Householder reflections, 256 rows at a time, on the
   request's threads; the triangles are folded in block order and the
   column-pivoted QR runs on the last one, which has the singular values and
   the column norms of the whole matrix: the same rank threshold (1e-10) drops
   the same columns. The cut is a constant, so the bits do not depend on the
   threads. Not the normal equations, which square the condition number. The
   leaf's loops are also compiled for AVX2 without FMA: the same bits. The
   pilot writes straight into date-major arrays; the packing is gone.
   At the same rule (degree 4, 50,000 paths, daily, two pinned cores, group
   rules included): 6.6 to 4.2 s, 720 to 316 MB. The regression of one rule
   goes from about 2.7 s to 0.7 s on one thread: most of the gain is the cache, not the
   second core. The library's early-exercise scripts under Black-Scholes,
   local vol, Heston and Hull-White, 2,000 and 50,000 pilot paths, 3 seeds:
   every price the same to the bit (`qm_lsm_pilot_bench prices`), the
   coefficients within rounding.

2. *The deflated spot as a control of the regression*, where the rule reads a
   stochastic volatility on one underlying. More paths alone do not close the
   gap (below). Rasmussen ("Control Variates for Monte Carlo Valuation of
   American Options", J. Comput. Finance 9(1), 2005) proposes martingale
   controls to make the estimation of the continuation value more efficient,
   sampled at the exercise time rather than at the expiry (from the paper's abstract; its full text
   was not read). Here M(t) = S(t) / (N(t) E[S(t) / N(t)]), which the models
   keep a martingale on the grid (`deflated_spot_mean`); M(tau) - M(e), tau
   where the path stops under the rule of the later dates, has mean zero given
   the state at e. It enters the least squares times the monomials up to
   degree 2 and is then dropped. The price stays the value of a rule on
   independent paths, a lower bound: the control changes the rule only.

3. *Degree 6, lowered where few paths are in the money.* With less noise a
   richer basis pays. But far from the money the first dates have a few
   hundred paths in the money, and a full basis fits their noise: a date takes
   the largest degree that leaves 50 rows a column (the same from 10 to 200),
   the monomials left out at 0.

Premium over the European, 1,048,576 pricing paths, mean of seeds 1 to 3 (each seed
+- 0.03), Heston; PDE 3.044 weekly, 3.061 daily:

| Rule | Pilot paths | Weekly | Daily |
|---|---|---|---|
| degree 4 (before) | 50,000 | 2.849 | 2.843 |
| | 100,000 | 2.872 | 2.914 |
| | 200,000 | 2.909 | 2.936 |
| degree 4, control | 50,000 | 2.929 | 2.952 |
| degree 5, control | 50,000 | 2.975 | 2.997 |
| | 75,000 | 2.976 | 2.993 |
| | 100,000 | 2.979 | n/a |
| degree 6, control | 50,000 | 2.979 | 2.987 |
| | **55,000** | **2.988** | **2.993** |
| | 75,000 | 3.001 | n/a |
| | 100,000 | 3.007 | n/a |

The control is worth more than four times the paths. 55,000 paths is what fits
the time the 50,000 took (two pinned cores of a shared machine, two runs, rule
and group rules, daily): Heston 6.7 to 7.4 s before, 6.0 to 7.0 s now; SLV at
504 steps a year 7.9 to 8.7 s before, 7.5 s now. The other half of the gain is
spent on the larger basis (34 columns against 15).

The kept rule against the one before, same seeds, SLV being that Heston under
a skewed leverage (not the page's calibrated one):

| | PDE | Before | Now |
|---|---|---|---|
| Heston, weekly | 3.044 | 2.849 | 2.988 |
| Heston, daily | 3.061 | 2.843 | 2.993 |
| SLV, weekly | 2.887 | 2.639 | 2.824 |
| SLV, daily | 2.903 | 2.650 | 2.815 |

Other strikes (Heston, 524,288 paths, two seeds, weekly / daily). There the
rule on few rows is what matters: at 70 %, degree 6 without it gives about
0.09 daily.

| Strike | PDE | Before | Now |
|---|---|---|---|
| 70 % | 0.295 / 0.296 | 0.177 / 0.139 | 0.250 / 0.208 |
| 85 % | 0.950 / 0.957 | 0.792 / 0.698 | 0.900 / 0.835 |
| 115 % | 12.089 / 12.138 | 11.716 / 11.748 | 11.965 / 12.024 |

Andersen & Broadie's duality gap, which owes nothing to the PDE, says the same:
weekly, 2,000 x 2,000 paths, seed 1, 0.313 +- 0.019 before and 0.118 +- 0.008 now.
The daily gap was not computed again.

The rule's noise falls with it: over 16 seeds the pathwise delta (Heston, 50,000
paths) spreads by 0.0013 weekly and 0.0010 daily, against 0.0027 and 0.0025, and the
error shown (#790) follows, 0.0013 and 0.0014 against 0.0025 and 0.0031.

**What remains.** 0.06 to 0.09 of premium, 0.1 to 0.2 % of the price, about a
quarter to a third of the bias before. It is still a bias: three to five
standard errors of a three-seed mean on a million paths. It is within one
50,000-path request's error (0.11 to 0.18 on the page).

**The compound reads `vol()` too, the chooser does not need it** (same date).
`qm_lsm_pilot_bench regressors`: the library's scripts decided on `spot()` and on
`spot(), vol()`, 131,072 Sobol paths, the difference on the same points, spot
100, range over 3 seeds and strikes 90 to 110 % (each +- 0.002 to 0.005):

| | Heston | SLV |
|---|---|---|
| compound | +0.032 to +0.050 | +0.041 to +0.052 |
| chooser | -0.003 to +0.009 | -0.001 to +0.003 |

On the compound that is 0.3 % of the price struck at 90 % and 3.7 % at 110 %. On the
chooser it is noise, as it must be: the call less the put is a forward by parity, so
the choice depends on the spot alone whatever the volatility.

Tests: `tests/testBlockedRegression.cpp` (against the whole matrix's QR, rank
deficient and fewer rows than monomials included),
`ScriptVol.TheStochasticVolRuleIsTheSameBitsOnAnyThreads`.

**The paths hedged, the boundary fitted again** (2026-12-27, issue #782). What was left was
measured without the simulation's noise. A rule that differs from the PDE's at a state loses the
PDE's own gain there, so the mean of those losses along the rule's paths is its deficit
(performance difference), known to 0.001 to 0.008 on 20,000 to 60,000 paths where the premium's own
error is 0.02 on a million. The PDE is a second one, written apart from the library's (prototype,
not kept). Four changes:

1. *The paths are hedged from date to date* (Potters, Bouchaud & Sestovic, "Hedged Monte-Carlo",
   Physica A 289, 2001, arXiv cond-mat/0008147). The control was the deflated spot's move from the
   date to where the path stops, one coefficient for the whole life. Now each date's regression
   explains the move to the next date only, and what it explains is taken out of the path's value
   before the date before is regressed. The paths no exercise is fitted on are hedged too, by a
   regression of their own (degree 3, on the spot and the volatility).
2. *The variance is a second martingale*, e^{kappa t} (v - theta), exact under the QE step
   (`ISimulationModel::variance_reversion`; Euler's truncation breaks it, and it is not used
   there). After 1 and 2, 400,000 pilot paths do no better than 55,000 at degree 6: the noise is
   no longer what limits the rule, the polynomial is.
3. *A second fit near the boundary*, on the box of the paths whose first fitted gain is above
   minus a tenth of its root mean square (`kBoundaryBand`): the paths near the strike no longer bend
   the polynomial where the decision is made. The box is the one the rule already carried; the
   compiled kernels do not change. It runs where some paths reach the date with nothing to decide,
   as the American scripts do.
4. *The American put and call decide on `sqrt(vol())`*. The better rule erred on one side: too
   late, mostly at a volatility under 5 %. That costs the price next to nothing and
   shifts the pathwise delta by 0.0038, 1.3 % of it; before, early and late errors cancelled there.
   The root spreads the low volatilities out and halves the shift. The compound keeps `vol()`.

A date with too few paths in the money for a fit has no rule. It used to be fitted on every path,
and could exercise out of the money, which pays nothing and uses the right up: at a 70 % strike, up
to half the paths lost their right that way.

35,000 pilot paths instead of 55,000 keep the fit's time (a rule whose paths cannot be hedged,
under SABR, rough Bergomi or with a knock-out, keeps 55,000). With the rules of the greeks' errors, daily,
two pinned cores, median of three: Heston 3.06 to 2.97 s, SLV 3.97 to 3.57 s.

What each rule loses in the money against the PDE's, mean of four seeds (QE, 252 steps a year;
the right lost out of the money is not counted, which flatters "before" at low strikes):

| | Before | Now |
|---|---|---|
| Heston, daily, at the money | 0.117 | 0.031 |
| Heston, daily, 70 % strike | 0.030 | 0.012 |
| Heston, daily, 85 % strike | 0.067 | 0.013 |
| Heston, daily, 115 % strike | 0.152 | 0.037 |
| Heston, weekly, at the money | 0.062 | 0.026 |
| Heston, weekly, 85 % strike | 0.040 | 0.012 |
| SLV, daily, at the money | 0.145 | 0.038 |
| SLV, daily, 85 % strike | 0.097 | 0.044 |

Premium over the European, 1,048,576 pricing paths, mean of seeds 1 to 3 (about +- 0.015),
`qm_lsm_vol_bench 1048576 3 35000 0 cpu`:

| | PDE | Before | Now |
|---|---|---|---|
| Heston, weekly | 3.044 | 2.988 | 3.029 |
| Heston, daily | 3.061 | 2.993 | 3.058 |
| SLV, weekly | 2.887 | 2.824 | 2.888 |
| SLV, daily | 2.903 | 2.815 | 2.910 |

The premium itself is noisier than that loss: SLV's daily one lands above the PDE's by chance.
Low strikes, Heston, 262,144 paths, mean of seeds 1 to 4 (about +- 0.012 at 70 %, 0.02 at 85 %):

| | PDE | Before | Now |
|---|---|---|---|
| 70 %, weekly | 0.295 | 0.253 | 0.291 |
| 70 %, daily | 0.296 | 0.212 | 0.291 |
| 85 %, weekly | 0.950 | 0.897 | 0.931 |
| 85 %, daily | 0.957 | 0.856 | 0.921 |

The delta (Euler's adjoint at 504 steps, 32,768 paths, mean of 8 seeds, against the PDE's):

| | PDE | Before | Now |
|---|---|---|---|
| Heston, daily | -0.2963 | -0.2955 +- 0.0006 | -0.2947 +- 0.0004 |
| SLV, daily | -0.3093 | -0.3088 +- 0.0008 | -0.3082 +- 0.0005 |

It spreads by 0.0011 and 0.0014 from seed to seed against 0.0016 and 0.0023; the error shown, 0.0015
and 0.0016, still covers it.

Tried and dropped: more pilot paths; degree 8 (as good, twice the time); weights that favour the
boundary instead of a box; a constant added to the gain (cancels the delta's shift in one case,
overshoots in the next); one hedge regression for all the paths (a third worse, daily).

**What remains.** 0.03 to 0.04 at the money, always low, under 0.1 % of the price, and up to 0.2 % of
it at low strikes. The rule still errs on the late side, which shifts the delta by up to 0.8 %.

Tests: `ScriptVol.TheVarianceRevertsAsTheModelsClaim`, `ScriptVol.TheHedgeSteadiesTheExerciseBoundary`,
`ScriptVol.TheRuleStaysInTheMoneyAndNearItsBoundary`,
`BlockedRegression.GivesTheControlsPartApart`.
