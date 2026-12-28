# Roadmap — faire de `quant-modeling` un projet qui se démarque

> Part I (below, in French): the strategy. [Part II](#part-ii--the-upgrade-plan-product-by-product)
> (in English): the upgrade plan, product by product.

> Document de stratégie, pas de spécification. Objectif : transformer une bonne
> librairie de pricing en un projet qui fait passer un entretien quant / quant dev.
> Rédigé à partir de l'état du repo (~28 000 LOC C++20, 25 fichiers de tests, CI,
> chaîne C++ → pybind11 → FastAPI → React).

---

## 0. Où on en est (septembre 2026)

Le diagnostic du §1 est celui de départ, conservé pour mémoire : plusieurs de
ses « trous » sont comblés. État par chantier :

| Chantier | Fait | Reste |
|---|---|---|
| **0. Fondations** | Framework de calibration C++ (`ObjectiveFunction`, Levenberg-Marquardt, rapport en points de vol) ; `DayCounter`, calendriers, `Schedule` ; bootstrap de courbe ; **multi-courbe OIS / projection (WP 21)** | Interpolation monotone convexe ; cotations OIS réelles (pas de source gratuite) |
| **1. Vol stochastique** | Heston (COS « Little Heston Trap », QE d'Andersen) ; SABR + calibration ; SVI + Dupire en C++ ; **grille de Dupire élargie et lissée en T (#82)** ; **Heston calibré sur la chaîne stockée, rapide et non dégénéré (#97)**, SLV (levier par particules) ; **rough Bergomi calibré (WP 22)** : ξ0 répliqué sur le variance swap, (H, η, ρ) par Levenberg-Marquardt, modèle de script `rough_bergomi` ; le modèle est choisi pour chaque script et les dynamiques se comparent sur la page pricing | Noyau GPU du schéma hybride ; AAD sur ξ0 et H ; calibration neuronale (chantier 5, option A) |
| **2. AAD** | Lots 17a–17g (tape, check-pointing, parallèle bit-à-bit, multi-adjoints, expression templates) ; 17h : superbucket Dupire, vega par cotation d'option ; **17i : ordre 2 (adjoint bumpé du livre, adjoint sur tangent)** ; **sur GPU** : duaux (Black-Scholes, Heston) et adjoint par chemin en vol locale, égaux à la tape à l'arrondi, ×130 à ×440 | Risques SLV sur GPU |
| **3. GPU** | **Fait (WP 19, lots G0–G4).** Philox et Sobol maison (bit à bit CPU = GPU), pont brownien, scripts compilés en bytecode et exécutés sur GPU, réduction de variance générique (contrôles, stratification, importance sampling), Sobol + pont sur GPU, **deux V100 au bit près**, benchmark publié (README, `blueprint/wp/19-gpu.md` §9) : une barrière quotidienne sous vol locale passe de 169 min sur un cœur à 12,7 s sur deux V100, 2,3 s en Sobol. **Profilage Nsight Compute fait (#105, §9.1)** : kernels limités par la latence, à 25 % d'occupation (registres) | Les trois leviers mesurés au §9.1 : occupation, dispatch de l'interpréteur, gradients de l'adjoint en mémoire partagée (issue #130) |
| **4. Taux, crédit, xVA** | Hull-White / Vasicek / CIR ; **4a (WP 21) : swaps, swaptions (Bachelier, Black décalé, SABR), Hull-White ajusté à la courbe et calibré sur swaptions, bermudan par réseau validé contre QuantLib, swap et swaption dans le workbench de pricing** ; **4b crédit (WP 20)** : courbe de hazard, CDS ISDA, bootstrap, Merton calibré, page `/credit` (spreads ICE BofA, 10-K / 10-Q SEC) ; **LSMC** : exercice anticipé dans les scripts par Longstaff-Schwartz (`exercise()`, `call()`) ; **hybride equity-taux** : modèle de script `hull_white` | **4c–4d, le capstone : moteur d'exposition, collatéral et marge initiale, CVA / DVA / FVA / MVA / KVA, capital réglementaire, wrong-way risk, sensibilités CVA par AAD sur GPU** — spécifiés lot par lot dans [`blueprint/wp/23-xva.md`](../blueprint/wp/23-xva.md). Cotations CDS single-name (pas de source gratuite : courbes proxy par notation) |
| **5. ML** | — | Tout, spécifié lot par lot dans [`blueprint/wp/25-ml.md`](../blueprint/wp/25-ml.md) : differential ML (Huge & Savine, absent des options ci-dessous) d'abord, puis l'option A, puis l'option B en facultatif ; PyTorch entraîne, le C++ évalue. Lot M0 fait |

**Sur « arrêter d'ajouter des produits ».** La bibliothèque de scripts (42
produits de Bouzoubaa & Osseiran, `api/app/product_library/`) n'ajoute aucun
payoff C++ : elle sert la profondeur (choix et comparaison des modèles, profils
de risque calculés, superbucket). Elle est **gelée** : un 43ᵉ script n'aurait
pas plus de valeur qu'un 25ᵉ payoff. Ce que le langage ne sait pas encore
exprimer (quanto / composite, vol locale multi-actifs) est suivi dans
l'issue #86.

**Suite, dans l'ordre** : tous les prérequis du capstone sont levés — GPU
(chantier 3), AAD (chantier 2), LSMC, taux (WP 21), crédit (WP 20), et la
qualité des modèles calibrés (#82, #97). Le chantier suivant est donc le
**4c–4d, xVA**, découpé en lots dans [`blueprint/wp/23-xva.md`](../blueprint/wp/23-xva.md) :
métriques et formules réglementaires d'abord (sans simulation), puis le moteur
d'exposition sur un portefeuille de taux USD, le collatéral, le CVA, l'AMC par
régression, FVA / MVA / KVA, le wrong-way risk, le portage sur les deux V100 et,
pour finir, les sensibilités du CVA par AAD. Alternative plus courte : le
chantier 1c sur GPU (noyau du schéma hybride) et le 5 option A (calibration
neuronale du rough Bergomi, déjà calibré en C++ et donc prêt à fournir la
vérité terrain). Les leviers GPU de l'issue #130 se glissent entre deux lots.

---

## 1. Diagnostic de l'existant (point de départ)

### 1.1 Ce qui est déjà un atout

| Atout | Pourquoi ça compte |
|---|---|
| Architecture C++20 propre : `instruments` / `models` / `engines` / `pricers` avec registry + adapters | La séparation payoff / modèle / moteur est *exactement* le découpage d'une lib desk. C'est ce qu'un lead regarde en premier. |
| Catalogue exotique déjà large : autocall, mountain, dispersion, rainbow, variance swap, lookback, basket, barrière, digitale, asiatique | Au-dessus de la quasi-totalité des repos « pricing library » de GitHub. |
| Chaîne complète jusqu'au produit : bindings pybind11, API FastAPI (auth, portefeuille, backtest, price tape), front React | Très rare chez un candidat. Montre que tu sais livrer, pas seulement coder un pricer. |
| Réduction de variance sérieuse : Sobol + direction numbers, pont brownien, control variates, stratification, importance sampling | C'est du contenu technique réel, pas du cosmétique. |
| Local vol / Dupire calibré sur données de marché réelles (`api/app/local_vol/`) | La partie « données sales » est celle que tout le monde évite. |
| `core/platform.hpp` déjà pensé pour nvcc (`QM_HOST_DEVICE`) et kernels isolés | Le portage GPU est à portée : le design est déjà bon. |

### 1.2 Les trous qui coûtent cher

| Trou | Conséquence |
|---|---|
| **Aucune vol stochastique** (ni Heston, ni SABR, ni rough vol) | Rédhibitoire. « Surface de vol » sans modèle stochastique ne tient pas trente secondes en entretien. |
| **Aucun framework de calibration** en C++ (pas d'optimiseur, pas d'objective function) | Un modèle non calibré n'est pas un modèle. C'est le point n°1 de ta propre checklist `todo.md`, section 5. |
| **AAD non implémenté** | `engines/mc/greeks.hpp` = différences finies centrées. Le AAD est *préparé* (macros, commentaires « foundation for AAD »), pas écrit. À corriger avant de l'écrire sur le CV. |
| **Les deux V100 ne servent à rien** | Zéro fichier `.cu`. C'est le plus gros levier de différenciation inexploité du projet. |
| **Pas de LSMC / Bermudéen Monte-Carlo** | Bloque l'américain MC, les autocalls avec exercice optimal, et surtout le xVA. |
| **Courbes : une seule `DiscountCurve`, pas de bootstrap, pas de multi-courbe** | Bloque swaps / swaptions, donc bloque xVA. |
| **Pas de crédit** (hazard rate, CDS, survie) | Prérequis direct du CVA. |
| **`README.md` = 16 octets** | Trente secondes de lecture décident si un recruteur clone ou ferme l'onglet. Aujourd'hui il ferme. |

---

## 2. La thèse : sur quoi se différencier

Il existe des centaines de « j'ai écrit un pricer Black-Scholes ». Il en existe très peu
qui tiennent les **trois** axes suivants en même temps :

```
   Numérique stochastique          ×          C++ haute performance          ×          Machine learning
   (Heston, rough vol, LSMC)                  (AAD, CUDA multi-GPU)                     (deep hedging, calib neuronale)
```

C'est *ton* intersection : tu viens du ML, tu as appris le calcul stochastique, tu écris
du C++ propre, et tu as deux V100. Personne ne va te battre sur « j'ai plus de produits
dans mon catalogue ». Tout le monde peut être battu sur « j'ai un moteur MC GPU avec
greeks adjoints qui calcule un profil d'exposition CVA ».

**Corollaire important : arrête d'ajouter des produits.** Le 25ᵉ payoff exotique
n'ajoute rien au CV. La profondeur sur trois sujets bat la largeur sur vingt.

---

## 3. Les chantiers, par ordre de priorité

### Chantier 0 — Fondations (2 à 3 semaines) · *prérequis, pas optionnel*

Sans ça, les chantiers 1 à 4 sont impossibles à faire proprement.

**Framework de calibration**
- Interface `ObjectiveFunction` : `residuals(params) -> vector<Real>`, bornes explicites.
- Optimiseurs : Levenberg-Marquardt (le workhorse des calibrations de smile) et
  Nelder-Mead ou Differential Evolution pour les cas non convexes.
- Poids par vega (on calibre en prix mais on pondère par sensibilité, sinon les ailes
  écrasent l'ATM), graine fixée, calibration reproductible.
- Rapport de calibration : RMSE en vol implicite (en points de vol, pas en prix),
  pire point, temps, nombre d'itérations.

**Infrastructure de marché**
- Conventions : `DayCounter` (ACT/360, ACT/365F, 30/360), `Calendar`,
  `BusinessDayConvention`, génération de `Schedule`.
- Bootstrap de courbe multi-instruments (dépôts → futures/FRA → swaps).
- Multi-courbe : courbe d'actualisation OIS/SOFR ≠ courbe de projection forward.
  C'est le standard post-2008 ; ne pas l'avoir date immédiatement le projet.
- Interpolation en forward instantané monotone, avec test de non-arbitrage.

**Ce qu'on te demandera en entretien**
> Pourquoi actualise-t-on à l'OIS un swap collatéralisé ? Que devient la courbe de
> projection ? Pourquoi interpoler sur les forwards plutôt que sur les taux zéro ?

---

### Chantier 1 — Volatilité stochastique et surface (5 à 7 semaines) · **priorité maximale**

C'est le trou le plus visible et le plus pénalisant.

**1a. Heston**
- Pricing semi-analytique par Fourier. Deux implémentations à connaître :
  Carr-Madan (FFT) et **la méthode COS de Fang & Oosterlee** — cette dernière est
  plus rapide et plus stable, c'est celle qu'il faut pour calibrer.
- Le piège classique : la **discontinuité du logarithme complexe** dans la fonction
  caractéristique. Utiliser la formulation « Little Heston Trap » d'Albrecher et al.,
  sinon la calibration diverge sur les maturités longues.
- Simulation Monte-Carlo : **schéma QE d'Andersen** (Quadratic Exponential).
  L'Euler naïf sur le processus de variance produit des variances négatives et un
  biais massif dès que la condition de Feller (2κθ > ξ²) n'est pas respectée —
  et elle ne l'est presque jamais sur les paramètres calibrés en pratique.
- Validation : reproduire les valeurs de référence publiées (Albrecher et al. 2007,
  Andersen 2008) à 1e-6 près.

**1b. SABR**
- Formule de Hagan pour la vol implicite, **et** sa correction : l'expansion originale
  produit des densités négatives en strikes bas, ce qui est le problème central des
  taux bas. Implémenter au minimum la version arbitrage-free de Hagan (2014)
  ou l'approche de Obłój.
- Usage : smile de taux (caps/floors, swaptions), et interpolation de smile equity.

**1c. Rough Bergomi** — *le différenciateur*
- Vol rugueuse : H ≈ 0.1, mémoire longue, reproduit la pente ATM en T^(H−1/2)
  que ni Heston ni la local vol ne capturent.
- **Schéma hybride de Bennedsen-Lunde-Pakkanen** pour simuler le mouvement brownien
  fractionnaire de façon efficace.
- C'est un sujet de recherche actif (Gatheral, Jaisson, Rosenbaum, « Volatility is
  rough », 2018) et **c'est extrêmement coûteux en calcul** — donc c'est le candidat
  parfait pour les chantiers GPU et calibration neuronale ci-dessous. Les trois se
  renforcent.

**1d. Objet surface de vol propre**
- `VolSurface` avec `vol(T, K)`, construite à partir de quotes de marché.
- **Paramétrisation SVI** (Gatheral) par tranche de maturité, avec les conditions
  de non-arbitrage : butterfly (densité positive) et calendar spread (variance
  totale croissante en T).
- Aujourd'hui la construction de surface est en Python (`api/app/local_vol/`) ;
  la faire remonter en C++ rend la lib autonome.

**Ce qu'on te demandera en entretien**
> Pourquoi l'Euler explose-t-il sur Heston ? Que fait le QE ? Qu'est-ce que la
> condition de Feller et pourquoi on s'en moque en pratique ? Pourquoi la local vol
> donne-t-elle une mauvaise dynamique forward du smile alors qu'elle recale
> parfaitement les vanilles d'aujourd'hui ? Qu'apporte la vol rugueuse ?

---

### Chantier 2 — AAD réel (4 à 5 semaines) · **le plus fort signal technique**

C'est le sujet qui sépare un candidat « a lu des livres » d'un candidat « peut
contribuer à une lib de production ». Référence : Antoine Savine, *Modern
Computational Finance: AAD and Parallel Simulations*.

**Ce qu'il faut construire**
- Un type `Number` avec surcharge d'opérateurs qui enregistre les opérations sur
  une **tape** (bande d'enregistrement) : mode adjoint / reverse.
- Tape par thread, allocation par blocs, pas d'allocation dynamique dans la boucle
  chaude (cohérent avec ta section 8 de `todo.md`).
- **Checkpointing** : sur un MC à 1M chemins × 250 pas, la tape complète ne tient pas
  en mémoire. Il faut enregistrer par chemin et rembobiner, ou faire du checkpointing
  par blocs de temps.
- Propagation vers les **paramètres de marché** et pas seulement les paramètres du
  modèle : c'est le passage des « greeks modèle » aux « greeks marché », qui demande
  de différentier à travers la calibration (théorème des fonctions implicites, ou
  matrice jacobienne de la calibration inversée).

**La démonstration qui frappe**
Un tableau comparant, pour un panier à 50 sous-jacents (donc ~50 deltas + 50 vegas +
corrélations) :

| Méthode | Coût relatif à un pricing | Précision |
|---|---|---|
| Bump-and-reprice, différences centrées | ~2 × N_params (≈ 200×) | Bruit MC amplifié par 1/h |
| AAD (mode adjoint) | ~3 à 5× | Exacte à la précision machine sur le path |

Ce ratio — **toutes les sensibilités pour quelques fois le prix, indépendamment de
leur nombre** — est le résultat central du sujet. C'est un excellent point de README.

**Ce qu'on te demandera en entretien**
> Pourquoi le mode adjoint coûte-t-il O(1) en nombre de paramètres et le mode tangent
> O(N) ? Comment gères-tu la mémoire de la tape sur un MC long ? Comment
> différentie-t-on un payoff discontinu (digitale, barrière) — pourquoi le pathwise
> échoue-t-il et que fait-on (lissage, likelihood ratio, ou combinaison) ?

*Note : ton lissage de digitales et tes probabilités de survie de barrière
(commit « Phase 3 smoothing ») sont précisément la brique qui rend le pathwise
applicable. C'est déjà fait, il faut le connecter.*

---

### Chantier 3 — Monte-Carlo GPU sur les deux V100 (4 à 6 semaines)

Tu as un actif matériel que presque aucun candidat n'a. Ne pas l'utiliser est un
gâchis pur.

**Pourquoi la V100 est particulièrement pertinente ici**
- Ratio FP64:FP32 de **1:2** (≈ 7,8 TFLOPS en double précision). C'est une carte de
  calcul scientifique, contrairement aux GeForce où le FP64 est bridé à 1:32 ou 1:64.
  Un MC de pricing en `double` y tourne réellement vite — argument technique concret
  et vérifiable à mettre dans le README.
- Compute capability 7.0 (`sm_70`), Tensor Cores FP16 disponibles pour la partie ML.
- 16 GB × 2 : largement assez pour des tableaux de chemins par blocs et pour
  l'entraînement des réseaux du chantier 5.

**Plan de portage**
1. `cuRAND` pour la génération : `MRG32k3a` ou `Philox` pour le pseudo-aléatoire,
   `scrambled Sobol` pour le QMC — tu as déjà tes direction numbers, il faut décider
   entre les tiens et ceux de cuRAND et documenter le choix.
2. Génération de chemins dans le kernel, payoff appliqué **sur place** : on ne
   rapatrie jamais les chemins en mémoire hôte, seulement les accumulateurs.
3. Réduction hiérarchique (warp shuffle → shared memory → grid) pour la moyenne
   et la variance. Attention à la stabilité numérique : accumulation de Welford ou
   Kahan, pas une somme naïve sur 10⁸ termes.
4. **Multi-GPU** : découpage du flux QMC par blocs disjoints de la séquence Sobol
   (surtout pas la même sous-séquence sur les deux cartes), un stream par carte,
   réduction finale sur l'hôte. Le point délicat et intéressant : **garantir la
   reproductibilité bit-à-bit** indépendamment du nombre de GPU. C'est une vraie
   exigence de desk (contrôle des risques doit pouvoir rejouer un chiffre).
5. Occupancy et coalescence : layout des chemins en structure-of-arrays.

**Le livrable qui compte : un benchmark honnête**
Un tableau CPU mono-thread / CPU multi-thread / 1 V100 / 2 V100, avec chemins par
seconde, erreur standard atteinte, et temps pour une erreur cible fixée. Un speedup
annoncé sans erreur standard associée ne vaut rien — la bonne métrique est
**« temps pour atteindre une erreur de 1e-4 »**, pas « chemins par seconde ».

**Ce qu'on te demandera en entretien**
> Qu'est-ce qui limite ton kernel, la bande passante mémoire ou le calcul ? Comment
> assures-tu que deux GPU ne consomment pas les mêmes nombres quasi-aléatoires ?
> Pourquoi la réduction en float naïve est-elle dangereuse à 10⁸ chemins ?

**Fait (WP 19, septembre 2026)** — conception, mesures et décisions dans
[`blueprint/wp/19-gpu.md`](../blueprint/wp/19-gpu.md). Ce qui a différé du plan
ci-dessus, et pourquoi :
- **Pas cuRAND** : Philox et Sobol (directions Joe-Kuo, jusqu'à 21 201
  dimensions) écrits dans le dépôt, pour que le CPU et le GPU tirent les mêmes
  bits — c'est ce qui fait du CPU l'oracle du GPU (ADR-G2, G3).
- **Pas de tableaux de chemins** : chaque chemin est une fonction pure de (graine,
  indice) ; seuls les accumulateurs remontent. Les deux cartes se partagent des
  **blocs logiques** d'indices, et l'ordre des additions est fixé par les
  indices : 1 GPU = 2 GPU au bit près, vérifié (ADR-G5).
- **Au-delà du plan** : les scripts compilés en bytecode et exécutés sur GPU,
  l'AAD sans tape sur GPU (duaux, adjoint par chemin), la réduction de variance
  générique mesurée technique par technique, et le brouillage d'Owen évalué sur
  toute la bibliothèque puis écarté (le verdict change de sens avec le nombre de
  points).
- Réponses aux trois questions : les kernels de prix ne lisent que de petites
  tables en cache et sont limités par le calcul FP64 (mesuré au lot G0 ; le
  profilage fin attend l'accès aux compteurs, issue #105) ; les nombres ne se
  chevauchent pas parce qu'un tirage est une fonction de son indice de chemin, et
  les cartes se partagent des plages d'indices disjointes ; la réduction est un
  Welford fusionné par la formule de Chan, dans un arbre fixe.

---

### Chantier 4 — Taux, crédit, puis xVA (8 à 10 semaines) · **le capstone**

C'est ton objectif déclaré et c'est le bon : le xVA est le point de convergence de
tout le reste. Il ne peut pas être fait en premier, mais il justifie tous les
chantiers précédents.

**4a. Prérequis taux (3 semaines)**
- Swaps vanille, avec legs et cashflows propres (ta section 2 de `todo.md`).
- Swaptions : Black, Bachelier (**indispensable en taux bas / négatifs**, où le
  lognormal n'a pas de sens), SABR pour le smile.
- Hull-White calibré sur une grille de swaptions — tu as déjà le modèle, il manque
  la calibration (chantier 0).

**4b. Prérequis crédit (2 semaines)**
- Courbe d'intensité de défaut (hazard rate) constante par morceaux.
- Bootstrap depuis des spreads CDS de marché.
- Probabilités de survie et de défaut, avec recovery rate.

**4c. Moteur d'exposition (3 semaines)**
- Simulation jointe de tous les facteurs de risque d'un portefeuille, sur une grille
  de dates futures (typiquement mensuelle jusqu'à 30 ans).
- Repricing du portefeuille à chaque date × chaque chemin. **C'est ici que le GPU
  du chantier 3 devient indispensable** : c'est un problème à 10⁴–10⁶ repricings
  imbriqués, c'est exactement ce que les desks font tourner la nuit.
- Pour les produits sans forme fermée à une date future : **LSMC (Longstaff-Schwartz)**
  comme proxy de pricing conditionnel. Tu as besoin du LSMC de toute façon pour le
  bermudéen — mutualiser.
- Profils : EE (Expected Exposure), EPE, ENE, PFE à 95% / 99%.
- **Netting sets** et collatéral CSA : seuil, MTA, période de marge (MPoR).
  Sans netting, un calcul de CVA est faux d'un ordre de grandeur.

**4d. Les ajustements (2 semaines)**
- **CVA** : perte attendue sur défaut de la contrepartie.
- **DVA** : le symétrique sur ton propre défaut (et la discussion sur son caractère
  discutable comptablement — bonne question d'entretien).
- **FVA** : coût de financement du collatéral non rémunéré.
- **MVA** : coût de financement de la marge initiale (SIMM).
- **Wrong-way risk** : corrélation entre exposition et défaut. C'est le sujet
  difficile et celui qui montre que tu as compris, pas seulement implémenté.

**Le bouquet final : CVA + AAD**
Calculer les **sensibilités du CVA** (à chaque point de courbe, chaque spread CDS,
chaque vol) par mode adjoint. Un desk XVA a des milliers de sensibilités à sortir
quotidiennement ; le bump-and-reprice y est physiquement impossible. C'est
littéralement le cas d'usage industriel qui a fait adopter le AAD en banque.

Si tu ne dois faire qu'**une** chose remarquable dans ce projet, c'est celle-là :
*un profil d'exposition CVA calculé sur GPU avec ses sensibilités par AAD*.

---

### Chantier 5 — La couche ML (3 à 5 semaines par sujet) · **ton avantage comparatif**

Ne pas faire les trois. En choisir **un**, le faire bien, savoir le défendre.

**Option A — Calibration neuronale** *(meilleur rapport valeur/effort)*
- Référence : Horvath, Muguruza, Tomas, *Deep Learning Volatility* (2019).
- Principe : un réseau apprend l'application `paramètres du modèle → surface de vol
  implicite`, hors ligne, sur des millions d'échantillons générés par ton moteur MC.
  Ensuite la calibration devient une inversion de ce réseau, en millisecondes au lieu
  de minutes.
- **Pourquoi c'est le bon choix ici** : ça branche directement sur le chantier 1,
  ça rend le rough Bergomi calibrable (sinon c'est trop lent pour être utilisable),
  ça consomme le GPU pour générer les données *et* pour entraîner, et ça met en
  valeur ton profil ML sur un problème authentiquement financier.
- Le point de rigueur : montrer que l'erreur du réseau reste **sous le bid-ask du
  marché**. Un réseau précis à 0,5 point de vol est inutile si le spread est de
  0,2 point.

**Option B — Deep hedging** *(le plus spectaculaire)*
- Référence : Buehler, Gonon, Teichmann, Wood (2019).
- Principe : au lieu de couvrir par le delta du modèle, un réseau apprend
  directement la politique de couverture qui minimise un risque (CVaR, entropique)
  **sous coûts de transaction et contraintes de liquidité** — c'est-à-dire dans le
  monde où le delta-hedging théorique n'est pas optimal.
- Démonstration : comparer P&L de couverture delta-BS vs deep hedging sur une barrière,
  en présence de coûts. Le réseau doit apprendre à sous-couvrir près de la barrière.
- Attention : c'est le sujet le plus « joli » mais le plus facile à faire
  superficiellement. Il faut une vraie fonction d'utilité et une vraie analyse de
  distribution de P&L, pas juste une courbe de loss qui descend.

**Option C — Deep Optimal Stopping / Deep BSDE**
- Références : Becker, Cheridito, Jentzen (2019) ; Han, Jentzen, E (2018).
- Pour le bermudéen en grande dimension, là où Longstaff-Schwartz s'effondre
  (régression polynomiale sur 50 sous-jacents = malédiction de la dimension).
- Bon complément au chantier 4 (exposition future de produits callables).

**Le piège à éviter absolument.** Un jury de quants est *sceptique* par défaut sur le
ML en finance. Ce qui te sauve : toujours comparer au benchmark classique, montrer
où le ML gagne **et où il perd**, et donner des barres d'erreur. Un candidat qui dit
« mon réseau bat Black-Scholes » sans intervalle de confiance perd le poste ;
un candidat qui dit « mon réseau égale le semi-analytique à 3e-4 près en 1/1000ᵉ du
temps, et voici où il se dégrade » le décroche.

---

## 4. Ce qui transforme un projet étudiant en projet crédible

À travail égal, c'est ça qui fait la différence. Ça vaut plus que deux produits de plus.

**Validation contre des références externes**
- Comparaison systématique à **QuantLib** sur tout ce qui existe des deux côtés,
  avec les écarts publiés dans le repo.
- Reproduction des valeurs de référence des articles fondateurs (Heston, QE d'Andersen,
  Longstaff-Schwartz table 1).
- Un test qui échoue si l'écart dépasse la tolérance : la validation doit être dans la
  CI, pas dans un notebook.

**Tests de convergence, pas seulement de valeur**
- Vérifier les **ordres de convergence** : Euler faible 1, fort 1/2 ; Milstein fort 1.
  Un test qui mesure la pente en log-log est bien plus convaincant qu'un test d'égalité.
- Convergence de grille PDE (Crank-Nicolson en O(Δt²) — et savoir pourquoi il oscille
  sur un payoff discontinu, et pourquoi on démarre par des pas Rannacher).
- Décroissance de l'erreur MC en 1/√N, et gain effectif du QMC.

**Parités et bornes de non-arbitrage comme tests**
- Put-call parity, put-call symmetry, bornes de monotonie et de convexité en strike,
  in + out = vanille pour les barrières, croissance de la variance totale en maturité.
  Ce sont des tests gratuits, très discriminants, et ils montrent que tu penses en
  financier et pas seulement en développeur.

**Benchmarks reproductibles**
- `google-benchmark` est déjà là ([benchmarks/](benchmarks/)). L'étendre.
- Publier un tableau chiffré avec le matériel exact (CPU, 2× V100 16 GB, versions).
- Métrique : **temps pour atteindre une erreur cible**, jamais « chemins/seconde » seul.

**Le README** — *l'action la plus rentable de toute la liste*

Il fait aujourd'hui 16 octets. C'est le seul fichier dont on est certain qu'un
recruteur l'ouvrira. Il doit contenir, dans cet ordre :
1. Une phrase qui dit ce que c'est et ce qui est notable.
2. **Les résultats chiffrés** (tableau de benchmark, écarts de validation vs QuantLib,
   ratio de coût AAD vs bump).
3. Un exemple de code de dix lignes qui price quelque chose.
4. L'architecture en un schéma.
5. Les références bibliographiques implémentées.
6. Les limites connues, assumées explicitement.

Le point 6 compte plus qu'on ne croit : un README qui dit « le QE d'Andersen est
implémenté mais je n'ai pas traité le cas κ→0 » inspire nettement plus confiance
qu'un README qui ne promet que des succès.

---

## 5. Séquencement proposé sur six mois

| Période | Chantier | Livrable vérifiable |
|---|---|---|
| Mois 1 | Chantier 0 : calibration + conventions + bootstrap multi-courbe | Calibration Hull-White sur swaptions, RMSE publié |
| Mois 1–2 | Chantier 1a/1b : Heston (COS + QE) et SABR | Valeurs de référence Albrecher/Andersen reproduites, surface calibrée sur données réelles |
| Mois 2–3 | Chantier 2 : AAD | Tableau coût AAD vs bump sur panier 50 actifs |
| Mois 3–4 | Chantier 3 : portage CUDA, puis multi-GPU | Benchmark 1 vs 2 V100, reproductibilité bit-à-bit démontrée |
| Mois 4 | Chantier 1c : rough Bergomi (schéma hybride) sur GPU | Pente ATM en T^(H−1/2) retrouvée numériquement |
| Mois 4–5 | Chantier 5 option A : calibration neuronale du rough Bergomi | Calibration en millisecondes, erreur sous le bid-ask |
| Mois 5–6 | Chantier 4 : crédit → exposition → CVA, puis sensibilités CVA par AAD | Profils EE/PFE sur portefeuille de swaps nettés, greeks CVA adjoints |

**Ordre non négociable** : chantier 0 avant 1 (rien ne se calibre sinon), 2 et 3 avant 4
(le xVA sans GPU ni AAD reste un jouet), LSMC avant 4c.

---

## 6. Utilisation concrète des deux V100

| Usage | Charge | Pourquoi ces cartes conviennent |
|---|---|---|
| MC de pricing en double précision | Vanilles, exotiques, paniers | FP64 à 1:2 — rare et déterminant |
| Moteur d'exposition xVA | 10⁴–10⁶ repricings imbriqués | Massivement parallèle, l'usage industriel type |
| Rough Bergomi | Schéma hybride, très coûteux | Devient praticable uniquement sur GPU |
| Génération du dataset de calibration neuronale | Millions de surfaces simulées | Le goulot est la génération, pas l'entraînement |
| Entraînement des réseaux (chantier 5) | Deep hedging / calibration | Tensor Cores FP16, 32 GB cumulés |

Deux cartes plutôt qu'une, c'est aussi ce qui rend le sujet **multi-GPU** légitime :
partitionnement de la séquence quasi-aléatoire, réduction déterministe, scaling mesuré.
Le sujet a bien plus de valeur que le simple facteur deux de performance.

---

## 7. Ce qu'il ne faut pas faire

- **Ajouter des produits.** Tu en as déjà plus que nécessaire. Le rendement marginal
  est nul, et ça donne l'impression d'un catalogue plutôt que d'une compétence.
- **Empiler des modèles sans en calibrer aucun.** Un Heston non calibré vaut moins
  qu'un Black-Scholes calibré.
- **Annoncer l'AAD sur le CV avant de l'avoir écrit.** L'état actuel, c'est du
  bump-and-reprice avec des macros préparatoires. La question tombera en entretien,
  et il vaut mieux qu'elle tombe sur du code qui existe.
- **Faire du ML pour faire du ML.** Chaque brique ML doit être comparée à sa
  référence classique, avec barres d'erreur, et le cas où elle perd doit être
  documenté.
- **Négliger le README et les benchmarks** au profit du code. À ce stade du projet,
  la valeur marginale d'une heure de README dépasse celle d'une heure de code.

---

## 8. Bibliographie de travail

| Sujet | Référence |
|---|---|
| AAD | Savine, *Modern Computational Finance: AAD and Parallel Simulations*, Wiley 2018 |
| Vol stochastique, smile | Gatheral, *The Volatility Surface*, Wiley 2006 |
| Heston par Fourier | Fang & Oosterlee, « A Novel Pricing Method... COS », 2008 ; Albrecher et al., « The Little Heston Trap », 2007 |
| Simulation de Heston | Andersen, « Efficient Simulation of the Heston Stochastic Volatility Model », 2008 |
| SABR | Hagan et al., « Managing Smile Risk », 2002 ; « Arbitrage-free SABR », 2014 |
| Vol rugueuse | Gatheral, Jaisson, Rosenbaum, « Volatility is Rough », 2018 ; Bennedsen, Lunde, Pakkanen (schéma hybride), 2017 |
| Monte-Carlo | Glasserman, *Monte Carlo Methods in Financial Engineering*, Springer 2003 |
| Taux | Andersen & Piterbarg, *Interest Rate Modeling*, 3 volumes |
| xVA | Green, *XVA: Credit, Funding and Capital Valuation Adjustments* ; Gregory, *The xVA Challenge* |
| Deep hedging | Buehler, Gonon, Teichmann, Wood, « Deep Hedging », 2019 |
| Calibration neuronale | Horvath, Muguruza, Tomas, « Deep Learning Volatility », 2019 |
| Arrêt optimal par réseaux | Becker, Cheridito, Jentzen, « Deep Optimal Stopping », 2019 |

---

## 9. Résumé en une phrase

Le projet a déjà la largeur ; il lui manque la profondeur sur trois axes —
**vol stochastique calibrée**, **greeks adjoints**, **Monte-Carlo GPU** — qui
convergent naturellement vers un capstone xVA. C'est cette convergence, et non le
nombre de produits, qui rend le projet difficile à ignorer sur un CV.

---

# Part II — The upgrade plan, product by product

(Formerly `etc/ROADMAP.md`, merged here by issue #378 C2: two files whose
names differ only by case collide on a case-insensitive file system. Part I
above is the strategy, this part the per-derivative technical plan; section
numbers below are this part's own, e.g. "Part II §1.1".)

Goal: evolve the library from a "learning" codebase into a high-performance pricing library featuring
**QMC (Sobol)**, **variance reduction** (antithetic, control variates, stratified sampling, importance
sampling), **AAD greeks**, and **CUDA Monte Carlo** on 2× V100 — plus modern C++ (templates,
memory alignment, devirtualized hot loops).

---

### 0. Current State (audit summary)

| Area | Today | Gap |
|---|---|---|
| RNG | PCG32 + Box-Muller, antithetic wrapper | No Sobol/QMC, no Brownian bridge, Box-Muller not vectorizable (branchy, stateful) |
| Variance reduction | Antithetic only | No control variates, no stratification, no importance sampling, no moment matching |
| Greeks | Pathwise delta, LRM vega/rho, FD gamma/theta with CRN | No AAD; FD requires many reprices; pathwise delta noisy for discontinuous payoffs |
| Hot loops | `vol.value(S,t)` virtual call per step per path; some per-request allocations | Devirtualize via templates/CRTP; pre-allocate; SoA layouts; alignment |
| Build | `-g` only, no `-O3`, no CUDA | Add Release presets, `-O3 -march=native`, CUDA toolchain |
| Parallelism | Single-threaded MC | CPU threading (per-stream PCG already supports it), then CUDA |

---

### 1. Cross-Cutting Infrastructure (build once, reuse everywhere)

These are the shared components every instrument section below refers to.

#### 1.1 QMC: Sobol sequences
- **Sobol generator** (Joe–Kuo direction numbers, up to ~21201 dimensions) with **scrambling**
  (Owen or random digit shift) so we get error bars back (randomized QMC, e.g. 32 independent shifts).
- **Inverse-normal transform** (Acklam/Beasley-Springer-Moro) instead of Box-Muller —
  required for QMC (preserves low-discrepancy structure) and branch-free, hence SIMD/CUDA friendly.
- **Dimension budget**: dimension = `n_steps × n_assets` (+1 per digital/barrier decision if smoothing needs it).
- **Effective-dimension reduction**:
  - **Brownian bridge** path construction: first Sobol coordinates drive the terminal value,
    subsequent ones refine — concentrates variance in the leading (well-distributed) dimensions.
  - **PCA construction** as an alternative for multi-asset (spectral decomposition of covariance).
- API: an `IPathGenerator`-style *compile-time* concept:
  ```cpp
  template <class Gen>
  concept GaussianSource = requires(Gen g, std::span<double> out) { g.fill(out); };
  // PseudoRandomSource<Pcg32>, SobolSource<BrownianBridge>, AntitheticSource<...>
  ```
  Engines become templates over the source → zero virtual calls in path generation.

#### 1.2 Variance-reduction toolkit
- **Antithetic variates** — keep, but restructure as a path-level transform (not RNG-level state) so
  it composes with Sobol (antithetic is redundant with scrambled Sobol; must be selectable per run).
- **Control variates (CV)** — generic accumulator:
  `Y_cv = Y − β (X − E[X])`, with `β` estimated on a pilot batch (or analytically = Cov/Var),
  one or multiple controls (multi-CV via small OLS solve with Eigen).
- **Stratified sampling** — stratify the *terminal* Gaussian (or the first Brownian-bridge coordinate):
  split N paths into M equiprobable strata of Z_T, sample uniformly within strata
  (proportional allocation first; optimal Neyman allocation as a refinement).
- **Importance sampling (IS)** — Girsanov drift shift: simulate under drift `μ + θσ`, weight each
  path by the Radon–Nikodym likelihood ratio `exp(−θ Z − θ²T/2)` (per-step version for path-dependent).
  θ chosen by:
  - closed form for vanilla-like payoffs (shift so the payoff region is centered), or
  - a cheap pilot optimization (minimize second moment over θ — 1-D Brent search).
- **Moment matching** (cheap, optional): rescale sampled normals to exact mean 0 / var 1 per batch.
- **Conditional Monte Carlo** — analytic conditional expectation of the last step (used for barriers
  and digitals; see per-instrument sections).

#### 1.3 AAD (adjoint algorithmic differentiation)
- Tape-based operator-overloading `Number` type (Savine-style, matching the book you'll study):
  - `Tape` with block memory pool (aligned arena, no per-node allocation),
  - `Number` records ops (adjoint = local derivative), reverse pass gives **all** sensitivities
    (delta, vega per point of vol surface, rho, dividend sensitivity) in **O(1) extra cost per path**.
  - Checkpointing per path: tape is rewound each path → constant memory.
- Engine templating: MC engines templated on scalar type `T ∈ {double, Number}` — the same code
  produces price (double) and greeks (Number). This is the main motivation for template refactor.
- **Smoothing for discontinuous payoffs** (digitals, barriers, autocall triggers): AAD needs
  a.e.-differentiable payoffs → replace indicators with tight call-spreads / sigmoid with width `ε ~ σS√dt`,
  or use conditional expectations (preferred, unbiased).
- Deliverables: `utils/aad/{tape.hpp, number.hpp}` + `T`-templated payoffs/models.

#### 1.4 CUDA backend (2× V100)
- **Design**: one kernel per (instrument family × model), one **path per thread**, blocks of 256,
  grid sized to saturate 80 SMs; multi-GPU = split paths across devices, reduce on host.
- **RNG on device**: cuRAND **Philox4x32-10** (counter-based → no state transfer, perfectly
  reproducible per path index) — matches CPU results when we add a CPU Philox for cross-checking.
  Sobol: cuRAND `CURAND_DIRECTION_VECTORS_32` scrambled Sobol.
- **Memory**: SoA everywhere; market data (vol grid, curve nodes) in `__constant__` / texture memory
  (bilinear interpolation of the local-vol grid maps perfectly to 2-D texture fetches on V100).
- **Precision**: V100 has 1:2 FP64 ratio → keep FP64 for accumulation; experiment FP32 paths +
  FP64 Kahan/pairwise reduction (document the bias study in a notebook).
- **Reductions**: warp-shuffle + block reduction into per-block partials, final reduce on host
  (also accumulate sum of squares for std errors).
- Build: `enable_language(CUDA)`, `CMAKE_CUDA_ARCHITECTURES 70`, separate `quantModeling_cuda`
  target so CPU-only builds still work; runtime engine selection `EngineKind::MonteCarloGPU`.
- Priority order for kernels (best speedup/effort): **basket/rainbow/dispersion → autocall → local-vol
  paths → Asian/barrier/lookback → short-rate**.

#### 1.5 Modern C++ refactor
- **Devirtualize hot loops**: template engines on `Model`, `Payoff`, `GaussianSource`
  (CRTP or plain templates + `if constexpr`); keep the virtual visitor layer only at the API boundary
  (one virtual call per *request*, zero per path/step).
- **Alignment & layout**:
  - `alignas(64)` accumulator structs (avoid false sharing when multithreaded),
  - SoA path buffers (`std::vector` with aligned allocator, or `std::assume_aligned`),
  - keep the existing eval-major layout from `short_rate.cpp` and generalize it.
- **Allocation discipline**: per-engine `Workspace` struct allocated once per request, reused across
  paths (already partly done in local_vol.cpp — make it the norm).
- **CPU parallel MC**: `std::jthread`/OpenMP over path chunks, per-thread PCG stream
  (RngFactory already supports stream ids), per-thread accumulators merged at the end.
- **Build hygiene**: CMake presets Release (`-O3 -march=native -DNDEBUG`), RelWithDebInfo,
  optional `-ffp-contract=fast`; keep `-Wall -Wextra -Wconversion`.
- Benchmarks: add `benchmarks/` with google-benchmark; every technique below gets a
  before/after entry (paths/sec and variance × time = efficiency).

#### 1.6 Validation framework
- Every variance-reduction technique validated by: (a) unbiasedness vs analytic/high-N reference,
  (b) **efficiency ratio** = (Var₀ × t₀)/(Var₁ × t₁) reported in tests,
  (c) QMC convergence plots (error vs N in log-log, expect ~N⁻¹ vs N⁻½) in a notebook.
- GPU vs CPU cross-check with identical Philox streams (bitwise-comparable path values).

---

### 2. Per-Derivative Plan

Legend: **CV** control variate, **IS** importance sampling, **BB** Brownian bridge,
**CMC** conditional Monte Carlo, **LSMC** Longstaff–Schwartz.

Each section is structured as **Payoff → Numéraire/measure → Closed form → Market conventions →
Numerics plan**. The formulas are the ones we implement (or will implement) as the analytic
reference and control variate for the corresponding MC engine.

#### 2.0 Common framework (applies to every section)

**Fundamental theorem.** For any numéraire $N_t>0$ and its associated measure $\mathbb{Q}^N$,
every tradable satisfies

$$V_t = N_t\,\mathbb{E}^{\mathbb{Q}^N}\!\left[\frac{V_T}{N_T}\,\middle|\,\mathcal F_t\right].$$

Choosing the right numéraire is what turns most of the closed forms below into one-liners.

| Numéraire | Measure | Martingale under it | Used for |
|---|---|---|---|
| Bank account $B_t=e^{\int_0^t r_s ds}$ | risk-neutral $\mathbb{Q}$ | discounted tradables $V_t/B_t$ | MC path generation (our engines) |
| Zero-coupon $P(t,T)$ | $T$-forward $\mathbb{Q}^T$ | forward $F(t,T)$, forward rate $L_i$ | any payoff paid at $T$, caplets |
| Share account $S_te^{qt}$ | share measure $\mathbb{Q}^S$ | inverse quotes $K/S_t$ | asset-or-nothing, Margrabe, FX symmetry |
| Annuity $A(t)=\sum_i\tau_iP(t,T_i)$ | swap measure $\mathbb{Q}^A$ | swap rate $S_{n,m}(t)$ | swaptions |
| Foreign bank account | foreign measure $\mathbb{Q}^f$ | $1/S^{d/f}_t$ | FX symmetry, quanto |

**Deterministic-rates simplification.** With deterministic $r,q$ (the world we live in for equity
exotics), $\mathbb{Q}$ and $\mathbb{Q}^T$ differ only by a deterministic factor, so every European
price is $P(0,T)\,\mathbb{E}^{T}[\text{payoff}]$ with $F_0=S_0e^{(r-q)T}$. All closed forms below are
written **Black-76 style on the forward** — what desks actually use, because it separates
discounting from the forward and generalises unchanged to FX, futures and rates.

**Discounting (post-2008 standard).** Multi-curve: discount at the **collateral (CSA) rate** —
SOFR / €STR / SONIA OIS — and take forwards from a separate source (listed futures, repo and
dividend curves for equity; forward points for FX). Our `DiscountCurve` *is* the CSA curve, and `q`
should be read as a "repo + dividend yield" continuous proxy, not as a physical dividend yield.

**Volatility.** The market quotes implied vols, never prices. Standard exotic pricing chain:
calibrate an arbitrage-free surface (SVI/SSVI on equity, SABR on rates, vanna–volga or SABR on FX)
→ **Dupire local vol**

$$\sigma_{\text{loc}}^2(K,T)=\frac{\partial_T C+(r-q)K\,\partial_K C+qC}{\tfrac12K^2\,\partial^2_{KK}C}$$

→ **LSV** (local-stochastic vol) for path-dependent, skew-sensitive books (barriers, autocalls),
because pure local vol misprices forward-smile dynamics.

#### 2.1 European Vanilla (call/put)
The testbed — analytic truth available for everything.

**Payoff** (settled at $T$): $\Phi(S_T)=\big(\phi(S_T-K)\big)^+$, $\phi=+1$ call, $\phi=-1$ put.

**Numéraire**: $T$-forward. $F_t=F(t,T)$ is a $\mathbb{Q}^T$-martingale, $dF_t/F_t=\sigma\,dW^T_t$, so
$V_0=P(0,T)\,\mathbb{E}^{T}\big[(\phi(F_T-K))^+\big]$.

**Closed form (Black-76 / Black–Scholes)**

$$V_0=\phi\,P(0,T)\big[F_0N(\phi d_1)-KN(\phi d_2)\big],\qquad
d_{1,2}=\frac{\ln(F_0/K)\pm\tfrac12\sigma^2T}{\sigma\sqrt T},$$

with $F_0=S_0e^{(r-q)T}$, $P(0,T)=e^{-rT}$ — collapses to the textbook spot form.
**Parity** $C-P=P(0,T)(F_0-K)$ must hold to machine precision in tests.
**Greeks** (spot convention): $\Delta=\phi e^{-qT}N(\phi d_1)$, $\Gamma=e^{-qT}n(d_1)/(S_0\sigma\sqrt T)$,
$\mathcal V=S_0e^{-qT}n(d_1)\sqrt T$ (per 1.0 of vol; ÷100 for the quoted "per vol point").

**Exact simulation** (no discretisation, one Gaussian per path):
$S_T=F_0\exp\!\big(-\tfrac12\sigma^2T+\sigma\sqrt T\,Z\big)$.

**Market conventions**: index options are European, cash-settled; single-stock listed options are
American with **discrete cash dividends** (desk standard: escrowed-dividend / Bos–Vandermark spot
adjustment, not a continuous $q$). OTC quotes are in implied vol against a forward-ATM strike.

Numerics plan:
- **QMC**: Sobol + inverse-normal (1-D → trivial, near machine-accuracy at low N). Reference case for the RQMC error-bar machinery.
- **IS**: Girsanov drift shift for deep OTM options — closed-form optimal shift θ ≈ solves
  `S₀ exp((r−q−σ²/2)T + σ√T θ) = K`. Demonstrate variance reduction of 10–100× for far OTM.
- **Stratified sampling**: stratify Z_T — near-perfect for monotone payoff (this is where stratification shines).
- **AAD**: full greeks (Δ, Γ via tape-of-tape or pathwise-LRM hybrid, vega, rho, dividend rho) —
  validate against closed-form BS greeks to 1e-10.
- **CUDA**: baseline kernel; use it to calibrate the reduction/multi-GPU plumbing.
- **C++**: becomes the templated-engine reference implementation (Model × Payoff × Source).

#### 2.2 Digital (cash-or-nothing / asset-or-nothing)
Discontinuous payoff — the stress test for everything.

**Payoff**: cash-or-nothing $Q\,\mathbf 1\{\phi(S_T-K)>0\}$; asset-or-nothing $S_T\,\mathbf 1\{\phi(S_T-K)>0\}$.
Identity: $\text{AoN}-K\cdot\text{CoN}_{Q=1}=\text{vanilla}$.

**Numéraire — the textbook change-of-numéraire pair.** Both digitals price the *same event* under
two different numéraires:

$$\text{CoN}=Q\,P(0,T)\,\mathbb{Q}^T\big(\phi(F_T-K)>0\big)=Q\,P(0,T)\,N(\phi d_2),$$

$$\text{AoN}=S_0e^{-qT}\,\mathbb{Q}^{S}\big(\phi(S_T-K)>0\big)=S_0e^{-qT}\,N(\phi d_1).$$

$d_2$ is the exercise probability under the $T$-forward measure, $d_1$ the same probability under
the share measure — that is the whole content of the "$d_1$ vs $d_2$" mystery.

**Smile correction (what the Street actually charges).** A digital is the limit of a call spread, so
with a strike-dependent implied vol $\sigma(K)$:

$$V_{\text{CoN}}=-Q\,\frac{\partial C}{\partial K}=Q\,P(0,T)N(d_2)\;-\;Q\,\mathcal V_{BS}\,\frac{\partial\sigma}{\partial K}.$$

On equity indices the skew term is 10–30 % of the price — pricing a digital at a flat vol is a
classic desk error. Risk management: replicate with a **finite-width call spread** (typically
$1\%\cdot K$, or the over-hedge width implied by bid/offer); a sold digital is priced with the wider,
conservative spread. One-touch / no-touch (FX) are the continuously-monitored cousins → §2.4.

Numerics plan:
- **CMC / smoothing**: replace `1{S_T > K}` by its conditional expectation given the path up to T−dt:
  `Φ(d)` under BS — removes the discontinuity entirely → unbiased, huge variance reduction, AAD-compatible.
- **IS**: essential for OTM digitals (shift into the payoff region).
- **LRM vs pathwise**: pathwise delta doesn't exist (a.e. zero) — keep LRM, add AAD-on-smoothed and
  compare bias/variance of the three estimators in a test.
- **QMC**: works well only after smoothing (discontinuity destroys QMC rates) — document this.

#### 2.3 Asian Option (arithmetic & geometric average)  ← flagship example

**Payoff**: fixings $t_1<\dots<t_n$, arithmetic average $A=\frac1n\sum_iS_{t_i}$, geometric average
$G=\big(\prod_iS_{t_i}\big)^{1/n}$. Fixed strike: $(\phi(A-K))^+$. Floating strike: $(\phi(S_T-\kappa A))^+$.
Settlement is a few days after the last fixing → discount at $P(0,T_{\text{settle}})$, not $P(0,t_n)$.

**Numéraire**: $T$-forward on the settlement date.

**Closed form — Kemna–Vorst (geometric average, exact).** $\ln G$ is Gaussian with

$$m=\ln S_0+\Big(r-q-\frac{\sigma^2}{2}\Big)\bar t,\quad \bar t=\frac1n\sum_i t_i,\qquad
v^2=\frac{\sigma^2}{n^2}\sum_{i,j}\min(t_i,t_j),$$

$$V_G=\phi\,P(0,T)\big[F_GN(\phi d_1)-KN(\phi d_2)\big],\quad F_G=e^{m+v^2/2},\quad
d_{1,2}=\frac{\ln(F_G/K)\pm\tfrac12v^2}{v}.$$

For uniform fixings $t_i=iT/n$: $\bar t=\frac{(n+1)T}{2n}$ and $v^2=\sigma^2\frac{(n+1)(2n+1)T}{6n^2}$,
whose continuous limit is $v^2\to\sigma^2T/3$ — the famous **vol over $\sqrt3$** rule of thumb.

**Arithmetic approximations used for quoting**: Turnbull–Wakeman / Lévy **moment matching** (fit a
lognormal to the first two moments of $A$, with
$\mathbb{E}[A^2]=\frac{S_0^2}{n^2}\sum_{i,j}e^{(r-q)(t_i+t_j)+\sigma^2\min(t_i,t_j)}$), Curran's
conditioning on the geometric mean, and Ju's Taylor expansion. Errors are typically < 1 bp for
commodity parameters, which is why these are still the desk quoting tools — MC is for the smile.

**Market conventions**: commodity swaps *are* Asians — arithmetic average of the daily settlement
prices over a calendar month (the standard oil/gas/power contract); FX Asians average the WMR fix;
structured notes use "Asian tails" (averaging the final 5–20 business days) to kill gap risk. The
fixing schedule follows a holiday calendar. **Seasoned trades**: with $n_f$ fixings already observed,
the option becomes an option on the residual average with an adjusted strike

$$K'=\frac{nK-\sum_{\text{fixed}}S_{t_i}}{n-n_f},$$

so the engine must accept a running average as state (and the vol effectively shrinks over time).

Numerics plan:
- **CV — geometric Asian** (the classic): geometric-average Asian has the closed-form
  Kemna–Vorst price. Use the *same paths* to compute the geometric payoff, then
  `price = MC_arith − β (MC_geom − KemnaVorst)`. Correlation ≈ 0.99+ → variance ÷ 50–1000.
  Add the analytic Kemna–Vorst engine (currently missing) as a standalone engine too.
- **Second CV option**: terminal `S_T` (E[S_T] known) as an extra control — multi-CV OLS.
- **QMC + BB**: dimension = n_fixings; Brownian bridge makes the average dominated by the first
  coordinates → Sobol convergence ~N⁻¹. This is *the* textbook QMC use case.
- **Stratification**: stratify the terminal point (first BB coordinate).
- **IS**: for OTM average strikes — drift shift applied to the whole path, per-step LR weights.
- **AAD**: pathwise Δ/vega through the average (smooth payoff → AAD directly applicable);
  vega bucketed per fixing date once local vol is in the picture.
- **CUDA**: fixings loop in registers, path per thread; geometric CV computed in the same kernel (free).
- **Target test**: arithmetic Asian, 30 fixings — show std error vs plain MC for
  {antithetic, CV, CV+QMC+BB, CV+QMC+BB+IS} in one table.

#### 2.4 Barrier Options (knock-in/out)

**Payoff**: with the first passage time $\tau=\inf\{t:S_t\le B\}$ (down) or $\{t:S_t\ge B\}$ (up),
knock-out $=(\phi(S_T-K))^+\mathbf 1\{\tau>T\}$ plus a rebate $R$ — **paid at hit or at maturity, a
contractual detail that changes the price**; knock-in $=(\phi(S_T-K))^+\mathbf 1\{\tau\le T\}$.
**Parity**: KI + KO = vanilla when the rebate is zero (exact, and one of our tests).

**Numéraire**: $T$-forward for the terminal leg; a rebate paid at $\tau$ discounts at $P(0,\tau)$,
which is why the closed form needs the first-passage density and not just the terminal law.

**Closed form — image / reflection method (Merton 1973).** For a down-and-out call with $B\le K$:

$$C_{DO}(S)=C(S)-\left(\frac{S}{B}\right)^{1-\frac{2(r-q)}{\sigma^2}}C\!\left(\frac{B^2}{S}\right),$$

i.e. the vanilla minus its image reflected through the barrier. The general case (all eight
in/out × up/down × call/put combinations, $B$ above or below $K$, with rebates) is the
**Reiner–Rubinstein (1991)** decomposition into six building blocks $A,B,C,D,E,F$ built from

$$\mu=\frac{r-q-\sigma^2/2}{\sigma^2},\quad \lambda=\sqrt{\mu^2+\frac{2r}{\sigma^2}},\quad
x_1=\frac{\ln(S/B)}{\sigma\sqrt T}+(1+\mu)\sigma\sqrt T,\quad
y_1=\frac{\ln(B/S)}{\sigma\sqrt T}+(1+\mu)\sigma\sqrt T,$$

where $E$ is the rebate-at-maturity term and $F$ (the one carrying $\lambda$) the rebate-at-hit term.
This is the standard analytic engine to add — reference *and* control variate.

**Discrete monitoring — Broadie–Glasserman–Kou (1997)**: a daily-monitored barrier is worth less
(KO) than a continuous one; the continuity correction

$$B\;\longrightarrow\;B\,e^{\pm\beta_1\sigma\sqrt{\Delta t}},\qquad
\beta_1=-\frac{\zeta(1/2)}{\sqrt{2\pi}}\approx0.5826$$

($+$ for up-barriers, $-$ for down-barriers) makes the continuous formula first-order exact in
$\sqrt{\Delta t}$. It is the standard cheap fix when the contract is daily but the formula is continuous.

**Market conventions**: FX is the barrier market — one-touch / no-touch / double-no-touch quoted as a
% of notional, **continuously monitored** (any interbank print, 24 h ex-weekends, with a
barrier-monitoring desk and an official determination process). Equity and structured barriers are
usually **daily close** or purely **European** (observed only at maturity — now the norm on
autocalls, precisely to remove gap risk). Smile handling: **vanna–volga** with survival-probability
weighting is the FX quoting standard; **LSV** is the book standard, because local vol alone
misprices barriers by several vol points. Risk management: **barrier shift / over-hedge** — price
the barrier 1–3 % beyond the contractual level in the direction that penalises the seller, to fund
the delta discontinuity and the hedging slippage at the trigger.

Numerics plan:
- **BB / continuity correction**: discrete monitoring of a continuous barrier biases the price.
  Two fixes:
  1. **Brownian-bridge hitting probability**: between steps, knock out with probability
     `exp(−2 ln(B/S_i) ln(B/S_{i+1}) / (σ² dt))` → removes discretization bias, smooths the payoff
     (AAD- and QMC-friendly!). **Priority implementation.**
  2. Broadie–Glasserman–Kou barrier shift `B → B exp(±0.5826 σ√dt)` (cheap alternative, keep for comparison).
- **CMC**: for knock-out + terminal vanilla payoff: survival-probability-weighted conditional value.
- **CV**: vanilla option (analytic BS) as control — high correlation for far barriers;
  analytic barrier price (already have `analytic/black_scholes` barrier? add Merton/Reiner–Rubinstein
  closed forms as reference + control).
- **IS**: for far-barrier knock-ins (rare event!) — drift shift toward the barrier, LR weights.
  This is the canonical rare-event IS example.
- **AAD**: only through the BB-smoothed version (survival probabilities are smooth in S, B, σ).
- **CUDA**: per-step barrier check = branch-free `min/max` + survival-prob multiply — GPU-perfect.

#### 2.5 Lookback (floating & fixed strike)

**Payoff** with $M=\max_{t\le T}S_t$ and $m=\min_{t\le T}S_t$:
floating strike call $=S_T-m$, floating put $=M-S_T$;
fixed strike call $=(M-K)^+$, fixed put $=(K-m)^+$.
Contracts specify the monitoring convention (almost always **daily close**) and may be *seasoned*,
i.e. start from a running extremum $M_0\ne S_0$ — the engine must accept it as an input.

**Numéraire**: $T$-forward; the payoff is a functional of the whole path, so no measure trick helps
beyond the joint law of $(S_T,M)$, which is known in closed form via the reflection principle.

**Closed form — Goldman–Sosin–Gatto (1979)**, continuous monitoring, floating-strike call:

$$C_{fl}=S_0e^{-qT}N(a_1)-m\,e^{-rT}N(a_2)
+\frac{\sigma^2S_0e^{-rT}}{2(r-q)}\left[\left(\frac{S_0}{m}\right)^{-\frac{2(r-q)}{\sigma^2}}
N\!\Big(\!-a_1+\frac{2(r-q)\sqrt T}{\sigma}\Big)-e^{(r-q)T}N(-a_1)\right]$$

with $a_1=\frac{\ln(S_0/m)+(r-q+\sigma^2/2)T}{\sigma\sqrt T}$, $a_2=a_1-\sigma\sqrt T$
(Conze–Viswanathan for the fixed-strike variants). Add as the analytic reference / CV.

**Bridge extremum law** (what we implemented in Phase 3): conditional on $S_i=a$, $S_{i+1}=b$,

$$\mathbb{P}\big(M_{[t_i,t_{i+1}]}\le x\big)=1-\exp\!\left(-\frac{2\ln(x/a)\ln(x/b)}{\sigma^2\Delta t}\right)
\;\Longrightarrow\;
M=\exp\!\left(\frac{\ln a+\ln b+\sqrt{(\ln b-\ln a)^2-2\sigma^2\Delta t\ln U}}{2}\right).$$

**Practitioner caveat (important)**: since contracts are discretely monitored, "removing the
discretisation bias" is only correct when the contract *is* continuous — otherwise it is a
mispricing of a few % in favour of the buyer. The monitoring convention must be an explicit contract
field, not an engine setting. Lookbacks are rarely listed: OTC, mostly FX and structured notes,
and always expensive (the buyer gets the ex-post optimal fixing), so they usually appear in capped
or partial form (lookback over the first month only, "best-of-N-fixings" strike).

Numerics plan:
- **Discretization bias**: running max of discrete path underestimates the true max —
  apply the BB correction: sample the *bridge maximum* between steps
  (inverse-CDF of the Brownian-bridge max: `M = (a + b + sqrt((b−a)² − 2 dt σ² ln U))/2`).
- **CV**: analytic continuous lookback (Goldman–Sosin–Gatto closed form — add as analytic engine)
  and/or vanilla control.
- **QMC + BB** construction, stratify terminal.
- **AAD**: max is a.e. differentiable → pathwise works; subgradient at ties is measure-zero.
- **CUDA**: running max in registers; bridge-max sampling needs one extra uniform per step.

#### 2.6 Basket Option (multi-asset)

**Payoff**: $\big(\phi(\sum_iw_iS_i(T)-K)\big)^+$. Industry convention: **performance weights** —
the basket is rebased to 100, $w_i=\tilde w_i\cdot100/S_i(0)$ with $\sum\tilde w_i=1$, and the strike
is quoted as a percentage of the initial level.

**Dynamics / numéraire**: $dS_i/S_i=(r-q_i)dt+\sigma_i dW_i$, $d\langle W_i,W_j\rangle=\rho_{ij}dt$;
$T$-forward measure, forwards $F_i=S_i(0)e^{(r-q_i)T}$. Path construction by Cholesky
$\Sigma=LL^\top$ or by PCA $\Sigma=V\Lambda V^\top$ (the latter for QMC dimension reduction).

**Closed forms**: the *geometric* basket is exactly lognormal —

$$m=\sum_iw_i\Big(\ln S_i(0)+(r-q_i-\tfrac12\sigma_i^2)T\Big),\qquad
v^2=T\sum_{i,j}w_iw_j\rho_{ij}\sigma_i\sigma_j$$

→ Black-76 with $F_G=e^{m+v^2/2}$, exactly as in §2.3, and it is the natural control variate.
For the arithmetic basket the quoting tools are **Lévy / Ju moment matching** and the
**Beisser / Deelstra–Diallo** conditioning bounds.

**Correlation hygiene (genuinely industry standard)**: correlation matrices assembled from pairwise
estimates or from broker marks are rarely PSD. Before any factorisation, project them with
**Higham's nearest-correlation-matrix** algorithm (alternating projections) or apply eigenvalue
flooring. Our spectral-sqrt fallback handles the PSD-but-singular case ($\rho=1$); the NCM
projection belongs in the model layer.

**Risk**: a basket call is **long correlation** (higher $\rho$ → higher basket variance), so the
seller is short correlation; correlation is marked with a bid/offer of several points and a
"correlation skew" (the $\rho$ implied by index vs constituent quotes is not the one implied by
worst-of quotes). Beyond vega, the real greeks are cross-gamma $\partial^2V/\partial S_i\partial S_j$
and cega $\partial V/\partial\rho_{ij}$ — $n(n-1)/2$ bumps, which is exactly the AAD argument.

Numerics plan:
- **CV — geometric basket**: geometric average of lognormals is lognormal → closed form.
  Same trick as the Asian: massive variance reduction for arithmetic baskets.
- **QMC + PCA**: dimension = n_assets × n_steps; use PCA of the covariance matrix (Eigen
  `SelfAdjointEigenSolver`) so leading Sobol dims carry the top eigen-modes.
- **Stratification**: stratify along the first principal component.
- **IS**: shift along the "payoff direction" (weighted-sum gradient) for OTM baskets.
- **AAD**: per-asset deltas + full correlation/vol sensitivities in one reverse pass —
  the case where AAD crushes bump-and-reprice (2n+n(n−1)/2 bumps → 1 sweep).
- **CUDA**: flagship GPU kernel — n_assets in registers/shared mem, Cholesky factor in
  `__constant__`; batch over strikes in the same kernel.
- **C++**: replace per-path Eigen temporaries with a pre-factorized `L` applied via hand-rolled
  aligned loop (n small); alignas(64) asset blocks.

#### 2.7 Rainbow (best-of / worst-of)

**Payoffs**: best-of call $\big(\max_iX_i(T)-K\big)^+$ and worst-of put $\big(K-\min_iX_i(T)\big)^+$
on *performances* $X_i=S_i(T)/S_i(0)$; exchange option $(S_1-S_2)^+$; spread option $(S_1-S_2-K)^+$.

**Margrabe (1978) — the change-of-numéraire showcase.** Take $S_2$ (dividend-reinvested) as
numéraire: $X=S_1/S_2$ is a $\mathbb{Q}^{S_2}$-martingale, so the exchange option is a *driftless*
Black formula and **no interest rate appears**:

$$V=S_1e^{-q_1T}N(d_1)-S_2e^{-q_2T}N(d_2),\quad
d_{1,2}=\frac{\ln\frac{S_1e^{-q_1T}}{S_2e^{-q_2T}}\pm\tfrac12\hat\sigma^2T}{\hat\sigma\sqrt T},\quad
\hat\sigma^2=\sigma_1^2+\sigma_2^2-2\rho\sigma_1\sigma_2.$$

Ideal analytic reference for the multi-asset engine (rates enter only through the forwards).

**Stulz (1982)** gives the two-asset max/min options in terms of the bivariate normal $M(a,b;\rho)$,
with the parity $\text{call}_{\max}+\text{call}_{\min}=\text{call}_1+\text{call}_2$ — another exact test.

**Spread options (energy standard)** — Kirk's approximation, the market tool for crack and spark
spreads:

$$V\approx P(0,T)\big[F_1N(d_1)-(F_2+K)N(d_2)\big],\quad
\hat\sigma^2=\sigma_1^2-2\rho\sigma_1\sigma_2\frac{F_2}{F_2+K}+\sigma_2^2\Big(\frac{F_2}{F_2+K}\Big)^2,$$

with Bjerksund–Stensland as the improved variant and a 2-D numerical integration
(Carmona–Durrleman) as the exact reference.

**Market**: worst-of structures dominate the retail structured-products flow (§2.8). A worst-of is
short the downside skew of *every* underlying and short correlation in the opposite sense to a
basket; because no single $\rho$ can fit both index/constituent and worst-of quotes, desks overlay
**local correlation** or copula adjustments.

Numerics plan:
- Same toolkit as basket (PCA-QMC, IS, AAD, CUDA).
- **CV**: individual vanillas (analytic) per asset, multi-CV OLS; for 2 assets, Stulz closed form
  (min/max of two lognormals) — add as analytic engine + exact reference.
- **AAD caution**: `min/max` kinks → a.e. fine for first-order; document Γ noise.

#### 2.8 Autocallable Notes
The realistic structured product — everything combines here.

**Contract (the standard retail Phoenix note)**: notional $N$, underlying = worst-of 2–4 indices,
performances $X^{(i)}_t=S^{(i)}_t/S^{(i)}_0$, $W_t=\min_iX^{(i)}_t$; observation dates
$T_1<\dots<T_n$ (quarterly or annual, 5–10 y final maturity); **autocall barrier** $AC\approx100\%$
(sometimes stepping down 2 %/yr); **coupon barrier** $CB\approx70\%$ with coupon $c$ and **memory**;
**knock-in barrier** $KI\approx60\%$, nowadays **European** (observed only at $T_n$).

**Cashflows**:

$$k^*=\min\{k:W_{T_k}\ge AC\};\qquad
\text{at }T_{k^*}\text{: pay }N\big(1+k^*c\big)\text{ and terminate},$$

$$\text{at each }T_k<T_{k^*}\text{: pay }N\,c\cdot(\text{unpaid count})\ \mathbf 1\{W_{T_k}\ge CB\}
\quad(\text{memory}),$$

$$\text{at }T_n\text{ if never called: }N\Big(1-\big(1-W_{T_n}\big)\mathbf 1\{W_{T_n}<KI\}\Big).$$

**Numéraire**: each cashflow under its own $T_k$-forward measure,
$V=\sum_kP(0,T_k)\,\mathbb{E}^{T_k}[\text{CF}_k]$; in practice one MC under $\mathbb{Q}$ with
deterministic discounting.

**Static decomposition (quoting tool and CV)**: *zero-coupon bond + strip of up-and-out digitals
(the coupons) − down-and-in put on the worst-of*. The bond floor is discounted at the **issuer's
funding spread**, which is a first-order component of the economics — it is why banks issue these
notes at all.

**Model standard**: one underlying → PDE under local vol; worst-of → MC under **LSV** with a
correlation matrix, plus explicit dividend and repo curves (a 10 y note is extremely sensitive to
forward assumptions).

**Risk profile (why smoothing is mandatory)**: the issuer is structurally **short vol, short skew,
short correlation**, long dividend risk, and carries **autocall gap risk** — the delta jumps
discontinuously as spot crosses $AC$ near an observation date. A raw MC delta on the unsmoothed
trigger is pure noise and unusable for hedging; CMC one step before each observation is the fix.

Numerics plan:
- **Smoothing mandatory**: autocall triggers = digital cliffs at each observation date. Apply CMC
  one step before each observation (conditional trigger probability `Φ(·)`) → smooth for AAD + QMC.
- **QMC + BB** across observation dates.
- **CV**: bond floor + strip of vanillas replication (approximate but highly correlated).
- **IS**: shift to balance early-redemption vs maturity scenarios.
- **CUDA**: per-thread state machine with precomputed trigger steps (pattern already exists in
  `short_rate.cpp`, reuse it).
- **AAD**: full vega map / delta / trigger-level sensitivities — the "why AAD exists" demo.

#### 2.9 Variance & Dispersion Swaps

**Payoff**: $N_{\text{var}}\big(\sigma^2_{\text{realised}}-K_{\text{var}}\big)$ with the *contractual*
realised variance

$$\sigma^2_{\text{realised}}=\frac{A}{n}\sum_{i=1}^{n}\ln^2\!\left(\frac{S_i}{S_{i-1}}\right)\times100^2,
\qquad A=252 .$$

Note the two conventions that are contractual rather than statistical: **no mean subtraction** and
Act/252 annualisation, on official closing prices. Quoting is in **vol points**, with
$N_{\text{vega}}=2K_{\text{vol}}N_{\text{var}}$ so that
$\text{P\&L}\approx N_{\text{vega}}\frac{\sigma_r^2-K_{\text{vol}}^2}{2K_{\text{vol}}}$.

**Numéraire**: $T$-forward (single payment at maturity).

**Fair strike by static replication — the log contract.** Because
$\mathbb{E}\big[\int_0^T\sigma_t^2dt\big]=-2\,\mathbb{E}\big[\ln(F_T/F_0)\big]$ and a log payoff is
replicated by a $1/K^2$-weighted strip of OTM options:

$$K_{\text{var}}=\frac{2}{T}\left[\int_0^{F_0}\frac{P(K)}{K^2}\,dK+\int_{F_0}^{\infty}\frac{C(K)}{K^2}\,dK\right]\Big/P(0,T).$$

This is *the* industry pricing and hedging argument (and the definition of **VIX** at 30 days). The
real modelling choices are the strike-grid discretisation and the tail truncation; jumps break the
replication (the well-known crash-sensitivity of var swaps).

**Conventions**: single-name var swaps are **capped**, usually at $2.5\times K_{\text{vol}}$ (so they
are var swap − var call and cannot be replicated statically); index var swaps are uncapped.
Variants: **gamma swap** (weights $S_i/S_0$, no cap needed) and **corridor variance**
(weights $\mathbf 1\{S_i\in[A,B]\}$).

**Dispersion**: sell index variance, buy constituent variance —
$\sum_iw_i^2\sigma_i^2-\sigma_{\text{idx}}^2$; the traded quantity is the implied correlation

$$\rho_{\text{imp}}=\frac{\sigma^2_{\text{idx}}-\sum_iw_i^2\sigma_i^2}{2\sum_{i<j}w_iw_j\sigma_i\sigma_j}
\;\approx\;\frac{\sigma^2_{\text{idx}}}{\big(\sum_iw_i\sigma_i\big)^2}\ \ (\text{the "clean" proxy}).$$

Numerics plan:
- Analytic replication (log-contract) already exists → use as **CV** for the MC engine.
- **QMC**: variance is a smooth functional of the path — QMC very effective.
- **AAD**: vega map w.r.t. local-vol grid nodes (adjoint through the σ(S,t) bilinear interpolation).
- **CUDA**: dispersion (n assets × n steps) is compute-heavy → priority kernel with basket.

#### 2.10 American Vanilla (and Bermudan extension)
Currently binomial/trinomial only.

**Value = optimal stopping** over stopping times $\mathcal T_{[0,T]}$ (Bermudan: over the exercise
dates only):

$$V_0=\sup_{\tau\in\mathcal T_{[0,T]}}\mathbb{E}^{\mathbb{Q}}\big[e^{-r\tau}\,\Phi(S_\tau)\big],$$

equivalently the variational inequality (free-boundary PDE) with exercise boundary $S^*(t)$:

$$\max\Big(\partial_tV+\tfrac12\sigma^2S^2\partial^2_{SS}V+(r-q)S\partial_SV-rV,\ \ \Phi(S)-V\Big)=0 .$$

**Numéraire**: bank account (the Snell envelope $V_t/B_t$ is a supermartingale, a martingale before
the optimal stopping time). No closed form; the classic approximations are **Barone-Adesi–Whaley**
and **Bjerksund–Stensland** (still used for fast marks on listed books), and the American call on a
non-dividend payer equals the European (exercise only just before an ex-dividend date).

**LSMC (Longstaff–Schwartz 2001)**: backward induction where the continuation value is regressed on
**in-the-money paths only** (the LS convention — essential for stability):

$$\hat C_k(x)=\sum_{l=1}^{L}\beta_l\psi_l(x),\qquad
\beta=\arg\min_\beta\sum_{p\,\in\,\text{ITM}}\Big(\sum_{j>k}e^{-r(t_j-t_k)}\text{CF}^p_j-\hat C_k(S^p_{t_k})\Big)^2,$$

basis $\psi$ = monomials of degree ≤ 3 or weighted Laguerre polynomials; solve with QR/SVD
(Eigen `ColPivHouseholderQR`), never the normal equations. Exercise if $\Phi(S_{t_k})>\hat C_k$.
The resulting policy is suboptimal, so the estimate is **low-biased**; the standard discipline is to
(a) re-price the *stopping rule* on independent paths to remove the foresight bias, and (b) add the
**Andersen–Broadie** dual upper bound to bracket the true value.

**Industry**: listed equity and FX options are American (trees / PDE with discrete dividends);
LSMC is the standard for Bermudan swaptions, multi-asset callables and swing options, and the very
same regression machinery drives XVA exposure profiles.

Numerics plan:
- **LSMC (Longstaff–Schwartz)**: new MC engine — regression of continuation value on polynomial
  (or Laguerre) basis; enables American under **local vol** and multi-asset Bermudan (impossible for trees).
  - Variance reduction: use the European price as CV; use the same paths for lower bound,
    add Andersen–Broadie duality upper bound later (stretch goal).
- **QMC**: works with LSMC (sort-based stratification of regression).
- **AAD**: differentiate through fixed regression coefficients (standard trick — coefficients frozen
  at optimum, envelope theorem) → greeks for American MC.
- **CUDA**: path generation on GPU; regression solve on host (or cuSOLVER batched QR).
- Keep trees as fast 1-D reference; fix `std::pow` per node → incremental `u/d` update.

#### 2.11 Bonds, Caplets, Cap/Floors (Vasicek, CIR, Hull–White)

**Affine building block**: $P(t,T)=A(t,T)e^{-B(t,T)r_t}$.
- **Vasicek / Hull–White**: $dr=a(\theta(t)-r)dt+\sigma dW$, $B(t,T)=\frac{1-e^{-a(T-t)}}{a}$;
  HW's $\theta(t)$ is fitted so that the model reproduces the initial curve **exactly** — the reason
  it, not Vasicek, is used in production. Exact Gaussian transition → no Euler bias.
- **CIR**: $dr=a(\theta-r)dt+\sigma\sqrt r\,dW$ with the Feller condition $2a\theta>\sigma^2$; exact
  transition is non-central $\chi^2$ (or Andersen's QE scheme).

**Caplet**: on the rate $L(T_{i-1},T_i)$ with accrual $\tau_i$, paid at $T_i$. Under the
$T_i$-**forward measure** the forward rate $F_i$ is a martingale, hence the market formula

$$\text{Caplet}=N\,\tau_i\,P(0,T_i)\,\text{Black}\big(F_i,K,\sigma_i\sqrt{T_{i-1}}\big).$$

**Post-2008 / negative rates**: the market standard is now the **normal (Bachelier)** model, or
shifted-lognormal, for rates volatility:

$$\text{Caplet}=N\tau_iP(0,T_i)\Big[(F-K)N(d)+\sigma_N\sqrt{T}\,n(d)\Big],\qquad d=\frac{F-K}{\sigma_N\sqrt T},$$

with $\sigma_N$ quoted in bp/year, and **SABR** ($dF=\alpha F^\beta dW$, $d\alpha=\nu\alpha dZ$,
$d\langle W,Z\rangle=\rho\,dt$) with Hagan's expansion as the smile parameterisation.

**Swaption — the annuity numéraire**: with $A(t)=\sum_i\tau_iP(t,T_i)$ the swap rate
$S(t)=\frac{P(t,T_0)-P(t,T_n)}{A(t)}$ is a $\mathbb{Q}^A$-martingale, so

$$V=N\,A(0)\,\text{Black or Bachelier}\big(S_0,K,\sigma\sqrt T\big).$$

Cash-settled versus physically-settled annuities are genuinely different conventions (cash-settled
needs a convexity adjustment) — worth a flag on the instrument.

**Hull–White ZCB option (analytic reference / CV)**:

$$\text{ZBC}=P(0,S)N(h)-K\,P(0,T)N(h-\sigma_p),\quad
\sigma_p=\sigma\sqrt{\frac{1-e^{-2aT}}{2a}}\,B(T,S),\quad
h=\frac{1}{\sigma_p}\ln\frac{P(0,S)}{P(0,T)K}+\frac{\sigma_p}{2},$$

and caps/floors follow from the caplet ↔ ZCB-put identity.

**Multi-curve reality**: forecast on the RFR/term curve, discount on the CSA curve; a caplet on a
*compounded* RFR (SOFR-in-arrears) additionally needs the compounding convention plus the
lookback/lockout/payment-delay parameters — the live industry detail post-LIBOR.

Numerics plan:
- **Exact simulation** where available: Vasicek/HW transition is Gaussian (exact step, no Euler bias);
  CIR via non-central χ² sampling (or Andersen QE) — removes step-size bias entirely.
- **CV**: analytic ZCB prices (affine closed forms) as controls for caplets/options.
- **QMC + BB** on the short-rate driver.
- **AAD**: sensitivities to curve nodes + model params (a, σ) in one sweep.
- Keep the eval-major buffer design — it is already the right layout; generalize it into the
  shared `Workspace` abstraction and reuse on GPU.

#### 2.12 FX & Commodity Options

**Garman–Kohlhagen**: a foreign currency is an asset paying the continuous "dividend" $r_f$, so

$$V=\phi\big[S_0e^{-r_fT}N(\phi d_1)-Ke^{-r_dT}N(\phi d_2)\big]
=\phi\,P_d(0,T)\big[F_0N(\phi d_1)-KN(\phi d_2)\big],\quad F_0=S_0e^{(r_d-r_f)T}.$$

In practice $F_0$ comes from the **quoted forward points**, not from the two deposit rates (the
cross-currency basis makes them disagree) — the engine should take the forward as an input.

**Foreign–domestic symmetry** (change to the foreign bank account as numéraire): a domestic call on
$S$ with strike $K$ is $S_0K$ times a foreign put on $1/S$ with strike $1/K$ and the same vol —
an exact, free unit test of the engine.

**Quoting conventions (what makes an FX engine credible)**: vols are quoted **by delta**, not by
strike. ATM is the **delta-neutral straddle** vol; the smile is given by the 25Δ (and 10Δ)
**risk reversal** and **butterfly**

$$RR_{25}=\sigma_{25C}-\sigma_{25P},\qquad
BF_{25}=\frac{\sigma_{25C}+\sigma_{25P}}{2}-\sigma_{ATM},$$

with the delta convention itself depending on the pair: spot vs forward delta, and
**premium-adjusted** delta when the premium is paid in the foreign currency (EURUSD premium in EUR).
Expiry/delivery follow the T+2 spot lag and dual holiday calendars. The market strangle vs smile
strangle distinction matters for calibration; **vanna–volga** or SABR builds the surface from the
3–5 quoted points.

**Quanto & composite**: a quanto (foreign asset, domestic payout, fixed FX) shifts the asset drift by
$-\rho\,\sigma_S\sigma_{FX}$; a composite (payout converted at the floating rate) prices with
$\hat\sigma^2=\sigma_S^2+\sigma_{FX}^2+2\rho\sigma_S\sigma_{FX}$. Both are one-line changes in a
templated engine and deserve dedicated tests.

**Commodities**: everything is written on **futures** → Black-76 with $F$ read from the listed curve;
there is no carry to model, the convenience yield is implicit in $F$. Volatility is term-structured
and **seasonal** (gas, power), and the flow products are Asians on the monthly average (§2.3), spread
options — crack, spark, location — (§2.7, Kirk), and swing/take-or-pay contracts (multiple exercises
with volume constraints → LSMC, §2.10).

Numerics plan:
- Garman–Kohlhagen ≡ BS with two carry rates → inherit *everything* from vanilla (2.1) once
  engines are templated on the model (this is the payoff of the template refactor: zero new MC code).
- Commodity convenience yield same story: the templated engine prices futures options unchanged.

---

### 3. Suggested Implementation Order

| Phase | Content | Depends on |
|---|---|---|
| **1. Foundations** | Release build flags + benchmarks; inverse-normal transform; template/devirtualize the vanilla MC engine (Model × Payoff × Source); Workspace allocation pattern | — |
| **2. QMC** | Sobol (+ scrambling), Brownian bridge, PCA construction; wire into vanilla + Asian | 1 |
| **3. Variance reduction** | CV framework (geometric Asian, geometric basket, vanilla-for-barrier), stratified sampling, IS (vanilla OTM, knock-in rare event), BB barrier survival probabilities, bridge-max for lookback, CMC for digitals/autocall | 1–2 |
| **4. CPU parallel MC** | jthread/OpenMP path chunking, per-stream RNG, aligned per-thread accumulators | 1 |
| **5. AAD** | Tape + Number, T-templated engines, smoothed payoffs, validate vs analytic greeks; roll out vanilla → Asian → basket → autocall | 1 (do after reading the book; design engines AAD-ready from phase 1) |
| **6. CUDA** | Toolchain + Philox parity, vanilla kernel, then basket/rainbow/dispersion, autocall, local-vol texture kernel; multi-GPU split | 1–3 |
| **7. LSMC** | American/Bermudan MC, CV with European, GPU path-gen | 2–4 |
| **8. Extras** | Andersen–Broadie upper bound, QE scheme for CIR/Heston(?), mixed-precision GPU study | 6–7 |

Each phase = benchmark entry + unit test proving unbiasedness + efficiency ratio.

---

### 4. New Files (sketch)

```
include/quantModeling/utils/
    sobol.hpp              # direction numbers, scrambling
    inverse_normal.hpp     # branch-free Φ⁻¹
    brownian_bridge.hpp    # BB + PCA path construction
    philox.hpp             # counter-based RNG (CPU mirror of cuRAND)
    aad/tape.hpp, aad/number.hpp
utils/variance_reduction/
    multi_control.hpp      # generic multi-CV accumulator (pilot β)
    stratified.hpp         # strata allocation + within-stratum sampling
    importance.hpp         # drift shift + LR weights
engines/mc/kernels/        # templated path kernels shared CPU/GPU (host/device functions)
cuda/                      # .cu kernels, reductions, multi-GPU driver
benchmarks/                # google-benchmark harness
```
