# WP 23 — xVA : exposition, collatéral, marge initiale, ajustements et capital (chantier 4c–4d)

| | |
|---|---|
| **Status** | In progress. Delivered: every lot of §14, X0 to X10 (tracker #133, closed 2026-10-03): formulas and regulatory capital, the Hull-White exposure engine under both measures, collateral, CVA / DVA on market data, exposure by regression (Bermudans, scripts), DIM / MVA / ColVA / FVA / KVA, the rates SIMM per path, wrong-way risk, the GPU engine, CVA sensitivities by AAD, the `/xva` page, two currencies; then X11 to X14, the xVA of a portfolio's netting sets with its equity options, the two-factor adjoint, several shares in one netting set, the SA-CVA with its FX and equity classes, American options on shares, the stressed calibration and path-by-path exposure of the internal model, a jump at the counterparty's default, the dual bound of the Bermudans' rule, the sensitivities of Bermudans and American options through their regressions, a second currency next to shares, scripts on one share, wrong-way risk in every adjustment, the recursive FVA, the cheapest-to-deliver collateral (library only), the volatility of a spot by period, as an option, and the Bermudans' continuation on nodes instead of a regression (#946), and a certificate of the regressions' bias on a CVA (#947), control variates on a script's regression (#956, #978), the floating cross-currency swap with its notional resets and two euro curves, as an option (#154 M4 and M6), the capital of the CVA hedges and the leverage ratio (#154 B6), and the historical measure of two currencies with its fan (#154 M2 and P2) (§14.16–§14.17, §14.19–§14.36). The library differentiates the initial margin by regression, the MVA, the KVA and every adjustment under wrong-way risk (#154 X8-A6, its own section), and so do the API and, for the MVA and the KVA, the two pages; the xVA page's wrong-way scenario reaches its sensitivities too. On the card (#281): PFE, the trades' CVA, running costs, initial margin and SIMM per path, wrong-way risk (steps 1 to 4, G8 done), the capital with its KVA (step 6), the API's requests that fit (step 7), the Bermudans (step 5), and the initial margin of the API's requests, fitted on the card (step 8). The margin posted is computed apart from the margin received (#824, its own section). Under wrong-way risk the hazard reprices the CDS of each period (#896, last section). A jump of the exchange rate or a share at the counterparty's default is a scenario of its own (#154 C1 and M5, §14.23). A hazard that follows the level of rates is in the library (#154 C2, its own section). The options on a share are each valued on the smile of its expiry (#173, its own section). Remaining: the improvements of §20 (lists A, B, S, K, G, C, T, P, X8, M) in #154; the rest of the API on the card (scripted trades and the regressions' pilot) in #281; what lots X12 to X14 left out of the portfolio's xVA in #173. |
| **Dépend de** | Hull-White ajusté à la courbe et calibré (WP 21, `models/rates/hull_white_curve.hpp`), swaps / swaptions / bermudans (WP 21), courbes de hazard et bootstrap (WP 20, `market/credit_curve.hpp`), LSMC (`engines/mc/lsm.hpp`, `exercise()` dans les scripts), AAD (WP 17), GPU (WP 19) |
| **Débloque** | La page `/xva` réservée par le [WP 15 §4](15-future-quant-surfaces.md) ; le chantier 5 option C (arrêt optimal par réseaux) comme alternative à la régression |
| **Branches** | une par lot : `feat/xva-x0-formulas`, `feat/xva-x1-exposure`, … (§14) |
| **Lecture principale** | Gregory, *The xVA Challenge: Counterparty Risk, Funding, Collateral, Capital and Initial Margin*, 4ᵉ éd., Wiley 2020 |
| **Lecture d'implémentation** | Savine & Andreasen, *Modern Computational Finance: Scripting for Derivatives and xVA*, Wiley 2021 ; Savine, *AAD and Parallel Simulations*, 2018 |

Ce document a deux usages. C'est d'abord un **compagnon de lecture** de
Gregory : chaque notion est expliquée, avec ses formules et les chiffres
réglementaires qu'il faut connaître par cœur. C'est ensuite la
**spécification** du chantier : les §13 à §16 disent ce qu'on construit, dans
quel ordre, et comment on le teste.

Les chiffres réglementaires (§11, §5) sont ceux du cadre de Bâle en vigueur
(SA-CCR, CRE52 ; cadre CVA révisé, MAR50 ; marges des dérivés non compensés,
BCBS-IOSCO) et ceux de la méthodologie ISDA SIMM. **Avant de les coder, les
revérifier contre le texte primaire** cité au §18, et citer le paragraphe dans
le code : un chiffre recopié de mémoire n'a pas sa place dans une formule
réglementaire.

---

## Sommaire

0. [Notation et convention de signe](#0-notation-et-convention-de-signe)
1. [Le problème en une page](#1-le-problème-en-une-page)
2. [Vocabulaire](#2-vocabulaire)
3. [Mesurer l'exposition](#3-mesurer-lexposition)
4. [Réduire le risque : netting, clauses, collatéral, compensation centrale](#4-réduire-le-risque--netting-clauses-collatéral-compensation-centrale)
5. [La marge initiale](#5-la-marge-initiale)
6. [Probabilités de défaut et courbes de crédit](#6-probabilités-de-défaut-et-courbes-de-crédit)
7. [CVA et DVA](#7-cva-et-dva)
8. [Wrong-way risk](#8-wrong-way-risk)
9. [FVA et ColVA](#9-fva-et-colva)
10. [MVA](#10-mva)
11. [Capital réglementaire et KVA](#11-capital-réglementaire-et-kva)
12. [Gérer les xVA : le desk, la couverture, les sensibilités](#12-gérer-les-xva--le-desk-la-couverture-les-sensibilités)
13. [Architecture dans quant-modeling](#13-architecture-dans-quant-modeling)
14. [Les lots](#14-les-lots)
15. [Tests de propriété](#15-tests-de-propriété)
16. [Données et limites assumées](#16-données-et-limites-assumées)
17. [Aide-mémoire : les chiffres et ratios à connaître](#17-aide-mémoire--les-chiffres-et-ratios-à-connaître)
18. [Bibliographie](#18-bibliographie)
19. [Questions d'entretien](#19-questions-dentretien)
20. [Améliorations notées](#20-améliorations-notées)

---

## 0. Notation et convention de signe

| Symbole | Sens |
|---|---|
| $I$, $C$ | la banque (*institution*, nous) et la contrepartie |
| $V(t)$ | valeur de marché sans risque (*MtM*) du netting set à $t$, vue de $I$ |
| $C(t)$ | collatéral détenu par $I$ à $t$ (négatif si $I$ en a versé) ; VM et IM séparés quand il le faut : $VM(t)$, $IM_C(t)$ reçue, $IM_I(t)$ versée |
| $E(t) = \max(V(t) - C(t), 0)$ | exposition positive (ce que $I$ perd si $C$ fait défaut à $t$, avant recouvrement) |
| $N(t) = \min(V(t) - C(t), 0)$ | exposition négative (ce que $C$ perd si $I$ fait défaut) |
| $D(t)$ ou $P(0,t)$ | facteur d'actualisation sans risque (OIS) |
| $S_C(t)$, $S_I(t)$ | probabilités de survie de $C$ et de $I$ |
| $PD_C(t_{i-1}, t_i) = S_C(t_{i-1}) - S_C(t_i)$ | probabilité (non conditionnelle) de défaut de $C$ dans l'intervalle |
| $R$, $LGD = 1 - R$ | taux de recouvrement, perte en cas de défaut |
| $\lambda(t)$ | intensité de défaut (*hazard rate*) |
| $s$ | spread de crédit (CDS ou obligataire) |
| $FS_B$, $FS_L$ | spreads de financement emprunteur / prêteur de $I$ |
| $\Phi$, $\varphi$ | fonction de répartition et densité de la loi normale standard |
| MPoR | *margin period of risk* |

**Convention de signe (celle de Gregory).** Un ajustement est **négatif
quand c'est un coût** pour la banque, positif quand c'est un bénéfice :

$$
V_{\text{ajustée}} = V_{\text{sans risque}} + \underbrace{CVA}_{\le 0} + \underbrace{DVA}_{\ge 0} + \underbrace{FVA}_{\lessgtr 0} + \underbrace{MVA}_{\le 0} + \underbrace{KVA}_{\le 0} + ColVA
$$

C'est aussi la convention de flux de trésorerie de l'interface du projet
(payé = négatif) : un CVA s'affichera négatif. Beaucoup de papiers (et Green)
écrivent au contraire $V - CVA$ avec $CVA \ge 0$ ; le code porte la
convention de Gregory et le dit dans la doc de chaque fonction.

---

## 1. Le problème en une page

Le pricing classique (tout le reste de ce dépôt) suppose trois choses fausses :

1. **Personne ne fait défaut.** Un swap vaut $V$ quelle que soit la
   contrepartie. En réalité, si la contrepartie fait défaut quand le swap est
   dans la monnaie pour nous, on perd $LGD \times V^+$.
2. **On se finance au taux sans risque.** En réalité, une banque qui paie un
   flux non collatéralisé l'emprunte à son propre spread.
3. **Le bilan ne coûte rien.** En réalité, chaque transaction consomme du
   capital réglementaire, que les actionnaires rémunèrent à 10–15 %.

Chaque xVA corrige une de ces hypothèses :

| Ajustement | Hypothèse corrigée | Porte sur |
|---|---|---|
| **CVA** (*credit valuation adjustment*) | la contrepartie ne fait pas défaut | exposition positive × crédit de $C$ |
| **DVA** (*debit*) | nous ne faisons pas défaut | exposition négative × crédit de $I$ |
| **FVA** (*funding*) — FCA + FBA | on se finance au sans-risque | besoin de financement × spread de $I$ |
| **ColVA** (*collateral*) | le collatéral est rémunéré au taux d'actualisation | écart de taux, option de livrer le moins cher |
| **MVA** (*margin*) | la marge initiale ne coûte rien | IM future versée × coût de financement |
| **KVA** (*capital*) | le capital est gratuit | capital futur × coût du capital |

**Pourquoi c'est devenu central.** Pendant la crise de 2008, le Comité de Bâle
a estimé qu'environ **deux tiers des pertes de risque de contrepartie venaient
de la variation du CVA**, pas des défauts eux-mêmes (le marché repricait le
risque de crédit des contreparties encore vivantes). D'où, dans Bâle III, une
charge en capital spécifique au risque de CVA (§11.4), puis la généralisation
du collatéral, de la compensation centrale et de la marge initiale
obligatoire, qui ont à leur tour créé FVA, MVA et KVA. Gregory raconte ce
basculement : on est passé d'un risque de contrepartie « géré par des
limites » à un ensemble d'ajustements de valeur *pricés* dans chaque
transaction et gérés par un desk xVA.

**Le schéma de calcul** est le même pour tous les ajustements : on projette
une quantité future (exposition, besoin de financement, IM, capital), on
l'intègre contre un taux de coût (probabilité de défaut, spread) et on
actualise :

$$
XVA = -\sum_i \mathbb{E}\big[\,\text{quantité}(t_i)\,\big] \times \text{coût}(t_{i-1}, t_i) \times \text{survie jointe} \times D(t_i)
$$

Tout le travail d'implémentation est dans le $\mathbb{E}[\cdot]$ : simuler
les facteurs de risque, repricer le portefeuille à chaque date future sur
chaque chemin, appliquer le netting et le collatéral. C'est le **moteur
d'exposition** (§13) — et c'est pour ça que le chantier vient après le GPU et
l'AAD.

---

## 2. Vocabulaire

| Terme | Définition |
|---|---|
| **Risque de contrepartie** (CCR) | Risque qu'une contrepartie à un dérivé fasse défaut avant la dernière échéance, alors que la valeur du contrat est positive pour nous. Bilatéral par nature : l'exposition change de signe. |
| **Exposition** | Ce qu'on perdrait en cas de défaut, avant recouvrement : $\max(V - C, 0)$. Toujours $\ge 0$. |
| **Replacement cost** (RC) | Coût de remplacement du contrat chez une autre contrepartie = l'exposition au moment du défaut. |
| **Close-out** | Procédure de résiliation après défaut (ISDA Master Agreement 1992 / 2002) : on calcule un *close-out amount*, on fait le netting, on réclame le solde dans la faillite. |
| **Netting set** | Ensemble des transactions couvertes par un même accord de netting juridiquement valide. Les expositions se compensent **à l'intérieur** du netting set, jamais entre deux. |
| **CSA** (*Credit Support Annex*) | Annexe de l'ISDA qui fixe les règles du collatéral : seuil, MTA, montant indépendant, arrondi, collatéral éligible, décotes, taux de rémunération, fréquence d'appel. |
| **VM** (*variation margin*) | Collatéral qui suit la valeur du portefeuille ; il réduit l'exposition courante. Rehypothéquable (réutilisable). |
| **IM** (*initial margin*) | Collatéral supplémentaire qui couvre la **variation possible** de valeur pendant la MPoR ; ségrégué, non réutilisable, versé par les deux parties. |
| **IA** (*independent amount*) | Ancêtre contractuel de l'IM : montant fixe demandé à une contrepartie jugée risquée, souvent unilatéral. |
| **Seuil** (*threshold*, $H$) | Exposition en dessous de laquelle on n'appelle pas de collatéral. |
| **MTA** (*minimum transfer amount*) | Montant minimal d'un appel de marge (évite les virements minuscules). |
| **MPoR** | Durée entre le dernier collatéral effectivement reçu et le close-out, pendant laquelle l'exposition peut dériver sans être couverte : délai de détection du défaut, contestation, liquidation. 10 jours ouvrés en bilatéral par défaut (§17). |
| **CCP** | Chambre de compensation centrale ; devient contrepartie de chaque membre. Exige VM + IM + contribution au *default fund*. |
| **PD**, **LGD**, **EAD** | Probabilité de défaut, perte en cas de défaut, exposition au défaut : les trois ingrédients d'une perte de crédit, $\mathbb{E}[\text{perte}] = PD \times LGD \times EAD$. |
| **Wrong-way risk** (WWR) | Dépendance défavorable entre exposition et qualité de crédit de la contrepartie (§8). |
| **RWA** | *Risk-weighted assets* ; le capital minimal est 8 % des RWA (plus les coussins). |

---

## 3. Mesurer l'exposition

### 3.1 Les métriques

Toutes sont des fonctions du temps calculées sur la distribution de
$V(t) - C(t)$ à chaque date future :

| Métrique | Définition | Usage |
|---|---|---|
| **EFV** — *expected future value* | $\mathbb{E}[V(t) - C(t)]$ | FVA symétrique ; contrôle (martingale) |
| **EE** — *expected exposure* | $EE(t) = \mathbb{E}[\max(V(t) - C(t), 0)]$ | CVA, FCA |
| **ENE** / NEE — *expected negative exposure* | $ENE(t) = \mathbb{E}[\min(V(t) - C(t), 0)]$ | DVA, FBA |
| **PFE$_\alpha$** — *potential future exposure* | quantile $\alpha$ de $\max(V(t)-C(t), 0)$ (souvent de $V(t)-C(t)$, ce qui revient au même pour $\alpha$ élevé), $\alpha = 95\%$ ou $99\%$ | limites de crédit |
| **MPFE** | $\max_t PFE_\alpha(t)$ | la limite est comparée à ce pic |
| **EPE** — *expected positive exposure* | $\frac{1}{T}\int_0^T EE(t)\,dt$ | résumé scalaire ; capital |
| **Effective EE** | $EEE(t_k) = \max\big(EEE(t_{k-1}), EE(t_k)\big)$ : l'EE rendue non décroissante | capital IMM : on suppose que les transactions qui arrivent à échéance sont remplacées |
| **EEPE** — *effective EPE* | moyenne pondérée par le temps de l'Effective EE **sur la première année** (ou jusqu'à l'échéance si elle est plus courte) | $EAD_{IMM} = \alpha \times EEPE$ |
| **EAD** | exposition au défaut utilisée par le capital | §11 |

Identité à tester : $EE(t) + ENE(t) = EFV(t)$ chemin par chemin, donc en
moyenne.

**Actualisé ou non.** Pour le CVA on intègre l'EE **actualisée**,
$EE^*(t) = \mathbb{E}[D(t)\max(V(t)-C(t),0)]$ (sous la mesure risque-neutre
avec le numéraire du compte bancaire, ou $P(0,t)\,\mathbb{E}^{t}[\cdot]$ sous
la mesure $t$-forward). Pour les limites (PFE) et le capital IMM on rapporte
des expositions non actualisées.

**Mesure risque-neutre ou historique.** Le CVA est un *prix* : facteurs
simulés sous la mesure risque-neutre, calibrés sur les prix d'options. La
PFE et les limites sont des *mesures de risque* : Gregory rappelle qu'elles
devraient l'être sous la mesure historique (dérives et volatilités
historiques). En pratique beaucoup de banques simulent tout en risque-neutre
par économie ; le moteur doit accepter les deux calibrations sans changer de
code.

**Décision (mainteneur, 2026-10-01) : on suit Gregory.** Calibration
risque-neutre pour ce qui est un prix ($EE^*$, CVA, DVA, FVA) ; calibration
historique (dérive et volatilité estimées sur l'historique de taux FRED de la
base) pour ce qui est une mesure de risque (PFE, limites, profils EPE / EEPE
affichés). Un seul moteur, deux jeux de paramètres. Fait : lot X1b (§14.4).

### 3.2 Formules fermées : la loi normale

Si $V(t) \sim \mathcal{N}(\mu, \sigma^2)$ (sans collatéral) :

$$
EE = \mu\,\Phi\!\left(\frac{\mu}{\sigma}\right) + \sigma\,\varphi\!\left(\frac{\mu}{\sigma}\right),\qquad
ENE = \mu\,\Phi\!\left(-\frac{\mu}{\sigma}\right) - \sigma\,\varphi\!\left(\frac{\mu}{\sigma}\right),\qquad
PFE_\alpha = \mu + \sigma\,\Phi^{-1}(\alpha)
$$

Pour $\mu = 0$ : $EE = \sigma\,\varphi(0) \approx 0{,}40\,\sigma$,
$PFE_{95} = 1{,}645\,\sigma$, $PFE_{99} = 2{,}33\,\sigma$. **Le « 0,4 » de
Gregory** vient de là ($\varphi(0) = 1/\sqrt{2\pi} = 0{,}3989$).

Ces formules sont les **oracles** du lot X0 : un moteur de simulation qui ne
les retrouve pas sur un produit gaussien a un bug.

### 3.3 Les profils types

| Produit | Profil d'EE | Pourquoi |
|---|---|---|
| Forward, FX forward | $\approx 0{,}4\,\sigma\sqrt{t}$, croissant jusqu'à l'échéance | un seul flux final ; la diffusion grandit en $\sqrt{t}$ |
| Swap de taux | $\approx 0{,}4\,\sigma\sqrt{t}\,(T - t)$ (à une constante près), en cloche, maximum vers $t = T/3$ | deux effets opposés : la diffusion des taux croît en $\sqrt t$, la duration restante décroît en $T - t$ |
| Swap de devises (cross-currency) | croissant, dominé par l'échange final de notionnel | le risque FX sur le notionnel final ne s'amortit pas |
| Option achetée | $EE^*(t) = V(0)$ constante (actualisée), aucune ENE | la valeur actualisée est une martingale positive, sans flux intermédiaire |
| Option vendue (prime payée d'avance) | EE nulle | l'exposition est toujours négative |
| CDS | faible, puis un saut au défaut de la référence | le risque est concentré dans un événement |

Deux détails qui comptent à l'implémentation :

- **Les pics de paiement.** Juste après un flux, la valeur du swap saute.
  Si la grille de simulation ignore les dates de flux, on rate ces pics, et
  surtout avec collatéral (§4.4), où l'essentiel de l'exposition résiduelle
  vient des flux payés pendant la MPoR. La grille doit contenir les dates
  de flux.
- **L'EPE d'un forward** vaut $\frac{1}{T}\int_0^T 0{,}4\sigma\sqrt{t}\,dt = \frac{2}{3}\times0{,}4\,\sigma\sqrt{T} \approx 0{,}27\,\sigma\sqrt T$.

### 3.4 De la simulation à l'exposition

L'algorithme de référence (Gregory, et Pykhtin & Zhu 2007) :

1. **Grille de dates** $0 = t_0 < t_1 < \dots < t_n$ : serrée au début
   (quotidienne ou hebdomadaire sur le premier mois, là où la MPoR et l'EEPE
   se jouent), puis mensuelle, puis trimestrielle jusqu'à 30 ans ; plus
   **toutes les dates de flux** ; plus, avec collatéral, les dates décalées
   $t_i - MPoR$.
2. **Simulation des facteurs de risque** sur la grille : taux (Hull-White par
   devise), FX, actions, crédit (pour le WWR), avec leurs corrélations.
3. **Repricing** de chaque transaction à chaque date sur chaque chemin :
   formule fermée quand elle existe (swap sous Hull-White : obligations
   zéro-coupon en forme fermée), sinon approximation par régression
   (*American Monte Carlo*, §13.4).
4. **Agrégation** par netting set, puis application du collatéral.
5. **Statistiques** : EE, ENE, PFE, EFV… par date, et contributions par
   transaction.

C'est $N_{\text{chemins}} \times N_{\text{dates}} \times N_{\text{trades}}$
évaluations : $10^4 \times 300 \times 10^3 = 3 \times 10^9$ pour un
portefeuille modeste. C'est le calcul type des batchs de nuit des banques, et
la raison du GPU (§13.6).

---

## 4. Réduire le risque : netting, clauses, collatéral, compensation centrale

### 4.1 Netting

- **Payment netting** : les flux d'une même date et d'une même devise se
  règlent pour leur solde (réduit le risque de règlement, pas le CCR).
- **Close-out netting** : au défaut, toutes les transactions du netting set
  sont résiliées et leurs valeurs **additionnées** ; la perte porte sur le
  solde positif :

$$
E_{\text{netté}}(t) = \max\Big(\sum_k V_k(t), 0\Big) \;\le\; \sum_k \max\big(V_k(t), 0\big) = E_{\text{brut}}(t)
$$

L'inégalité (sous-additivité de $x \mapsto x^+$) est un test.

**Le facteur de netting de Gregory.** Pour $n$ expositions normales de même
variance et de corrélation moyenne $\bar\rho$, le rapport exposition nettée /
exposition brute vaut

$$
\text{facteur de netting} = \frac{\sqrt{n + n(n-1)\bar\rho}}{n}
$$

$= 1/\sqrt{n}$ pour des transactions indépendantes, $= 1$ pour des
transactions parfaitement corrélées. Autrement dit, le netting rapporte
beaucoup sur un portefeuille diversifié, rien sur un portefeuille
directionnel.

**Contributions, incrémentales et marginales.**

- **EE incrémentale** d'une nouvelle transaction : $EE(NS + \text{trade}) - EE(NS)$.
  C'est ce qu'on facture au moment de traiter. Elle peut être négative (la
  transaction réduit le risque du netting set).
- **EE marginale (allocation d'Euler)** : pour répartir l'EE d'un netting set
  sur ses transactions de façon que la somme retombe exactement sur le total.
  Sans collatéral, $x\mapsto x^+$ est homogène de degré 1, donc
$$
EE_{NS}(t) = \sum_k \mathbb{E}\big[V_k(t)\,\mathbf{1}_{\{V_{NS}(t) > 0\}}\big]
$$
  Chaque contribution se lit sur **les mêmes chemins** que le total : aucune
  simulation supplémentaire. Même chose pour le CVA marginal. Avec seuil et
  MTA l'homogénéité est perdue et l'allocation n'est qu'approchée — à dire.

### 4.2 Clauses de résiliation et de reset

- **Break clause** (mutuelle ou optionnelle) : droit de résilier à des dates
  fixées. Si on suppose qu'on l'exerce, l'exposition s'arrête à la première
  date ; Gregory insiste sur le fait que les banques l'exercent rarement pour
  des raisons commerciales, d'où un traitement prudent.
- **Reset** : la transaction est remise à la monnaie à des dates fixées
  (paiement de la valeur), ce qui ramène l'exposition à zéro périodiquement.
- **Clauses de déclenchement** (*additional termination events*, dégradation
  de notation) : peu efficaces précisément quand on en aurait besoin.

Côté moteur : une break clause est une troncature de la grille, un reset un
flux de valeur ; les deux se modélisent sans nouveau produit.

### 4.3 Collatéral : les paramètres du CSA

| Paramètre | Effet sur le collatéral appelé |
|---|---|
| Seuil $H_C$ (pour $C$), $H_I$ (pour $I$) | on n'appelle que l'exposition au-dessus du seuil |
| MTA | pas d'appel si la variation requise est inférieure à la MTA |
| Arrondi | le montant appelé est arrondi (par exemple à 10 000) |
| IA / IM | montant additionnel indépendant de $V$ |
| Fréquence | quotidienne depuis les règles de marge (§5.1) |
| Décote (*haircut*) | un titre de valeur $X$ ne compte que pour $(1-h)X$ |
| Unilatéral / bilatéral | qui verse |
| Taux de rémunération | taux payé sur le collatéral cash reçu (souvent €STR / SOFR / Fed Funds) |

**Collatéral requis** (VM, sans MTA ni arrondi) :

$$
C(t) = \max\big(V(t) - H_C, 0\big) - \max\big(-V(t) - H_I, 0\big)
$$

La MTA rend l'appel dépendant du collatéral déjà détenu :
on ne met à jour $C$ que si $|C_{\text{requis}} - C_{\text{détenu}}| \ge MTA$.
C'est une récursion **par chemin**, séquentielle dans le temps.

### 4.4 La période de marge en risque (MPoR)

Même sous un CSA parfait (seuil nul, appels quotidiens), il reste un risque :
entre le dernier collatéral reçu et le close-out, la valeur dérive.

**Modèle classique** (Gregory ; exigé par l'IMM) : le collatéral à $t$ est
celui qui correspondait à la valeur à $t - MPoR$ :

$$
E(t) = \max\big(V(t) - C(t - MPoR),\,0\big)
$$

Approximation fermée avec seuil nul : si $V$ diffuse avec une volatilité
annuelle $\sigma_V$, l'exposition résiduelle vaut

$$
EE_{\text{collat}} \approx 0{,}4\,\sigma_V\,\sqrt{MPoR}
$$

soit, avec 10 jours ouvrés ($\sqrt{10/250} = 0{,}2$), environ **8 % de
$\sigma_V$** : c'est pour ça qu'un portefeuille bien collatéralisé a un CVA
petit mais non nul.

**Modèle avancé** (Andersen, Pykhtin & Sokol 2017, que Gregory reprend) :
pendant la MPoR, chaque partie arrête de payer la VM à des moments
différents, et **les flux des transactions** continuent ou non. Le cas qui
fait mal : nous payons un flux à la contrepartie pendant la MPoR alors
qu'elle ne paie plus le sien (ni la VM). Les pics d'exposition autour des
dates de flux deviennent alors dominants. Deux variantes dans le papier :
« Classical+ » (les deux parties arrêtent tout paiement de flux en même temps
que la VM) et « Classical− » (les flux continuent jusqu'au bout) ; le
modèle complet distingue les dates d'arrêt de chaque partie.

Conséquence pour la grille : on a besoin de $V$ aux paires
$(t_i - MPoR,\,t_i)$ **et** de la liste des flux payés dans l'intervalle, par
chemin.

### 4.5 Risques résiduels du collatéral

Gregory en fait la liste, à connaître : risque de marché (MPoR), risque
opérationnel, risque de liquidité (vendre le collatéral reçu), risque de
crédit du collatéral (titre émis par un émetteur corrélé à la contrepartie :
wrong-way), risque de FX (collatéral dans une autre devise), risque de
financement (le collatéral qu'on doit verser, §9), risque juridique
(ségrégation).

### 4.6 Compensation centrale (CCP)

- Obligatoire depuis le G20 de Pittsburgh (2009) pour les dérivés standardisés
  (swaps de taux vanilles, indices CDS).
- **Novation** : la CCP s'interpose, devient contrepartie de chacun ;
  netting multilatéral.
- Exige **VM** (quotidienne, souvent intrajournalière), **IM** (§5.4) et une
  contribution au **default fund**.
- **Cascade de défaut** (*default waterfall*), dans l'ordre : IM du membre
  défaillant → sa contribution au default fund → *skin in the game* de la CCP
  → contributions des membres survivants → appels supplémentaires
  (*assessment rights*) → mesures de fin (réduction des gains, *tear-up*).
- Dimensionnement du default fund : **Cover 2** (défaut simultané des deux
  membres les plus exposés en scénario extrême).
- Le CCR ne disparaît pas : il devient un risque de *mutualisation* (le
  default fund) et un coût de financement (IM, donc MVA).

---

## 5. La marge initiale

L'IM couvre **la perte possible pendant la MPoR** avec une confiance élevée,
là où la VM couvre la perte déjà constatée. Avec une IM à 99 % sur
10 jours, l'exposition résiduelle devient faible : le problème se déplace du
risque de crédit vers le **coût de financement** de l'IM (MVA, §10).

### 5.1 Les règles de marge des dérivés non compensés (UMR, BCBS-IOSCO)

- **VM** obligatoire, seuil nul, pour toutes les entités couvertes (depuis
  mars 2017).
- **IM** obligatoire en six phases (septembre 2016 → septembre 2022), selon
  l'encours notionnel moyen (AANA) de dérivés non compensés du groupe :
  3 000 Md€ en phase 1, jusqu'à **8 Md€** en phase 6.
- **Confiance 99 %** unilatérale, **horizon 10 jours**, période calibrée
  incluant un stress.
- IM **versée par les deux parties, brute** (pas de netting entre IM versée et
  reçue), **ségréguée**, pas de réutilisation (sauf exception encadrée).
- **Seuil d'IM** jusqu'à **50 M€** par groupe de contreparties ; **MTA**
  jusqu'à **500 k€** (VM + IM combinées).
- Deux méthodes : la grille réglementaire (§5.2) ou un modèle agréé, en
  pratique **ISDA SIMM** (§5.3).

### 5.2 La méthode standard (grille)

IM brute $= \sum_k \text{notionnel}_k \times \%_{\text{classe}}$ :

| Classe | % du notionnel |
|---|---|
| Crédit, 0–2 ans | 2 % |
| Crédit, 2–5 ans | 5 % |
| Crédit, 5 ans et plus | 10 % |
| Matières premières | 15 % |
| Actions | 15 % |
| Change | 6 % |
| Taux, 0–2 ans | 1 % |
| Taux, 2–5 ans | 2 % |
| Taux, 5 ans et plus | 4 % |
| Autres | 15 % |

Puis la reconnaissance partielle du netting :

$$
IM_{\text{nette}} = 0{,}4 \times IM_{\text{brute}} + 0{,}6 \times NGR \times IM_{\text{brute}},\qquad
NGR = \frac{\text{coût de remplacement net}}{\text{coût de remplacement brut}} = \frac{\max(\sum_k V_k, 0)}{\sum_k \max(V_k, 0)}
$$

Simple, et très conservatrice : c'est ce qui pousse tout le marché vers SIMM.

### 5.3 ISDA SIMM

Modèle de sensibilités : on part des **deltas, vegas et courbures** du
portefeuille, au format **CRIF** (*Common Risk Interchange Format*), on les
multiplie par des poids de risque calibrés par l'ISDA (révisés chaque année)
et on agrège avec des corrélations. Il imite une VaR 99 % 10 jours sans
simulation, et surtout la **méthode** est la même pour les deux parties, ce qui
évite les litiges. The method, not the amount: each party computes what it
collects from its own sensitivities, and curvature depends on their sign, so the
margin received and the margin posted differ as soon as there are options
(§14.10, #824).

**Structure.**

- 4 classes de produits : *RatesFX*, *Credit*, *Equity*, *Commodity*.
- 6 classes de risque : taux, crédit qualifiant, crédit non qualifiant,
  actions, matières premières, change.
- 4 types de marge par classe de risque : delta, vega, courbure, corrélation
  de base (tranches de crédit).
- Taux : tenors 2s, 1m, 3m, 6m, 1y, 2y, 3y, 5y, 10y, 15y, 20y, 30y, par
  sous-courbe et par devise (bucket = devise).

**Delta, pour une classe de risque.** Pour chaque facteur $k$ du bucket $b$ :

$$
WS_k = RW_k \; s_k \; CR_b
$$

($s_k$ : sensibilité, $RW_k$ : poids de risque, $CR_b$ : facteur de
concentration, $\ge 1$ au-delà d'un seuil de concentration). Dans le bucket :

$$
K_b = \sqrt{\sum_k WS_k^2 + \sum_k \sum_{l \ne k} \rho_{kl}\, f_{kl}\, WS_k WS_l}
$$

($f_{kl} = \min(CR_k, CR_l)/\max(CR_k, CR_l)$). Entre buckets :

$$
\text{DeltaMargin} = \sqrt{\sum_b K_b^2 + \sum_b \sum_{c \ne b} \gamma_{bc}\, g_{bc}\, S_b S_c},\qquad
S_b = \max\Big(\min\Big(\sum_{k\in b} WS_k,\; K_b\Big),\, -K_b\Big)
$$

**Vega** : même agrégation, sur les $VR_k = \sum_i RW^{vega}\,\sigma_{ki}\,\partial V/\partial\sigma_i$
(sensibilité à la vol, multipliée par la vol : un « vega en variance »).

**Courbure** : dérivée des vegas, pour approximer le gamma :
$CVR_k = \sum_i SF(t_{ki})\,\sigma_{ki}\,\partial V/\partial \sigma_i$ avec
$SF(t) = 0{,}5 \min(1, 14\,\text{j} / t)$. On agrège comme le delta mais
avec les **carrés** des corrélations,
$K_b = \sqrt{\sum_k CVR_k^2 + \sum_{k\ne l}\rho_{kl}^2\,CVR_k CVR_l}$ et
$K = \sqrt{\sum_b K_b^2 + \sum_{b\ne c}\gamma_{bc}^2\,S_b S_c}$ (avec $S_b$
borné par $\pm K_b$ comme pour le delta), puis

$$
\text{CurvatureMargin} = \max\Big(\sum_{b,k} CVR_{b,k} + \lambda\,K,\ 0\Big),\quad
\lambda = \big(\Phi^{-1}(0{,}995)^2 - 1\big)(1 + \theta) - \theta,\quad
\theta = \min\Big(\frac{\sum CVR}{\sum |CVR|}, 0\Big)
$$

(La méthodologie applique en plus un facteur d'échelle à la courbure des
taux ; voir la version en vigueur.)

**Agrégation finale.** Par classe de risque
$IM_r = \text{Delta} + \text{Vega} + \text{Courbure} + \text{BaseCorr}$ ; par
classe de produits
$SIMM_p = \sqrt{\sum_r IM_r^2 + \sum_r \sum_{s\ne r}\psi_{rs} IM_r IM_s}$ ;
total $= \sum_p SIMM_p$ (plus d'éventuels add-ons).

**À savoir pour l'implémentation.** La méthodologie et les paramètres sont
publiés par l'ISDA ; l'**utilisation** commerciale demande une licence. Pour
un projet personnel, coder la méthodologie publique est défendable ; les
tests unitaires officiels de l'ISDA sont réservés aux licenciés. Ce
qu'on a de mieux que la plupart des implémentations : **les sensibilités CRIF
sortent de notre AAD** (WP 17) — un portefeuille entier en une passe
adjointe.

### 5.4 IM des CCP

Modèles de VaR / Expected Shortfall historiques (typiquement 99 % à 99,7 %,
horizon 5 jours pour les dérivés compensés, fenêtre avec période de stress),
plus des add-ons de liquidité et de concentration. On ne réplique pas un
modèle de CCP : on l'approche par une VaR historique filtrée sur nos
facteurs, suffisante pour le MVA.

### 5.5 L'IM et l'exposition

Avec IM reçue $IM_C(t)$ :

$$
E(t) = \max\big(V(t) - VM(t - MPoR) - IM_C(t - MPoR),\ 0\big)
$$

Avec une IM à 99 % de la variation sur la MPoR, $\mathbb{P}(E > 0) \le 1\%$
par construction et l'EE est réduite d'un ordre de grandeur : le CVA devient
petit, le MVA grand. **L'IM versée** ne crée pas d'exposition (elle est
ségréguée : la contrepartie ne peut pas la perdre) — sauf en cas de défaut du
dépositaire.

### 5.6 Projeter l'IM future (DIM)

Le MVA et l'exposition sous IM demandent $IM(t)$ **sur chaque chemin et à
chaque date future** : c'est le problème difficile du sujet.

| Méthode | Principe | Coût | Remarque |
|---|---|---|---|
| **Profil déterministe** | IM d'aujourd'hui × décroissance (par exemple $\propto \sqrt{\text{durée restante}}$) | nul | biaisée, mais c'est le point de départ de tout le monde |
| **Régression** (Anfuso, Aziz, Giltinan & Loukopoulos 2017) | la variance conditionnelle de $\Delta V$ sur la MPoR est régressée sur l'état du chemin ; $IM(t) \approx \Phi^{-1}(0{,}99)\,\hat\sigma(t)$, recalée sur la SIMM d'aujourd'hui | faible | la méthode standard ; backtestable |
| **SIMM par chemin** | les sensibilités sont recalculées sur chaque chemin et chaque date, puis passées dans SIMM | énorme ($N_{\text{chemins}}\times N_{\text{dates}}$ calculs de sensibilités) | c'est précisément ce que l'AAD sur GPU rend faisable : **cible ambitieuse, lot X5b** |
| **Réseaux de neurones** | apprendre $\text{état} \mapsto IM$ | entraînement | lien avec le chantier 5 |

Le test de qualité d'une DIM est un **backtest** : on compare la distribution
de l'IM projetée à l'IM réellement calculée en rejouant l'historique (Anfuso
et al. décrivent la procédure).

---

## 6. Probabilités de défaut et courbes de crédit

### 6.1 Réelle ou risque-neutre

- **Probabilités historiques** (agences de notation, défauts observés) :
  pour le capital économique, les limites, les provisions.
- **Probabilités risque-neutres** (implicites des CDS ou des spreads
  obligataires) : pour le CVA, qui est un prix et doit être couvrable. IFRS 13
  impose la juste valeur, donc les spreads de marché.

Les secondes sont bien plus élevées que les premières (prime de risque de
défaut, prime de liquidité) ; Gregory discute longuement ce choix et conclut,
comme la réglementation, pour le risque-neutre.

### 6.2 Le « triangle du crédit »

Avec un spread $s$ et un recouvrement $R$ constants :

$$
\lambda \approx \frac{s}{1 - R} = \frac{s}{LGD},\qquad S(t) = e^{-\lambda t},\qquad PD(t_1,t_2) \approx e^{-s t_1/LGD} - e^{-s t_2/LGD}
$$

Exemple : $s = 150$ pb, $R = 40\%$ → $\lambda = 2{,}5\%$ par an →
$PD(0, 5\text{ ans}) = 1 - e^{-0{,}125} = 11{,}8\%$.

La courbe de hazard constante par morceaux et son bootstrap depuis des
CDS existent déjà (WP 20, `market/credit_curve.hpp`, `credit_bootstrap.hpp`).

### 6.3 Recouvrement

Conventions de marché CDS : **40 %** pour le senior non garanti, **25 %**
pour le subordonné. Le recouvrement *réalisé* après une faillite peut être
très différent de celui du CDS (le règlement par enchère fixe un prix, pas le
recouvrement final). Le CVA est **presque linéaire en LGD** à spread fixé…
sauf que le hazard lui-même dépend de LGD via le triangle : à spread
constant, le CVA est **peu sensible** à $R$ (les deux effets se compensent au
premier ordre). Bon exercice de test (§15).

### 6.4 Courbes proxy

La plupart des contreparties n'ont **pas de CDS liquide**. Le marché (et Bâle
III) accepte une courbe **proxy** construite depuis des contreparties
comparables par notation × secteur × région. Deux méthodes chez Gregory :

- **Mapping** : on affecte à la contrepartie la courbe d'un indice ou d'un
  panier (par notation et secteur).
- **Régression transversale** (Chourdakis et al. 2013) : sur l'univers des
  CDS liquides,
$$
\ln s_{i} = \beta_0 + \beta_{\text{secteur}(i)} + \beta_{\text{région}(i)} + \beta_{\text{notation}(i)} + \beta_{\text{séniorité}(i)} + \varepsilon_i
$$
  puis on lit le spread de la contrepartie sans CDS sur ses caractéristiques.

**Chez nous** : les OAS ICE BofA par notation (AAA → CCC) et par maturité
de `data-ingest` (WP 20) sont exactement une matière de mapping par notation.
C'est la seule source réaliste, et la documentation doit dire que la base
CDS-obligation et la prime de liquidité en font une approximation.

---

## 7. CVA et DVA

### 7.1 CVA unilatéral

Hypothèses : $I$ ne fait pas défaut, défaut de $C$ indépendant de
l'exposition, recouvrement constant. La perte actualisée est
$LGD \cdot D(\tau)\,E(\tau)\,\mathbf{1}_{\tau \le T}$ ; son espérance donne

$$
CVA = -LGD \int_0^T EE^*(t)\, dPD_C(t) \;\approx\; -LGD \sum_{i=1}^{n} EE^*(t_i)\; PD_C(t_{i-1}, t_i)
$$

avec $EE^*$ actualisée. Variante plus précise : évaluer l'EE au milieu de
l'intervalle, ou moyenner $EE^*(t_{i-1})$ et $EE^*(t_i)$.

### 7.2 Le CVA comme spread

Si le hazard est constant et les taux nuls, $dPD \approx \lambda\,dt$ et
$LGD\,\lambda = s$ :

$$
CVA \approx -s \int_0^T EE^*(t)\,dt = -s \times EPE \times T
\quad\Longleftrightarrow\quad
\frac{CVA}{\text{durée risquée}} \approx -\,EPE \times s
$$

**Le CVA exprimé en spread courant est l'EPE (en % du notionnel) multipliée
par le spread de crédit de la contrepartie.** C'est l'approximation de
Gregory à connaître par cœur : un swap 10 ans d'EPE 3 % face à une
contrepartie à 200 pb coûte ≈ 6 pb par an.

### 7.3 CVA d'une option achetée

$EE^*(t) = V(0)$ (valeur actualisée martingale, positive, sans flux
intermédiaire), donc

$$
CVA = -LGD \times V(0) \times PD_C(0, T)
$$

**C'est le premier test du moteur** (lot X1) : il ne dépend ni du modèle ni
de la grille.

### 7.4 CVA bilatéral : CVA + DVA

Si les deux parties peuvent faire défaut, seul le **premier défaut** compte :
après, le contrat est résilié. En supposant l'indépendance des deux défauts :

$$
CVA = -LGD_C \sum_i EE^*(t_i)\; S_I(t_{i-1})\; PD_C(t_{i-1}, t_i)
$$

$$
DVA = -LGD_I \sum_i ENE^*(t_i)\; S_C(t_{i-1})\; PD_I(t_{i-1}, t_i)
$$

($ENE \le 0$ donc $DVA \ge 0$.) Le facteur de survie de l'autre partie est
la correction « premier défaut » ; si on l'omet, on double-compte.

**Symétrie** : le CVA de $I$ sur $C$ est exactement le DVA de $C$ sur $I$ ;
BCVA est donc symétrique entre les deux parties, et c'est ce qui permet de se
mettre d'accord sur un prix. Test (§15).

### 7.5 La controverse du DVA

- Le DVA est un **gain quand notre propre crédit se dégrade** : absurde en
  gestion, et impossible à monétiser (on ne peut pas vendre de la protection
  sur soi-même, et racheter sa dette n'est qu'une approximation).
- IFRS 13 l'impose pourtant en comptabilité (risque de non-performance dans
  la juste valeur).
- Bâle III **retire les gains de DVA du capital CET1** : le régulateur ne
  croit pas à ce bénéfice.
- Le DVA recoupe le **FBA** (§9.3) : les deux monétisent notre propre spread,
  il ne faut pas les additionner sans réfléchir.

### 7.6 Exemple chiffré à reproduire (lot X3)

Swap payeur 5 ans, notionnel 100, spread de la contrepartie 200 pb à
$R = 40\%$, EE issue du moteur ; comparer :

1. la somme discrète du §7.1 ;
2. l'approximation du §7.2 ($-s \times EPE \times T$) ;
3. la même chose avec seuil, MTA et MPoR (§4) ;
4. avec IM (§5).

C'est le tableau « effet des mitigants » du WP 15 §4.

---

## 8. Wrong-way risk

### 8.1 Définition et exemples

**Wrong-way risk (WWR)** : l'exposition augmente quand la probabilité de
défaut de la contrepartie augmente. **Right-way risk** : l'inverse.

- **WWR général** : corrélation macro (une entreprise emprunteuse à taux
  variable qui a swappé en fixe : quand les taux baissent, notre swap
  receveur vaut plus… et son activité ralentit).
- **WWR spécifique** : lien structurel. Exemples canoniques :
  - une **banque d'un pays** qui nous vend de la protection CDS sur ce pays ;
  - un **FX forward** contre une contrepartie d'un pays émergent : la
    devise s'effondre au moment du défaut souverain (saut au défaut) ;
  - un **producteur de matières premières** qui couvre sa production ;
  - du **collatéral** émis par la contrepartie elle-même ou par une entité
    corrélée.
- Bâle III interdit de reconnaître le bénéfice d'une transaction à WWR
  spécifique dans le netting et impose un traitement séparé.

### 8.2 Méthodes (de la plus simple à la plus complète)

| Méthode | Principe | Référence |
|---|---|---|
| **Multiplicateur α** | le 1,4 réglementaire couvre en partie le WWR général | Bâle (IMM) |
| **Exposition conditionnelle** | remplacer $EE(t)$ par $\mathbb{E}[E(t)\mid\tau = t]$ | Gregory |
| **Hazard fonction de l'exposition** | $\lambda(t) = \exp\big(a(t) + b\,V(t)\big)$, $a(t)$ calé pour retrouver la courbe de survie de marché ; $b$ règle le WWR ($b>0$) ou le right-way ($b<0$) | Hull & White 2012 |
| **Hazard stochastique corrélé** | intensité CIR++ corrélée aux facteurs de marché | Brigo & Pallavicini 2007 |
| **Copule / défaut corrélé** | temps de défaut gaussien corrélé au facteur de marché | Gregory (modèle « simple » à corrélation) |
| **Saut au défaut** | la devise ou l'actif saute d'un facteur fixé au moment du défaut (done, §14.23) | pour les souverains et le FX |

**Choix pour le lot X6 : Hull & White 2012.** C'est le plus simple à brancher
sur un moteur existant (le hazard est une fonction de $V$ déjà simulée), il a
un seul paramètre interprétable, et il inclut l'indépendance ($b = 0$) comme
cas particulier : c'est le test de non-régression.

Mesure à publier : le **ratio CVA avec WWR / CVA indépendant** en fonction de
$b$, par type de portefeuille (payeur / receveur).

---

## 9. FVA et ColVA

### 9.1 D'où vient le coût de financement

Cas type : la banque traite un swap **non collatéralisé** avec une entreprise
et le couvre avec un swap miroir **collatéralisé** avec une autre banque. Quand
le swap client est dans la monnaie pour nous, la couverture est hors de la
monnaie : nous **versons** du collatéral sur la couverture sans en recevoir
du client. Ce collatéral, il faut l'emprunter, à notre spread de financement.
Symétriquement, quand le swap client est hors de la monnaie, nous
**recevons** du collatéral sur la couverture sans en verser : un bénéfice de
financement.

### 9.2 FCA et FBA

$$
FCA = -\sum_i EE^*(t_i)\; S_C(t_i)\,S_I(t_i)\; FS_B(t_{i-1}, t_i)\; \Delta t_i
$$

$$
FBA = -\sum_i ENE^*(t_i)\; S_C(t_i)\,S_I(t_i)\; FS_L(t_{i-1}, t_i)\; \Delta t_i
$$

$FVA = FCA + FBA$ ; $FCA \le 0$ (coût), $FBA \ge 0$ (bénéfice). Avec un
spread symétrique $FS_B = FS_L = FS$ :

$$
FVA = -\sum_i EFV^*(t_i)\; S_C S_I\; FS\; \Delta t_i
$$

L'exposition de financement est $V - C$ où $C$ **n'inclut que le collatéral
réutilisable** : l'IM ségréguée ne finance rien (elle relève du MVA).

### 9.3 Le débat

- **Hull & White (2012)** : le FVA ne devrait pas entrer dans la valorisation
  (Modigliani-Miller ; le coût de financement est compensé par le gain
  « DVA2 » sur notre propre dette). Réponse de l'industrie : les banques ont
  commencé à comptabiliser le FVA (JP Morgan a pris une charge d'environ
  1,5 Md$ en 2014), parce que le coût est réel pour le desk qui se finance
  auprès de sa trésorerie.
- **Recouvrement DVA / FBA** : les deux reposent sur notre spread. Pratiques
  cohérentes : CVA + DVA + FCA (sans FBA) ou CVA + FCA + FBA avec un DVA
  limité à la part de crédit non liée au financement. Gregory présente
  plusieurs combinaisons ; le code expose les quatre composantes séparément
  et laisse le choix de l'agrégat à l'appelant, **documenté**.
- **Cadres théoriques** : Piterbarg (2010, actualisation au taux du
  collatéral, taux de financement pour la partie non collatéralisée) ;
  Burgard & Kjaer (2011, EDP de réplication avec défaut bilatéral et
  financement) ; Brigo, Morini & Pallavicini (2013, espérances récursives,
  non linéaires quand $FS_B \ne FS_L$).

### 9.4 ColVA

- **Taux de rémunération** : si le collatéral cash est rémunéré à un taux
  $r_c$ différent du taux d'actualisation $r$, $ColVA = -\sum_i \mathbb{E}[C^*(t_i)]\,(r_c - r)\,\Delta t_i$.
  C'est ce qui justifie l'**actualisation OIS** des transactions
  collatéralisées (Piterbarg 2010) : la courbe OIS du WP 21 en est l'application.
- **Option du collatéral le moins cher** (*cheapest-to-deliver*) : quand le
  CSA autorise plusieurs devises ou titres, le verseur choisit le moins cher,
  ce qui revient à actualiser au maximum des taux de collatéral (option à
  valoriser).
- Décotes et collatéral non-cash : les titres ont un coût de repo.

---

## 10. MVA

$$
MVA = -\sum_i \mathbb{E}\big[IM_I(t_i)\big]\; S_C(t_i)\,S_I(t_i)\;\big(FS_B(t_{i-1}, t_i) - s_{IM}\big)\;D(t_i)\;\Delta t_i
$$

($IM_I$ : l'IM que **nous versons** ; $s_{IM}$ : spread de rémunération de
l'IM ségréguée, souvent nul ou négatif.) Tout le difficile est
$\mathbb{E}[IM_I(t)]$, donc la DIM du §5.6. Ordre de grandeur (Gregory) :
pour un swap compensé, le MVA peut dépasser le CVA qu'il remplace ; c'est le
coût caché de la compensation obligatoire.

Référence d'implémentation : Green & Kenyon (2015), *MVA by replication and
regression* — exactement notre approche par régression.

---

## 11. Capital réglementaire et KVA

Trois charges de capital portent sur les dérivés, en plus du risque de
marché : le **capital de risque de contrepartie** (perte de défaut), le
**capital CVA** (perte de valeur du CVA), et le **ratio de levier**.

$$
\text{Capital minimal} = 8\% \times RWA,\qquad RWA = 12{,}5 \times K
$$

(plus les coussins : conservation 2,5 %, contracyclique, systémique ; le
CET1 minimal est 4,5 %.)

### 11.1 EAD par SA-CCR (CRE52)

Méthode standard depuis 2017, qui remplace CEM et SM. **À implémenter
entièrement : c'est la formule que toute banque calcule.**

$$
EAD = \alpha\,\big(RC + PFE\big),\qquad \alpha = 1{,}4
$$

**Replacement cost.**

$$
RC_{\text{non margé}} = \max(V - C, 0),\qquad
RC_{\text{margé}} = \max\big(V - C,\; TH + MTA - NICA,\; 0\big)
$$

($NICA$ : collatéral indépendant net, IM et IA ; $TH$, $MTA$ : ceux du CSA.)

**PFE et multiplicateur** (reconnaissance de la sur-collatéralisation et de
la valeur négative) :

$$
PFE = \text{multiplicateur} \times AddOn^{\text{agrégé}},\qquad
\text{multiplicateur} = \min\left(1,\; F + (1 - F)\exp\left(\frac{V - C}{2(1 - F)\,AddOn^{\text{agrégé}}}\right)\right),\quad F = 5\%
$$

$AddOn^{\text{agrégé}} = \sum_{\text{classes}} AddOn_{\text{classe}}$ (aucune
diversification entre classes).

**Notionnel ajusté, delta, facteur de maturité.** Pour chaque transaction :

$$
D_k = \delta_k \times d_k \times MF_k
$$

- **Taux et crédit** : $d = \text{notionnel} \times SD$, durée de supervision
  $SD = \dfrac{e^{-0{,}05 S} - e^{-0{,}05 E}}{0{,}05}$ ($S$, $E$ : début et fin
  en années, $S \ge 0$, $E \ge 10$ jours ouvrés). Change : notionnel dans la
  devise de reporting. Actions, matières premières : prix × quantité.
- **Delta** $\delta$ : $+1$ long, $-1$ court pour le linéaire ; pour une
  option,
$$
\delta = \pm\,\Phi\!\left(\pm\frac{\ln(P/K) + \tfrac{1}{2}\sigma^2 T}{\sigma\sqrt{T}}\right)
$$
  (call acheté $+\Phi(d)$, call vendu $-\Phi(d)$, put acheté $-\Phi(-d)$, put
  vendu $+\Phi(-d)$ ; $\sigma$ = volatilité de supervision ; décalage $\lambda$
  permis quand $P$ ou $K$ est négatif).
- **Facteur de maturité** :
  $MF_{\text{non margé}} = \sqrt{\min(M, 1)/1}$ (en années, $M \ge 10$ jours
  ouvrés) ; $MF_{\text{margé}} = \tfrac{3}{2}\sqrt{MPoR/1\text{ an}}$.

**Add-on par classe.**

- **Taux** : un ensemble de couverture par devise, trois buckets de maturité
  (< 1 an, 1–5 ans, > 5 ans) :
$$
EN = \sqrt{D_1^2 + D_2^2 + D_3^2 + 1{,}4\,D_1 D_2 + 1{,}4\,D_2 D_3 + 0{,}6\,D_1 D_3},\qquad AddOn_{IR} = \sum_{\text{devises}} SF_{IR} \times EN
$$
- **Change** : par paire de devises, $AddOn = SF_{FX}\,\big|\sum_k D_k\big|$.
- **Crédit, actions** : par entité puis agrégation à un facteur
$$
AddOn = \sqrt{\Big(\sum_k \rho_k\, AddOn_k\Big)^2 + \sum_k (1 - \rho_k^2)\, AddOn_k^2},\qquad AddOn_k = SF_k \sum_{j\in k} D_j
$$
- **Matières premières** : même formule par ensemble (énergie, métaux,
  agriculture, autres), $\rho = 40\%$.

**Paramètres de supervision.**

| Classe | Sous-classe | Facteur $SF$ | Corrélation $\rho$ | Vol d'option $\sigma$ |
|---|---|---|---|---|
| Taux | | 0,5 % | — | 50 % |
| Change | | 4,0 % | — | 15 % |
| Crédit, single name | AAA / AA / A / BBB | 0,38 % / 0,38 % / 0,42 % / 0,54 % | 50 % | 100 % |
| | BB / B / CCC | 1,06 % / 1,6 % / 6,0 % | 50 % | 100 % |
| Crédit, indice | IG / SG | 0,38 % / 1,06 % | 80 % | 80 % |
| Actions | single name | 32 % | 50 % | 120 % |
| | indice | 20 % | 80 % | 75 % |
| Matières premières | électricité | 40 % | 40 % | 150 % |
| | autres (pétrole, gaz, métaux, agricole…) | 18 % | 40 % | 70 % |

**MPoR réglementaire** (pour $MF_{\text{margé}}$ et l'IMM) : 10 jours ouvrés
en bilatéral avec appels quotidiens ; 5 jours pour les transactions de
clients compensées ; **20 jours** si le netting set dépasse 5 000
transactions ou contient du collatéral illiquide ou des dérivés difficiles à
remplacer ; doublée après plus de deux litiges de marge sur deux trimestres.
Avec des appels tous les $N$ jours, ajouter $N - 1$.

**Validation** : le texte du Comité (BCBS 279, 2014) contient des exemples
chiffrés complets de netting sets ; les reproduire à l'unité près est le
critère d'acceptation du lot X0.

### 11.2 EAD par modèle interne (IMM, CRE53)

$$
EAD = \alpha \times EEPE,\qquad \alpha = 1{,}4\ (\text{plancher } 1{,}2 \text{ si la banque l'estime elle-même})
$$

**Pourquoi α.** L'EEPE suppose une exposition déterministe ; α corrige la
granularité du portefeuille, l'aléa de l'exposition et une partie du WWR
général. Défini comme le rapport entre le capital économique d'une
simulation complète (exposition et défauts joints) et celui calculé avec
l'EPE comme exposition déterministe. Le 1,4 vient des travaux de Canabarro,
Picoult et Wilde (2003), qui trouvaient ~1,1 sur des portefeuilles réels ;
le régulateur a pris une marge.

L'EEPE doit être calculée aussi sur une **calibration stressée** (trois ans
incluant une période de stress), et on retient la plus grande. C'est le
moteur d'exposition du lot X1 appliqué avec une autre calibration.

### 11.3 Capital de défaut : la formule IRB

$$
K = LGD \left[\Phi\!\left(\frac{\Phi^{-1}(PD) + \sqrt{R}\,\Phi^{-1}(0{,}999)}{\sqrt{1 - R}}\right) - PD\right] \times \frac{1 + (M - 2{,}5)\,b}{1 - 1{,}5\,b}
$$

$$
R = 0{,}12\,\frac{1 - e^{-50\,PD}}{1 - e^{-50}} + 0{,}24\left(1 - \frac{1 - e^{-50\,PD}}{1 - e^{-50}}\right),\qquad
b = \big(0{,}11852 - 0{,}05478 \ln PD\big)^2
$$

C'est la **perte au quantile 99,9 %** d'un modèle de Vasicek à un facteur
(ASRF), moins la perte attendue, avec un ajustement de maturité. La
corrélation d'actifs $R$ est multipliée par **1,25** pour les grandes
institutions financières (actifs ≥ 100 Md$) et les financières non régulées.
$RWA = 12{,}5 \times K \times EAD$. Approche standard (sans IRB) : poids de
risque par notation.

### 11.4 Capital CVA (MAR50)

Cadre révisé de 2020 (entré en vigueur avec la finalisation de Bâle III) ;
deux méthodes, et un raccourci :

- **Raccourci** : si le notionnel des dérivés non compensés est
  **≤ 100 Md€**, la banque peut prendre capital CVA = 100 % du capital de
  risque de contrepartie.

**BA-CVA (méthode de base).** Par contrepartie $c$ :

$$
SCVA_c = \frac{1}{\alpha}\; RW_c \sum_{NS} M_{NS}\; EAD_{NS}\; DF_{NS},\qquad \alpha = 1{,}4
$$

($M$ : maturité effective ; $DF = \frac{1 - e^{-0{,}05 M}}{0{,}05 M}$ pour
une EAD en SA-CCR, $DF = 1$ pour une EAD IMM, déjà actualisée.) Version
réduite (sans couvertures) :

$$
K_{\text{réduit}} = \sqrt{\Big(\rho \sum_c SCVA_c\Big)^2 + (1 - \rho^2)\sum_c SCVA_c^2},\quad \rho = 50\%,\qquad
K_{BA\text{-}CVA} = DS \times K_{\text{réduit}},\quad DS = 0{,}65
$$

Version complète (couvertures CDS reconnues) :
$K = DS\,\big(\beta\,K_{\text{réduit}} + (1-\beta)\,K_{\text{couvert}}\big)$,
$\beta = 0{,}25$, avec
$K_{\text{couvert}} = \sqrt{\big(\rho\sum_c (SCVA_c - SNH_c) - IH\big)^2 + (1-\rho^2)\sum_c (SCVA_c - SNH_c)^2 + \sum_c HMA_c}$
($SNH$ : couvertures single-name, $IH$ : couvertures indice, $HMA$ :
désalignement des couvertures).

Poids de risque $RW_c$ :

| Secteur | IG | HY / non noté |
|---|---|---|
| Souverains, banques centrales, BMD | 0,5 % | 2,0 % |
| Collectivités locales, entités publiques, éducation | 1,0 % | 4,0 % |
| Financières (y compris garanties par l'État) | 5,0 % | 12,0 % |
| Matériaux, énergie, industrie, agriculture, mines | 3,0 % | 7,0 % |
| Consommation, transport, stockage, services administratifs | 3,0 % | 8,5 % |
| Technologie, télécommunications | 2,0 % | 5,5 % |
| Santé, services aux collectivités, activités professionnelles | 1,5 % | 5,0 % |
| Autres | 5,0 % | 12,0 % |

**SA-CVA (méthode standard, sensibilités).** Le calcul du capital de marché
FRTB appliqué au **CVA comptable** : sensibilités delta (et vega) du CVA aux
taux, au change, aux spreads de contrepartie, aux spreads de référence, aux
actions et aux matières premières ; $WS_k = RW_k\,s_k$ ; agrégation par
bucket avec un terme de non-reconnaissance des couvertures ($R = 0{,}01$),
puis entre buckets ; multiplicateur $m_{CVA} = 1$ (MAR50.41, 1,25 avant la révision de 2020), relevable par le superviseur. Exige un modèle de CVA
approuvé **et ses sensibilités** : c'est l'usage réglementaire de l'AAD du
lot X8. Paramètres complets dans MAR50 (à lire, pas à recopier ici).

### 11.5 Capital sur les CCP

- Expositions de transaction envers une CCP qualifiée (QCCP) : poids de
  risque **2 %**.
- Contribution au default fund :
  $K_{CM,i} = \max\!\Big(K_{CCP}\,\frac{DF_i}{DF_{CCP} + DF_{CM}},\ 8\% \times 2\% \times DF_i\Big)$,
  avec $K_{CCP}$ le capital hypothétique de la CCP ($\sum EAD_i \times 20\% \times 8\%$).

### 11.6 Le ratio de levier

Fonds propres Tier 1 / exposition totale non pondérée ≥ **3 %** (plus un
coussin pour les banques systémiques). Les dérivés y entrent par l'EAD
SA-CCR, avec une reconnaissance limitée du collatéral : c'est souvent la
contrainte liante pour les portefeuilles collatéralisés. Measured on one
netting set in §14.34: there it does not bind, and why.

### 11.7 KVA

$$
KVA = -\sum_i \mathbb{E}\big[K(t_i)\big]\; CC\; S_C(t_i)\,S_I(t_i)\; D(t_i)\;\Delta t_i
$$

$K(t)$ : capital total projeté (défaut + CVA + marché, éventuellement levier) ;
$CC$ : coût du capital, typiquement **10 à 15 %** (rendement exigé par les
actionnaires, net du rendement sans risque du capital placé). Projeter
$K(t)$ en SA-CCR demande $V(t)$ par chemin (pour le RC et le multiplicateur)
mais le PFE est surtout déterministe : c'est bien moins lourd que la DIM.
Référence : Green, Kenyon & Dennis (2014).

---

## 12. Gérer les xVA : le desk, la couverture, les sensibilités

- **Le desk xVA** centralise le risque de contrepartie de la banque : chaque
  desk de trading lui « achète » la protection au prix du CVA incrémental, le
  desk xVA gère le portefeuille de CVA agrégé (netting entre desks).
- **Couvertures** : les sensibilités du CVA au spread de crédit de la
  contrepartie (CDS single-name si possible, indices sinon) et **aux facteurs
  de marché** (le CVA d'un swap payeur est une option sur le taux : on couvre
  son delta taux). Le **cross-gamma** crédit × marché n'est pas couvrable
  proprement.
- **Nombre de sensibilités** : un portefeuille de banque a des milliers de
  contreparties × des centaines de piliers de courbe. Le bump-and-reprice
  est **physiquement impossible** dans la nuit : c'est le cas d'usage
  industriel qui a fait adopter l'AAD (Capriotti & Giles ; Savine). Chez nous,
  c'est le lot X8 et le point de convergence de tout le dépôt.
- **P&L explain** : la variation quotidienne du CVA doit s'expliquer par ses
  sensibilités (thêta, deltas, spreads, nouvelles transactions). Un xVA qui
  ne s'explique pas ne se gère pas.
- **Le lissage** : $\max(V, 0)$ est non dérivable en $V = 0$, comme une
  digitale ; la dérivée par chemin reste juste en espérance (l'ensemble
  $\{V = 0\}$ est de mesure nulle) mais bruitée. La logique floue du WP 16
  (`fuzzy_evaluator`) et les proxies de régression **lisses** règlent la
  question dans le cadre de Savine & Andreasen.

---

## 13. Architecture dans quant-modeling

### 13.1 Principe : suivre Savine & Andreasen

Le second livre de Savine (avec Andreasen), *Scripting for Derivatives and
xVA*, traite le xVA **comme un produit scripté** : le netting set est agrégé
en un seul script, le CVA est lui-même un « payoff » sur ce script, les
valeurs futures sont estimées par **régression** (les mêmes proxies que le
LSMC), et l'AAD appliquée à l'ensemble donne d'un coup toutes les
sensibilités du CVA. Notre scripting (WP 16) et notre LSMC (`exercise()`)
suivent déjà ce livre ; le chantier xVA le suit aussi. **Les écarts sont
consignés en ADR** (règle du projet pour les chantiers qui suivent Savine),
en particulier les deux prévus :

- **ADR-X1 : repricing fermé quand il existe.** Les swaps et swaptions
  européennes sous Hull-White se repricent **exactement** à chaque date
  (obligations zéro-coupon en forme fermée, `HullWhiteCurveModel::zcb`,
  Jamshidian pour les swaptions). La régression est réservée à ce qui n'a
  pas de forme fermée (bermudans, callables, scripts quelconques). Raison :
  une exposition exacte est l'oracle de l'exposition par régression, et le
  cas des swaps est l'essentiel du portefeuille.
- **ADR-X2 : collatéral et IM hors du script.** Le collatéral (récursion
  sur la MTA, MPoR) et la DIM sont des post-traitements C++ sur la matrice
  $V(\text{chemin}, \text{date})$, pas des instructions du langage : ils ne
  dépendent pas du produit et le langage n'a pas à les exprimer.

### 13.2 Découpage (respecter les couches du dépôt)

| Couche | Ce qui arrive | Où |
|---|---|---|
| `market/` | courbes proxy par notation (sur les OAS ICE BofA), spreads de financement, paramètres de CSA sous forme de données | `market/credit_proxy.hpp`, `market/csa.hpp` |
| `models/` | modèle joint des facteurs : Hull-White par devise + FX + actions + hazard (WWR), corrélations ; calibration risque-neutre ou historique | `models/xva/joint_factor_model.hpp` |
| `engines/xva/` | le moteur d'exposition : grille, simulation, repricing (fermé ou par régression), matrice $V$ ; CPU puis GPU | `engines/xva/exposure_engine.hpp` |
| `risk/` (nouveau) | ce qui ne dépend ni du produit ni du modèle : netting, collatéral, métriques, intégrales xVA, allocation d'Euler, SA-CCR, BA-CVA, IRB, SIMM, grille d'IM | `risk/exposure_metrics.hpp`, `risk/collateral.hpp`, `risk/xva.hpp`, `risk/regulatory/sa_ccr.hpp`, … |
| `pricers/` | adaptateur « portefeuille + CSA + contrepartie → rapport xVA » | `pricers/adapters/xva.hpp` |
| bindings / API | `POST /api/xva/netting-set` ; événement d'audit `xva.valuation` par `api/app/audit/` (rejouable comme `pricing.valuation`) | `api/app/routers/xva.py` |
| front | la page `/xva` du WP 15 §4 | `web/src/features/xva/` |

Règles du dépôt qui s'appliquent : aucun engine ne branche sur le type de
produit (le repricing passe par une interface « valeur future » fournie par
chaque instrument, ou par le script) ; aucun instrument ne lit de marché ;
`unique_ptr` et références non propriétaires plutôt que `shared_ptr`.

### 13.3 Le moteur d'exposition

- **Sortie centrale** : une matrice $V_{k}(\omega, t_i)$ par transaction (ou
  directement par netting set quand l'allocation n'est pas demandée),
  $N_{\text{chemins}} \times N_{\text{dates}}$, plus les flux payés entre
  deux dates (pour le modèle de MPoR avancé). À $10^4$ chemins × 400 dates en
  double, 32 Mo par netting set : tient en mémoire GPU sans découpage.
- **Mesure** : simulation de Hull-White dans l'état $x(t)$ sous la mesure
  $T^*$-forward (`HullWhiteCurveModel::transition`), numéraire $P(t, T^*)$ ;
  $EE^*(t) = P(0,T^*)\,\mathbb{E}^{T^*}\!\big[E(t)/P(t,T^*)\big]$.
- **Reproductibilité** : Philox par indice de chemin et réduction dans un
  ordre fixe (comme WP 19) — le même rapport xVA sur 1 thread, 56 threads, 1
  ou 2 V100. Condition du replay (`POST /api/admin/replay/{id}`).
- **Chemins communs** : toutes les transactions, tous les netting sets, et
  les calculs avec et sans collatéral utilisent **les mêmes chemins** : les
  différences (incrémental, effet du CSA) sont alors peu bruitées.

### 13.4 AMC : repricing par régression

Pour une transaction sans forme fermée, $V(t_i) = \mathbb{E}[\text{flux futurs actualisés}\mid\mathcal F_{t_i}]$
est estimée par régression des flux futurs réalisés sur des fonctions de
base de l'état (Longstaff-Schwartz, Carriere) :

1. passe pilote sur des chemins indépendants → coefficients de régression par
   date ;
2. passe principale : $\hat V(t_i) = \beta_i^\top \psi(\text{état}_i)$.

Chaque produit avec exercice (bermudan physique) doit **suivre son état
d'exercice** chemin par chemin : après exercice, la swaption devient un
swap et son exposition continue. Le LSMC existant (`engines/mc/lsm.hpp`)
fournit la passe pilote et les bases polynomiales ; il faut l'étendre des
seules dates d'exercice à **toute la grille d'exposition**.

Pièges connus (à tester) : biais de régression dans les queues (PFE à 99 %),
choix des régresseurs (le taux swap résiduel plutôt que $x$ seul), et
régression sur les chemins de la passe principale (biais haut) contre
passe pilote séparée (notre choix, comme pour le LSMC).

### 13.5 AAD : les sensibilités du CVA

Le CVA est une espérance d'une fonction lisse par morceaux des facteurs :
son adjoint par chemin se calcule avec la tape (WP 17) en **une passe
arrière** pour toutes les sensibilités (piliers de courbe OIS et de
projection, $\sigma$ et $a$ de Hull-White, piliers de hazard de chaque
contrepartie, spreads de financement). Points de conception :

- **Différencier à travers la régression** : on fige les coefficients de la
  passe pilote (ils ne dépendent des paramètres qu'au second ordre dans
  l'espérance — l'argument est dans Savine & Andreasen et doit être redonné
  dans l'ADR).
- **Différencier à travers la calibration** Hull-White (pour des
  sensibilités aux vols de swaptions de marché) : théorème des fonctions
  implicites, comme le superbucket du lot 17h.
- **Mémoire** : check-pointing par chemin (lot 17b), pas une tape du
  portefeuille entier.
- **GPU** : adjoint par chemin sans tape, comme la vol locale du WP 19, une
  fois la version CPU validée.
- **Critère** : sensibilités AAD = différences finies à l'erreur MC près
  sur nombres aléatoires communs, et coût AAD / coût d'un pricing mesuré
  (le tableau du chantier 2 appliqué au CVA).

### 13.6 GPU

Le repricing de swaps sous Hull-White en forme fermée est un kernel
parfaitement parallèle (chemin × date × flux) ; la récursion du collatéral
est séquentielle en temps mais indépendante par chemin (un thread par
chemin). Le benchmark suit la règle du dépôt : **temps pour atteindre une
erreur donnée** sur le CVA, CPU 1 cœur / 56 cœurs / 1 V100 / 2 V100, et
égalité bit à bit.

### 13.7 Ce que l'outil doit être (décisions du mainteneur, 2026-10-01)

Le mainteneur doute que l'outil soit utilisable « en vrai » (ni portefeuilles
ni CSA réels) et en fixe donc l'objet :

1. **Un outil pédagogique auto-explicatif.** Il sert à apprendre et à
   expliquer (entretien, démonstration), mais la page doit se suffire : chaque
   étape porte son explication, sa formule (celle de Gregory) et sa source, à
   côté du chiffre calculé. Texte du site en anglais, sources savantes, tout
   chiffre défendable avec son erreur Monte-Carlo (règles du dépôt).
2. **Plusieurs portefeuilles, du simple au complexe**, avec les seuls
   produits existants :

   | # | Portefeuille | Ce qu'il enseigne |
   |---|---|---|
   | P1 | un swap payeur 10 ans, sans CSA | profil en cloche, EE / PFE / EPE, CVA ≈ spread × EPE |
   | P2 | une swaption achetée, puis vendue | $EE^* = V_0$, CVA d'une option, exposition nulle du vendeur |
   | P3 | un book directionnel (plusieurs payeurs) | le netting ne rapporte presque rien |
   | P4 | un book équilibré (payeurs et receveurs) | facteur de netting, allocation d'Euler, CVA incrémental |
   | P5 | P4 sous CSA, puis avec marge initiale | seuil, MTA, MPoR, pics de coupons, le CVA devient du MVA |
   | P6 | swaps + swaptions + bermudans, wrong-way | AMC (X4), WWR (X6), capital et KVA |

3. **Un pricing aussi proche du réel que possible.** Ce que cela demande,
   entrée par entrée :

   | Entrée | État | Écart au réel |
   |---|---|---|
   | Courbe d'actualisation | réelle : courbe de swaps SOFR 1–30 ans tirée des swaps traités (`rates.dtcc_swap_rates`), en plus de FRED | médiane des transactions du jour, pas des cotations ; rien sous 1 an |
   | Vol de Hull-White | **réelle depuis le 2026-10-01** : transactions de swaptions publiées par la DTCC (`data-ingest`, `rates.dtcc_swaptions`), inversées en vols normales ATM (`api/app/swaption_market.py`) | médianes de quelques transactions par point, pas une surface de dealer ; échéances ≤ 2 ans ; USD SOFR seulement |
   | Crédit des contreparties | réel mais proxy (OAS ICE BofA par notation) | pas de CDS single-name |
   | Termes des CSA | réels : ceux des règles de marge (seuil nul, MTA 500 k€, 10 jours) | — |
   | Transactions | synthétiques, calibrées sur des tailles réalistes | pas de portefeuille de banque public |
   | Chiffres de contrôle | à ingérer : rapports Pilier 3 (EAD, capital CVA) | ordres de grandeur seulement |

   Le verrou était la volatilité ; il est levé (issue #137). Les
   **transactions de swaptions** publiées par le référentiel central de la
   DTCC (*public price dissemination*, un fichier par jour) sont ingérées par
   `~/data-ingest` (sources `dtcc-swaptions` et `dtcc-swap-rates`), et
   `GET /api/rates/market` en tire un jeu de cotations USD SOFR : courbe de
   swaps du jour et vols normales ATM, avec le nombre de transactions derrière
   chaque point. Sur les données du 30 septembre 2026, Hull-White se cale à
   a = 4,6 %, σ = 122 pb, avec 5 pb d'écart quadratique. Les fichiers ne
   restent téléchargeables qu'environ deux ans : l'historique part de fin
   septembre 2024. Reste ouvert : la convention de prime des échéances
   longues (comptant ou à l'échéance), qui limite la grille à 2 ans
   d'échéance. L'estimation historique sur les taux reste nécessaire pour la
   mesure historique (lot X1b).

---

## 14. Les lots

Chaque lot = une branche, une issue, des tests de propriété (§15). L'ordre
suit les dépendances ; X0 ne demande aucune simulation.

| Lot | Contenu | Critère d'acceptation vérifiable |
|---|---|---|
| **X0 — Formules** | `risk/` : métriques normales (§3.2), facteur de netting, SA-CCR complet, grille d'IM + NGR, IRB, BA-CVA, intégrales CVA / DVA / FVA / MVA / KVA sur des profils donnés | exemples chiffrés du BCBS 279 reproduits ; formules normales vs intégration numérique à 1e-12 ; CVA = $-LGD\,V_0\,PD$ sur un profil constant |
| **X1 — Moteur d'exposition, taux USD** | grille (dates de flux, piliers), Hull-White $T^*$-forward, swaps et swaptions européennes en forme fermée, netting, EE / ENE / EFV / PFE / EPE / EEE / EEPE, allocation d'Euler, CPU multi-thread | $EE+ENE = EFV$ ; $EFV^*(t)$ = valeur analytique à 3 σ MC ; option achetée : $EE^* = V_0$ ; profil de swap en cloche, pic vers $T/3$ ; mêmes bits sur 1 et 56 threads ; somme des contributions d'Euler = total |
| **X2 — Collatéral** | CSA (seuil, MTA, arrondi, IA), MPoR classique puis avancée (flux pendant la MPoR), grille d'IM ; IM déterministe | EE collatéralisée ≈ $0{,}4\sigma_V\sqrt{MPoR}$ sur un produit gaussien ; monotonie en seuil et en MTA ; seuil infini = non collatéralisé ; pics de flux visibles |
| **X3 — CVA / DVA** | courbes proxy ICE BofA, CVA unilatéral et bilatéral (premier défaut), CVA incrémental et marginal, API + événement d'audit | symétrie CVA$_I$ = DVA$_C$ ; hazard nul → CVA nul ; approximation $-s\,EPE\,T$ à quelques % ; rejouable par le replay |
| **X4 — AMC** (fait : §14.6 et §14.8) | exposition par régression sur toute la grille, bermudans avec état d'exercice, scripts quelconques | sur swaps et swaptions européennes, régression = forme fermée à l'erreur MC près (EE et PFE 99 %) ; bermudan : exposition cohérente avec le prix du réseau (WP 21) à $t=0$ |
| **X5 — FVA, ColVA, MVA, KVA** (fait : §14.7) | FCA / FBA (symétrique et asymétrique), ColVA, DIM par régression (Anfuso et al.) calée sur une SIMM d'aujourd'hui, MVA ; capital projeté SA-CCR + BA-CVA → KVA | FVA symétrique = $-FS\sum EFV^*\Delta t$ ; DIM backtestée sur un historique simulé ; KVA d'un netting set vide = 0 |
| **X5b — SIMM par chemin** (fait : §14.10 ; sensibilités en forme fermée, CPU) | sensibilités CRIF par AAD sur chemins et dates, SIMM par chemin, sur GPU | SIMM à $t = 0$ = SIMM calculée directement ; DIM par chemin vs régression |
| **X6 — Wrong-way risk** (fait : §14.9 ; FX jump at default done 2026-12-27, §14.23) | hazard de Hull & White 2012, $\lambda = e^{a(t) + bV}$ ; saut FX au défaut (si le multi-devise existe) | $b = 0$ redonne X3 au bit près ; survie de marché retrouvée pour tout $b$ ; CVA croissant en $b$ sur un portefeuille payeur |
| **X7 — GPU** (fait : §14.11 ; transactions en forme fermée, bit à bit entre cartes, à 10⁻¹³ près contre le CPU) | moteur d'exposition et collatéral sur les deux V100 | égalité bit à bit CPU / 1 GPU / 2 GPU ; tableau temps pour une erreur donnée |
| **X8 — CVA par AAD** *(le capstone)* (fait : §14.13 ; transactions en forme fermée, CPU ; pas à travers la régression ni sur GPU) | sensibilités du CVA à tous les piliers (courbes, vols HW, hazards, financement), à travers la régression et la calibration ; sur GPU ensuite ; SA-CVA à partir de ces sensibilités | AAD = différences finies (CRN) à l'erreur MC ; coût AAD / pricing publié ; SA-CVA reproduit à la main sur un cas jouet |
| **X9 — Page `/xva`** (fait : §14.14) | WP 15 §4 : profils EE / PFE avec enveloppe, surface chemin × temps × exposition en 3D, décomposition par ajustement et par transaction, effet des mitigants superposé, sensibilités | chaque chiffre affiché avec son erreur MC ; convention de signe cash-flow |
| **X10 — Multi-devise** (fait : §14.15 ; formes fermées, CPU, mesure de pricing ; un seul produit ajouté, le swap de devises) | FX lognormal couplé à deux Hull-White, cross-currency swaps et FX forwards existants (`instruments/fx/forward.hpp`) ; rejoint l'issue #86 (quanto) | parité forward FX retrouvée ; profil de CCS dominé par le notionnel final |
| **X11 — Contreparties et netting sets du portefeuille** (fait : §14.16) | un portefeuille porte ses contreparties (notation, secteur, recouvrement) et leurs netting sets (CSA ou non) ; un dérivé se traite sous un netting set ; sous-onglet *Counterparties* de la page Portfolio ; contreparties d'exemple | un instrument coté n'a pas de netting set ; un netting set utilisé ne se supprime pas ; le mark d'un dérivé ne dépend pas de qui il fait face |
| **X12 — Transactions de taux et de change dans le registre** (fait : §14.16 ; sans script) | swap, swaption, bermudan, forward de change, swap de devises et script de taux comme instruments du portefeuille, à termes libres, marqués chaque jour sur la courbe du jour | P&L cumulé = valeur − flux ; un swap traité au pair vaut 0 le jour du trade ; une date sans courbe est une erreur dite, pas un mark ancien |
| **X13 — xVA d'un netting set du portefeuille** (fait : §14.16 ; sans sensibilités, swap entamé simulé depuis son prochain coupon) | `POST` qui prend le registre et un netting set, en tire les transactions (vie résiduelle, taux fixe du contrat) et appelle le moteur existant ; mêmes panneaux que `/xva`, déplacés dans `shared/` | le portefeuille d'exemple `single_swap` recomposé dans un portefeuille donne les chiffres de `/xva` au bit près |
| **X14 — Dérivés actions dans le moteur d'exposition** (fait : §14.16 ; options européennes, CPU ; plusieurs actions depuis #173, §14.19, and next to a second currency, end of §14 ; American options since, « American options on a share »; the library's other products on one share since 2026-12-28, §14.27) | modèle joint taux + action (Hull-White et action lognormale corrélés), options actions du portefeuille dans le netting set ; amélioration A6 du §20 | option achetée : $EE^* = V_0$ ; corrélation nulle et taux déterministe redonnent le profil Black-Scholes fermé |

### 14.1 Lot X0 : ce qui est fait, et les choix d'implémentation

Le lot X0 est livré dans `include/quantModeling/risk/` (`exposure_metrics.hpp`,
`xva.hpp`, `regulatory/sa_ccr.hpp`, `irb.hpp`, `ba_cva.hpp`, `im_schedule.hpp`)
avec ses tests (`tests/testExposureMetrics.cpp`, `testXvaIntegrals.cpp`,
`testSaCcr.cpp`, `testRegulatoryCapital.cpp`). Les chiffres réglementaires ont
été revérifiés contre les textes primaires ; le paragraphe est cité dans le
code. Choix à connaître pour les lots suivants :

- **Grille** : un profil est donné aux dates $t_1 < \dots < t_n$, $t_0 = 0$
  implicite, et toute intégrale en temps est la somme « à droite »
  $\sum_i f(t_i)\,(t_i - t_{i-1})$ : c'est la formule discrète de Gregory et la
  définition bâloise de l'EEPE (CRE53.13). Erreur d'ordre 1 en pas de temps
  (mesurée dans les tests) ; la variante au point milieu du §7.1 n'est pas
  codée. **No longer so since #886 (§14.18)**: every integral but the EEPE takes
  the mean of the two ends of a period.
- **Profils actualisés** : `risk/xva.hpp` reçoit $EE^*$, $ENE^*$,
  $\mathbb{E}[D\,IM]$, $\mathbb{E}[D\,K]$ déjà actualisés (c'est le moteur qui
  prend l'espérance de la quantité actualisée) ; aucune courbe de taux n'y
  entre.
- **Spreads de financement et coût du capital constants** : un scalaire par
  appel. Une structure par terme attendra le lot X5.
- **Agrégat non imposé** : CVA, DVA, FCA, FBA, MVA, KVA sont des fonctions
  séparées ; le recouvrement DVA / FBA (§9.3) reste le choix de l'appelant.
- **SA-CCR** : non couverts, faute de produit dans la librairie — tranches de
  CDO (CRE52.41), options digitales (CRE52.42 ; done since for a digital on a share,
  §14.27), plusieurs accords de marge sur
  un netting set (CRE52.74–76). L'EAD margée est plafonnée à l'EAD non margée
  (CRE52.2).
- **IRB** : la formule de CRE31.5 est publiée en image ; les coefficients sont
  validés contre les poids de risque illustratifs de CRE99 (tableau 1). Le
  plancher réglementaire de PD est laissé à l'appelant.
- **Grille d'IM** : $NGR = 0/0$ (aucune transaction de valeur positive) est
  pris égal à 1, le choix prudent ; les bornes 2 ans et 5 ans tombent dans la
  tranche inférieure. Le texte ne tranche ni l'un ni l'autre.

### 14.2 Lot X1 : ce qui est fait, et les choix d'implémentation

Livré : `engines/xva/future_value.hpp` (l'interface « valeur future »),
`engines/xva/hull_white_future_value.hpp` (swap et swaption européenne, exacts
sous Hull-White), `engines/xva/exposure_engine.hpp` (grille + simulation),
`risk/exposure_paths.hpp` (le cube et les métriques par netting set), tests
dans `tests/testExposureEngine.cpp`.

- **Aucun branchement sur le produit** : le moteur ne voit que `FutureValue`
  (`value(i, état)`, `cashflow(i, état)`, `event_times()`), construit par un
  visiteur d'instrument, comme les engines de pricing. Une transaction vendue
  est une quantité négative.
- **Valeur après paiement** : $V(t_i)$ est la valeur des flux strictement
  postérieurs à $t_i$ ; le flux de la date est rendu à part par `cashflow`.
  Le coupon flottant en cours est repricé avec son fixing lu sur le chemin
  (l'exactitude en dépend : la propriété « valeur + flux payés = martingale »
  est testée).
- **Mesure** : état $x$ de Hull-White simulé par ses transitions gaussiennes
  exactes sous la mesure $T^*$-forward, $T^*$ = dernière date de la grille ;
  le cube porte le poids d'actualisation $w = P(0,T^*)/P(t,T^*)$, de moyenne
  $P(0,t)$ (testé).
- **Deux familles de profils** : actualisés ($EE^*$, pour les xVA) et non
  actualisés, définis comme $EE(t) = EE^*(t)/P(0,t)$, c'est-à-dire
  l'espérance sous la mesure $t$-forward. La PFE est le quantile sous cette
  même mesure (chemins pondérés par $w$). EPE et EEPE sont calculées sur le
  profil non actualisé.
- **Le cube garde les transactions séparées** (`ExposurePaths`), le netting
  est un post-traitement (`exposure_statistics(paths, transactions)`) : un
  seul jeu de chemins répond pour n'importe quel netting set, pour
  l'incrémental et pour l'allocation d'Euler. Mémoire : transactions × chemins
  × dates × 8 octets, avec une limite explicite (4 Gio par défaut) au-delà de
  laquelle la simulation refuse de partir.
- **Reproductibilité** : Philox par (graine, chemin, date) ; chaque chemin
  écrit sa ligne ; les réductions se font en ordre de chemin sur un thread.
  Mêmes bits sur 1 ou 8 threads (testé).
- **Grille** : hebdomadaire le premier mois, mensuelle jusqu'à 2 ans,
  trimestrielle ensuite, plus toutes les dates d'événement. Since #886, also the
  dates that bound the jumps at the events (§14.18).
- **Swaption** : à règlement physique ; après l'expiry c'est le swap sur les
  chemins exercés (donc une exposition négative possible). Le prix fermé a
  été généralisé à toute date future (`HullWhiteExerciseRegion` : la région
  d'exercice est calculée une fois).
- **Non couverts** : swap déjà commencé (il faudrait son fixing historique),
  bermudans et scripts (lot X4), réduction de variance, EE non actualisée sous
  la mesure risque-neutre proprement dite (elle demanderait de simuler le
  compte bancaire) et calibration historique pour la PFE (§3.1).
- **Constat utile** : la valeur d'un swap est presque gaussienne (EE à 2 %
  de la formule normale) mais la PFE à 95 % est quelques pourcents sous le
  quantile normal — la convexité des obligations borne la valeur d'un swap
  payeur.

### 14.3 Lot X2 : ce qui est fait, et les choix d'implémentation

Livré : `market/csa.hpp` (les termes du CSA, en données), `risk/collateral.hpp`
(la mécanique), tests dans `tests/testCollateral.cpp`.

- **Post-traitement du cube** (ADR-X2) : `collateralise(cube, csa)` rend un
  cube à une seule « transaction », la valeur collatéralisée
  $V(t) - C(t - MPoR)$, que `exposure_statistics` traite comme les autres.
  Avec et sans CSA se comparent donc sur les mêmes chemins ; des seuils
  infinis redonnent le cube d'origine au bit près (testé).
- **Dates décalées sur la grille** : `ExposureGridSettings::margin_period_of_risk`
  ajoute $t - MPoR$ pour chaque date $t$. Les dates de reporting sont celles
  dont la date décalée existe ; avant $MPoR$, le collatéral est celui appelé
  sur la valeur d'aujourd'hui.
- **Récursion de la MTA** : le solde part de l'appel d'aujourd'hui et n'est
  mis à jour qu'aux dates décalées, dans l'ordre du temps (les appels
  quotidiens intermédiaires ne sont pas simulés). Arrondi au multiple le plus
  proche. Le montant indépendant s'ajoute au-dessus de la VM.
- **Flux pendant la MPoR** (Andersen, Pykhtin & Sokol) : trois traitements —
  `Paid` (Classical−, défaut : pics aux dates où la banque paie),
  `Withheld` (Classical+ : aucun flux échangé, pas de pic), `OnlyBankPays`
  (le cas défavorable). Le modèle complet, avec une date d'arrêt par partie,
  n'est pas codé.
- **Marge initiale** : profils déterministes, reçue et versée ; la reçue ne
  réduit que l'exposition de la banque, la versée (ségréguée) que celle de la
  contrepartie. L'EFV du cube avec IM n'est plus un besoin de financement :
  le FVA se calcule sur le cube sans IM.
- **Allocation d'Euler** non reportée sous CSA (l'homogénéité est perdue).
- **Mesuré** : l'exposition résiduelle à seuil nul suit la formule normale du
  lot X0 à 3 % près et se multiplie par $\sqrt 2$ quand la MPoR double ; sur
  un swap payeur 10 ans, le pic d'une date de coupon vaut le coupon net payé.

### 14.4 Lot X1b : mesure historique

Livré : `market/historical_rate_dynamics.hpp` (la dynamique et son
estimation), `ExposureSimulationSettings::historical` dans le moteur, le
drapeau `ExposureMeasure` sur le cube ; tests dans
`tests/testHistoricalMeasure.cpp`.

- **Simuler sous P, pricer sous Q.** Le taux court suit
  $dr = a(\theta - r)\,dt + \sigma\,dW$ sous la mesure historique, depuis le
  taux court d'aujourd'hui ; l'état du modèle est $x(t) = r(t) - f(0,t)$ et
  chaque transaction est toujours valorisée, sur chaque chemin, par le
  Hull-White risque-neutre. Seule la probabilité des scénarios change.
- **Rien n'est actualisé** : poids et facteurs d'actualisation valent 1, les
  profils sont des espérances et des quantiles simples. `profile()` refuse de
  donner un cube historique aux intégrales xVA (le CVA est un prix).
- **Estimation** par maximum de vraisemblance exact (le processus
  échantillonné est un AR(1)), avec les erreurs standard.
- **Ce que disent les vraies données** (bons du Trésor à 3 mois, FRED) :

  | Fenêtre | $a$ | $\theta$ | $\sigma$ |
  |---|---|---|---|
  | depuis 1990 | 0,11 ± 0,05 | 1,95 % ± 1,06 | 73 pb ± 1 |
  | depuis 2010 | pas de retour à la moyenne mesurable | — | 40 pb |
  | depuis oct. 2016 | 0,06 ± 0,08 | 9,4 % ± 2,7 | 49 pb ± 1 |
  | depuis oct. 2021 | 0,63 ± 0,16 | 5,3 % ± 0,4 | 58 pb ± 1 |

  **La volatilité s'estime, le niveau de long terme et la vitesse de rappel
  non** : ils changent du tout au tout selon la fenêtre. Or c'est $\theta$
  qui fait le résultat : sur un swap payeur 10 ans au pair (courbe SOFR du
  30 septembre 2026), le pic de PFE à 95 % passe de 18,5 (risque-neutre,
  vol implicite 122 pb) à 5,3 (historique depuis 1990 : les taux sont
  supposés redescendre vers 2 %). À l'affichage, $\theta$ et $a$ doivent être
  des choix visibles de l'utilisateur, pas un chiffre présenté comme mesuré.
- **Garde-fou** : une courbe dont le facteur d'actualisation saute (tenue
  plate avant son premier pilier) n'a pas de taux court de départ ; le moteur
  le refuse au lieu de simuler depuis des milliers de pourcents.

### 14.5 Lot X3 : CVA / DVA de bout en bout

Livré : `risk/xva_report.hpp` (le rapport d'un netting set), les bindings
`qm.xva_netting_set` et `qm.estimate_historical_rate_dynamics`,
`api/app/xva.py` avec `GET /api/xva/portfolios` et
`POST /api/xva/netting-set`, l'événement d'audit `xva.valuation` ; tests dans
`tests/testXvaReport.cpp` et `api/tests/test_xva.py`.

- **Rapport** : exposition (après collatéral s'il y a un CSA), CVA et DVA au
  premier défaut **avec leur erreur Monte-Carlo** (dispersion de la perte
  chemin par chemin, corrélations entre dates comprises), CVA unilatéral, FCA
  / FBA, la règle de pouce $-s \times EPE \times T$ en regard, et par
  transaction : CVA seule, **incrémental** (avec et sans la transaction, sous
  le même CSA) et **marginal** (Euler ; indéfini sous CSA). Il est rangé dans
  `risk/` et non dans `pricers/adapters/` comme le prévoyait le §13.2 : il ne
  dépend d'aucun produit.
- **Entrées, toutes lues en base, sans repli** : courbe SOFR et Hull-White
  calé sur les transactions DTCC (§13.7) ; crédit de la contrepartie et de la
  banque par notation (OAS ICE BofA, hazard constant qui reprice un CDS 5 ans,
  comme la page crédit) ; dynamique historique estimée sur le taux à 3 mois
  depuis 1990, dont chaque paramètre peut être remplacé par l'utilisateur.
- **Portefeuilles** P1 à P4 du §13.7 (`single_swap`, `bought_swaption`,
  `sold_swaption`, `directional`, `balanced`), transactions au pair sur la
  courbe du jour, notionnel de référence 10 M$ ; P5 est n'importe lequel avec
  un CSA ; P6 attend les lots X4 et X6.
- **Sur les données du 30 septembre 2026** (contrepartie BBB à 102 pb, banque
  A, 20 000 chemins) : swap payeur 10 ans, CVA −24 100 $ ± 200 (règle de
  pouce −27 200), DVA +15 600 ; book équilibré, CVA −15 700 pour −67 500 de
  CVA des transactions prises une à une ; le même sous CSA à seuil nul et MTA de 250 k$,
  CVA −3 900.
- **Constat** : avec un fixe annuel et un flottant trimestriel, un swap
  receveur porte une exposition systématique entre deux dates de coupon ; les
  portefeuilles de l'API utilisent des jambes annuelles des deux côtés
  (convention SOFR) pour ne pas mêler cet effet aux leçons.
- **Reste** : le rejeu par `POST /api/admin/replay/{id}` n'est pas branché
  (l'événement porte ce qu'il faut : requête, graine, modèle, empreintes des
  entrées) ; la page `/xva` (lot X9).

### 14.6 Lot X4a : exposition par régression (AMC), bermudans

Livré : `engines/xva/regression_future_value.hpp` (la régression et le
« jumeau par régression » d'une transaction),
`src/engines/xva/hull_white_bermudan_value.cpp` (le bermudan), la passe pilote
dans `HullWhiteExposureEngine::simulate`, le type `bermudan` dans
`qm.xva_netting_set`, deux portefeuilles dans l'API (`bermudan`,
`cancellable`) ; tests dans `tests/testExposureRegression.cpp` et
`api/tests/test_xva.py`. Les scripts quelconques sont le lot X4b (§14.8).

- **Ce qu'une transaction dit d'elle-même.** `FutureValue` gagne trois
  crochets : `needs_pilot()` / `fit(pilot)`, et la description de ce dont la
  valeur dépend — un **régime** discret (option, swap après exercice, rien) et
  des **régresseurs** continus (l'état du jour, plus ce qui a été fixé et
  reste à payer : le coupon flottant en cours). La régression se fait régime
  par régime : un polynôme ne suit pas « exercé ou non ». Le moteur ne sait
  toujours pas ce qu'est un swap.
- **Passe pilote séparée** (§13.4) : chemins indépendants (complément de la
  graine), toujours sous la mesure de pricing, simulés et ajustés sur un seul
  thread — les mêmes bits quel que soit le nombre de threads (testé). Par
  défaut **quatre fois** les chemins principaux, entre 20 000 et 200 000.
- **La cible** : $V(t_i) = \mathbb{E}[\sum_{j>i} \text{flux}_j\,N(t_i)/N(t_j) \mid \mathcal F_i]$,
  donc on régresse la somme des flux futurs réalisés, déflatés. Seuls les
  rapports de déflateurs d'un même chemin comptent.
- **Régression par tranches.** Les chemins pilotes sont triés selon l'état
  et coupés en tranches de même effectif (4 par défaut), un polynôme de degré
  2 par tranche. Un polynôme global de degré 4 ne suit pas le coude d'une
  option près de son échéance : sur la swaption européenne il plafonne à 2,5 %
  d'écart sur l'EE et 3,2 % sur la PFE à 99 %, quel que soit le nombre de
  chemins.
- **C'est le bruit qui limite, pas la base.** On régresse dix ans de flux
  sur un nombre : l'écart à la forme fermée décroît comme $1/\sqrt{N_{pilote}}$.

  | Chemins pilotes (degré 2, 4 tranches) | EE swap | PFE 99 % swap | EE swaption | PFE 99 % swaption |
  |---|---|---|---|---|
  | 20 000 | 2,1 % | 3,6 % | 2,1 % | 3,3 % |
  | 80 000 (défaut pour 20 000 chemins) | 0,9 % | 1,8 % | 0,7 % | 2,0 % |
  | 200 000 | 0,5 % | 1,0 % | 0,5 % | 1,3 % |

  (écart maximal sur le profil, en % du pic ; l'erreur Monte-Carlo de l'EE
  exacte elle-même est d'environ 1 % du pic à 20 000 chemins.) D'où le défaut
  à quatre fois les chemins principaux : un chemin pilote ne fait qu'évaluer
  des flux. Une cible moins bruitée (régresser la valeur estimée à la date
  suivante plutôt que tous les flux futurs) est l'amélioration à essayer.
- **Bermudan** : état d'exercice chemin par chemin. Tant qu'il n'a pas
  exercé, valeur de continuation par régression sur l'état à **chaque date
  de la grille** ; à chaque date d'exercice le détenteur compare avec la
  valeur du swap entré, **exacte** sous Hull-White (ADR-X1 : la forme fermée
  dès qu'elle existe), et exerce si elle est positive et supérieure (Longstaff
  & Schwartz). Ensuite la transaction **est** ce swap : valeur exacte, flux
  compris, exposition négative possible. Vendu = quantité négative, la règle
  d'exercice reste celle du détenteur.
- **Vérifications** : un bermudan à une seule date d'exercice redonne la
  swaption européenne (mêmes valeurs au bit près après l'échéance) ; valeur
  simulée 4,942 pour 4,949 au réseau (la règle estimée est sous-optimale, la
  borne est du bon côté) ; valeur actualisée + coupons payés = martingale sur
  toute la grille, à 1,5 erreur standard ; EE* du bermudan ≥ celle de
  l'européenne. `value_today()` est le prix du réseau.
- **Mesure historique.** Une régression ne dit rien hors de la plage où
  elle a été ajustée, et les scénarios historiques n'y sont pas forcément.
  Le pilote part alors d'un **état initial dispersé**, $x(0) \sim N(0, s_0^2)$,
  avec le plus petit $s_0$ tel qu'à chaque date trois écarts-types du pilote
  couvrent quatre écarts-types des scénarios historiques autour de leur
  moyenne. La loi conditionnelle du futur sachant $x(t_i)$ n'est pas touchée,
  et c'est tout ce qu'une régression estime. Sur un swap, taux ramenés à zéro
  en un an : erreur chemin par chemin 0,56 % avec, 0,99 % sans.
- **API** : portefeuille `bermudan` (un bermudan acheté) et `cancellable`
  (swap payeur 10 ans + droit d'annuler chaque année = bermudan receveur au
  taux du swap). La réponse porte `pilot_paths`.
- **Sur les données du 1ᵉʳ octobre 2026** (contrepartie BBB à 103 pb, banque
  A, 20 000 chemins, 80 000 chemins pilotes, notionnel 10 M$) :

  | Portefeuille | Valeur | CVA | DVA |
  |---|---|---|---|
  | swap payeur 10 ans | 0 | −24 900 ± 200 | +15 500 |
  | swaption 1 an → 10 ans achetée | 302 700 | −22 600 | +4 200 |
  | bermudan payeur, annuel de 1 à 9 ans | 523 100 | −31 900 ± 200 | +900 |
  | swap annulable (swap + bermudan receveur) | 469 500 | −29 300 | +60 |

  Le droit d'annuler supprime presque tout le DVA (la banque annule quand
  le swap lui est défavorable) et **augmente** le CVA : l'option est un actif.
  Temps : 4 à 5 s pour les deux simulations (prix et mesure historique) sur
  16 threads, contre 1 s sans régression.
- **Non couverts** : scripts (X4b) ; bermudan à règlement en espèces ;
  régresseurs autres que l'état pour la continuation ; biais de la règle
  d'exercice non borné par le haut (pas de dual ; since #154 A2 there is one).

### 14.7 Lot X5 : marge initiale dynamique, MVA, ColVA, capital projeté et KVA

Livré : `utils/bucketed_regression.hpp` (la régression du lot X4, sortie de
`engines/xva/` pour servir aussi au risque), `risk/initial_margin.hpp` (DIM et
son backtest), `risk/capital.hpp` (capital projeté), ColVA dans `risk/xva.hpp`,
le collatéral attendu et la marge initiale **par chemin** dans
`risk/collateral.hpp`, le tout dans `risk/xva_report.hpp`, `qm.xva_netting_set`
et `POST /api/xva/netting-set` ; tests dans `tests/testInitialMargin.cpp`,
`tests/testCapitalProjection.cpp`, `tests/testXvaReport.cpp` et
`api/tests/test_xva.py`. FCA et FBA (symétrique ou non) dataient du lot X3.

- **DIM par régression** (Anfuso, Aziz, Giltinan & Loukopoulos 2017). Pour
  chaque date, le carré du mouvement de valeur sur la MPoR (flux de la période
  compris quand le cube les garde) est régressé sur la valeur du netting set :
  c'est sa variance conditionnelle, et $IM = \Phi^{-1}(0{,}99)\,\hat\sigma$.
  Un seul polynôme de degré 2 : une variance n'a pas de coude à suivre. La
  même marge pour les deux parties (règles de marge des dérivés non compensés).
  C'est un post-traitement du cube (ADR-X2), sans produit ni modèle.
- **Pas de SIMM.** Le lot prévoyait de caler la DIM sur une SIMM d'aujourd'hui ;
  il n'y a pas de SIMM dans le dépôt, et ses paramètres ne se citent pas de
  mémoire. La DIM donne donc **son propre** montant d'aujourd'hui (écart-type
  du mouvement sur la plus longue période partant d'aujourd'hui, ramené à la
  MPoR en racine du temps), et `im_today` permet de **recaler tout le profil**
  sur un montant calculé ailleurs. *Décision à prendre par le mainteneur :
  coder la SIMM taux (lot X5b) ou s'en tenir à ce modèle.*
- **Backtest** (le critère du lot) : ajustée sur un jeu de chemins, appliquée
  à un autre, la marge est dépassée sur 0,99 % des chemins (cible 1 %), 0,91 %
  à la hausse et 1,07 % à la baisse. Deux limites visibles, et écrites dans
  l'en-tête : la dérive de la valeur sur dix jours est ignorée (d'où
  l'asymétrie), et une fois le dernier coupon fixé la valeur ne bouge plus que
  par portage — un montant infime que le modèle gaussien ne décrit pas.
- **Exposition sous marge initiale** : `CollateralSettings` accepte une marge
  par chemin. Il reste de l'exposition sur environ un chemin sur cent (testé),
  et le CVA disparaît presque. Le FVA reste celui de la marge de variation :
  la marge ségréguée ne finance rien.
- **ColVA** : $-\sum \mathbb{E}[D\,C](t_i)\,S_C S_I\,(r_c - r)\,\Delta t_i$ sur
  le collatéral détenu ($C > 0$) ou versé, lu sur la même récursion que
  l'exposition collatéralisée.
- **Capital projeté** (Green, Kenyon & Dennis 2014). EAD SA-CCR chemin par
  chemin : l'add-on est calculé une fois par date sur les transactions
  **vieillies** (maturités raccourcies), le coût de remplacement et le
  multiplicateur viennent de la valeur du chemin, la marge initiale détenue
  compte comme collatéral et comme NICA. Capital de défaut = formule IRB sur
  cette EAD, capital CVA = BA-CVA réduit ; les deux sont linéaires en EAD.
  Paragraphes vérifiés sur le texte de Bâle en ligne le 2 octobre 2026 :
  plancher de PD 0,05 % (CRE32.4), LGD fondation 45 % / 40 % (CRE32.6),
  maturité effective plancher 1 an et plafond 5 ans (CRE32.46), moyenne
  pondérée par les notionnels (CRE32.49), pas de plafond pour BA-CVA
  (MAR50.15), bermudan $S$ = première date d'exercice et $T$ = dernière
  (CRE52.32 tableau 1, CRE52.42).
- **Approximations du capital**, toutes côté réglementaire : ni capital de
  marché des couvertures ni ratio de levier (since #154 B6 the library computes
  both apart, §14.34). Since #154 B5 the supervisory
  delta of a European option is taken at each path's moneyness (the forward
  swap rate under a swaption, the spot under an equity option), and past its
  exercise date it is carried as its underlying only where it ended in the
  money; a Bermudan keeps today's moneyness and, past its last exercise date,
  is carried as its underlying swap.
- **La PD.** Faute de taux de défaut historiques en base, l'API prend par
  défaut la PD **implicite du spread** de la notation (1,7 % pour BBB), bien
  au-dessus de ce qu'estimerait le système de notation d'une banque : le
  capital est surestimé, la réponse le dit (`pd_is_market_implied`, un
  avertissement) et accepte une PD saisie. *Décision à prendre : ingérer des
  taux de défaut par notation dans `~/data-ingest`.*
- **Sur les données du 1ᵉʳ octobre 2026** (swap payeur 10 ans de 10 M$,
  contrepartie BBB, banque A, financement à 50 pb, coût du capital 10 %) :

  | | CVA | FCA | MVA | KVA | IM aujourd'hui | EAD aujourd'hui |
  |---|---|---|---|---|---|---|
  | sans CSA | −24 900 | −12 100 | 0 | −110 000 | — | 550 900 |
  | CSA (seuil nul) | −2 600 | −1 300 | 0 | −21 300 | — | 165 300 |
  | CSA + marge initiale | −20 | −1 300 | −7 400 | −4 700 | 322 200 | 45 600 |

  Le KVA est le plus gros ajustement d'un swap non collatéralisé (avec la PD
  de marché ; −83 900 avec une PD de 0,2 %). Sous marge initiale le CVA
  disparaît et le MVA qui le remplace coûte près de trois fois le CVA retiré.
- **Coût** : la DIM est réajustée pour chaque sous-ensemble (CVA incrémental
  de chaque transaction) ; le book équilibré sous CSA et marge initiale prend
  14 s à 20 000 chemins.
- **Non couverts** : DIM sous la mesure historique dans le rapport (le modèle
  s'y applique, `DynamicInitialMargin::margin`) ; régression de la dérive ;
  option du collatéral le moins cher ; FVA asymétrique récursif.

### 14.8 Lot X4b : les scripts dans le moteur d'exposition

Livré : `engines/xva/script_future_value.hpp` (`make_script_future_value`),
`ScriptedProduct::replay` (le script événement par événement),
`FutureValue::evaluate_path` et `make_workspace` (une transaction qui valorise
un chemin d'un trait, avec son état par thread), le type `script` dans
`qm.xva_netting_set` ; tests dans `tests/testExposureScript.cpp`.

- **Le script tourne sur les chemins du moteur.** À chaque événement, l'état
  $x(t)$ donne tous les facteurs d'actualisation que le script demande,
  `df(T)` $= P(t, T \mid x)$. Rejoué avec un numéraire égal à 1, ses `pays`
  **sont** les flux du chemin, date par date. Vérifié : un swap écrit en
  script paie, chemin par chemin, ce que paie le swap natif.
- **Valeur par régression** des flux à venir (la cible du lot X4a) sur l'état
  **et sur les variables du script**, qui portent ce que le chemin a déjà
  décidé. Une variable qui prend beaucoup de valeurs est un **régresseur**
  (le coupon fixé, pas encore payé) ; une variable qui en prend peu (quatre au
  plus sur les chemins pilotes) est un **régime**, avec sa propre régression
  (un drapeau `done = 1` posé à l'exercice) ; une variable identique sur tous
  les chemins est ignorée. Swap en script contre forme fermée : EE à 2 % du
  pic, PFE à 99 % à 4 %.
- **Exercice** : la règle vient du LSMC existant (`fit_exercise_policy`), sur
  le modèle hybride des scripts dont l'action n'est lue par personne. *(Until 2026-12-21; the state is now read off the evaluator, §20 A5.)* **Le
  script doit consigner l'exercice dans une variable** : vu de l'extérieur, on
  ne sait pas qu'un chemin a exercé. C'est écrit dans l'en-tête et testé (un
  bermudan réglé en espèces vaut exactement zéro après exercice).
- **Valeur d'aujourd'hui** : le prix Monte-Carlo du script (50 000 chemins par
  défaut), pas une forme fermée ; le moteur la lit désormais après la passe
  pilote.
- **Un état par thread.** L'évaluateur d'un script garde l'état du chemin : le
  moteur demande à chaque transaction un espace de travail par tâche
  (`make_workspace`) et lui passe le chemin entier (`evaluate_path`). Pour les
  transactions en forme fermée rien ne change, bit pour bit.
- **Taux seulement** : un script qui lit `spot()` ou `forward()` est refusé à
  la construction. Les scripts actions demandent le modèle joint (lot X10).
- **Capital** : SA-CCR ne décrit pas un script quelconque ; la liaison Python
  refuse de projeter le capital d'un netting set qui en contient un plutôt que
  de l'inventer.

### 14.9 Lot X6 : wrong-way risk (Hull & White 2012)

Livré : `risk/wrong_way_risk.hpp` (`wrong_way_survival`), `wrong_way_b` dans
`XvaInputs`, CVA et DVA à survie par chemin dans `risk/xva_report.hpp`, le
paramètre dans `qm.xva_netting_set` et `POST /api/xva/netting-set` ; tests dans
`tests/testWrongWayRisk.cpp` et `api/tests/test_xva.py`.

- **Le modèle** : $\lambda(t) = \exp(a(t) + b\,V(t))$, $V$ la valeur du netting
  set **avant collatéral**. Sur la grille, $\lambda$ est constant sur
  $(t_{i-1}, t_i]$ à $\exp(a_i + b\,V(t_i))$ et la survie du chemin est
  $q_i = q_{i-1}\,e^{-\lambda_i \Delta t_i}$. Post-traitement du cube (ADR-X2).
- **$a(t)$ comme dans l'article** (superseded by § « #896 » at the end: a(t) is
  now solved on the CDS of each period) : à chaque date, la valeur pour laquelle la
  survie **moyenne sur les chemins** est celle du marché (bissection, date
  après date ; l'exposant est décalé de son maximum pour ne jamais déborder).
  $b$ déplace la probabilité de défaut entre scénarios sans en créer. *Écart
  consigné* : caler sur l'obligation risquée $\mathbb{E}[D\,q] = P(0,t)\,S(t)$
  serait plus exact (la moyenne est prise sous la mesure de simulation), mais
  n'a pas toujours de solution sur une grille fine — la covariance entre la
  survie et l'actualisation dépasse le hazard du pas.
- **CVA et DVA par chemin** :
  $-LGD_C \sum D\,V^+ S_I(t_{i-1})\,(q_{i-1} - q_i)$ et
  $-LGD_I \sum D\,V^- q_{i-1}\,(S_I(t_{i-1}) - S_I(t_i))$. Avec $b = 0$ le
  rapport prend le chemin du lot X3 : **mêmes bits** (testé), et le CVA
  indépendant est toujours rendu à côté (`cva_independent`).
- **Constats** (tests ; mean survival at the market's until #896, the CDS of each period since) : la survie moyenne est celle du marché pour tout $b$ ;
  le défaut est plus fréquent là où la contrepartie doit ; le CVA croît avec
  $b$, **le DVA aussi** (là où la banque doit, la contrepartie survit plus
  longtemps, donc la banque fait plus souvent défaut la première) ; vu de
  l'autre côté, $b$ change de signe et chaque chemin a la même survie.
- **Le ratio à publier** (§8.2), sur les données du 1ᵉʳ octobre 2026, $\beta =
  b \times 10$ M$ (le paramètre de l'API) :

  | $\beta$ | −10 | −5 | 0 | +5 | +10 | +20 |
  |---|---|---|---|---|---|---|
  | swap payeur 10 ans | 0,27 | 0,54 | 1 | 1,63 | 2,34 | 3,61 |
  | book équilibré | 0,62 | 0,79 | 1 | 1,28 | 1,64 | 2,53 |
  | swaption achetée | 0,38 | 0,61 | 1 | 1,64 | 2,54 | 4,37 |

  $\beta = 10$ multiplie le hazard par $e^{0,5} \approx 1{,}65$ quand le netting
  set vaut 5 % du notionnel de plus.
- **Sous CSA l'effet disparaît presque** (swap, $\beta = 10$ : CVA −2 900 pour
  −3 500 sans dépendance). L'exposition collatéralisée est le mouvement de la
  valeur sur dix jours, pas son niveau, et il n'est pas plus grand là où la
  valeur est haute. C'est une limite du modèle, pas une bonne nouvelle : le
  wrong-way risk d'une position collatéralisée est un **saut au défaut**
  (done since, 2026-12-27, for a currency or a share: §14.23).
- **Ce que $b$ ne touche pas** : FCA, FBA, MVA, KVA gardent la courbe de
  survie de marché (given under $b$ beside them, on request, since 2026-12-28:
  « Wrong-way risk in every adjustment » below) ; pas d'allocation d'Euler sous wrong-way risk (done since,
  2026-12-19, § « #154 C4 » at the end).

### 14.10 Lot X5b : la SIMM, aujourd'hui et sur chaque chemin

Livré : `risk/simm.hpp` (la SIMM de la classe de risque taux, une devise),
`FutureValue::sensitivities` (ce à quoi la valeur d'une transaction est
sensible, dans un scénario), le calcul de la SIMM par chemin dans
`HullWhiteExposureEngine` (`ExposureSimulationSettings::simm`),
`simm_initial_margin` et `XvaInputs::margin_model` dans le rapport, le choix du
modèle dans `qm.xva_netting_set` et l'API ; tests dans `tests/testSimm.cpp`,
`tests/testSimmPaths.cpp`, `tests/testXvaReport.cpp`, `api/tests/test_xva.py`.
**La décision D1 du §20 est prise par ce lot** : la SIMM taux est codée.

- **Paramètres lus sur le document de l'ISDA**, version **2.8+2512** (calée à
  décembre 2025, en vigueur depuis le 11 juillet 2026), extraits par script du
  PDF public : poids de risque par vertex des trois groupes de devises (§33),
  matrice de corrélation 12 × 12 (§36), VRW = 0,20 (§35), HVR = 0,74 (§34),
  seuils de concentration (§74, §81). Chaque constante porte son paragraphe ;
  un test vérifie la symétrie de la matrice et des valeurs relevées dans le
  texte. L'ISDA recalibre chaque année : une nouvelle version est un
  changement de tables. **Since 2026-12-16 (§20 S6) the tables are data**:
  `src/risk/simm_parameters/isda-simm-2.8+2512.json` holds them with the
  version, its source and each table's paragraph;
  `scripts/gen_simm_parameters.py` generates the `constexpr` header
  `risk/simm_parameters.hpp` from it (`simm::version`), and a pytest fails
  when the committed header drifts from the file. A new version is a new JSON
  file and a rerun of the script. **Since 2026-12-22 (WP 38)** the versions
  stay side by side in one generated source, `simm::default_version` names the
  one used when none is, and the six risk classes are in
  `risk/simm_portfolio.hpp`.
- **Ce qui est couvert** : une devise, une sous-courbe (la courbe OIS) —
  marges delta (§7), vega (§10) et courbure (§11, avec le facteur $HVR^{-2}$
  propre aux taux). Pas plusieurs devises ni sous-courbes, pas l'inflation ni
  la base de change, pas les autres classes de risque.
- **Les sensibilités sortent des formes fermées, pas de l'AAD** (écart au
  libellé du lot, dans l'esprit de l'ADR-X1). La valeur d'un swap est une
  somme de flux × zéro-coupons : chaque terme $c\,P(t, T)$ perd
  $(T - t)\,c\,P \times 1$ pb quand son taux zéro monte d'un point de base,
  réparti sur les deux vertex qui l'encadrent. Pour une swaption européenne,
  la formule de Hull-White donne la valeur **obligation par obligation**,
  $c_k P(t, T_k)\,Q^{T_k}(\text{exercice})$, et chaque terme est aussi la
  sensibilité à $P(t, T_k)$ : la frontière d'exercice est là où le swap vaut
  zéro, la déplacer ne change rien au premier ordre (Jamshidian). Vérifié
  contre un choc de courbe suivi d'une revalorisation complète : 1 % d'écart
  au plus, dans et hors de la monnaie.
- **Vega** : la SIMM demande une sensibilité à une vol implicite ATM, qu'un
  modèle de taux court n'a pas comme paramètre. On prend la vol normale que
  le prix implique et le vega de Bachelier à cette vol, $\sigma_N\,\partial V
  / \partial\sigma_N$. Vérifié : c'est, à 2 % près, la sensibilité du prix à
  1 % de $\sigma$ de Hull-White.
- **Critère du lot** : la SIMM d'aujourd'hui = celle calculée directement à
  partir de sensibilités par choc (1 %) ; sur un chemin, à une date de coupon,
  la SIMM du moteur = celle du même swap revalorisé de zéro sur la courbe de
  ce scénario (0,5 %).
- **SIMM par chemin contre régression.** Même profil, à un facteur stable
  d'environ 1,5 : la régression lit la volatilité du modèle, la SIMM les poids
  de l'ISDA, calés sur une période de stress. Sur les données du 1ᵉʳ octobre
  2026 (CSA à seuil nul, financement à 50 pb) :

  | Portefeuille | IM aujourd'hui, SIMM | IM, régression | MVA, SIMM | MVA, régression |
  |---|---|---|---|---|
  | swap payeur 10 ans | 487 000 | 322 200 | −9 600 | −7 400 |
  | swaption achetée | 356 800 (delta 225 900, vega 60 500, courbure 70 300) | 164 900 | −5 900 | −5 400 |
  | book équilibré | 144 900 | 47 700 | −3 800 | −2 800 |

  Le book équilibré est la leçon : **trois fois** plus de marge en SIMM. Des
  swaps de maturités différentes ne se compensent qu'à la corrélation entre
  vertex près, alors qu'un modèle à un facteur les voit parfaitement couverts.
- **Trois modèles de marge dans le rapport** : la régression seule, la
  régression **recalée sur la SIMM d'aujourd'hui** (ce que prévoyait le lot
  X5), la SIMM par chemin. L'API choisit et l'annonce : SIMM quand toutes les
  transactions savent donner leurs sensibilités, régression sinon, avec la
  raison ; le choix reste possible à la main.
- **Margin received, margin posted (#824, 2026-12-22)**: two amounts per path,
  see § #824 at the end of this document. Until then the engine used the margin
  received on both sides.
- **Non couverts** : sensibilités d'un bermudan ou d'un script (valorisés par
  régression : leur valeur est une fonction de l'état, pas de chaque point de
  la courbe) — le moteur refuse la SIMM pour un netting set qui en contient ;
  sensibilités aux **taux de marché** (la SIMM le demande, §22 ; on prend les
  taux zéro) ; parts de chaque transaction sous SIMM (régression recalée) ;
  GPU (lot X7).

### 14.11 Lot X7 : le moteur d'exposition et le collatéral sur GPU

Livré : `engines/xva/exposure_program.hpp` (les transactions en tableaux
plats), `FutureValue::compile`, `risk/collateral_path.hpp` (le collatéral d'un
chemin, écrit une fois pour l'hôte et la carte), `gpu/exposure.hpp` et
`src/gpu/exposure.cu`, `ExposureSimulationSettings::device`,
`HullWhiteExposureEngine::simulate_netting_set`, le paramètre `device` de
`qm.xva_netting_set` et de l'API, `benchmarks/gpu_exposure.cpp` ; tests dans
`tests/testExposureProgram.cpp` (lancés par la CI, sans carte) et
`tests/gpu/testGpuExposure.cpp` (sur le serveur, `ctest -L gpu`).

- **Le problème, et le programme plat.** Le moteur demande sa valeur à chaque
  transaction par une interface virtuelle (`FutureValue`), qu'une carte ne
  peut pas appeler. Une transaction à forme fermée sous Hull-White n'est
  pourtant faite que de trois sortes de termes, dont aucune ne nomme un
  produit : des **exponentielles de l'état du jour**, $c\,e^{-G x(t_i)}$ (un
  flux fois un zéro-coupon) ; des **montants fixés plus tôt et payés plus
  tard** (un coupon flottant en cours) ; une **intégrale gaussienne**
  d'exponentielles sur des intervalles de l'état à une date future, avec une
  **porte** lue à cette date (une option avant son échéance, et ce qu'elle
  est devenue après). `FutureValue::compile` écrit la transaction dans ces
  termes ; le kernel les évalue. Ni le moteur ni le kernel ne savent ce
  qu'est un swap : le découpage du dépôt tient.
- **Une seule écriture.** Les fonctions d'évaluation du programme et la
  récurrence du collatéral sont marquées `QM_HOST_DEVICE` : le même code
  tourne sur l'hôte et sur la carte. `collateralise()` appelle désormais ces
  fonctions — il n'y a qu'un énoncé de ce qu'est un appel de marge — et la
  CI, qui n'a pas de carte, vérifie sur l'hôte que le programme redonne les
  valeurs et les flux de chaque transaction.
- **Deux entrées, deux usages.** `simulate()` avec `device = Gpu` rapatrie le
  **cube** : tout le post-traitement de `risk/` (collatéral, marge initiale,
  wrong-way risk, capital, rapport) tourne dessus sans changement.
  `simulate_netting_set()` fait le netting, applique le CSA et réduit les
  profils **sur la carte** : seuls EE\*, ENE\*, EFV\*, leurs erreurs et deux
  sommes pondérées par chemin reviennent (avec les probabilités de défaut
  pour poids : le CVA et le DVA, et leur erreur Monte-Carlo corrélations
  entre dates comprises). Le cube n'existe jamais : le nombre de chemins
  n'est plus borné par la mémoire de l'hôte ni le temps par la copie.
- **Reproductibilité — écart au critère du lot.** Le critère demandait
  l'égalité bit à bit CPU / 1 GPU / 2 GPU. Elle est tenue **entre les
  cartes** : chemins découpés en blocs logiques de 4 096, chaque bloc réduit
  par le même arbre, partiels repliés dans l'ordre — une carte, deux cartes,
  des lancements de n'importe quelle taille donnent les mêmes bits (testé).
  Contre le CPU elle ne peut pas l'être, pour la raison déjà établie au WP 19
  §7 : l'exponentielle et la fonction d'erreur de la carte ne sont pas celles
  de la libm, et le compilateur de la carte fusionne multiplications et
  additions. Les scénarios sont les mêmes (mêmes tirages Philox) ; les
  valeurs s'accordent à **treize ou quatorze chiffres** : écart maximal
  mesuré de 3,6 × 10⁻⁸ unité de devise sur des transactions de 10⁷ de
  notionnel, et un CVA identique au quinzième chiffre.
- **Mémoire.** Les cartes sont partagées avec le LLM de l'assistant : un
  lancement prend au plus la moitié de la mémoire libre à cet instant, et au
  plus 256 blocs. Une carte rejoint le calcul dès son premier bloc (un chemin
  vaut ici des milliers d'exponentielles ; le seuil de 128 blocs du WP 19
  est fait pour des chemins à une exponentielle).
- **`Auto`.** L'API demande `auto` : la carte quand il y en a une et que
  toutes les transactions ont une forme fermée, le CPU sinon, **avec la
  raison dans la réponse** (`device`, `gpus`, `device_reason`). Une carte
  qui échoue en cours de calcul (mémoire prise par un autre processus)
  renvoie sur le CPU au lieu de faire échouer la requête. `gpu` refuse le
  repli.

**Temps pour une erreur donnée** (`build-cuda/qm_gpu_exposure_bench 5e-4 16
4000000`) : netting set de 10 transactions (8 swaps de 2 à 20 ans, 2
swaptions), CSA à seuil nul, MTA 100 000, MPoR de 10 jours, 198 dates. Erreur
relative du CVA de 0,05 % : 126 439 chemins, CVA = −67 629 ± 34 sur chaque
ligne.

| | Temps | Rapport |
|---|---|---|
| CPU, 1 thread | 71,5 s | 1 |
| CPU, 16 threads | 8,2 s | 9 |
| CPU, 48 threads | 5,8 s | 12 |
| 1 V100, cube rapatrié puis post-traité sur l'hôte | 2,4 s (dont 1,7 s pour le cube) | 30 |
| 1 V100, réduit sur la carte | 0,206 s | 348 |
| 2 V100, réduit sur les cartes | 0,141 s | 507 |

À 4 millions de chemins (un cube de 65 Gio, qu'aucun hôte ne tient ici) :
4,8 s sur une carte, 2,4 s sur deux — 1,66 million de chemins par seconde,
et un CVA à 0,009 % près. Trois lectures :

1. **Le CPU sature bien avant 48 cœurs** (× 12) : la simulation est
   parallèle, le collatéral et les statistiques ne le sont pas.
2. **Rapatrier le cube coûte bien plus que le calculer** : 1,7 s pour
   2 Gio, quand tout le calcul réduit sur la carte prend 0,2 s. La carte ne
   paie vraiment que si la réduction s'y fait.
3. **Les lignes CPU calculent aussi la PFE** (un tri par date), que la
   réduction sur carte ne rend pas : la comparaison porte sur le CVA et son
   erreur.

**Ce que le lot change pour l'API, et ce qu'il ne change pas.** Mesuré sur le
portefeuille directionnel, 50 000 chemins, CSA : 23,0 s avant le lot, 7,6 s
après (8,2 s sans carte). La carte n'y est donc que pour 0,6 s. Le reste vient de deux corrections
de l'hôte faites en chemin : le rapport appelait `exposure_statistics` une
vingtaine de fois (CVA autonome et incrémental de chaque transaction), et
chaque appel triait tous les chemins à chaque date pour une PFE dont ces
appels n'ont pas besoin — `exposure_profile()` ne calcule que les profils,
aux mêmes bits ; et le tri de la PFE porte maintenant sur les valeurs avec
leurs poids plutôt que sur des indices. **Le temps d'une requête est
désormais celui du post-traitement sur l'hôte** (environ 7 s sur 7,6) : c'est
la suite logique, notée G1 et G2 au §20.

**Non couverts** : les transactions valorisées par régression (bermudans,
scripts) et la SIMM par chemin restent sur le CPU ; la réduction sur carte ne
donne ni PFE ni allocation d'Euler, ne prend la marge initiale que comme un
profil (pas par chemin) et ignore le wrong-way risk — pour tout cela, le
cube.

### 14.12 Décisions D2, D3 et D4 (2026-10-02)

Les trois décisions laissées au mainteneur par les lots X5 et X6 sont prises
et codées.

**D2 — la PD du capital est une fréquence historique.** La formule IRB veut
la probabilité qu'un émetteur de cette notation fasse défaut dans l'année,
telle qu'on l'a observée ; le spread implique une probabilité sous la mesure
de pricing, qui rémunère aussi le portage du risque. Mainteneur : « trouve
une table de vraies données et fais l'ingestion ».

- **Source : le répertoire central de l'ESMA (CEREP)**, où les agences de
  notation déposent leurs statistiques. Les études de défaut des agences sont
  la référence habituelle, mais leurs conditions interdisent de stocker ou de
  redistribuer les tables (l'étude 2024 de S&P interdit de reproduire son
  contenu ou de le stocker dans une base sans autorisation écrite) ; la
  notice légale de l'ESMA autorise la
  reproduction avec mention de la source. Les chiffres sont ceux des agences,
  dans un format réglementaire.
- **Ingestion** : source `rating-default-rates` de `~/data-ingest` (PR #11),
  table `credit.rating_default_rates` : par agence (S&P, Moody's, Fitch),
  année civile et catégorie de notation, le nombre de défauts et le taux en
  pourcentage. 1 028 lignes ; S&P de 2000 à 2025.
- **Contrôle** : la moyenne des taux annuels de S&P sur 2000-2025 donne
  AA 0,01 %, A 0,04 %, BBB 0,11 %, BB 0,53 %, B 2,96 %, CCC 24,7 % ; l'étude
  de S&P sur 1981-2024 donne 0,02 %, 0,05 %, 0,14 %, 0,56 %, 2,93 % et
  26,1 % (CCC/C).
- **Usage** : sans PD saisie, l'API prend la moyenne des taux annuels de la
  catégorie de la contrepartie (S&P, dont l'échelle est celle de la page),
  l'annonce avec ce sur quoi elle repose (`pd_source`, `pd_reason`,
  `market.default_rate`) et la consigne dans l'événement d'audit. Table
  absente : erreur explicite, pas de repli sur le spread. Le plancher de
  0,05 % (CRE32.4) s'applique à AAA, AA et A.
- **Effet** (swap payeur 10 ans, contrepartie BBB, 1ᵉʳ octobre 2026) : PD de
  0,11 % au lieu de 1,69 % implicite du spread ; capital de défaut 20 000 au
  lieu de 55 400 ; KVA −78 500 au lieu de −110 000. Le capital CVA ne dépend
  pas de la PD.
- **Limites** : la cohorte est celle de l'entité européenne de l'agence (peu
  de noms en AAA) ; moyenne simple des années, l'ESMA ne publiant pas le
  dénominateur ; la catégorie CCC seule (CC et C, une poignée de noms par an,
  sont laissées de côté) ; pas de PD « through the cycle » au sens d'un
  système de notation interne.

**D3 — le wrong-way risk se choisit par un bouton de scénario, expliqué au
survol.** Le paramètre $b$ n'a pas de cotation et ne peut pas s'estimer sur
des courbes par notation. `GET /api/xva/portfolios` renvoie les scénarios
(`wrong_way_scenarios`) : indépendant ($b = 0$), wrong-way (10), wrong-way
fort (20), right-way (−10), chacun avec le texte du survol, dont les chiffres
sont calculés à partir du paramètre (le hazard monte de 65 % quand le netting
set gagne 5 % du notionnel de référence, est multiplié par 2,7, baisse de
39 %). La page `/xva` (X9) affiche ces boutons ; le champ numérique de la
requête reste pour qui veut une autre valeur. L'estimation historique reste
notée (C6).

**D4 — une transaction en script a une exposition, un CVA et un capital.**
Mainteneur : « Savine a littéralement fait le scripting compatible pour
xVA ». C'est la thèse d'Andreasen et Savine : les flux sont *la*
représentation de la transaction, et tout calcul — valeur, exposition,
capital — se fait dessus. L'exposition existait (lot X4b) ; il manquait le
capital, parce que SA-CCR part d'une description réglementaire (classe
d'actif, notionnel, dates, sens) qu'un script ne porte pas.

- **La méthode des modèles internes** (CRE53, relue sur le texte) n'en a pas
  besoin : $EAD = 1{,}4 \times$ Effective EPE (CRE53.11, 53.14), l'Effective
  EE étant l'EE rendue non décroissante à partir de l'exposition courante
  (53.12) et l'Effective EPE sa moyenne sur la première année (53.13). La
  maturité effective est un rapport d'aires (53.20), plafonnée à cinq ans
  pour le capital de défaut et pas pour le BA-CVA, dont elle remplace
  l'actualisation prudentielle (MAR50.15). Codée dans `risk/capital.hpp`
  (`ExposureMethod::InternalModel`, `internal_model_exposure`).
- **Ce qu'un modèle agréé fait et que l'outil ne fait pas** : l'exposition
  d'une date future est celle attendue aujourd'hui (le profil à partir de
  $t$), pas celle que la banque calculerait dans chaque scénario, qui
  demanderait une simulation dans la simulation ; le profil vient de la
  simulation de pricing (la note 1 de CRE53.12 le permet) ; la calibration
  stressée (53.7) n'est pas faite. *(2026-12-27: the exposure of each scenario and
  the stressed calibration are now options, §14.22.)*
- **Dans l'API** : `capital.method` vaut `auto` (SA-CCR, sauf si le netting
  set contient un script : modèle interne, avec la raison), `sa_ccr` ou
  `internal_model` — demandable sur des swaps, pour comparer. `scripts`
  ajoute jusqu'à trois transactions en script au portefeuille ; le
  portefeuille `custom` n'est fait que d'elles ; `scripted_swap` est le swap
  payeur 10 ans écrit en script par l'API. Un script qui ne se lit pas, qui
  lit un spot ou qui est dans le passé est une erreur 422 avec le message du
  parseur.
- **Vérifié** : le swap écrit en script a le CVA du swap natif (−24 841
  contre −24 914), la même EAD par modèle interne (283 300 contre 283 000)
  et le même KVA (−46 400 contre −46 500), en 5 s pour 20 000 chemins.
- **SA-CCR contre modèle interne**, même swap : EAD de 550 900 contre
  283 000, KVA de −78 500 contre −46 500. L'approche standard est construite
  pour être la plus prudente des deux.
- **Ce qui suit du script** : exposition par régression (CPU), valeur
  d'aujourd'hui par Monte-Carlo, marge initiale par le modèle de régression
  (la SIMM demande des sensibilités).

### 14.13 Lot X8 : les sensibilités du CVA par différentiation adjointe

Livré : `engines/xva/xva_risks.hpp` et `src/engines/xva/xva_risks.cpp`
(`HullWhiteExposureEngine::xva_risks`, `xva_values`),
`engines/xva/xva_market_risks.hpp` (des entrées du modèle aux cotations),
`risk/regulatory/sa_cva.hpp` (SA-CVA, MAR50), le programme plat et le
collatéral rendus génériques sur le type de nombre
(`engines/xva/exposure_program.hpp`, `risk/collateral_path.hpp`),
`qm.xva_sensitivities`, `POST /api/xva/sensitivities`,
`benchmarks/xva_aad_cost.cpp` ; tests dans `tests/testXvaRisks.cpp`,
`tests/testXvaMarketRisks.cpp`, `api/tests/test_xva.py`.

**L'algorithme est celui du livre** (WP 17 §7), le moteur d'exposition à la
place du modèle et du produit :

1. les **entrées** sont les feuilles de la tape : le taux zéro de chaque
   pilier de la courbe, $a$ et $\sigma$ de Hull-White, les hazards des deux
   parties, les LGD, les spreads de financement ;
2. **avant la marque**, une fois : tout ce avec quoi la simulation est montée
   est enregistré comme fonction de ces entrées — transitions de l'état,
   poids d'actualisation, **chaque coefficient de chaque transaction**,
   probabilités de défaut. C'est le programme plat du lot X7 qui le permet :
   chaque coefficient garde sa **source** (les dates dont il vient) et se
   recalcule dans n'importe quel type de nombre ;
3. **après la marque**, chemin par chemin : l'état, la valeur du netting set
   à chaque date, le collatéral, et le CVA, le DVA, le FCA et le FBA *du
   chemin* ; une passe arrière les porte tous jusqu'à la marque
   (multi-adjoint, WP 17 lot 17f), et la tape est rembobinée ;
4. par **lot de 64 chemins**, ce qui s'est accumulé à la marque descend
   jusqu'aux entrées : les risques du lot. Leur dispersion donne l'erreur
   Monte-Carlo de chaque sensibilité (ADR-A6).

Le même code tourne en `double` (`xva_values`) : c'est contre lui que les
sensibilités sont contrôlées, par différences finies sur les mêmes scénarios,
et contre lui que le coût est mesuré.

**Le critère du lot.**

- *AAD = différences finies.* Les 17 entrées × 5 ajustements d'un book de
  swaps, sous CSA, d'un book d'options : l'adjoint égale la différence
  centrée du même estimateur à 2 × 10⁻⁵ près (dix chiffres à 64 chemins ; la
  différence finie, elle, se dégrade avec le nombre de chemins, car chaque
  chemin dont l'exposition change de signe à l'intérieur du choc la fausse).
- *Coût.* Netting set de 10 transactions sous CSA, 21 entrées, 5 ajustements
  (`build/qm_xva_aad_bench`) : une valorisation 0,53 s, toutes les
  sensibilités 4,6 s, soit **8,8 valorisations** sur un thread, là où choquer
  chaque entrée dans les deux sens en demande 42. Sur les données de marché
  (27 entrées), le rapport mesuré par requête est de 8 à 10.
- *SA-CVA à la main.* Un portefeuille jouet dont le capital se calcule de
  tête (une sensibilité par classe, puis deux avec leur corrélation), et les
  tables relues sur le texte.

**Le lissage de l'exercice — le point où l'adjoint se trompe sans prévenir.**
Une swaption à règlement physique devient un swap ou rien à son échéance.
Chemin par chemin, l'indicatrice ne bouge pas quand la courbe bouge un peu :
l'adjoint ignore les chemins qui changent de côté. Pour la *valeur* de
l'option cela ne coûte rien (elle vaut zéro à la frontière) ; pour
l'**exposition après l'échéance**, si : un swap qui vaut zéro à l'échéance a
une exposition attendue positive ensuite. Mesuré sur une swaption achetée
2 ans dans 8, sensibilité du CVA au taux 10 ans : −2,35 M par l'adjoint brut,
−2,86 M par un choc large, soit **18 % d'écart**. L'indicatrice est donc
remplacée par une rampe (la logique floue du livre de scripting), d'une
demi-largeur de 5 % de l'écart-type de la valeur du swap à l'échéance :
l'adjoint donne −2,856 M, et le CVA bouge de 0,002 %. Un test le garde.

**Des entrées du modèle aux cotations** (WP 17 §11). Les cotations
déterminent les entrées par trois calibrations, chacune dérivée à sa solution
et non à travers ses itérations :

- la **courbe** est le bootstrap des taux de swap : $dz/dq$ ;
- **$a$ et $\sigma$** minimisent $\sum w\,(v - m)^2$. La condition
  d'optimum est $F(\theta; z, m) = J^\top W (v - m) = 0$, d'où
  $d\theta/dm = (\partial F/\partial\theta)^{-1} J^\top W$ et
  $d\theta/dz = -(\partial F/\partial\theta)^{-1}\,\partial F/\partial z$.
  **Écart à l'ADR-A9** : le hessien de Gauss-Newton ($J^\top W J$) néglige
  les dérivées secondes pondérées par les résidus. Deux paramètres ne
  reproduisent pas douze vols : les résidus valent quelques points de base,
  et l'approximation se trompait d'un quart sur $da/dq$. On garde donc
  $\partial F/\partial\theta$ entier ;
- les **hazards** sont le bootstrap des spreads de crédit : $dh/ds$, et
  $dh/dz$ — à spreads fixés, les hazards qui les reprisent bougent avec la
  courbe, ce qui déplaçait le risque de taux de plus de 10 % sur un pilier.

Un taux de swap agit donc par trois chemins : la courbe, le modèle recalé sur
elle, les hazards. Vérifié contre le calcul direct, « choquer la cotation,
reconstruire la courbe, recaler, repricer » à 2 %. Ces jacobiennes sont
celles de petites fonctions déterministes à forme fermée ; elles sont prises
par différences centrées (erreur de l'ordre de 10⁻⁹), là où le WP 17 les
enregistre sur une tape. La carte est linéaire : elle est appliquée lot par
lot, et chaque risque de marché garde son erreur Monte-Carlo.

**SA-CVA** (MAR50.42 à 50.77, relu sur le texte, formules d'agrégation
comprises). Capital à partir des sensibilités du CVA **réglementaire**
(unilatéral, MAR50.3) : delta de taux aux cinq échéances 1, 2, 5, 10, 30 ans
(pondérations 1,11 % à 0,74 %, corrélations du tableau 4), vega de taux
(choc relatif de toutes les vols, pondération 100 %), delta du spread de la
contrepartie à 6 mois, 1, 3, 5, 10 ans (pondération par secteur et qualité,
tableau 7 ; corrélation de 90 % entre échéances). Le texte autorise l'AAD
(MAR50.47, FAQ 1). Sur les données du 1ᵉʳ octobre 2026, swap payeur 10 ans,
contrepartie BBB financière : delta de taux 14 700, vega 25 200, spread
117 100, **157 000 au total** — le spread de la contrepartie domine, comme
attendu. Le BA-CVA du même swap vaut 100 600.

**SA-CVA, FX and equity classes** (issue #173, `sa_cva::capital`). The
foreign-exchange (MAR50.59 to 50.62) and equity (MAR50.70 to 50.73) delta and
vega classes are in the library: one risk factor per bucket (a currency other
than the reporting one; an equity bucket of Table 11), risk weights 11 % (FX
delta), 100 % (FX vega), Table 12 (equity delta), 78 % / 100 % (equity vega,
large caps / others), cross-bucket correlations 60 % (FX) and 15 / 45 / 75 /
0 % (equity, MAR50.71). These two classes take eligible-hedge sensitivities:
$WS_k = RW_k\,(s_k^{CVA} - s_k^{hdg})$ (MAR50.51, 50.52) and
$K_b = \sqrt{WS_b^2 + R\,(WS_b^{hdg})^2}$ with $R = 0.01$ (MAR50.53), then
$K = m_{CVA}\sqrt{\sum_b K_b^2 + \sum_{b\neq c}\gamma_{bc}S_bS_c}$ with $S_b$
clamped to $[-K_b, K_b]$. The aggregation formulas are images in the corpus copy
of MAR50 (only their prose is transcribed); the published formulas are used.
Tests: `tests/testSaCvaFxEquity.cpp` (hand-worked cases, a perfect hedge leaves
$\sqrt{R}$ of it, sign symmetry, homogeneity, order invariance, monotonicity).
Fed by the two-factor adjoint since 2026-12-27: see §14.20.

**Ce que la mesure a appris sur la tape.**

- Le netting set n'a pas besoin de la valeur de chaque transaction : les flux
  de même échéance de toutes les transactions linéaires forment un seul
  terme. Deux fois moins d'exponentielles, en valeur comme en adjoint.
- **L'adjoint ne passe pas à l'échelle au-delà de 8 threads sur cette
  machine** : 20 000 chemins en 5,4 s sur 8 threads, 6,1 s sur 16, 8,5 s sur
  32. La tape d'un chemin pèse environ deux mégaoctets ; à 16 threads elles
  ne tiennent plus ensemble dans le cache de dernier niveau. La liaison
  Python s'arrête à 8.
- `Tape::multi` et `Node::num_adj` deviennent `thread_local`, comme la tape
  (ADR-A2) : le multi-adjoint du lot 17f ne pouvait pas tourner en parallèle.

**Écarts au libellé du lot**, assumés :

- **pas à travers la régression** : bermudans et scripts sont refusés avec la
  raison. Il faudrait écrire la régression évaluée (polynômes par bucket,
  état d'exercice) dans le type de nombre générique. *Update (#154 X8-A1,
  2026-12-27)*: done for Bermudans, §14.26 ;
- **pas sur GPU** : la version CPU est validée, l'adjoint par chemin sans
  tape reste à écrire ;
- marge initiale, wrong-way risk et capital ne sont pas dérivés ; un MTA ou
  un arrondi font sauter le collatéral, et ces sauts sont laissés de côté
  (l'API le dit) ;
- une seule courbe ;
- pas d'événement d'audit pour une requête de sensibilités : le contrat de
  `xva.valuation` porte une EPE et une PFE que ce calcul n'a pas.

**Ne pas ajouter de produits** (règle de la roadmap) : le portefeuille de
démonstration n'utilise que ce qui existe — swaps, swaptions, bermudans, FX
forwards, options actions, CDS (WP 20), scripts.

### 14.14 Lot X9 : la page `/xva`

Livré : `web/src/features/xva/` (la page et ses quatre onglets),
`web/src/shared/api/xva.ts`, `web/src/shared/viz/charts/ProfileChart.tsx`,
la route `/xva` et sa carte sur la page d'accueil ; côté moteur, les
quantiles de la valeur (`ExposureStatistics::value_quantiles`,
`XvaInputs::quantile_levels`), rendus par `POST /api/xva/netting-set`
(`exposure.quantile_levels`, `exposure.value_quantiles`). Tests :
`web/src/features/xva/xva.integration.test.tsx` sur des réponses enregistrées
de la vraie API (`shared/test/xva.fixtures.json`),
`ExposureEngine.TheQuantilesOfTheValueBracketThePfe`, `api/tests/test_xva.py`.

**Ce que la page montre.** Tout ce qui définit la vue est dans l'URL
(portefeuille, notations, CSA, scénario de wrong-way risk, spread de
financement, chemins, onglet) : une vue est un lien.

- *Exposure* : EE, ENE et PFE sur un éventail de quantiles de la valeur
  (1–99 %, 5–95 %, 20–80 %), l'EE sans CSA en pointillé quand il y en a un,
  la mesure de pricing ou la mesure historique au choix ; dessous, la
  **surface scénario × temps × valeur** dans le `SurfaceView` du lot 05.
- *Adjustments* : CVA, DVA, FVA, ColVA, MVA, KVA, signés en flux (un coût est
  négatif), avec le même netting set sans collatéral à côté ; chaque
  ajustement avec son texte, sa formule (notation de Gregory) et sa source ;
  puis la part de chaque transaction (CVA autonome, incrémental, marginal).
- *Margin and capital* : marge initiale projetée et son modèle, EAD, capital
  de défaut et CVA, KVA, avec la méthode choisie par le serveur et sa raison.
- *Sensitivities* : le lot X8, calculé à la demande ; coût en valorisations,
  barres par cotation avec leur erreur, table SA-CVA ; un portefeuille non
  couvert (bermudan, script) affiche la raison donnée par l'API.

Les boutons de scénario de la décision D3 sont là, expliqués au survol.

**La surface n'est pas « chemin × temps ».** Rapatrier des chemins pèserait
(5 000 × 60 valeurs) pour une image illisible : des chemins voisins dans le
cube ne le sont pas dans le marché. L'axe est donc le **rang du scénario** :
quinze quantiles de $V(t)$ à chaque date, tirés du tri que la PFE paie déjà.
La PFE est une ligne de cette surface, l'EE la moyenne de ce qui dépasse
zéro. Les quantiles sont ceux de la mesure de pricing ; sous la mesure
historique la page ne montre que les profils.

**Chaque chiffre avec son erreur Monte-Carlo** — le critère du lot. Le CVA
et le DVA l'avaient (lot X3) ; les autres l'ont reçue dans un second temps,
par trois estimateurs selon ce qu'est le chiffre :

- **par chemin** pour ce qui est la moyenne sur les chemins d'une somme sur
  les dates — FCA, FBA, ColVA, MVA : la dispersion des sommes par chemin,
  corrélations entre dates comprises. Le FVA a la sienne, plus petite que la
  somme de celles du FCA et du FBA : le coût et le bénéfice viennent de
  scénarios opposés. Celle du MVA est conditionnelle au modèle de marge : elle
  ne porte pas le bruit de la régression qui l'a calé ;
- **par lots** (*batch means*, au plus 32 lots d'au moins huit chemins) pour
  ce qui n'est pas une moyenne sur les chemins — l'EPE effective (un maximum
  courant du profil), le KVA (le capital par modèle interne est une fonction
  de tout le profil attendu), et l'EPE avec elles : chaque lot donne son
  chiffre, leur dispersion donne l'erreur ;
- **par les statistiques d'ordre** pour la PFE : la demi-distance entre les
  quantiles de niveaux $\alpha \pm \sqrt{\alpha(1-\alpha)/N}$, sans
  estimer de densité.

Vérifié comme le CVA l'était : sur 40 graines, l'écart-type du chiffre
rapporté à l'erreur annoncée vaut entre 0,91 et 1,06 pour les neuf premiers
(`XvaReport.TheErrorOfEachAdjustmentIsItsDispersionBetweenSeeds`), et 1,13
pour le MVA — l'écart est le bruit de la régression. Swap payeur 10 ans,
contrepartie BBB, 2 000 chemins, 2 octobre 2026 : CVA −24 664 ± 681, FVA
−90 ± 539 (FCA −11 635 ± 321, FBA +11 545 ± 285), KVA −76 145 ± 1 741,
EPE 325 373 ± 9 177.

Reste sans erreur : le CVA autonome, incrémental et marginal de chaque
transaction, le CVA unilatéral, les profils de marge et d'EAD (§20, P1).
**Since 2026-12-16 they have theirs** (§20 P1): `xva_report` keeps the CVA
of each path for every subset, the API returns the errors
(`XvaTrade.*_cva_error`, `Adjustments.cva_unilateral_error`,
`InitialMarginOut.expected_error`, `CapitalOut.expected_ead_error`); the page
has no slot for them and is unchanged.

**Pas vérifié** : la page n'a pas été ouverte dans un navigateur contre
l'API réelle (pile de développement à l'arrêt) ; les tests tournent dans
jsdom, où la surface se replie sur sa carte de chaleur.

### 14.15 Lot X10 : deux devises

Livré : `models/rates/cross_currency_hull_white.hpp`,
`engines/xva/cross_currency_exposure_engine.hpp`,
`instruments/fx/cross_currency_swap.hpp`, `qm.xva_netting_set(..., foreign=)`,
`qm.cross_currency_fx_volatility` ; côté API `xva_fx.py` (le marché de la
seconde devise) et `fx_option_market.py` (les vols de change) ; trois
portefeuilles sur la page ; côté `~/data-ingest`, la source
`dtcc-fx-options` et les courbes €STR et Euribor dans `dtcc-swap-rates`
(PR #12). Tests : `tests/testCrossCurrencyExposure.cpp`,
`api/tests/test_fx_option_market.py`, `test_xva_fx.py`, `test_xva.py`.

**Le modèle** (Brigo & Mercurio 2006, §14.3 ; Piterbarg 2006). Sous la
mesure risque-neutre domestique, $S$ le prix d'une unité de devise
étrangère :

$$dx_d = (y_d - a_d x_d)\,dt + \sigma_d\,dW_d,\quad
dx_f = (y_f - a_f x_f - \rho_{fS}\sigma_f\sigma_S)\,dt + \sigma_f\,dW_f,\quad
dS/S = (r_d - r_f)\,dt + \sigma_S\,dW_S.$$

Le terme $-\rho_{fS}\sigma_f\sigma_S$ est le drift quanto : le taux étranger
vu de la mesure domestique.

**Ce qui est simulé n'est pas le spot.** Son drift est la différence de deux
taux stochastiques, dont il faudrait simuler l'intégrale. Le change à terme
vers l'horizon, $F(t, T^*) = S(t)\,P_f(t, T^*) / P_d(t, T^*)$, est une
martingale sous la mesure $T^*$-forward domestique, de volatilité
déterministe : $dF/F = \sigma_S\,dW_S - \sigma_f G_f\,dW_f + \sigma_d G_d\,dW_d$.
L'état $(x_d, x_f, \ln F)$ est donc gaussien et markovien : ses transitions
sont exactes, et le spot se relit par les deux obligations, formes fermées
des taux. Pas d'erreur de discrétisation, comme dans le moteur à une devise
(ADR-X1). Les covariances d'un pas sont des intégrales de produits
d'exponentielles, prises par Gauss-Legendre à seize points plutôt que
développées à la main.

**Le même cube.** Le moteur remplit l'`ExposurePaths` du moteur à une devise,
en devise domestique : netting, collatéral, métriques, rapport xVA, capital,
wrong-way risk s'appliquent sans une ligne de plus. Un swap ou une swaption
de l'une des deux devises réutilise sa valeur future à une devise, lue sur le
taux de sa devise et convertie au spot du chemin. Le taux domestique prend
les tirages du moteur à une devise : un netting set domestique a le même cube
**au bit près**.

**Le seul produit ajouté : le swap de devises**, fixe contre fixe, contre la
règle de la roadmap et par décision du mainteneur (2026-10-03). Le blueprint
parlait de « cross-currency swaps existants » ; seul `FXForward` existait, et
une exposition à deux devises n'a pas d'autre exemple de manuel. Forward et
swap de devises sont des flux connus dans chaque devise :
$V(t) = \sum c_{d,j} P_d(t, T_j) + S(t) \sum c_{f,j} P_f(t, T_j)$.

**Le critère du lot.**

- *Parité forward retrouvée* : valeur d'aujourd'hui
  $N (S_0 P_f(0,T) - K P_d(0,T))$ à $10^{-10}$, nulle au change à terme.
- *Profil dominé par le notionnel final* : sur 10 ans le pic d'EE est après
  $0{,}85\,T$ (avant $T/2$ pour un swap de taux), le profil croît d'année en
  année, et en fin de vie il vaut celui du seul échange final à 15 % près.
  Sur les données du 2 octobre 2026 : EPE de 1,03 M contre 331 k pour le
  swap payeur de même taille, pic à 9,75 ans, CVA −68 800 contre −25 100.

**Ce que les tests gardent, et comment ils ont été éprouvés.** Chaque
transaction est une martingale une fois actualisée, ses flux remis —
c'est le test du drift quanto, par un swap en euros converti au spot. La loi
jointe des facteurs à chaque date : covariance des deux taux et variance de
$\ln S(t)$ en forme fermée (ce sont des gaussiennes à volatilités
déterministes : elles ne dépendent pas de la mesure). Un swap de devises
égale ses flux échangés un à un. **Chaque terme du modèle a été retiré tour à
tour pour voir un test échouer** : le drift quanto, le changement de mesure,
le drift de martingale, les trois covariances. Deux retraits passaient
inaperçus avec les seuls tests de martingale — les covariances n'y entrent
pas — d'où le test de loi jointe.

**Les données : ce que le dépôt apprend des fichiers.** Décision du
mainteneur : ingérer d'abord plutôt que caler sur l'historique.

- *Swaptions EUR* : elles étaient déjà en base, `dtcc-swaptions` stocke
  toutes les devises (environ 120 transactions exploitables par jour, sur
  swaps Euribor). Il manquait la courbe où lire leur forward : ajoutée.
- *Une ligne, un straddle.* Les swaptions dont le type n'est ni call ni put
  (« Opt » : le détenteur choisit à l'échéance) portent la prime d'un payeur
  et d'un receveur. Lues comme une option, elles sortent au double : 186 pb
  contre 94 en EUR, 210 contre 107 en USD. Elles pesaient un tiers des
  transactions EUR retenues ; le Hull-White EUR se calait à $a = 29$ %, $\sigma = 253$ pb
  avec 27 pb d'écart. Corrigé (pour l'USD aussi, qui bouge peu) :
  $a = 4{,}0$ %, $\sigma = 107$ pb, 4,7 pb d'écart.
- *Options de change* : le fichier FOREX de la DTCC, environ 5 000 options
  vanille par jour dont un quart sur EUR/USD.
- **Des straddles, parce qu'ils n'ont pas besoin du spot.** La base n'a
  qu'un fixing BCE par jour, et le change bouge d'un demi-pour-cent en
  séance : autant que la distance à la monnaie d'une option à la monnaie.
  Lue contre le fixing, une option à 3 mois sort à 4 % ou à 8,5 % pour un
  marché à 6 %. Un call et un put de même strike traités ensemble portent
  leur forward par parité, $C - P = DF\,(F - K)$. Résultat : 5,9 % à 3 mois
  (quartiles 5,7 – 6,0), 6,3 % à 6 mois, 6,8 % à 1 an (6,7 – 6,9).
- *Actualisation avant le premier pilier* : `qm.discount_factors` rend un
  facteur plat sous 1 an, où la courbe du moteur extrapole à taux forward
  constant. Les vols courtes en sortaient gonflées de 2 à 4 % ; un test l'a
  montré. Le marché à deux devises lit `qm.rate_curve_discount_factors`.

**Calage.** $\sigma_S$ est la vol spot qui donne à l'option de l'échéance de
calage — la plus longue ayant au moins dix straddles, 1 an ici — sa vol de
marché ; la variance de Black est un trinôme en $\sigma_S$, résolu
exactement. Les trois corrélations n'ont pas de prix libre qui les implique :
estimées sur trois ans de variations hebdomadaires (taux 5 ans de chaque
devise, fixing BCE), avec leur intervalle à 95 %, et affichées comme des
estimations. Au 2 octobre 2026 : taux entre eux 0,72 [0,64 ; 0,79], taux USD
et change −0,14 [−0,29 ; 0,02], taux EUR et change 0,01.

**Écarts et limites**, assumés :

- **un seul $\sigma_S$** : le modèle égale le marché à 1 an et a sa propre
  structure par terme ailleurs (6,9 % à 3 mois contre 5,9 %, 6,8 % à 2 ans
  contre 8,0 %). La page montre les deux colonnes ;
- la vol de change est une **extrapolation au-delà d'un an** : il ne se
  traite presque rien de plus long, et les transactions vont à dix ans ;
- la courbe EUR est celle des swaps Euribor, en courbe unique ;
- **pas de mesure historique** (elle porte sur un taux ; since 2026-12-29, §14.36), pas de SIMM (la
  marge initiale est le modèle par régression), pas de sensibilités, pas de
  GPU, pas de transaction par régression : chaque refus dit pourquoi ;
- SA-CCR : forward et swap de devises sont des transactions de change, par
  le notionnel de leur jambe en euros ; le risque de taux du swap de devises
  n'y est pas compté ;
- seul l'historique depuis juillet 2026 est chargé pour les options de
  change et les courbes EUR ; le DAG de `dtcc-fx-options` n'est pas encore
  déployé (`~/data-ingest/scripts/deploy.sh`).

### 14.16 Lots X11 à X14 : les xVA du portefeuille (décisions du mainteneur, 2026-10-12)

La page `/xva` reste l'outil pédagogique du §13.7, avec ses portefeuilles
d'exemple. Elle est rigide par construction : on n'y choisit pas ses
transactions. Le mainteneur décide donc que **la page Portfolio devient
l'endroit où l'on compose ses propres netting sets** (ce que le §16 prévoyait),
avec trois choix :

1. les dérivés actions du portefeuille doivent pouvoir entrer dans un netting
   set, et pas seulement les transactions de taux et de change que le moteur
   simule aujourd'hui — d'où le lot X14, un modèle joint dans le moteur C++ ;
2. les transactions de taux et de change sont des positions comme les autres :
   marquées chaque jour, dans la valeur et le P&L du portefeuille (lot X12) ;
3. `/xva` est conservée telle quelle.

Ordre : X11 (fait) → X12 → X13 → X14. X13 ne demande que X11 et X12 ; X14 est
indépendant de X12 mais n'a d'interface qu'après X13.

**Lot X11, ce qui est fait.** Les contreparties vivent **dans le portefeuille**
(`Portfolio.counterparties`, `api/app/portfolio_schemas.py`), pas dans un
magasin à part : la page Portfolio marche sans compte (registre dans le
navigateur), et un portefeuille exporté ou copié depuis une démo emporte ainsi
les siennes. Une contrepartie a un nom, une notation (celles de `/xva` : la
courbe de crédit est celle de la notation, OAS ICE BofA), un secteur (BA-CVA),
un taux de recouvrement et un à dix netting sets ; un netting set a un nom et
un CSA facultatif, le `CsaInput` de `/xva`. Le rattachement est
`Instrument.netting_set_id`, hors du `spec` : la clé des marks stockés
(`MarkStore.key`) hache le `spec`, et à qui l'on fait face ne change pas un
mark. `portfolio_ledger.validate` refuse un netting set inconnu, un identifiant
en double, et un instrument coté sous un netting set (il est compensé). Les
exemples (`api/app/portfolio_counterparties.py`, servis par
`GET /api/portfolio-valuation/counterparty-examples`) sont cinq contreparties
fictives, une par type : banque, fonds, entreprise, entreprise à haut
rendement, souverain, avec le collatéral habituel du type (marge de variation
des règles de marge pour les financières, rien pour les autres). La démo
*Options overlay* traite son put de gré à gré sous l'un d'eux.

**Lot X12, ce qui est fait.** Un troisième type d'instrument, `RateFxSpec`
(`kind: "rate_fx"`) : swap de taux, swaption européenne, forward de change et
swap de devises fixe contre fixe, en USD ou en EUR pour les taux, en euros
contre dollars pour le change. Une position est **un contrat entier** (quantité
+1 pour le sens décrit, −1 pour l'autre), et le prix d'un trade est ce que vaut
le contrat ce jour-là, qui peut être négatif. `POST
/api/portfolio-valuation/rate-fx/quote` rend le contrat avec les taux laissés
vides mis au marché du jour du trade (taux pair, strike à la monnaie, cours à
terme, coupons pairs et notionnel en dollars au comptant) et sa valeur : le
formulaire s'en sert comme prix par défaut, zéro pour un trade au marché.

Le marquage (`api/app/portfolio_rates.py`) lit le marché de `/xva`, sans
repli : courbes de swaps SOFR et Euribor des transactions DTCC, vols de
swaptions tirées des swaptions traitées, cours de référence BCE. Un jour sans
courbe à moins d'une semaine n'a pas de mark. Choix :

- **conventions du moteur d'exposition**, pour que le lot X13 simule ce que le
  registre marque : deux jambes annuelles, une courbe par devise, durée en
  années entières (refusé sinon), temps en 365,25 jours ;
- **les coupons déjà payés restent dans le mark** (non capitalisés). Le
  registre n'a pas de compte de trésorerie : sans cela chaque coupon payé
  apparaîtrait comme une perte. Mark d'un swap = valeur de ce qui reste + ce
  qui a été payé depuis le départ ; l'exposition (X13) ne compte que ce qui
  reste ;
- **le coupon flottant d'une période est fixé à son premier jour**, au taux à
  un an de la courbe de ce jour : le fixing pour l'Euribor, et pour le SOFR
  composé à terme échu l'espérance, ce jour-là, du taux composé — la
  composition réalisée n'est pas rejouée (pas d'historique de fixings
  nécessaire, seulement celui des courbes) ;
- **swaption** : Bachelier à la vol normale à la monnaie la plus proche de la
  grille du jour, quel que soit le strike (les vols traitées n'ont pas de
  smile), statut `proxied` ; pas de mark quand aucune swaption n'a été traitée
  dans les dix jours ;
- **change** : chaque jambe sur sa courbe, la jambe en euros convertie au
  comptant, pas de base de devises (aucune n'est en base) ; valeur en dollars.

Laissé de côté, et pourquoi : le **bermudan** et le **script de taux** restent
sur `/xva`. Les marquer chaque jour demande une calibration de Hull-White par
date (une seconde chacune, sur tout l'historique) ; à faire avec un cache de
calibrations par date si le besoin se confirme.

*Update (#173, 2026-12-21).* Both are in the ledger now. The Bermudan was
added in d56e981 (below). The rates scripts came with the script library
(#313, lot b3, `portfolio_scripts.py`): a product of the library on the
SOFR curve (swap, European or Bermudan swaption) is booked with its terms,
marked each day under the day's Hull-White calibration, and enters its
netting set's xVA as a scripted trade valued by regression
(`portfolio_xva._script_trade`), its capital by the internal model. A
script on a government curve is left out of the netting set (the engine
simulates the SOFR curve), and said. Next to a second factor (a second
currency or a share) the trades valued by regression, scripts and
Bermudans, are left out and said; the rest of the netting set is still
valued (`_without_regression`; before, the whole netting set was refused).
Tests: `api/tests/test_portfolio_xva_scripts.py`. The
library's swap fixes at the reset and pays at the end of each period, so
its exposure runs to the last payment (#803,
`test_portfolio_xva_library_rates.py`). A library
swaption is physically settled once booked (#809, maintainer's decision of
2026-12-21): `product_templates.physically_settled` writes the exercise in a
variable and pays the swap entered coupon by coupon. Against the same rate
trade: largest exposure gap 2.3 % of the peak (European) and 1.7 %
(Bermudan), CVA within 0.6 %. The Pricing page keeps the script that pays
the swap's value at the exercise: the same price, with a Monte-Carlo error
about six times smaller for the European. A position booked before stays
cash-settled, and its netting set says so.

**Lot X13, ce qui est fait.** `POST /api/xva/portfolio` prend le registre, un
netting set et le côté de la banque (sa notation, ses spreads de financement,
son coût du capital) ; la notation, le secteur et le recouvrement de la
contrepartie, et le CSA, viennent du registre. `api/app/portfolio_xva.py` en
tire les transactions détenues à la date de la courbe — vie résiduelle, taux
du contrat, quantité signée — et appelle `xva.compute`, qui accepte désormais
un portefeuille fourni (`book`) et des transactions à taux donné (`_Spec.rate`)
au lieu du taux de marché. La réponse est le `XvaResponse` de `/xva`, avec
`portfolio = "ledger"`. Critère tenu : le swap de `single_swap` recomposé dans
un portefeuille rend l'exposition, les ajustements et le capital de `/xva` à
l'identique (`test_portfolio_xva.py`). L'événement `xva.valuation` porte les
termes des transactions, pas le portefeuille.

Côté front, les panneaux de résultats (exposition, ajustements, marge et
capital, table des transactions, marché en euros) passent de `features/xva/`
à `shared/xva/`, et la page Portfolio a un sous-onglet **xVA** : choix du
netting set, calcul lancé à la demande.

Ce que le moteur ne sait pas tenir est **écarté et dit dans les
avertissements**, jamais approché en silence :

- **swap entamé** : le moteur refuse un coupon commencé dans le passé (il lui
  faudrait son fixing). Le coupon en cours, un montant connu, est laissé hors
  de l'exposition, et le reste est simulé comme un swap qui démarre à la
  prochaine date de coupon. L'écart est d'un coupon net jusqu'à cette date ;
- **swap de devises entre deux dates de coupon** : écarté (le moteur compte
  des années entières jusqu'à l'échéance) ;
- **dérivé action** : écarté jusqu'au lot X14 ;
- pas de sensibilités dans ce lot (ajoutées ensuite, voir « Sensibilités »
  plus bas).

Les deux premières limites se lèvent en C++ : un flux connu comme transaction
du moteur, et un échéancier de swap de devises compté depuis l'échéance.

**Lot X14, ce qui est fait.** Le modèle joint n'est pas un modèle de plus :
une action qui verse un rendement connu **est** une devise étrangère dont le
taux ne bouge pas. Son cours est le « taux de change », son rendement de
dividende le « taux étranger », son prix à terme la parité couverte des taux
d'intérêt. Le moteur à deux devises du lot X10 simule donc déjà une action
lognormale sous un taux Hull-White, corrélée avec lui (Brigo & Mercurio 2006,
§14.3). En C++ :

- `make_asset_model` (`models/rates/cross_currency_hull_white.hpp`) construit
  ce modèle : taux étranger de courbe plate $q$ et de volatilité
  `kDeterministicRateVolatility` $= 10^{-10}$ (le modèle de taux exige
  $\sigma > 0$ ; cette valeur ne change aucun chiffre imprimé), corrélations
  $(0, \rho_{rS}, 0)$ ;
- `CrossCurrencyHullWhiteModel::forward_variance(t, T)` $= \int_t^T
  \sigma_F(u;T)^2\,du$, la variance que le forward doit encore accumuler,
  déterministe ;
- une **option européenne sur le taux de change** (donc sur l'action), réglée
  en espèces, entre dans le moteur par le visiteur, sur l'instrument
  `VanillaOption` existant — aucun produit ajouté. À $t < T$, sur chaque
  chemin, $V(t) = N\,P_d(t,T)\,\mathrm{Black}(F(t,T), K, \sqrt{v(t,T)})$ avec
  $F(t,T) = S(t)P_f(t,T)/P_d(t,T)$ : une forme fermée de l'état, comme les
  swaps (ADR-X1). À $T$ elle paie sa valeur intrinsèque ; après, rien.

Tests de propriété (`tests/testCrossCurrencyExposure.cpp`) : martingale de la
valeur actualisée à toutes les dates ; call − put = forward **sur chaque
chemin et à chaque date** ; option achetée jamais négative, nulle après
l'échéance ; limite Black-Scholes à $10^{-7}$ quand le taux ne bouge presque
pas ; la volatilité implicite croît avec $\rho_{rS}$ ; le « taux étranger » ne
bouge pas ; variance écoulée + variance restante = variance totale.

Côté API (`api/app/xva_equity.py`, `portfolio_xva.py`, `xva.py`) : les options
`vanilla` en dollars d'un netting set entrent dans la simulation, avec une
quantité signée et une action par option. Entrées, toutes lues en base :
clôture et rendement de dividende ; volatilité implicite du smile du jour au
strike et à l'échéance de l'option de calage, ou volatilité réalisée 63 jours
quand aucune chaîne d'options n'est en base (proxy, dit) ; corrélation
taux-action estimée sur trois ans de variations hebdomadaires (DGS5 contre
rendements log de l'action), avec son intervalle à 95 %. La volatilité du
cours dans le modèle est calée (`qm.cross_currency_fx_volatility`) pour que
l'option la plus longue ait sa volatilité de marché. SA-CCR décrit l'option
comme une transaction action (`EquitySingleName`, `EquityIndex` pour un
ticker en `^`), par le prix des titres. La réponse porte `market.equity`,
affiché par `shared/xva/EquityMarketPanel.tsx`.

**Sensibilités (après X14).** Deux ajouts, sans C++ nouveau :

- *Les risques des transactions de taux et de change* dans l'onglet Risk
  (`portfolio_rates.sensitivities`) : PV01 par devise (un point de base sur
  tous les taux zéro de la courbe de swaps du jour), delta de change (les
  euros dont la transaction est longue), vega normal des swaptions (un point
  de base). Bump et revalorisation des formes fermées du marquage ; un coupon
  déjà fixé ne bouge pas avec la courbe du jour. L'onglet n'affiche plus des
  grecs actions à zéro pour ces lignes : ils n'existent pas.
- *Les sensibilités des xVA d'un netting set du portefeuille*
  (`POST /api/xva/portfolio/sensitivities`) : l'adjoint du lot X8 prenait déjà
  des transactions quelconques ; seule l'API le réservait aux portefeuilles de
  `/xva`. `xva.compute_sensitivities` accepte maintenant le `book` d'un
  portefeuille. Vérifié contre des différences finies sur les cotations
  (mêmes tirages) pour un receveur hors marché à départ différé netté avec un
  payeur : CVA et DVA à 3 % près. Même périmètre que `/xva` : swaps et
  swaptions européennes en dollars, avec ou sans marge de variation ; un
  netting set qui porte une option action, une seconde devise ou de la marge
  initiale dit pourquoi il n'est pas couvert.

Limites, dites dans les avertissements de la réponse :

- ~~pas d'action avec une seconde devise~~ (done on 2026-12-28: §14.25).
  (Une seule action par netting set jusqu'au
  2026-12-27 ; several shares since then: §14.19) ;
- **options européennes seulement** (American options since 2026-12-27, section
  « American options on a share ») : asiatiques, barrières,
  digitales et lookbacks sont écartées, faute de forme fermée par chemin (done since 2026-12-28,
  §14.27) ;
- **une seule volatilité** pour l'action : plusieurs options sont valorisées
  sans le smile entre elles ;
- sous-jacents en dollars seulement ; CPU, mesure de pricing, marge initiale
  par régression (comme à deux devises) ; dividende en rendement continu
  constant.

**Limites levées ensuite (issue #173).**

- *Swap entamé.* Le moteur a une transaction de plus, qui n'est pas un
  produit : un **flux connu** (`make_cash_flow_future_value`,
  `engines/xva/hull_white_future_value.hpp`), montant × $P(t, T)$ jusqu'à son
  paiement. Il se compile dans les termes à plat des swaps, donc il passe sur
  le GPU et dans les deux adjoints sans code propre. Un swap entamé devient
  son coupon en cours — fixé au premier jour de la période, lu sur la courbe
  de ce jour — et le swap qui démarre à la prochaine date de coupon. Vérifié :
  un swap d'un an est son premier coupon, chemin par chemin ; à une date de
  coupon, un swap entamé a la valeur, l'exposition, le CVA **et le capital**
  du swap neuf de ce qui reste. Pour SA-CCR, les deux morceaux doivent
  redonner le swap entier (une transaction de taux d'aujourd'hui à sa fin,
  CRE52.34) : le coupon reçoit la fin du swap, donc sa tranche de maturité, et
  le début $S$ qui lui laisse la durée prudentielle de $(0, t)$,
  $e^{-0{,}05 S} = e^{-0{,}05\,fin} + 1 - e^{-0{,}05\,t}$.
- *Swap de devises entre deux coupons.* Les dates de coupon de
  `CrossCurrencySwap` se comptent depuis l'échéance : une échéance qui n'est
  pas un nombre entier de périodes est un swap entamé, dont le coupon en cours
  est payé en entier à la prochaine date (un coupon fixe ne dépend pas du jour
  où on le regarde). Un nombre entier de périodes garde ses dates au bit près.
- *Bermudan dans le registre.* `RateFxSpec.product = "bermudan"` : premier
  exercice, puis chaque anniversaire tant qu'il reste un an de swap. Marqué
  sur le réseau (`hull_white_bermudan_swaption`) sous un Hull-White calé
  **ce jour-là** sur les vols de swaptions traitées, une calibration par
  devise et par date gardée dans `RatesHistory` (pas de mark avec moins de
  trois points de vol). Si son premier exercice est passé sans trade de
  clôture, il est valorisé vivant sur les dates qui restent. PV01 à
  paramètres de modèle fixés, pas de vega (bouger une vol cotée, c'est une
  calibration). Dans un netting set il est valorisé par régression (lot X4),
  donc sans sensibilités adjointes ni seconde devise.

Restent ouverts (the rates scripts are in the ledger, see the update above) : pour les actions,
le smile entre options (digital, barrier,
Asian and lookback options are done: §14.27; several shares per netting
set are done: §14.19, also next to a second currency: §14.25, American options too: §14.21, and the
FX and equity classes of the SA-CVA: §14.20) ; la marge
initiale dans les sensibilités. (The euro side in euro quotes is done:
§14.17. A day without a mark no longer breaks a position's daily P&L chain: #173, `day_pnl_since`.)

### 14.17 L'adjoint à deux facteurs (commencé le 2026-10-12)

Le lot X8 différencie la simulation à un taux. Un netting set qui porte une
seconde devise ou une action passe par le moteur à deux devises (lots X10 et
X14), qui n'avait pas d'adjoint : ses sensibilités étaient refusées. Ce lot
lui en donne un, sur le même plan que X8.

**Ce qui est fait** (`src/engines/xva/cross_currency_xva_risks.cpp`,
`CrossCurrencyExposureEngine::xva_risks` et `xva_values`) :

- un seul code générique, instancié sur le nombre différentiable pour les
  risques et sur `double` pour les valeurs contre lesquelles on les vérifie ;
  mise en place enregistrée une fois avant la marque, chemins après, adjoints
  d'un lot de 64 chemins redescendus jusqu'aux entrées (Savine, WP 17 §7) ;
- le modèle en `T` : les transitions gaussiennes exactes de $(x_d, x_f, z)$,
  leurs intégrales par Gauss-Legendre (`utils/gauss_legendre.hpp`, partagé
  avec le modèle), la factorisation de Cholesky, la variance restante du
  forward ; les mêmes tirages Philox que `simulate()` ;
- les **entrées** : taux zéro des deux courbes (ou le rendement de dividende
  d'un actif), $a$ et $\sigma$ des deux taux, le cours, sa volatilité, les
  trois corrélations, les taux de hasard, les pertes en cas de défaut, les
  spreads de financement (`XvaRiskFactor` étendu) ;
- les **transactions** : flux connus dans chaque devise (forwards de change,
  swaps de devises fixe contre fixe), nettés par date de paiement, et options
  européennes sur le cours ou sur l'actif. Une transaction se décrit à plat
  par `CrossCurrencyFutureValue::describe` (`xva::TwoFactorTerms`), parce
  qu'un `evaluate_path` virtuel sur des `double` ne se rejoue pas sur un
  nombre différentiable ;
- ce que les deux adjoints partagent (courbe et transition de Hull-White en
  `T`, lots de chemins, tape par thread) sort de `xva_risks.cpp` vers
  `src/engines/xva/adjoint_support.hpp`.

Tests (`tests/testCrossCurrencyXvaRisks.cpp`) : les valeurs du passage sur
`double` sont celles du moteur de pricing à $10^{-9}$ près (CVA bilatéral, DVA,
FCA, FBA, CVA unilatéral, sur le cube de `simulate()`) ; **chaque sensibilité
adjointe est la différence centrée du même estimateur sur les mêmes
scénarios**, à $2 \cdot 10^{-5}$ près, pour un book de forwards et de swaps de
devises, un book avec options de change, et des options sur un actif ; mêmes
bits sur un thread ou plusieurs ; signes (delta, vega, dividende) et
linéarité en LGD.

**Suite, faite le même jour.**

- *Swaps et swaptions d'une devise.* Ils entrent dans cet adjoint par les
  termes à plat du moteur à un facteur (`FutureValue::compile`, que
  `SingleCurrency::describe` relaie) : `build_program` en recalcule les
  coefficients en `T` sur le modèle de taux de leur devise, et `add_program`
  les lit sur l'état de ce taux, convertis au cours du chemin pour une
  transaction en devise étrangère. L'exercice d'une swaption est lissé par la
  même rampe qu'en X8, une largeur par transaction de taux, dans la devise du
  swap.
- *Marge de variation.* Comme en X8 : `collateral_plan`, soldes et valeur
  collatéralisée par chemin, flux de la période de marge (flux connus,
  règlement des options, coupons des swaps), appel d'aujourd'hui enregistré
  avant la marque.
- *Des entrées aux cotations.* `xva_market_risks` repère ses facteurs par
  type : il s'applique tel quel au côté dollar (taux de swap, vols de
  swaptions, spreads de crédit). Avant lui, `fold_spot_volatility_calibration`
  replie la calibration de $\sigma_S$ : le marché cote la volatilité d'une
  option, pas celle du cours dans le modèle, et celle-ci bouge avec $a$ et
  $\sigma$ des taux et avec les corrélations. À volatilité de marché fixée,
  $d/d\theta = \partial/\partial\theta + \partial/\partial\sigma_S \cdot
  \partial\sigma_S/\partial\theta$ ; $\sigma_S$ est la racine d'une
  quadratique, dérivée par différences centrées. Vérifié contre un bump à
  volatilité de marché fixée ($10^{-4}$ près).
- *Binding, API, page.* `qm.xva_sensitivities(..., foreign=...)` ;
  `xva.compute_sensitivities` ne refuse plus une action ni une seconde devise
  (les portefeuilles à deux devises de `/xva` y gagnent aussi leurs
  sensibilités) ; la réponse porte `second_factor` — cours, volatilité de
  marché, rendement de dividende, corrélations —, chaque ligne avec le mouvement pour lequel elle est
  affichée (1 % du cours, un point de volatilité, 0,01 de corrélation, un
  point de base). Côté API, le delta du CVA au cours d'une action est vérifié
  contre un cours déplacé en base.

Tests : `tests/testCrossCurrencyXvaRisks.cpp` (12 tests : valeurs = moteur de
pricing avec et sans CSA sur des books mêlant tout ; adjoint = bump partout),
`test_xva.py`, `test_portfolio_xva.py`.

**The euro side, to the euro quotes (#173, 2026-12-21).** Until then the euro
curve was reported by zero rate at each pillar and the euro rate model by its
two parameters. `xva_foreign_market_risks` applies to the foreign factors the
map `xva_market_risks` applies to the dollar ones (one code: `rate_side`,
`add_rate_rows`): $dz/dq$ of the bootstrap, then the implicit function theorem
on the Hull-White fit, batch by batch, so that each quote keeps its own
Monte-Carlo error. It runs after `fold_spot_volatility_calibration`: a euro
swap rate or swaption vol also moves $\sigma_S$, at a fixed market volatility
of EUR/USD. The hazard curves do not follow, being bootstrapped on the dollar
curve. A curve that is not the bootstrap of the quotes, or a model that is not
their fit, is refused.

- *What is shown* (maintainer's decision, 2026-12-21): the rows by euro quote
  **replace** those of the euro zero rates, $a$ and $\sigma$, as on the dollar
  side; `model_risks` keeps every input. Each swaption vol, dollar and euro,
  carries the **number of trades** whose median it is: a vega to a vol made of
  three trades is hardly a hedge.
- *Binding, API*: `foreign["swap_rates"]` and `foreign["swaption_vols"]`;
  `foreign_swap_rates`, `foreign_swaption_vols`, `trades` in the response.
- *Tests*: every one of 13 euro quotes (7 swap rates, 6 vols that two parameters
  do not fit exactly) against a central bump of the same estimator on the
  same scenarios, everything rebuilt (bootstrap, Hull-White, $\sigma_S$), on a
  book holding every kind of trade. Tolerance $10^{-4}$ of the bump, with no
  floor; measured with a bump of $10^{-7}$: $2.3 \cdot 10^{-5}$ at worst.
  From $10^{-6}$ up, a path's exposure changes sign inside the bump and the
  finite difference itself is off by up to 3 %. The same with the euro mean
  reversion at its lower bound, where the vols of 2026-12-18 put it as they
  were read then (#815, below):
  only $\sigma$ then follows the quotes, and every vol weighs about the same.
  The sum of the risks is the parallel bump. Through the API, a ledger
  netting set in `test_portfolio_xva.py` ($4.6 \cdot 10^{-5}$ at worst).

**The 24 bp of the euro fit (#815, 2026-12-27).** On the market of 2026-12-18
the euro Hull-White fit had its mean reversion at the lower bound and an error
of 24.4 bp. The cause was the reading of the premiums, not the model: six of
the 15 points were medians over premiums of the other convention, whole or
mixed with good ones (0.25Y into 2Y and 30Y, 0.5Y into 5Y, 10Y and 30Y,
1Y into 30Y: 105 to 139 bp, where the others read 65 to 85). #887 leaves those
trades out. Rebuilt from the public DTCC files, with the production code before
and after it:

| EUR fit | Points | Trades | Mean reversion | Sigma | Error |
|---|---:|---:|---:|---:|---:|
| 2026-12-18, before #887 | 15 | 112 | 0.01 % (bound) | 90.6 bp | 24.4 bp |
| 2026-12-18, after | 6 | 37 | 1.77 % | 80.6 bp | 2.7 bp |

| EUR, the 53 days from 2026-10-12 to 2026-12-23 | Before | After |
|---|---:|---:|
| median error | 21.6 bp | 4.4 bp |
| largest error | 37.3 bp | 7.3 bp |
| days with the mean reversion at its bound | 12 | 1 |

- *Weights and counts would not have mended it.* On the 15 points, weighting by
  the number of trades, or asking for at least 4, 5, 6 or 8 trades, leaves the
  mean reversion at its bound and the error between 24 and 28 bp.
- *Nor was a negative mean reversion asked for.* Let free, it goes to -2.4 % and
  the error only to 22.7 bp. On the points read after #887 the free fit is the
  bounded one. The bound stays.
- *What remains.* 2026-12-07 still ends at the bound, on six points and an error
  of 4.4 bp (4.2 with a free mean reversion of -1.7 %). With three to fifteen
  points a day, the euro mean reversion is weakly determined: it ranges from 0 to
  4.7 % over the 53 days.
- *Said on the page.* When a fit stops at a bound (`mean_reversion_free` of
  `calibrate_hull_white`), the sensitivities, dollar or euro, say that their
  volatility rows all show one move, that of the whole level, and that only
  their sum, a parallel move, can be read.

**Limites, dites dans la réponse :**

- (the SA-CVA of a two-factor netting set is reported since 2026-12-27, last
  subsection of §14) ;
- les **corrélations** sont des estimations : leurs sensibilités disent ce que
  coûte une erreur d'estimation, pas ce qui se couvre ;
- pas de marge initiale, pas de transaction valorisée par régression, comme
  en X8 ; le coût adjoint / valorisation est renvoyé par l'API mais pas encore
  mesuré dans `qm_xva_aad_bench`.

### 14.18 The dates of the exposure and its integrals (#886, 2026-12-27)

Each period of the grid, a quarter past two years, stood for the exposure at its
last date, which is a payment date. Under a CSA (`Paid`) that date carries the
spike of the margin period: ten days counted as a quarter, a CVA 23 to 29 % too
large. Without one it is the value after the payment, not the one held over the
quarter: about 3 % too small.

- **Dates.** For each event $e$ the grid has $e - 1$ day; with a margin period of
  risk, also $e + MPoR - 1$ day and $e + MPoR + \frac12$ day: the exposure falls
  back at $e + MPoR$, the initial margin just after it. A date already there
  within the day, on the same side of the jump, does: a trade with daily events
  keeps its grid. The lagged dates $t - MPoR$ are added after. For the ten-year
  swap, 70 dates in place of 60 without a CSA, 90 in place of 62 with one.
- **Integrals.** A period counts for the mean of its two ends (§7.1's second
  variant); the first one, whose start is today and not in a profile, for its
  end. This holds for CVA, DVA, FCA, FBA, ColVA, MVA, KVA, the EPE and the
  wrong-way sums, on the CPU, on the card and in the adjoint. A spike between
  $e$ and $e + MPoR$ then weighs $MPoR$ to within half a day.
- **Not changed.** The Effective EPE and the capital read off it keep the
  regulatory sum (CRE53.13), and the first-to-default factor stays at the start
  of a period: the bilateral CVA and the DVA keep a first-order error, +0.14 %
  for the CVA of the ten-year swap.
- **Measured** by `testExposureDates.cpp`: CVA, DVA, FCA, FBA and EPE within
  0.5 % of the same paths read on 50 dates a year or more, for the ten-year swap
  and the balanced book, with and without a ten-day CSA.

### 14.19 Several shares in one netting set (#173, 2026-12-27)

A netting set nets all its trades, so an option on a second share cannot be
valued apart: until this lot the page simulated the options on the first share
and left the others out, with a warning. They are now all in the simulation.
**The figures of a netting set with several shares therefore change; those of a
netting set with one share do not, to the last bit.**

**The model** (`models/rates/multi_asset_hull_white.hpp`). Each share keeps the
law it had alone (§14.16: a foreign currency whose rate, the dividend yield, does
not move), and every pair is correlated:

$$\frac{dS_k}{S_k} = (r - q_k)\,dt + \sigma_k\,dW_k, \qquad
d\langle W_j, W_k\rangle = \rho_{jk}\,dt, \quad d\langle W_d, W_k\rangle = \rho_{dk}\,dt.$$

The log forward prices are jointly Gaussian with the rate, so a step stays exact.
Over $[s, t]$ two of them have the covariance

$$\int_s^t \big[\rho_{jk}\sigma_j\sigma_k + \sigma_d G_d(u,T)(\rho_{dj}\sigma_j + \rho_{dk}\sigma_k)
+ \sigma_d^2 G_d(u,T)^2\big]\,du ,$$

in closed form: the bond of the numeraire is in both forwards, so two
uncorrelated shares still have correlated forwards. What the rate's normal does
not explain is a $K \times K$ covariance, whose Cholesky factor gives the step.
The matrix of the rate and the shares together must be positive definite, or the
model refuses it.

**Adding a share changes no other share's path.** Share $k$ reads a random stream
of its own and the normals of the shares before it. The first share's paths are
those of the one-share engine, and each trade's stand-alone CVA is what it was.

**The engine and its adjoint** are those of two currencies (§14.15, §14.17), with
a list of shares in place of the second currency: the values of a trade are the
same closed forms, on the share it is on. The adjoint pass carries the inputs of
each share and the correlation of each pair, and the calibration of each share's
volatility is differentiated apart. The sensitivities are thus the price, the
market volatility, the dividend yield and the rate correlation of each share, and
one correlation per pair.

**The market** (`xva_equity.markets`). As for one share, plus the correlations of
the pairs, on weekly log returns over three years. With several shares *every*
correlation, those with the rate included, is estimated on the weeks all the
series have: they are then the correlations of one sample, whose matrix cannot be
contradictory. Below 52 common weeks the request is refused. A share the store
has no market for, or whose volatility the rate alone exceeds, is left out and said,
when another one remains.

**Capital.** SA-CCR already aggregates equity trades by entity with the
supervisory correlations (CRE52.66): each share is an entity. The simulated
correlation plays no part in it.

**Checked** (`testMultiAssetExposure.cpp`, `test_portfolio_xva.py`): one share is
the two-factor engine to the bit, cube and sensitivities; a share added changes
no other trade's values; the covariance is its integral and the simulated one;
discounted prices are martingales; the CVA of bought options is the sum of the
separate ones whatever $\rho$, while their PFE rises with it; a sold option
offsets more of a bought one when $\rho$ rises; the order of the shares does not
matter beyond the Monte-Carlo error; the adjoint is the finite difference of the
same paths, with and without a CSA.

**Cost**, measured on 2026-12-27 on a 4-thread cloud machine, one option of one to
five years per share. A valuation of 10 000 paths without a CSA takes 0.04 s with
one share, 0.31 s with 10 and 1.75 s with 50. The sensitivities under a CSA
(5 000 paths) take 0.3 s with one share, 2.2 s with 10 and 4.7 s with 20, where
the four tapes hold 0.8 GB (1.7 GB with options of six to ten years). The set-up
of the adjoint grows with the number of shares, its covariance with the number of
pairs, so the bond of the numeraire, which is the same for every pair, is
integrated once. The API computes the sensitivities for 20 shares at most, one such
request at a time: a tape is capped at 256 MB per pool, and three requests side by
side would not fit in the production container's 2 GB. The valuation takes any number
of shares as long as its cube holds in 1 GiB, and says so otherwise.

**Limits, stated in the response:** options in dollars (European until the American
options of §14.21), on the CPU, under the pricing measure; one volatility per share
(one per period on request, §14.30), no smile between its options; constant correlations, historical, with their
intervals; no initial margin in the sensitivities. (The SA-CVA has its equity
class since 2026-12-27, §14.20. A second currency stands next to the shares
since 2026-12-28: §14.25.)

### 14.20 SA-CVA with the FX and equity risk classes (#173, 2026-12-27)

`sa_cva::capital` had the FX and equity classes, and the two-factor adjoint
(§14.17, §14.19) had the CVA's risks to the spots and their market volatilities;
nothing joined them, and the API refused the capital of any netting set with a
second currency or a share. It now returns it. **A dollar-only netting set keeps
its figures to the last bit**; the others had none.

**The sensitivities** are those of the unilateral CVA, in the units of the text:

| Class | Sensitivity | From |
|---|---|---|
| Interest-rate delta, each currency | yield at 1, 2, 5, 10, 30 years, per unit (MAR50.56) | risks to the par swap rates of that currency, spread linearly over the five tenors |
| Interest-rate vega, each currency | $\sum_j v_j\,\partial CVA/\partial v_j$: every vol by one relative amount (MAR50.58) | risks to that currency's swaption vols |
| FX delta, vega | $S\,\partial CVA/\partial S$, $v\,\partial CVA/\partial v$ (MAR50.61, 50.62) | the factors `Spot` and, once folded, `SpotVolatility` |
| Equity delta, vega | the same per share, added within a bucket (MAR50.72, 50.73) | the same, asset by asset |
| Counterparty spread | unchanged (MAR50.65) | |

The volatility is the **market's**, not $\sigma_S$ of the model: the helpers refuse
risks that did not go through `fold_spot_volatility_calibration`. The model reads
one volatility per spot, so its relative shift is that of all of them; with one per
period (§14.30) the quotes of a spot move together, by the same relative amount.

**A second currency is a second interest-rate bucket** (MAR50.54): each has its
$K_b$ and $S_b$, and $\gamma = 50\,\%$ between them (MAR50.55), for the delta and for
the vega. `Sensitivities::foreign_interest_rate` holds them. The euro has the five
tenors and weights of the dollar, being one of the currencies MAR50.56 names; a
currency it does not name has one factor, the parallel shift, at 1.58 %
(MAR50.57), which the library does and the API has no use for yet. The reporting
currency is the dollar.

**The bucket of a share** (MAR50.70, Table 11) depends on the issuer's size, region
and sector. The store has none of the three for any share it may be asked for.
MAR50.70(4) sends an issuer that cannot be assigned to a sector to bucket 11, "other
sector": delta weight 70 %, which no bucket exceeds, vega weight 100 %, correlation 0
with every other bucket. That is the default; `equity_buckets` in the two
sensitivities requests gives another one, by ticker, and the response says for each
share the bucket and where it comes from (`given`, `index`, `unassigned`).
Bucket 11 has the highest weight but is **not an upper bound of the capital**: the
names of a bucket are one factor, so a bought and a sold option on two unknown
shares offset in full, where two buckets would offset at 15 %. The response says it.

**Indices.** The text lets a qualified index be one name in bucket 12 or 13 (MAR50.50)
when it meets MAR21.31: known constituents, 20 or more, none above 25 %, the largest
tenth below 60 %, USD 40 billion in total. Only the S&P 500 (`^SPX`, `^GSPC`, `^XSP`)
is put in bucket 12 without being asked. Its concentration was **not checked**: the
store has no weights, and the response says so. Any other index, and a fund on one
(MAR21.35 asks for its tracking difference), is in bucket 11 until the caller says.

**What has no risk factor.** MAR50 names none for a dividend yield or a correlation:
their sensitivities are shown and are not in the capital. The response says it.

**Checked.** `testSaCvaFxEquity.cpp`: the second bucket worked by hand, a steepener
whose $S_b$ is zero, $S_b$ capped by $K_b$, the parallel shift, one currency to the bit.
`testCrossCurrencyXvaRisks.cpp`, `testMultiAssetExposure.cpp`: every shift of the text
applied to the market and revalued on the same scenarios, then the capital by hand;
three shares in one, two and three buckets. `test_sa_cva.py`: the same through the
binding, every class at once, the tables written out from the text rather than read
from the library.
Measured: the capital is within $2.3 \cdot 10^{-5}$ of the hand calculation, class by
class, for two currencies and for three shares.

**Figures** (the invented market of `test_sa_cva.py`, 1 024 paths, a financial
investment-grade counterparty, three options of which two offset the first in delta).
The same sensitivities, by the buckets given:

| Buckets of the three shares | Equity delta | Equity vega | Capital, every class |
|---|---|---|---|
| 11, 11, 11 (none given) | 703 | 2 663 | 15 487 |
| 5, 5, 8 | 1 063 | 2 228 | 15 411 |
| 5, 11, 12 | 1 836 | 1 861 | 15 818 |
| 11, 11, 12 | 1 882 | 2 885 | 16 888 |

The default is here the lowest delta of the four: the offset within bucket 11.

**Left out.** Eligible hedges (the library takes them for the FX and equity classes),
several counterparties, inflation, the reference-spread and commodity classes (no
such trade); the bucket of a share from data. For a member of the S&P 500 the store
has the GICS sector (`prices.sp500_sectors`), but the map from GICS to Table 11 is a
choice to make: transportation is in GICS Industrials and in bucket 5, not 6.

### 14.21 American options on a share (#173, 2026-12-27)

The engine of a rate and several shares took European options only. It now takes
American ones, and options with exercise dates of their own (Bermudan style), on
any share of the netting set, bought or sold, settled in cash.
**The figures of a netting set that holds an American change, since the option was
left out until now; those of any other are the same to the last bit** (the whole
report of three options on two shares, without a CSA, with one and with initial
margin, compared with the build before the lot).

**The value on a path** (`src/engines/xva/early_exercise_option.cpp`). The European
on the same expiry has a closed form $E(t)$ on every path (§14.16), so the
regression of lot X4 estimates the early-exercise premium alone. With $\tau$ the
date the rule exercises, $X$ the payoff and $D$ the deflator,

$$V(t) = E(t) + \mathbb{E}\!\left[(X_\tau - E(\tau))\,\frac{D(\tau)}{D(t)} \,\Big|\, \mathcal F_t\right],$$

because the deflated European is a martingale: swapping its simulated payoff for its
value changes no expectation. The target's standard deviation falls from 16.2 to
1.4 on a three-year put, from 20.3 to 4.2 on a seven-year one. Where exercising early
is never worth it (a call on a share without dividend, the rate staying positive) every
target is zero and the option is the European, bit for bit.

- **Regressors**: $\ln(S(t)/K)$ and the rate's state $x_d(t)$, a polynomial of degree
  2 in each of 4 buckets of the first (the defaults of §14.6). The two are the whole
  Markov state of the model, the dividend yield being known; on an exchange rate
  the foreign rate's state joins them. The rate is not optional: a rule that sees
  the share alone earns 0.7 % less on a three-year put and 1.5 to 1.7 % less on a
  seven-year one (rate volatility 1 % and 2 %, 60 000 paths apart from the
  pilot). More buckets or degree 3 move the price by 0.01 to 0.07 % and make the
  values on a path noisier.
- **Pilot**: 4 times the paths of the run, 20 000 to 200 000, on streams of the
  seed's complement. Each share has a pilot of its own, drawn from its law with the
  rate: the American does not change with the other shares of the netting set, nor
  they with it. It counts against the memory limit.
- **Exercise state**: at each exercise date the holder exercises when the payoff is
  worth at least $V$ not exercised. The payoff is paid, and the exposure is zero from that date on.
  Sold is a negative quantity: the rule stays the holder's.
- **Exercise dates**: an American is exercised on the dates of the grid up to its
  expiry (weekly for a month, monthly to two years, quarterly beyond, plus the
  events of the other trades and, under a CSA, the margin period's dates). Its value
  can thus move slightly with the netting set or its CSA: 11.702 without a
  CSA, 11.713 with a ten-day one, on a two-year put. A Bermudan puts its own dates on the grid.
- **Today's value** is the European plus the premium's mean over the pilot, with its
  error (`trade_values_today_error`), or the payoff when exercising now is worth more.

**Capital.** SA-CCR describes it as the European with its latest exercise date for $T$
(the rule §14.7 took for a Bermudan, CRE52.42). In the capital projected for the KVA
the add-on also stops on the paths that have exercised
(`ExposurePaths::option_exercised_at`, `OptionUnderlyingPaths::exercised_at`): nothing
is left of a cash-settled option, where the European's description would keep a
delta near one on exactly those paths.

**The adjoint refused it** (until #154 X8-A1, §14.26: its regression is
now differentiated, and the option is in the sensitivities and the SA-CVA), naming the trade and its kind ("trade 1 is an American
option, valued by regression"). The API leaves the option out of a portfolio's
sensitivities and of its SA-CVA, and says so: the rest of the netting set keeps
them, as before this lot. The valuation, which has the option, and the
sensitivities are then not of the same netting set.

**API.** A library American in dollars enters its netting set as `american_option`,
struck like the European on the close of its start. The library's exercise is on
every business day, taken as an American on the grid; one booked with a sparser
schedule keeps its dates (`exercise_times`). In the binding, an `asset_option` has
`exercise` (`european`, `american`, `bermudan`) and `exercise_times`. Asian, barrier,
digital and lookback options stayed out until §14.27.

**Checked** (`testEarlyExerciseExposure.cpp`, `test_portfolio_xva.py`), against prices that
owe nothing to the simulation, under a rate that does not move ($S = 100$, volatility 25 %,
80 000 pilot paths):

| Option | Engine | Finite differences, same dates | Continuous exercise (ALO) | European |
|---|---|---|---|---|
| put 100, 1y, $r$ 5 %, $q$ 0 | 7.920 ± 0.003 | 7.926 | 7.975 | 7.459 |
| put 110, 2y, $r$ 5 %, $q$ 2 % | 16.857 ± 0.005 | 16.870 | 16.920 | 15.518 |
| put 90, 5y, $r$ 4 %, $q$ 0 | 10.159 ± 0.008 | 10.171 | 10.242 | 8.647 |
| call 100, 2y, $r$ 3 %, $q$ 6 % | 11.112 ± 0.006 | 11.114 | 11.152 | 10.270 |
| call 100, 5y, $r$ 2 %, $q$ 5 % | 15.250 ± 0.015 | 15.263 | 15.346 | 12.875 |

(± one standard error.) The engine is just under the price on its dates, as an
estimated rule must be, and the dates miss 0.3 to 0.7 % of continuous exercise. On 106
points of the paths of a two-year put worth 13.3, the value is within 0.019 (rms) of
finite differences, 0.067 at worst. With a rate that moves there is no
independent price: the discounted value and its payment are a martingale at every
date, and the value a year before an exercise date misses nothing that the share or the rate explain
(without the rate as a regressor that test is off by 17 standard errors). Also: an
American is worth at least the European on every path and more than its payoff
until exercised; one date is the European to the bit; other trades and the thread
count change nothing.

**Cost**, 10 000 paths, 4-core cloud machine shared with other builds: the simulation of
one option takes 0.24 s against 0.01 s for the European at one year, 0.72 s against
0.02 s at five, nearly all of it the fit on 40 000 pilot paths, which one thread does for each
option. A whole valuation with its capital at two years: 0.58 s against 0.12 s,
1.36 s against 0.36 s under a CSA, 1.2 s against 0.30 s with five options.

**Left out**: continuous exercise between the dates of the grid; an upper bound of the
exercise rule (A2 of §20); sensitivities; physical settlement; the GPU; and
everything §14.19 leaves out, the smile between options first.

### 14.22 The internal model's stressed calibration and its EAD path by path (#154 K1 and K2, 2026-12-27)

Two options of the internal models method (§11.2, §14.12). Both are off by
default, and every figure is then what it was, to the bit.

**The rule** (read on bis.org on 2026-12-27). CRE53.7: the default risk capital
is the greater of the *portfolio-level* requirement, "not including the CVA
charge", on the Effective EPE under current market data and of the one under a
stress calibration, a single one for all counterparties, and the choice is not
made counterparty by counterparty. CRE53.51: the stress calibration takes three
years of data that include a period of stress to the counterparties' credit
spreads (corporate bond spreads may stand for them), or implied data of a
suitable stress period; current exposure stays on current market data (its FAQ).

**K1, stressed calibration.** `xva_report(..., stressed)` takes a second cube: the
same trades, dates and draws under another Hull-White $(a, \sigma)$.
`greater_of_calibrations()` keeps, today and at each date, the calibration whose
default risk charge is larger; the CVA charge follows with the same EAD, which
MAR50.15 asks for. Today's exposure is the current calibration's. The initial
margin on the stressed scenarios is the current margin model read there, or SIMM
on their paths. `capital_comparison` holds both capitals and both KVAs. In the
API: `capital.stressed` (`internal_model` only), with a `sigma` or, without one,
the realised volatility of DGS3MO over the most volatile three years during which
Moody's Baa yield over the ten-year Treasury was above its long-run average. The
response names the window, and a history that holds none is an error, not a guess.

**K2, EAD path by path.** `FutureExposure::PathByPath`
(`capital.future_ead = path_by_path`). With $E$ the exposure and $X_t$ the state of
the path,

$$EE(t_k \mid X_t) = \frac{\mathbb{E}[D(t,t_k)\,E(t_k) \mid X_t]}{P(t,t_k \mid X_t)},\qquad
EEE(t_k \mid X_t) = \max\big(EEE(t_{k-1} \mid X_t),\, EE(t_k \mid X_t)\big),\quad EEE(t) = E(t),$$

each expectation by regression on the paths (four buckets of the rate state, a
quadratic in each). The maximum is taken **after** the conditional expectation: a
regression of the path's own running maximum would estimate $\mathbb{E}[\max]$,
which is larger. The state is the logarithm of the discount weight (the rate
state up to an affine map), $V - C - IM$, and under a CSA $V$. The effective
maturity and its five-year cap are taken on each path too.

**Checked** (`testInternalModelCapital.cpp`, `test_xva.py`). Equal calibrations
change nothing; a higher volatility gives a higher Effective EPE of a swap, payer
or receiver, and twice the volatility twice the figure (within 10 %); the default
charge decides; today's EAD is the same with K2; without dispersion K2 is the
expected profile. Against a nested simulation (a new simulation of the remaining
five-year swap from 60 states of the rate), what the dispersion adds to the EAD
is 0.0137, 0.0209 and 0.0202 at 1, 2 and 3 years for a notional of 100, against
0.0133, 0.0198 and 0.0199; an expired swaption is within 3 % of its own. Over
16 seeds the dispersion of the KVA and of the EAD is the reported error.

**Figures** (ten-year payer swap of 10 M, flat curve at 4.7 %, $\sigma$ = 110 bp,
10 000 paths, cost of capital 10 %; synthetic market, stressed $\sigma$ = 150 bp
entered by hand):

| KVA | default | path by path | stressed | both |
|---|---|---|---|---|
| no CSA | −45 061 ± 572 | −45 250 | −61 378 | −61 784 |
| CSA | −4 895 ± 20 | −5 742 | −6 707 | −7 848 |
| CSA and initial margin | −824 ± 12 | −850 | −1 471 | −1 580 |

The expected profile is a good stand-in for an open swap (the paired difference is
−189 ± 19) and not under a CSA (the KVA path by path is 17 % larger), where a path that has just
moved keeps that exposure as the floor of its year. The expected EAD can only
rise; the default charge can fall (−2 % at one year for the five-year swap), the
cap on the maturity then applying path by path. K2 takes 0.5 s without a CSA and
3 s with one, against 0.2 s and 0.5 s (4 threads).

**Limits.**

- The greater of the two is taken on one netting set. A bank decides for its whole
  portfolio: summed over counterparties, these maxima are at least its capital.
- The comparison is made on expectations at each date, not in each scenario, and
  the stressed profile of a future date is that of a stress lasting since today.
- The current volatility is implied, the stressed one realised: CRE53.51(2) asks
  for data used in a manner consistent with the current calibration. The stored
  swaptions do not reach a stress period. Realised volatilities of the bill rate
  measured so far (§14.4) are below the implied one, so the estimate may well not
  bite; the response then says so, and shows the realised volatility of the latest
  three years next to it.
- "A period of increased spreads" has no threshold in the text; "above the long-run
  average" is a choice of this repository. The benchmark portfolios of CRE53.51(3)
  are not built.
- K1 covers one currency: a share or a second currency would need its own stressed
  volatility and correlations, and is refused. K2 covers them, with $V$ alone
  standing for the other factors, which was not checked against a nested simulation;
  nor was the CSA case.
- The noise of the fits can only raise a running maximum: +0.35 % on the EAD at
  one year with 5 000 paths against 40 000.
- Both run on the CPU's cube, not in the card's reduction, and are not on the page.

### 14.23 A jump of the exchange rate or a share at the counterparty's default (#154 C1 and M5, 2026-12-27)

Under a CSA the hazard of Hull & White (§14.9) gives almost no wrong-way risk:
the exposure is the move of the value over the margin period, and it is no larger
where the value is high. What a collateralised position fears is a price that
moves *because* the counterparty defaults. The scenario: at the default time
$\tau$ each spot goes from $S_k$ to $S_k(1 + J_k)$, after the last margin call,
$J_k > -1$ given for the exchange rate or for each share.

**The law.** Under the domestic pricing measure $S$ still has to earn $r - q$, so
its drift before the default carries $-J\lambda$, $\lambda$ the counterparty's hazard:

$$\frac{dS}{S} = \big(r - q - J\lambda(t)\,1_{t<\tau}\big)\,dt + \sigma\,dW + J\,dN,
\qquad N_t = 1_{\tau \le t}.$$

This is the drift of Brigo, Pede & Petrelli (arXiv:1512.07256, §1.4), who follow
Ehlers & Schönbucher (2006). Here $\lambda$ is a known function of time, so the
compensator is **exact and free**: the paths before the default are those without
the jump times $e^{-J\int_0^t\lambda} = S_C(t)^J$. No transition and no draw
changes. The same paper gives the hazard under the foreign measure,
$(1+J)\lambda$: quanto CDS spreads would imply $J$. No source of them is stored,
so $J$ is a scenario, and is shown as one.

**What is computed.** Asked for the jump, the two-factor engine values the trades
twice more on each path: at $S\,S_C(t)^J$, the counterparty alive, and at
$S\,S_C(t)^J(1+J)$, given default at $t$. The closed forms take the spot, so nothing
is approximated. Then, with $C$ the balance called on the *first* values:

- CVA, and the trades' stand-alone, incremental and marginal shares:
  $\max(V_{\text{default}}(t) - C(t - \text{MPoR}), 0)$, the flows of the margin period that
  were not exchanged being read after the jump as well;
- DVA: the first values throughout. The bank's own default moves no price, but
  the drift does change it;
- initial margin, by regression: fitted on the first values;
- everything else, `cva_independent` included: without the jump, to the bit.

**Where.** `JumpAtDefault` in `ExposureSimulationSettings`, `ExposurePaths::jump`,
the `closeout` argument of `collateralise()`, `XvaReport::exposure_at_default`;
`jump_at_default` ({name: J}) in `qm.xva_netting_set`, `POST /api/xva/netting-set`
and `/api/xva/portfolio`, none by default. The response has `adjustments.cva`
(with), `adjustments.cva_independent` (without) and `jump_at_default` (the
scenario in words, the exposure given default). A netting set in dollars alone
refuses it, as do the sensitivities. With `wrong_way_risk` it is refused too: a hazard that
follows the value would make the compensator a function of the path.
An American option (§14.21) refuses it as well: it is exercised, or not, on the spots
before the jump, and valuing its path at jumped spots would move past exercises.

**Measured** (20 000 paths; a 5-year EUR/USD forward on 10 M EUR struck at the
forward, $\sigma_S = 9$ %, rates 4 % and 2.5 %, hazards 3 % and 1 %, LGD 60 %; CSA
without threshold, ten days; in dollars). "H&W" is §14.9 at $b = 10$ / 11 M$:

| CVA of who sold the euros | none | H&W | $J=-10$ % | $J=-20$ % | $J=-30$ % | $J=+20$ % |
|---|---|---|---|---|---|---|
| no CSA | −41 451 | −110 050 | −88 455 ± 430 | −152 596 ± 469 | −225 516 ± 450 | −7 981 ± 138 |
| CSA | −5 717 | −5 757 | −79 802 ± 58 | −160 745 ± 123 | −242 871 ± 190 | −13 |

- Under the CSA a 20 % devaluation multiplies the CVA by 28, where the hazard
  model adds 0.7 %. It even costs more than without one: where the
  value was negative the jump first has to fill it, while a margined netting set
  starts from zero, its posted collateral being part of what is lost.
- *The compensator.* Left out, the CVA of $J=-20$ % is −160 862 without a CSA
  (5.4 % too large) and −158 629 with one (1.3 % too small); for the buyer of the
  euros, whose jump is right-way, −3 210 instead of −4 241. The DVA moves by it
  too: 16 358 against 14 188 without a CSA.
- Time: 0.51 s without the jump, 0.80 s with it, under the CSA.

**Approximation, stated in the response: the volatility.** $\sigma_S$ (or the
share's) is calibrated as if there were no jump, though the jump explains part of
the variance the options price: about $\lambda T \ln^2(1+J)$. A volatility reduced
by that much ($\sigma^2 - \lambda\ln^2(1+J)$) moves the CVA of the forward above by
0.8 % without a CSA and less than 0.1 % with one ($J=-20$ %, 9 % → 8.13 %); that
of a bought 2-year put on a share at 25 % with $J=-40$ % by 0.8 % and 2.3 %. The
right-way figures, small ones, move more: −4 241 becomes −2 993. For the same
reason an option is marked before the default with Black's formula at $\sigma_S$,
not with the mixture of the two states. Forwards and swaps have no such error.

**Checked** (`testJumpAtDefault.cpp`, `test_xva.py`, `test_portfolio_xva.py`):
$J = 0$ is no jump to the bit, on every figure, with and without collateral,
flows withheld and initial margin; an FX forward is Black's formula without a
CSA, stochastic rates included (each date, CVA and DVA), and a one-dimensional
quadrature with one; the forwards given default and the one delivered without a
default average to today's price, and do not without the compensator; the sign
turns with the side and with $J$; the shares add up; each share has its own jump;
the error is the dispersion between 40 seeds. Calling the margin after the jump,
or leaving the compensator out, fails four tests each.

**Left out.** The jump in FCA, FBA, MVA, KVA and in the unilateral CVA (as
$b$, C5; done since, on request, « Wrong-way risk in every adjustment » below); a jump of the rates; a random $J$, or one spread over the margin period;
an implied $J$; the volatility calibrated with the jump; the sensitivities; the
control on the `/xva` page (the request field is there). Pykhtin & Sokol,
"Exposure under systemic impact", *Risk*, 2013, calibrate the shock to past
defaults: only the abstract was read.

---

### 14.24 A Bermudan's rule and regression against the lattice (#154 A1, A2, A8, 2026-12-27)

The lattice of `hull_white_bermudan_swaption` is now kept
(`HullWhiteBermudanLattice`): it gives the value of the Bermudan at any date and
state, hence the exact exposure on the same paths as the regression's. Every
figure below comes from `build/qm_bermudan_regression_bench` and is in
`benchmarks/results/2026-12-27-154-bermudan-regression.txt`: annual rights from
year 1, notional 100, flat 4 % curve, $\sigma$ = 1 %, $a$ = 3 % unless said.
**With the defaults nothing moves**: the lattice prices, values, cash flows and
pilot dispersions of Bermudans and regression twins, under both measures, are
those of the code before, to the bit.

**A2, the upper bound.** `exercise_bounds()` fits the rule `simulate()` would and
returns its value on fresh paths (lower bound) and that value plus the duality
gap of Andersen & Broadie (upper bound), with their standard errors
(`engines/xva/exercise_dual.hpp`). The martingale is the rule's, its
continuation values nested simulations; the estimator and the Hermite control
variates are those of the scripts' `lsm_dual_bound`, on the clock of the
Hull-White state's own Gaussian martingale. The engine sees an `ExerciseRule`
(rights, value of exercising, decision), not a swaption. 80 000 pilot paths,
4 000 outer × 1 000 inner paths, 2 000 000 paths for the rule:

| Payer / receiver | Lattice | Rule less lattice (se) | Gap (se) | Upper less lattice (se) |
|---|---|---|---|---|
| payer 5Y, par | 1.8236 | −0.0002 (0.0004) | 0.0001 (0.0000) | −0.0001 (0.0004) |
| payer 10Y, par − 100 bp | 8.6746 | +0.0001 (0.0009) | 0.0011 (0.0001) | +0.0012 (0.0009) |
| payer 10Y, par | 4.6227 | +0.0005 (0.0010) | 0.0002 (0.0000) | +0.0007 (0.0010) |
| payer 10Y, par + 100 bp | 2.2829 | −0.0004 (0.0009) | 0.0008 (0.0001) | +0.0005 (0.0010) |
| payer 20Y, par | 9.8382 | −0.0040 (0.0032) | 0.0035 (0.0004) | −0.0005 (0.0032) |
| payer 20Y, par + 100 bp | 5.6368 | −0.0057 (0.0029) | 0.0051 (0.0005) | −0.0005 (0.0030) |
| receiver 10Y, par | 4.5032 | +0.0002 (0.0007) | 0.0004 (0.0001) | +0.0005 (0.0007) |
| receiver 20Y, par | 9.1475 | −0.0003 (0.0014) | 0.0007 (0.0001) | +0.0004 (0.0014) |
| receiver 20Y, par + 100 bp | 15.9164 | −0.0031 (0.0012) | 0.0011 (0.0001) | −0.0021 (0.0012) |

The gap is at most 0.09 % of the price over the 18 swaptions: the rule is good
enough, and its bias is far below the Monte-Carlo error of an exposure. The
last row's lower bound is 2.7 standard errors below the lattice, more than its
gap: its upper bound falls 1.8 short, the largest of the 18, which share their
draws. The gap has a heavy tail on 20 years (300 × 200 paths gave 0.13 ± 0.12
on a payer whose gap is 0.0035): its standard error is not to be trusted at
few outer paths.

**A8, the pilot under the historical measure: the rule fails.** Error of the
exposure of an at-the-money Bermudan, 1 000 scenarios, 80 000 pilot paths, one
seed. EE: root mean square gap over the dates, in % of the exact peak.

| Case | Not dispersed | One dispersion (default) | Per date |
|---|---|---|---|
| pricing measure, for reference (worst of 6) | 0.19 | 0.19 | 0.19 |
| 10Y, $a$ = 3 % and −2 %, 11 dynamics (worst of 44) | 97 | 1.36 | 0.56 |
| payer 20Y, $a$ = 15 %, mild dynamics (reversion 0.10, 3 %, $\sigma$ 1 %) | 0.15 | **5.05** | 0.46 |
| receiver 20Y, $a$ = 15 %, mild dynamics | 0.06 | **13.1** | 0.24 |
| receiver 20Y, $a$ = 15 %, drift up (0.3, 10 %) | 2.42 | **39.7** | 0.22 |
| receiver 20Y, $a$ = 15 %, volatility × 2 | 0.66 | **3 753** | 0.06 |
| 20Y, $a$ = 15 %, 11 dynamics (worst of 22) | 60 | > 10⁶ | 0.76 |

Three standard deviations for four do cover the scenarios. What breaks is the
single starting dispersion: a starting state decays like $e^{-at}$, so covering
year 20 at $a$ = 15 % asks for $s_0$ = 54 % of short rate, and the pilot's four
buckets are then spread over states no scenario of the early years visits. The
criterion is $aT$, not how extreme the history is. Within 10 years and small $a$
the default holds, at up to seven times the error under the pricing measure (EE 1.4 %).
A swap valued by its regression twin fails earlier (10 years, $a$ = 3 %,
volatility × 4, 40 000 pilot paths: values off by 110 % root mean square, 4 %
per date; figures recorded by the `APilotDealtToTheDates…` test).

`PilotCoverage::PerDate` keeps the principle (a starting state changes no
conditional expectation) and applies it date by date: paths are dealt to the
dates in turn, each starting from the law that centres its date on the
scenarios; a date is then fitted only on the paths found where its scenarios
are, or where the pricing measure takes those of the dates before. Choosing
paths by the state of the date is harmless for the same reason. Worst case over
the 66 historical ones: EE 0.76 %, PFE 97.5 % 1.08 %. It is not free: where the default works it is a little
noisier (0.32 % against 0.15 to 0.3 % under mild dynamics), each date reading
part of the paths.
**To decide: make it the default.** It would move the PFE, EPE and EEPE of
netting sets holding a Bermudan or a script; no CVA.

**A1, less noisy targets.** What was there: the Bermudan does not regress all
its coupons but the exact value of the swap entered on the date the rule
exercises, and the regression twins can add pathwise differentials (WP 25, M2;
the Bermudan's own fit does not read them). Two options are added
(`RegressionTarget`), default unchanged:

- `ControlVariate` (Bermudans): the target less $\beta$ times the closed-form
  European swaption on the dearest remaining right, stopped where the path
  exercises, less its value at the date: mean zero given the state by optional
  stopping, $\beta$ fitted bucket by bucket;
- `NextDate`: the value fitted at the next grid date instead of the realised
  one (Tsitsiklis & Van Roy 2001).

Error of the exposure (1 000 paths, mean of 4 seeds, % as above; "values": path
by path, where neither rule has exercised) and CPU time of the fit:

| Bermudan | Pilot | EE realised / control / next | Values | Fit (s) |
|---|---|---|---|---|
| payer 10Y, par | 5 000 | 0.88 / 0.31 / 0.80 | 4.30 / 2.63 / 2.00 | 0.07 / 0.09 / 0.07 |
| | 20 000 | 0.38 / 0.26 / 0.34 | 2.18 / 1.45 / 1.15 | 0.27 / 0.33 / 0.33 |
| | 80 000 | 0.21 / 0.13 / 0.18 | 1.32 / 0.98 / 0.93 | 1.18 / 1.46 / 1.44 |
| receiver 10Y, par | 5 000 | 0.49 / 0.25 / 0.41 | 3.52 / 2.08 / 1.53 | 0.07 / 0.09 / 0.09 |
| | 20 000 | 0.32 / 0.26 / 0.30 | 1.93 / 1.24 / 1.06 | 0.27 / 0.34 / 0.33 |
| | 80 000 | 0.20 / 0.11 / 0.18 | 1.06 / 0.81 / 0.81 | 1.24 / 1.47 / 1.43 |
| receiver 20Y, par | 5 000 | 0.42 / 0.29 / 0.28 | 3.15 / 2.08 / 1.27 | 0.13 / 0.21 / 0.15 |
| | 80 000 | 0.14 / 0.10 / 0.12 | 0.96 / 0.79 / 0.72 | 3.04 / 3.25 / 3.61 |

The control variate lowers both errors for 7 % to 67 % more fitting time, 22 %
to 27 % at 20 000 paths, less than the paths it replaces: for the EE of the two
at-the-money 10-year ones, 5 000 paths with it do as well as 20 000 without. The
next date's value gives the best values path by path at small pilots and
improves the EE much less: it removes the noise of a path's future, not that of
the pilot's average, which each date hands to the one before. No bias from
stacking the fits is visible down to 80 000 paths. What is left at 80 000 is
partly the basis (four quadratics). **To decide:** the control variate as the
default for Bermudans, which would move their CVA and DVA (by how much on the
site's portfolios is not measured). On 20 years it is not worth a pilot four
times larger for the EE (0.29 at 5 000 paths, 0.23 without it at 20 000).

Tests: `ExposureRegression.TheKeptLattice…`, `TheDualBound…` (three),
`TheRuleReadsTheSwapEntered…`, `TheOtherTargets…`, `APilotDealtToTheDates…`.
Left out: the bounds and both options in the bindings and the API; the bound of a
script inside the exposure engine; a control variate for scripts; the lattice
itself as the Bermudan's value in the engine, which would do away with its
regression.

### 14.25 A second currency and shares in one netting set (#173, 2026-12-28)

The engine had shares or a second currency beside the dollar rate, and the
portfolio's equity options were left out of a netting set that held euros, with a
warning. They are now simulated together. **The figures of such a netting set
change; those of the others do not, to the last bit.**

**The model.** A share was already a foreign currency whose rate does not move
(§14.16), so EUR/USD is one more asset of `MultiAssetHullWhiteModel`, the first,
with a rate that does move. The state is $(x_d, x_f, z_0, z_1, \dots, z_K)$, jointly
Gaussian, and a step stays exact. Two covariances are new. With
$H_d = \sigma_d G_d(u,T)$ and $H_f = \sigma_f G_f(u,T)$, that of the forward exchange
rate and of the forward price of share $k$ is

$$\int_s^t \big[\rho_{0k}\sigma_0\sigma_k + H_d(\rho_{d0}\sigma_0 + \rho_{dk}\sigma_k)
+ H_d^2 - H_f(\rho_{fk}\sigma_k + \rho_{df}H_d)\big]\,du ,$$

the last term being the euro bond the forward exchange rate holds; that of the
euro rate and of the share is
$\int_s^t e^{-a_f(t-u)}\sigma_f(\rho_{fk}\sigma_k + \rho_{df}H_d)\,du$. They were
derived here from the dynamics of §14.15 and checked by simulation, not read in a
paper. The matrix of the two rates, the exchange rate and the shares must be
positive definite, or the model refuses it.

**The trades in euros keep their paths.** The exchange rate comes first in the
Cholesky factor and a share reads a stream of its own, so a trade in euros has, on
every path, the value it has without the shares. The shares then take a part of
the normals of the euro rate and of the exchange rate: their paths are not those of
the engine without euros, their law is.

**The adjoint** gets one more input per share, its correlation with the euro rate;
the exchange rate keeps its own inputs, and the euro side its quotes (§14.17). For
the SA-CVA the exchange rate goes to the FX class, the shares to the equity
buckets, the two curves to one interest-rate bucket each (§14.20).

**The market** (`xva_equity.beside_currency`). Each share also needs its correlation
with the euro rate and with EUR/USD, on weekly changes over three years, with its
interval. *Every* correlation of such a netting set, those of the euro side
included, is then estimated on the weeks all the series have, for the reason of
§14.19, and the volatility of EUR/USD in the model is calibrated with them. They may
therefore differ slightly from those of the euro alone: the response says so. When no
share has a usable market, the options are left out by name and the euros valued.

**Capital.** Nothing new in SA-CCR: each currency's rate trades, the currency pair
and each share keep their hedging sets, and the asset classes add up. The simulated
correlations play no part in it.

**Beside the other features.** A jump at default (§14.23) takes a size for the euro
and one per share. American options are valued next to euros, differentiated
through their regressions (§14.26), and refused with a jump, as without euros. Bermudans and
scripts are left out by name. The SIMM, the graphics card, the real-world profiles
and the stressed calibration stay refused, or absent with their reason.

**Checked** (`testCurrencyAndShares.cpp`, `test_portfolio_xva.py`, `test_sa_cva.py`):
without a share the run is the two-currency one, bit for bit; a share changes no
euro trade on any path; the covariances are their integrals and the simulated ones;
every trade is a martingale; the exposure of an FX forward beside a share is
Black's formula; euros bought against a share sold have the exposure of
Margrabe's exchange option, whatever the correlation of the share with the
exchange rate or with the euro rate; every adjoint sensitivity is the finite
difference of the same paths, with and without a CSA; every class of the SA-CVA is
rebuilt from shifted markets. Dropping the euro rate's part of a share's step, or
the euro bond from the covariance, fails three tests each. The 251 calls to the
library that the API tests make without a mixed netting set return the same bits
with the module of before.

**What it changes, on an example.** Nine million euros bought forward at 1.15 for
five years, and a share of volatility 25 % sold forward for the same dollars, on
the test market of `test_portfolio_xva.py` (20 000 paths, no CSA). The CVA is
58 000 dollars when the share has a correlation of −0.5 with EUR/USD, 50 600 at 0
and 42 200 at +0.5 (errors 340 to 470). In two netting sets it would be
26 000 + 42 100 = 68 100.

**Cost**, measured on 2026-12-28 on a 4-thread cloud machine that other builds
shared; a ten-year dollar swap, an FX forward and one option of one to five years
per share. "Memory" is the growth of the process.

| Shares | Valuation, 10 000 paths | Memory | Sensitivities with a CSA, 5 000 paths | Memory |
|---|---|---|---|---|
| 0 | 0.2 s | 0.07 GB | 1.0 s | 0.06 GB |
| 1 | 0.4 s | 0.12 GB | 1.2 s | 0.15 GB |
| 10 | 2.0 s | 0.47 GB | 3.7 s | 0.77 GB |
| 20 | 3.6 s | 0.92 GB | 12.8 s | 1.57 GB |
| 50 | 9.4 s | 2.2 GB | refused | |

With options of six to ten years the sensitivities take 1.24 GB for 10 shares and
2.5 GB for 20. Next to euros they are therefore computed for 10 shares at most, one
request at a time. **An open point, not of this lot:** the same trades without the
forward take 2.2 GB in the valuation of 50 shares, and 1.4 to 2.3 GB in the
sensitivities of 20. The bounds of §14.19 count the cube and the tapes, not all the
process holds.

**The valuation's memory, brought down after the review of these lots.** Each of the
batches the capital's error is read from copied every path of every option before
keeping its own rows, and the cube kept a second copy of the options' prices. A batch
now copies its rows alone and the prices are moved out of the cube: with SA-CCR and
10 000 paths, 50 options on 50 shares take 0.56 GB instead of 1.37, and 0.26 instead
of 0.53 for eight under a CSA, with the same figures to the bit. The engine's limit now
counts the copy that remains, so 50 such options under a CSA, which took 3.07 GB, are
refused. A valuation with more than 100 000 trades times paths next to a second factor,
or with trades on a share valued by regression, waits for the other large runs
(`_LARGE_RUN`): one at a time, as the sensitivities. It waits no longer than for a
computing slot (10 s), one of which it holds meanwhile, then answers 429.

**Left out:** a third currency; a share in euros; the options on EUR/USD, which the
engine takes but the binding and the API do not; one volatility per share and for
the exchange rate (one per period since §14.30, as an option); constant correlations, historical, which no free price implies;
and what the previous paragraph refuses.

### 14.26 Sensitivities through a regression (#154 X8-A1, 2026-12-27)

A netting set with a Bermudan had no sensitivities, and an American option was left out of
them and of the SA-CVA. Both are now differentiated by the same adjoint run (`xva_risks`, both
engines). Scripts and the regression twins are still refused, by the trade's number.

**What depends on the market.** On a path the option is worth $\phi(x)\cdot\beta$. The state
$x$ and the discounting were already on the tape. Three things were not:

1. *The coefficients.* $\beta$ solves $\sum_p \phi(x_p)\,(Y_p - \phi(x_p)\cdot\beta) = 0$ on the
   pilot, $Y_p$ what path $p$ goes on to receive. By the implicit function theorem
   $$\frac{d\beta}{d\theta} = H^{-1}\,\frac{d}{d\theta}\sum_p \phi(x_p)\,(Y_p - \phi(x_p)\cdot\hat\beta),
   \qquad H = \sum_p \phi\phi^\top .$$
   The pilot is replayed once in forward mode, eight inputs at a time (`utils/dual.hpp`). The
   coefficients are then leaves of the tape, and their adjoints are taken to the inputs by
   $d\beta/d\theta$ at the end of each batch.
2. *The rule on the pilot.* Held: each pilot path keeps its exercise date and its bucket. At
   the best rule the value is stationary in the rule (envelope theorem), so this costs nothing
   to first order. The fitted rule is only close to the best one: **this is the approximation**.
3. *The rule on the scenarios.* Not held. An exercised option is no longer exposed, so the CVA
   is not stationary in the rule and the envelope argument does not apply. The exercise is a
   ramp of 0.05 standard deviation of the state on each side of the boundary, as for the
   swaptions of §14.13.

Today's value, which a CSA's first call reads, moves by the pilot's mean payoff. The
code is in `src/engines/xva/regression_adjoint.hpp`.

**Checked** (`testRegressionXvaRisks.cpp`). Without a ramp the values are the pricing engine's.
The adjoint is the central difference of the same estimator, its rule and buckets held
(`XvaRiskInputs::regressions`), within 2e-5: Bermudans bought, sold and cash settled, options on two
shares and on an exchange rate, with and without a CSA. Then against references that owe nothing to a regression, bumped widely:
the lattice for Bermudans on the same paths, a backward induction for Americans under a rate
that does not move. Each part removed in turn (coefficients still, no ramp, today's value still)
fails 5, 3 and 2 of the 8 tests.

Gap to the reference, in % of it (`qm_xva_regression_risks_bench`,
`benchmarks/results/2026-12-27-154-xva-regression-risks.txt`). "Still": coefficients held.
"Sharp": no ramp.

| CVA of a Bermudan, 32 000 paths | Input | Shipped | Still | Sharp |
|---|---|---|---|---|
| payer 10Y, 3.9 % | zero rates, together | −0.7 | −70 | +10 |
| | zero 5Y / 10Y | +1.6 / −0.1 | −45 / −57 | −3.7 / +2.8 |
| | mean reversion / volatility | +0.3 / +0.2 | −42 / −41 | −0.8 / −0.4 |
| receiver 10Y, 3.9 % | zero rates, together | +0.1 | −35 | −1.8 |
| | zero 5Y / 10Y | −0.4 / +0.1 | −32 / −34 | −4.0 / −1.9 |
| | mean reversion / volatility | +0.1 / 0.0 | −22 / −25 | +0.3 / −0.4 |

A payer struck at 3.0 % is within 0.8 %. The DVA of a bought Bermudan is about a fortieth of its CVA: its sensitivities are within 12 %, partly noise (errors of 2 % to 14 %); on the 3.0 %
payer the parallel one is nil within its error.

| CVA of an American, 64 000 paths | Input | Shipped | Still | Sharp |
|---|---|---|---|---|
| put 105, 2Y, $r$ 5 %, $q$ 1 % | share price | **−12.1** | −15 | +241 |
| | volatility / rate / dividend | +1.2 / +1.3 / +1.0 | +88 / +221 / +200 | −18 / −43 / −39 |
| put 90, 5Y, $r$ 4 %, $q$ 0 | share price | +1.9 | −3.3 | +148 |
| | volatility / rate / dividend | −0.6 / −2.1 / −1.9 | +42 / +131 / +113 | +14 / −20 / −11 |
| call 100, 3Y, $r$ 3 %, $q$ 6 % | share price | +3.9 | +1.6 | +106 |
| | volatility / rate / dividend | +1.3 / −1.3 / −1.6 | +58 / +154 / +175 | −14 / −25 / −32 |

The 12 % on a share's price is 0.15 % of the CVA per 1 % of spot: the delta of the paths and
that of their rule nearly cancel. The gap is the same (−12.6 %) against the engine's own values
revalued with a new fit, so it is the boundary held on the pilot, not the ramp (widths of 0.02,
0.05 and 0.10 give the same figures). With 16 buckets instead of 4 it falls to
between 5 % and 8 %, the other way (a trial, not in the results file): the default basis puts the boundary slightly off, where the envelope
argument no longer holds exactly. The CVA itself is 0.7 % to 1.9 % above the reference for the same
reason. The basis is not changed here, since it would move every American's figures.
Under a rate that moves there is no exact price: against the engine's own values, volatility,
rate and dividend are within 2.7 % and the rate's volatility within 7.2 %.

**The error reported** is that of the scenarios and leaves out the pilot's noise. Over 24 seeds
of both (5 000 paths) the true dispersion is 1.0 to 1.7 times the error for a Bermudan (1.66 on
the 5-year pillar), 0.8 to 1.0 times for an American.

**Cost**, one thread, 5 000 paths, quiet machine: Bermudan 10Y 1.20 s against 0.30 s for its
value, 20Y 2.48 against 0.59, American put 2Y 0.95 against 0.26: about four valuations for 17 to
19 inputs. Nearly all of it is the pilot, trade by trade. `seconds_adjoint`,
`seconds_valuation` and `cost_ratio` include the fit and the replay.

**Memory**, process peak on two threads (production has two cores and 2 GB), under a CSA, 1 000
paths: 20 Bermudans of 30 years 1.5 GB (0.87 GB for their valuation alone), 10 of them 0.9 GB; 20
American options of 10 years on 20 shares 1.35 GB. So one adjoint over shares *or* through
regressions at a time (`_LARGE_RUN`); the replay's set-up is held to a quarter of the
engine's limit, lowered to 1 GB; past it, or past the tape's ceiling, a 422 says to split the
netting set. Those 20-trade cases take 73 s to 85 s: at more paths the 120 s limit of a request answers
first (408).

**API.** The page and the portfolio differentiate Bermudans and Americans, SA-CVA included, and
the warnings state the approximation and the gaps above. A script of a portfolio is left
out with a warning (its whole netting set was refused); the page's portfolios made of
scripts are refused. Without such a trade every figure is the same to the bit (five page
portfolios with no CSA, a CSA and a transfer amount, and a netting set on two shares).

**With the other features**: initial margin, a jump at default, wrong-way risk, the historical
measure and the capital adjustments are not differentiated, as before. A Bermudan or a script next to a share
or a second currency is not in the simulation, so not in the sensitivities.

**Left out**: scripts and twins; the SIMM per path of a Bermudan (S1), which needs the
derivative of its value on each path and date to that date's curve; the pilot's noise in
the errors; a finer basis for Americans; one replay for all the trades of a netting set, which
would cut the time of large ones; the GPU (A2 of X8).

### 14.27 Scripts on one share: digital, barrier, average, extremum (#173, #154 M8 and A6, 2026-12-28)

Every product of the library on **one share** now joins the netting set of §14.16,
except the two with a choice to make that is not an American option's (chooser,
compound). Before, all but the European and the American were left out.

**Two ways in.**

- *A digital whose strike is known* is a closed form on every path, as the
  European: `SpotDigital`, from the library's `DigitalOption`.
- *Everything else is its own script*, played on every path:
  `make_spot_script_future_value` (`engines/xva/spot_script_future_value.hpp`), the
  counterpart of §14.8 in the joint engine. No engine knows what a barrier is.

**The dates are the contract's.** A daily barrier over five years has 1 300 fixings; a cube
on all of them would not fit. The engine now separates the **exposure dates**
(kept: those where the script can pay, and its last) from the **monitoring dates**
(simulated, read by the script, not kept: `CrossCurrencyFutureValue::monitoring_times`).
The path is one path: the share seen at an exposure date is the one the fixings
lead to. Without monitoring dates the simulation is what it was, to the bit. The
closes already past are replayed once, from the stored ones, so that the running
average, the extremum and the barrier start where they stand.

**The value on a path** is regressed on the pilot (20 000 paths at least). The state is
$\ln S$, the rate, and what the script remembers:

- a variable that takes a few values (four at most) is a **regime** with its own
  regression: barrier hit or not, redeemed or not. Where no pilot path of a regime is
  paid anything the value is exactly zero, which is what a knocked-out product is worth;
- a variable that takes many is a **regressor**: a sum, an extremum, a strike set
  later. The buckets are then cut on the linear fit of the target on the regressors,
  not on $\ln S$: an option on an average bends along the average. On a geometric
  average that takes the error on a path from 0.24 to 0.06 (rms, for a price of 6.19).

The gains of the share and of a straddle struck at the forward, both held to the last
date, have a mean of zero given the state: they are taken out of the target
with regressed coefficients. A coefficient fitted on the paths it corrects pulls the
extreme points to zero (up to 20 % of the value, measured); each half of the pilot is
therefore corrected with the coefficients of the other. `knockOutAbove()` and
`lastStepDigital()` are the thresholds they stand for: a path of this engine is knocked
out or it is not.

**Capital.** The text describes two of these trades (CRE52.42 and the Committee's
[FAQ of March 2018](https://www.bis.org/publications/201803-faq-frequently-asked-questions-basel-iii-standardised-approach-measuring-counterparty-credit-risk-exposures.pdf),
§3.4):

- a **digital** is the collar of two European options struck at 95 % and 105 % of its
  strike, in the number that gives back its payoff beyond them; its effective
  notional is capped by the payoff over the supervisory factor
  (`sa_ccr::OptionTerms::digital_payoff`);
- an option on an **average** has the current value of the average for $P$; before the
  first fixing we take the spot.

It says nothing of barriers, extrema or notes. Decision D4 (§14.12) holds: a netting
set with one of them has its exposure at default by the internal models method, and
the response says why. No delta is made up for them.

**With the others.**

| Feature | What happens |
|---|---|
| several shares, swaps, European, American options | together, on the same paths |
| variation margin, initial margin (by regression), `wrong_way_risk` | supported |
| jump at default (§14.23) | a digital is supported; a script is not (its payoff depends on the share before the jump): left out by name when other trades remain, as an American option is, refused otherwise |
| sensitivities and SA-CVA | both left out with a warning, the rest of the netting set keeps its own |
| stressed calibration (§14.22), GPU | refused with any share, as before |
| a second currency (§14.25) | digitals and scripts simulated next to the euro, on the share's own paths |
| Bermudans and SOFR scripts next to a share | left out next to an option on a share, as before; next to these products alone they stay, and the products are left out, as before this lot |
| a share without a price of the day | its trades are left out, the others valued (§14.16 refused the netting set when no share remained) |

**One volatility** (one per period since §14.30, as an option). The share is lognormal with the volatility of one option, that of the
longest European or American option on it, read at its strike; without any, that of the product that
ends last, at its strike or at the level it started from. A digital is a slope of
the smile, a barrier or a cliquet depends on how the smile moves: the value today in
the netting set is not the position's mark on the Portfolio page, which has the
smile, and the response warns so. A product longer than the
options beside it does not move what they are worth; it is itself valued at their volatility, which
the response names with its expiry; with one volatility per period (§14.30) the periods go on to the
product's own expiry.

**Checked** (`testSpotScriptExposure.cpp`, `test_portfolio_xva_shares.py`), $S = 100$,
volatility 25 %, 80 000 pilot paths, against prices that owe nothing to the simulation:

| Product, one year | Engine today | Exact | On a path, rms (bias) |
|---|---|---|---|
| call 100, out above 140, 52 weekly fixings | 4.544 ± 0.027 | 4.583 (quadrature on the same dates) | 0.105 (−0.032) |
| put 100, in below 75, 52 weekly fixings | 5.851 ± 0.033 | 5.862 (same) | 0.121 (0.006) |
| call 100 on a geometric average of 13 fixings | 6.180 ± 0.021 | 6.188 (closed form) | 0.063 (0.011) |

(± one standard error; the weekly barrier keeps 17 dates.) The digital is the slope of the European in its strike
on every path. The discounted value and its payments are a martingale at every date within 2.1
standard errors on five products. Nothing is left after a knock-out or a redemption, on every
path. Other trades and the thread count change nothing. Without regimes
the zero after a knock-out fails; without the cut on the fitted index the geometric average does.
Netting sets without these products are identical to the bit to the engine before (options, an
American, a swap, two shares, CSA, initial margin, jump, capital).

**Cost**, 10 000 paths, 4 threads: a daily barrier takes 1.3 s at one year and 4.8 s at five,
2.2 s and 6.4 s under a CSA; 0.2 GB. At 50 000 paths, the most the API
takes, a five-year daily barrier under a CSA takes 34 s and 0.8 GB. As many trades as fit in
the engine's limit of 1 GiB are fitted on one pilot, then the next ones on the same paths drawn
again: the grouping changes no figure. A trade that does not fit alone is a 422 that asks for fewer
paths. A script that remembers more numbers at one date than a regression takes (six, next to a dollar
rate and a known dividend) is left out by name when the netting set is put together: it is fitted once,
on a thousand paths, when it has that many variables.

**Left out**: `exercise()`, `call()` and `vol()` in a script on a share; several underlyings and
quantos (M8); the smile; sensitivities, of the digital too; a jump at default with a
script; the page's own script box, which stays on SOFR scripts; the netting set
moves slightly in its dates, hence in its draws, when a script joins it (statistical error only).

### 14.28 Wrong-way risk in every adjustment (#154 C5, 2026-12-28)

The two scenarios of wrong-way risk (§14.9, §14.23) reached the CVA and the DVA
only: a total added a CVA under one set of assumptions to a funding and a capital
cost under another.

**A hazard that follows the value.** With $q_C$ and $q_I$ the survivals *of the
path*, the two defaults independent given the path, the expectation is taken over the
product:

$$
CVA = -LGD_C \sum_i E\big[\langle D V^+\rangle_i\, q_I(t_{i-1})\,(q_C(t_{i-1}) - q_C(t_i))\big],
\qquad
\text{cost of } X = -\,s \sum_i E\big[\langle D X\, q_C\, q_I\rangle_i\big]\,\Delta t_i,
$$

$X = V^+, V^-, C, IM, K$ for FCA, FBA, ColVA, MVA, KVA; the unilateral CVA is the
first with $q_I = 1$, the DVA its mirror image. $V$, $C$ and $IM$ on a path are what
they were: the hazard changes the weight of the path. $q_C$ is that of §14.9.

- *The bank's own default.* $\lambda_I = \exp(a_I(t) - b_I V)$, $a_I$ solved on the
  bank's curve as $a$ is on the counterparty's: $b_I > 0$ is wrong-way seen from the
  counterparty, the bank defaulting where it owes. With $b_I = 0$, the default, $q_I$ is
  the market's.
- *The capital* $K$ of a path is SA-CCR's there, or the internal model's path by path;
  the expected profile is one amount a date, so $b$ reaches it only through
  $E[D\,q_C\,q_I]$. The regulatory exposure itself is not made conditional on survival.
- *The errors* hold the noise of both $a(t)$ (§ « #154 C4 »); for the MVA also the noise
  of the margin's regression, weighted by $D q_C q_I$; for the KVA, the batches plus the
  calibration's noise.

**A jump at default.** The hazard is known, so the survivals are the market's and the
value moves. Whatever accrues while the counterparty is alive (FCA, FBA, ColVA, MVA,
KVA) and the DVA are read on the spots that drift by the compensator, the moneyness of
an option in SA-CCR's delta included; the two CVAs on the spots that have jumped.

**Where.** `XvaInputs::wrong_way_everywhere` and `own_wrong_way_b`,
`XvaReport::wrong_way`; the same names in the Python binding; `wrong_way_everywhere` and
`own_wrong_way_risk` in the API, the figures in `adjustments.wrong_way`. Off by default.
No other figure of the report moves, on or off: 28 reports ($b$ zero or $10^{-6}$; with
and without a CSA; regression margin and SIMM; the three capitals; an FX forward with and
without a jump) are the same to the last digit as before the change.

**Measured** (20 000 paths, 10 M; spreads 60 and 40 bp, flat hazards 3 % and 1.5 %, LGD 60 %;
payer swap at 4.1 % on a 4 % curve; no CSA; currency units):

| | payer 10Y, report | $b$ = 10 / 10 M | and $b_I$ = 10 / 10 M | 5Y euros sold, report | $J = -20$ % |
|---|---|---|---|---|---|
| CVA | −35 771 (independent) | −73 558 | −75 961 | −39 267 (independent) | −133 551 |
| DVA | 18 888 (independent) | 20 131 | 49 512 | 31 983 (independent) | 35 572 |
| unilateral CVA | −38 033 | −78 037 | −78 037 | −41 004 | −138 351 |
| FCA | −11 904 | −10 815 | −11 139 | −13 068 | −11 646 |
| FBA | 8 368 | 8 939 | 8 320 | 14 172 | 15 762 |
| KVA | −176 107 | −167 142 | −170 142 | −89 280 | −78 493 |

(KVA: SA-CCR with a PD of 2 % for the swap, the internal model for the forward. Errors are
about 1 % of each figure or less.) The CVA doubles or triples; with $b$ or $J$ alone the
other terms move by 5 to 12 %, and the *costs* the other way: where the counterparty dies
with the value, less is funded and less capital held. Under a CSA with initial margin, $b$
moves FCA, MVA and KVA by about 1 % or less. The jump is another matter there: the CVA goes
from −61 to −119 256, since neither margin covers it, and the KVA from −1 641 to −1 929.
ColVA, a small difference of two signs, moves the most (143 ± 59 to 778 ± 60 on the swap).
Three trades under CSA, margin and SA-CCR, 20 000 paths, three threads, both hazards:
11.8 to 17.2 s, 727 to 809 MiB. The API therefore takes 20 000 paths at most with
`wrong_way_everywhere` or `funding_detail`, one such run at a time.

**Checked** (`testWrongWayEverywhere.cpp`, `test_xva.py`): $b = b_I = 0$ and $J = 0$ give
the independent figures to the bit, and $b = 10^{-10}$ to $10^{-8}$ relative; an FX forward
under both hazards against a quadrature; under a jump, against Black's formula; the two
parties' views mirror each other; MVA and ColVA from their definition; the errors against
the dispersion of 40 seeds (ratios 0.90 to 1.34). Mutations: reading the jump's costs on
the undrifted cube fails three tests; leaving the noise of $a$ out of the running costs
fails one. That noise moves those errors by 10 to 25 % at most; without it the unilateral
CVA's error would be too small by 1.8 at a 15 % hazard.

**Refused by name**: a stressed calibration of the capital (another simulation than the
one the hazard is solved on); $b_I$ without the option, or with a jump; the reduction on
the card (`reduction_obstacle()`).
**Left out**: the control on the `/xva` page; the trades' shares, which remain those of the
CVA with the counterparty's hazard alone; the sensitivities; a direct dependence between
the two defaults; a test of American options with the option on.

### 14.29 Funding on the collateral of the day, and the recursive FVA (#154 B7, 2026-12-28)

**The collateral of the day.** FCA and FBA are computed on $V(t) - C(t - \text{MPoR})$,
the exposure of a default. While both parties live the calls are answered, and what is
left to fund is $V(t) - C(t)$: the threshold and the minimum transfer amount, nothing
without them. Calls fall on the dates of the simulation.

**The recursion.** A desk that charges the FVA holds $V + F$, and funds that:

$$
F(t) = -E_t\!\int_t^T\! D(t,u)\,S_C S_I(t,u)\,\big[s_B\,(U+F)^+ + s_L\,(U+F)^-\big]\,du,
\qquad U = V - C .
$$

The close-out is at the risk-free value and no other adjustment is funded. The equation
was derived here; the papers of §9.3 were not reread. It is solved backward over the
dates, the half-period ahead being implicit and solved exactly on each side of zero; $E_t$
of the later costs is a regression, used only in the argument of the spreads, the costs
summed being the path's own.

**Where.** `risk/funding.hpp` (`recursive_fva()`), `XvaInputs::funding_detail`,
`XvaReport::funding`; `funding_detail` in the binding and the API, the figures in
`adjustments.funding`. Off by default, no other figure moves. Always under the market's
survival and without the jump, whatever the scenario. The reduction on the card refuses it
by name.

**Measured** (the payer swap above, 20 000 paths, FCA + FBA):

| $s_B$, $s_L$ | CSA | FVA of the report | collateral of the day | recursive |
|---|---|---|---|---|
| 60, 40 bp | none | −3 536 | −3 536 ± 152 | −3 410 ± 150 |
| | threshold 200 000 | −1 317 | −1 272 | −1 232 |
| | threshold 0 | −479 | 0 | 0 |
| 200, 50 bp | none | −29 221 | −29 221 ± 403 | −26 832 ± 385 |
| | threshold 200 000 | −9 342 | −9 054 | −8 357 |

The lag creates a funding cost where there is none (threshold 0). The recursion takes 3 to
4 % off the FVA at 60 and 40 bp, 8 % at 200 and 50 bp.

**Checked** (`testFunding.cpp`): without a CSA the report's figures; the collateral of the
day on an FX forward; the recursion against a backward quadrature; spreads $10^{-6}$ as
large give the linear FVA; the error against the dispersion of seeds. Mutation: dropping $F$
from what is funded fails the quadrature.

**Left out**: making either the default (the site's FCA and FBA would move: the
maintainer's decision); the other adjustments in what
is funded; the noise of the fits in the error; the control on the page.

#### The cheapest-to-deliver collateral (#154 B7, 2026-12-28)

**The rule.** The party that posts chooses among the collaterals the CSA accepts, and
delivers the one that earns it the most: $\max_k s_k(t)$, $s_k$ the spread of collateral
$k$, brought to the currency of the trades by the FX swaps, over the rate the trades are
discounted at (Fujii & Takahashi 2011, eq. 4.5; Wolf, Grzelak & Deelstra 2021, eqs. 1.2
and 1.8; both read). Two uses:

$$
\frac{P^{ctd}(0,T)}{P(0,T)} = E\Big[e^{-\int_0^T \max_k s_k}\Big], \qquad
ColVA = -\int_0^T E\Big[D\, S_C S_I\,\big(C^+ m_\mathcal{C} + C^- m_\mathcal{I}\big)\, e^{-\int_0^t m}\Big]\,dt, \quad m_\mathcal{C} = \max_{k \in \mathcal{C}} s_k,
$$

$\mathcal{C}$ what the counterparty may deliver, $\mathcal{I}$ what the bank may: a party
that does not exercise its choice has a list of one; $m$ is the one of the two that the
sign of $C$ calls for. The last factor, which `colva` does not have, makes the adjustment
the change of rate from $r$ to $r + m$: without it a collateral whose curve is that of the
trades costs its convexity, and the option is worth 2 % too much in the example below (5 % for a
collateral constant over ten years at the same volatility and a forward spread of zero, 3 % at −10 bp).
The spreads are Hull-White processes,
correlated, each fitted to its forward curve ($E[e^{-\int s_k}]$ is the curve's), drawn by
their exact transition; the periods are cut where a forward jumps. The ColVA draws one path of spreads per path of the cube.

**Where.** `risk/collateral_choice.hpp`: `CollateralChoice`, `collateral_from_curves()`,
`collateral_choice_curve()`, `cheapest_to_deliver_colva()`; `XvaInputs::collateral_choice`
and `XvaReport::collateral_choice` (the ColVA, its intrinsic part, the time value). **Library
only.** `colva` and every other figure stay as they were; the reduction on the card refuses it by name.

**Measured.** The discount factor ratio at ten years, cash at the rate of discount against
one currency (flat forward spread, $\kappa$ = 5 %, 20 000 antithetic pairs, 0.6 s; error
at most 0.00012):

| Forward spread | known spread | $\xi$ = 25 bp | $\xi$ = 50 bp |
|---|---|---|---|
| −20 bp | 1.0000 | 0.9897 | 0.9723 |
| 0 | 1.0000 | 0.9818 | 0.9636 |
| +20 bp | 0.9802 | 0.9701 | 0.9531 |

A ten-year receiver swap of 10 million (annual against quarterly, curve flat at 4 %, Hull-White 3 % and 1 %, CSA
without a threshold, hazards 2 % and 1 %, 20 000 paths), cash against a currency at −10 bp,
$\kappa$ = 5 %, $\xi$ = 40 bp. The intrinsic part is zero, all of it is time value:

| Fixed rate, value today | the counterparty chooses | the bank chooses | both |
|---|---|---|---|
| 4.04 %, −33 183 | −5 986 ± 85 | +3 635 ± 68 | −2 344 ± 114 |
| 3.00 %, −873 322 | −2 629 ± 50 | +7 909 ± 109 | +5 293 ± 125 |

The report takes 1.3 s instead of 1.0 s. **These volatilities are inputs chosen for the
example, not calibrated**: `data-ingest` has no cross-currency basis curve to fit them to.

**Checked** (`testCollateralChoice.cpp`): one collateral of known spread gives `colva`; the
expected spread is the maximum of two Gaussians (closed form); the discount factor is a
backward quadrature; the ColVA of a constant collateral, and of an FX forward far in the
money, is that quadrature; a collateral whose curve is the trades' costs nothing; a jump of
a forward costs what it lasts, on the grid or off it, a change of the best collateral
included; at small spreads the ColVA of an FX
forward is Black's formula times the closed-form maxima; one more collateral costs who holds and pays who posts; the two sides mirror each
other; the errors against the dispersion of seeds. Mutations: without the convexity, the
decay, the correlation, or with the two lists exchanged, tests fail.

**Left out**: the dependence of the spreads on the rates and on the value of the trades
(Wolf et al. call the independence "a strong assumption" for a rates product: for a swap at
par, whose expected collateral is small, a correlation could weigh more than the option);
sticky collateral, where only new calls may be paid in another currency; haircuts other than
through the spread; the collateral called on the value once adjusted; the
collateral of the day (it is read at $t - \text{MPoR}$, as in `colva`); the adjustment under
wrong-way risk; the binding, the API and the page.

### 14.30 The volatility of a spot by period (#154 M1, 2026-12-28)

One constant $\sigma_S$ reprices one option. The exchange rate and each share
may now have a volatility constant by period, fitted expiry by expiry. **An
option of the request, `volatility_term_structure`, off by default**: with one
volatility every figure is what it was, to the bit; turning it on moves the
site's (table below), which is the maintainer's decision.

**The fit** (`models/rates/spot_volatility.hpp`, `fit_spot_volatility`). The
Black variance of an option of expiry $T_i$ is that of the forward **to $T_i$**,
so the rates' part of every period changes with the expiry. Given the periods
before, it is a quadratic in the last one's volatility,

$$\sigma_{BS}^2(T_i)\,T_i = A\,\sigma_i^2 + B\,\sigma_i + C,\qquad
A = T_i - T_{i-1},$$

with $B$ from the correlations of the spot with the two rates over the period
and $C$ from the periods before and the rates alone. It is solved exactly; the
first period is the calibration there was. **An expiry without a positive root
is left out and reported** with the lowest volatility it could have had, never
clipped: the variance in between would be negative. The next one is fitted from
the last expiry kept. Past the last expiry the last volatility holds.

**What follows it.** Every integral of the model is split at the breakpoints:
the transitions, the covariance of two shares with different periods (split at
both sets), the forward variance of an option on a path, in the engine and on
the tape of the adjoint. The rest reads those: the American's regression, the
jump at default, a hazard that follows the exposure, collateral, initial margin.
SA-CCR reads the supervisory volatilities and the underlying's price on the path,
no volatility of the model: today's EAD is the same. The stressed calibration
stays refused with a second factor (§14.22), with or without the option.

**Sensitivities.** One per quoted volatility. Moving a quote moves its own period
and the ones after it, so the adjoint's derivatives to the periods are folded:
$\partial/\partial v_j = \sum_{k \ge j} (\partial/\partial\sigma_k)(\partial\sigma_k/\partial v_j)$.
The vega of SA-CVA moves every volatility of the factor by the same relative
amount (MAR50.62, MAR50.73): it is $\sum_j v_j\,\partial CVA/\partial v_j$.

**With the lots beside it.** Each of these runs with one volatility per period:

| With | |
|---|---|
| euros and shares in one netting set (§14.25) | supported: the exchange rate and each share have their own periods; the covariances of a share with the exchange rate and with the euro rate, and the foreign bond in them, are split at both sets of dates, in the model and on the tape |
| sensitivities through a regression (§14.26) | supported: the pilot is differentiated to the volatility of each period, for an American on a share, next to euros too |
| digital, barrier, average, scripts on a share (§14.27) | supported in the valuation; the volatility of an intermediate date is read on the smile's expiries around it. No sensitivity and, for a script, no jump at default, refused or left out by name as without the option |
| wrong-way risk in every adjustment, funding detail (§14.28, §14.29) | supported: they read the simulated exposure |
| Bermudans and SOFR scripts next to a share or to euros, the stressed calibration, the GPU | left out or refused, as without the option |
| a netting set in dollars alone | nothing to change, and the response says so |

**The market.** The exchange rate: the expiries with enough straddles for the
calibration there was. A share: the expiries of the netting set's options, then
the listed ones nearest to 1M, 3M, 6M, 1Y, 2Y, 3Y, 5Y, 7Y, at least half a month
apart, up to the calibration option's; each read off the day's smile as far from
its forward, in proportion, as the calibration option, where the total variance
of a surface without arbitrage does not fall (Gatheral & Jacquier 2014). A share
without a chain keeps its realised volatility, constant, and the response says so.

**By how much it moves the figures**, measured on synthetic markets (20 000 paths,
seed 42; option off, then on). EUR/USD rising: 5.5 / 6 / 6.8 / 8 % at 3M / 6M / 1Y
/ 2Y; falling: 9 / 8.2 / 7.5 / 7 %. Share: at-the-money volatility from 40 % at
1M to 26 % at 2Y.

| Netting set | CVA | DVA | Peak PFE |
|---|---|---|---|
| 10Y cross-currency swap, rising | +3.1 % | +6.6 % | +9.1 % |
| same, CSA | +8.0 % | +8.6 % | +10.9 % |
| book in two currencies, rising | +3.9 % | +2.7 % | +8.2 % |
| 10Y cross-currency swap, falling | −1.2 % | −2.7 % | −3.4 % |
| same, CSA | −4.0 % | −4.4 % | −5.5 % |
| bought 2Y call | +0.2 % | 0 | +0.6 % |
| same, CSA | −6.6 % | +16.9 % | +0.5 % |
| bought 2Y call and 1Y put | +2.0 % | 0 | +0.5 % |
| American put 2Y | −14.1 % | 0 | +1.0 % |
| sold 2Y call, bought 1Y put | +39.5 % | +1.9 % | +8.9 % |

The euro book moves because its exposure lives past the last quoted expiry, where
the last period's volatility replaces the average. A bought European option without
collateral hardly moves: its CVA is its value times the default probability, and
its own expiry was already repriced. The short options gain the most: the 1Y put
is now valued at its own expiry's volatility (the last row's value goes from
−91 832 to −84 046, its small CVA with it). The American put loses exposure though
it is worth 1.8 % more: with the variance early and little later, waiting is worth
less, so it is presumably exercised sooner (the exercise dates were not compared).

**Cost** (4-thread cloud machine, CPU): valuation time unchanged within the noise.
Twenty shares, the largest netting set differentiated, with five expiries each: sensitivities in
6.7 s against 6.3 s, 349 rows against 270, the same peak memory of the process
(1.19 GB, reached by the valuation before it). The sensitivities alone, 20 000 paths, off
then on: 20 shares 8.3 and 8.8 s, 593 and 677 MB for the whole process; ten shares next to
euros 4.6 and 4.9 s, 438 and 479 MB; ten Americans on ten shares 32.0 and 35.6 s, 522 and
557 MB (measured after the merge with §14.25 to §14.29). The bounds on the number of shares
are kept.

**Checked** (`testSpotVolatilityTermStructure.cpp`,
`test_volatility_term_structure.py`): every expiry kept repriced to 1e-10, for the
exchange rate and for shares; the simulated option of each expiry against Black
and the martingales; a step equal to the composition of the steps of constant
models; equal periods equal to one; an American put against a finite-difference
scheme with the same periods; the forward with a jump at default against Black;
each period's derivative against bumps of the same paths, each quote's against a
new calibration, the vega against a parallel relative move, also through the API
by moving the smile. Next to euros: every covariance the sum of the constant models' over each
piece, the exact step included; Black at each expiry and the martingales of a run with four
spots; every input's derivative against bumps, with and without a CSA, and through the
regressions of three early exercises (exchange rate, second and third share); the two vegas
against a move of the quotes; a script that pays at three expiries against three Black
prices. Four mutations fail them: the first period's volatility in the covariance of a pair
(3 tests) or in that of a share with the euro rate (1), a quote that moves its own period
only (2), the inputs of a share looked for where they were with one volatility (2).

**Left out**: the smile in strike; the term structure of the correlations; a
quote past the last expiry; the page `/xva`, which has no switch. The share's
volatility is still quoted at one moneyness: an option at another strike is
valued off its own quote, as before. **To decide:** the option as the default.

### 14.31 A Bermudan's continuation on nodes instead of a regression (#946, 2026-12-28)

The state's transition is an exact Gaussian, so the continuation of a Hull-White
Bermudan needs no simulation. `make_future_value(bermudan, model)`, what the engine
and the site use, now tabulates it (`engines/xva/bermudan_nodes.hpp`); the
regression stays behind `make_future_value(bermudan, model, settings)`, for the
studies of §14.24 and as the tests' second opinion.

**What is computed.** At each date of the grid, the value the kept lattice of
§14.24 gives at a few states, in closed form (a piecewise cubic against a Gaussian,
from the next exercise date alone), and polynomials of degree 6 between them. The
study (WP 41 §5, PR 951) proposed a recursion from one grid date to the next, by
Gauss-Legendre integrals, on a cubic spline. Two departures:

- from the next *exercise* date, not the next grid date: no error is handed down,
  and no integral has to be cut at the boundary, which is the trap the study fell
  in on the day before an exercise;
- pieces of degree 6 at Chebyshev-Lobatto points rather than a cubic spline: the
  form the regression already had (`BucketedRegression`), so the exercise rule, the
  compiled program and the card's kernel read it unchanged.

The cells grow with the distance to the exercise boundary carried back to the date,
and are halved while the last coefficients are above 2e-7 of the date's largest
value: 16 to 21 a date on average, some 35 at most. Beyond the range, the tangent.

**The range** is the engine's to say (`FutureValue::tabulate`): six standard
deviations around the scenarios' mean, and around the pricing measure's. Under the
historical measure a wider lattice is built when the scenarios leave today's, at the same spacing up
to 8001 points; past that the spacing opens (4e-5 to 1.4e-3 of today's value at a
hundred to 250 times the model's volatility) rather than the trade being refused.

**Error** at the simulated states against the lattice asked there, exercise dates
included, over payers and receivers, ± 200 bp, volatilities of 0.2 % to 3 %, $a$
from −2 % to 20 %, 30 years, quarterly rights and a far historical measure: at most
7e-4 % of the value today, no path exercised on another date (criterion:
1e-3 %). `build/qm_bermudan_regression_bench nodes`, 20 000 paths, in % of the peak
(`benchmarks/results/2026-12-28-946-bermudan-nodes.txt`):

| | Regression: EE, PFE 97.5 % | CPU s | Nodes: EE, PFE | CPU s |
|---|---|---|---|---|
| payer, 10 years | 0.17, 0.23 | 2.06 | 1e-8, 2e-8 | 0.25 |
| payer, 20 years | 0.16, 0.17 | 4.30 | 3e-8, 5e-8 | 0.66 |
| payer, 10 years, historical volatility × 2 | 0.68, 0.34 | 2.08 | 7e-8, 1e-7 | 0.33 |

The tolerance is relative to the largest value over the range: far out of the money
(+400 bp at 30 bp of volatility), where the option is worth 1e-8, it is no longer
small against today's value, but it is against the notional. The nodes' error is
against the lattice, not against the truth: the lattice's own
error is that of today's price.

**The figures of the site move**, and not always within their noise. On the test
market of `api/tests/test_xva.py`, 10 000 paths, three seeds, before → after (`benchmarks/xva_bermudan_figures.py` at
the two commits, `benchmarks/results/2026-12-28-946-site-figures.txt`):

| | CVA | DVA | KVA | PFE (peak) | EEPE |
|---|---|---|---|---|---|
| Bermudan | −0.3 to 0.0 % | +1.6 to +4.4 % | −0.2 to 0.0 % | −3.3 to −0.7 % | −0.8 to +0.1 % |
| Cancellable swap | −0.3 to +0.5 % | −2.3 to +4.5 % | −0.2 to +0.3 % | −1.8 to +0.5 % | −0.3 to +0.6 % |
| Bermudan under a CSA | −0.7 to −0.3 % | −0.8 to −0.4 % | −0.2 to −0.1 % | **−37 to −27 %** | **−42 to −37 %** |

Under a CSA the exposure is the difference of two values ten days apart: a
continuation estimated date by date puts its own error in both, and the pilot
dispersed for the historical measure makes that error large. Against the lattice on
the same paths (`qm_bermudan_regression_bench margined`, other dynamics, 8 seeds) the
regression's EEPE is 4 % to 39 % too high, the nodes' within 1e-6 %: the old figures
were the wrong ones (`BermudanNodes.UnderACsaTheMoveOverTheMarginPeriodIsTheLattices`).
**A script keeps its regression and had that defect too** (#956, corrected in §14.33): a swap written as a
script, under the historical measure, had an EEPE 1 % to 33 % above its closed form
on six seeds. American options on a share do not: their regression carries only the
premium over the European, and their margined EEPE is within 0.4 % of a backward
integration.

**The CVA's validation file agrees** (`docs/validation/cva.md` §6.6, its Bermudan cases
run again): against its challenger, which shares no code with the library, the gap goes
from 0.05 % to 0.04 % on the CVA of the Bermudan and from 0.10 % to 0.04 % on the
cancellable swap's, and from 0.43 % to 0.39 % and 0.70 % to 0.12 % on their DVA. Without a CSA.

**The sensitivities keep the regression** (§14.26): they differentiate its
coefficients through the least squares, and the nodes have no such derivative yet.
The binding of the sensitivities adds a Bermudan as
`make_future_value(bermudan, model, AmcSettings{})`; `xva_risks` refuses one on its
nodes, by the trade's number. The CVA that run reports next to its derivatives is
therefore the regression's, a little off the one of the valuation.

**Not covered.** The two-currency engine refuses a Bermudan as
before, for want of a formula to differentiate and no longer for a pilot. So did the SIMM per path
until § #154 S1.

### 14.32 The bias of a regression on the CVA: a certificate (#947, 2026-12-28)

A regression serves every path with the same error, so the simulation's error bar
does not show it. The study of #374 (WP 41 §3, PR 951) measured it on trades of its
own; here it is measured on the engine's scripts.

**The certificate.** `HullWhiteExposureEngine::certify_regression()`
(`engines/xva/regression_certificate.hpp`), on demand, never run by a request. From
the state of an outer path at an exposure date it averages again, over $2^l$ inner
paths, the flows still to come, and returns the bias of
$\sum_i a_i E[D(t_i) V(t_i)^+]$ with its half-width at 95 %. Levels are coupled by
the antithetic halves of the inner paths, and the first is read on the same outer
path as the fitted value; a planning run picks the levels and the samples. It takes
a netting set without a CSA: closed forms and nodes count as exact. It certifies the
value under the exercise rule the trade holds, not the rule (§14.24's dual bound
does that).

**Checks.**
- A swap written as a script, next to a native swap the other way: the certificate
  gives the gap to the closed form, path by path the same scenarios
  (`RegressionCertificate.OnASwapItIsTheGapToTheClosedForm`).
- A ratchet cap, whose strike remembers the past fixings, has no closed form. A plain
  nested simulation writes it again (its own payoff in C++, its own paths, under the
  risk-neutral measure; it takes the date grid from the engine:
  `qm_script_regression_bias check`). The two regressions, 5 % apart, lead to it (one
  standard error, `benchmarks/results/2026-12-28-947-script-regression-bias.txt`):

| CVA | 4 buckets of degree 2 (default) | One straight line, wrong on purpose |
|---|---|---|
| Engine, by regression, 10⁶ paths | −0.04608 ± 0.00006 | −0.04834 ± 0.00005 |
| Bias found | +0.00030 ± 0.00004 | −0.00188 ± 0.00011 |
| Corrected | −0.04638 ± 0.00008 | −0.04646 ± 0.00012 |
| Paths, CPU | 1.5e7, 19 s | 4.9e6, 8 s |
| Brute force, K = 64, 256 inner paths | −0.04633 ± 0.00004, −0.04632 ± 0.00008 | |

**Where it says nothing.** A netting set hardly ever worth something (a payer swap at
10 % or more on a 4 % curve) shows its few positive scenarios to too few samples: the
half-width is then infinite, not zero, and `bias` means nothing.

*A little less out of the money, at 8 or 9 %,* the first version could state a bias of half
the CVA within 1 % when there was none: 17 runs of 40 at 9 %. The planning run took rounding for
sign changes, then extrapolated the deep levels from the handful of true ones. A review found it.
A change is now exactly zero when the two halves have the same sign, and a constant resting on
fewer than 30 sign changes is replaced by a bound on what was not seen. The truth is then inside the interval
in 186 runs of 186 (rates of 0 to 10 % on the 4 % curve, 19 of them with an infinite half-width);
`RegressionCertificate.AnExposureSeldomPositiveIsNotGivenABiasItDoesNotHave`.
The figures of this section, computed again with the corrected version, are the same to every digit shown.

**The engine's scripts** (`qm_script_regression_bias bias`, 40 000 pilot paths, what
the site draws for 10 000; six pilots; bias in % of the CVA's size, > 0 when the CVA
is too small; ± is the half-width at 95 %; in brackets the standard deviation from
one pilot to the next, the certificate's own noise removed, which ± leaves out: over
six pilots it adds 0.1 to 0.4 %):

| Regression | Swap | Ratchet | Target redemption | Average call | Bermudan |
|---|---|---|---|---|---|
| 4 buckets (default) | +0.20 ± 0.22 (0.31) | +1.21 ± 0.22 (0.54) | +0.28 ± 0.38 (0.31) | −0.43 ± 0.21 (0.17) | −0.40 ± 0.36 (0.89) |
| 16 buckets | +0.13 ± 0.22 (0.27) | +0.93 ± 0.22 (0.61) | +0.20 ± 0.38 (0.18) | −0.37 ± 0.21 (0.00) | −0.58 ± 0.38 (0.82) |
| 4 buckets on the variable | +0.21 ± 0.22 (0.30) | +1.16 ± 0.24 (0.74) | +2.63 ± 0.44 (0.34) | +0.41 ± 0.22 (0.26) | −0.46 ± 0.37 (0.65) |
| 4 buckets, pilot x 4 | +0.22 ± 0.22 (0.21) | +1.33 ± 0.22 (0.26) | +0.31 ± 0.38 (0.40) | −0.39 ± 0.22 (0.20) | −0.08 ± 0.36 (0.10) |
| 16 buckets, pilot x 4 | +0.19 ± 0.22 (0.25) | +1.18 ± 0.21 (0.31) | +0.36 ± 0.37 (0.15) | −0.38 ± 0.22 (0.17) | −0.17 ± 0.36 (0.16) |

**The defaults stay, and no figure of the site moves.**
- *16 buckets instead of 4* takes at most 0.3 % off, on the ratchet, where 0.9 % is
  left, within the error of the comparison. The study's basis bias of 0.37 % does not
  show on these scripts.
- *A pilot four times larger* leaves the bias where it is, for four to five times the
  fitting time. It narrows the spread from pilot to pilot on the ratchet and the
  Bermudan.
- *The script's variable ahead of the state* is no rule: it makes the target
  redemption swap 2.6 % wrong. It stays behind `bucket_on_variable`, off.

The largest bias, 1.2 %, is of the size of the Monte-Carlo error of a CVA on 10 000
paths. The certificate is there for the next product or basis; the multi-asset
scripts, where the study found 21 %, are not in this engine.

### 14.33 A script's regression under a CSA: bonds as control variates (#956, 2026-12-28)

**The defect.** Under a CSA the exposure is the difference of two values ten days
apart, and a regression date by date puts its noise in both. A script's was large at
the first dates of the historical measure, where the pilot is dispersed; the EEPE,
a running maximum, keeps the worst date and averages it over the year. The CVA,
which weighs every date, hardly saw it.

**The correction** (`ScriptExposureSettings::bond_controls`, on;
`engines/xva/script_future_value.cpp`). The noise of the target is mostly that of the
discount factors between $t$ and each flow. For an event date $T$ still to come,

$$
C = \frac{D(T)}{D(t)} - P(t, T; x(t)), \qquad E[C \mid x(t)] = 0,
$$

and the same holds of $C^2 - P^2 (e^v - 1)$, with $v$ the variance of the log of the
discount factor given $x(t)$, and of $C$ times the state or a variable of the script. A least-squares
combination of them, fitted per regime on the whole sample, is taken off the target,
and the bucketed regression runs on what is left (control variates: Glasserman 2003,
§4.1). At most 48 columns: a script with more events keeps bonds spread over them, a
small regime fewer, at fifty paths a coefficient.

*A bond to the last date of the grid is left out.* The engine works under that date's
forward measure, where its discount factor is known: $C$ is then zero, and what is
computed of it is rounding, whose mean is not zero once scaled. A review found it;
`ExposureScript.TheBondControlsLeaveWhatIsEstimated` holds it.

So a script that pays only on that last date got no control and kept the defect, until §14.35 (#978).

**What it gives** (`qm_script_regression_bias margined`, 10 000 paths, 40 000 pilot
paths, historical measure, cash flows withheld; range of the gap to the reference
over six seeds; `benchmarks/results/2026-12-28-956-script-bond-controls.txt`):

| Script | EEPE, without | EEPE, with | Peak PFE, without | Peak PFE, with | CPU s |
|---|---|---|---|---|---|
| Swap (reference: closed form) | +0.9 to +33.0 % | ±0.02 % | +0.6 to +4.4 % | ±0.1 % | 2.2 → 4.0 |
| Ratchet | +1.4 to +40.0 % | −2.9 to +1.4 % | −0.7 to +6.8 % | +0.2 to +4.0 % | 1.7 → 2.6 |
| Target redemption | +2.0 to +18.9 % | −0.1 to +2.2 % | −0.6 to +5.0 % | −0.6 to +0.3 % | 2.7 → 4.7 |
| Average call | −0.5 to +36.9 % | −0.1 to +2.3 % | −3.1 to +2.0 % | −3.1 to +2.0 % | 2.6 → 4.6 |
| Bermudan | +2.6 to +28.9 % | +0.1 to +6.3 % | +1.5 to +9.0 % | −3.0 to +6.3 % | 2.6 → 4.3 |

For the scripts other than the swap the reference is the same regression with the
controls on ten times the pilot: it has a noise of its own and would not show a bias
common to both. An option's flow is no combination of bonds, so part of its noise
stays; on the Bermudan the exercise rule differs too, and up to 6 % is left. The
simulation takes up to twice the CPU time.

**The site** (`benchmarks/xva_bermudan_figures.py`, synthetic market, seeds 42, 7 and
2026). Only netting sets with a script move; the "swap written as a script" demo:

| | Without a CSA, change | With a CSA, change |
|---|---|---|
| Value today | none | none |
| CVA | −1.1 to +0.3 % | −1.4 to −0.8 % |
| DVA | −0.7 to +0.5 % | −1.6 to −0.6 % |
| KVA | −0.7 to +0.1 % | −1.1 to −0.3 % |
| EPE | −10.8 to −1.2 % | −8.5 to −4.4 % |
| EEPE | **−19.7 to −14.9 %** | **−32.3 to −20.7 %** |
| Peak PFE | −10.4 to −7.9 % | −44.0 to −15.9 % |

The new figures are those of the native swap of the "One 10-year payer swap" demo, seed by
seed: CVA, DVA, EPE, EEPE and peak PFE within 0.2 %. The old ones were the wrong
ones. The KVA of the two differ by their method (internal models for a script,
standardised for a swap), as before.

**The certificate** (§14.32) measures any of these regressions; its table was made
without the controls.

### 14.34 The capital of the CVA hedges, and the leverage ratio (#154 B6, 2026-12-28)

The KVA covered default risk and the CVA charge of an unhedged netting set under the
reduced BA-CVA. Three things are added, in the library, and no existing figure moves.

**The hedges in SA-CVA.** The FX and equity classes took the sensitivities of eligible
hedges; the interest rates and the counterparty spread now do. They net against the
CVA's (MAR50.52) and leave the disallowance $R\sum_k (WS_k^{hdg})^2$, $R = 1\,\%$
(MAR50.53): a perfect hedge keeps a tenth of the charge of a single factor, and more than
a tenth of a net charge where the factors of a bucket have opposite signs (deltas of 1 M at
ten years and −0.9 M at thirty: 24 %).
A credit hedge on another name brings that name's own factors: the correlation of the
names is 90 % when they are legally related and 50 % otherwise, another sector is another
bucket, a qualified index is bucket 8 (MAR50.63 to 50.65). At 50 %, protection of the same
size on another bank gains nothing: $\sqrt{1 + 1 - 2 \times 0.5} = 1$.

**One hedge, two places** (`risk/cva_hedges.hpp`, MAR50.11). An eligible external hedge is
in the CVA capital and out of the market-risk one; an ineligible one is a trading-book
instrument, capitalised by the FRTB standardised approach (WP 37), and the CVA capital does
not see it. SA-CVA accepts what hedges the exposure (MAR50.38), BA-CVA credit default swaps
alone (MAR50.18). So **hedging the rates of a CVA raises the capital under BA-CVA**.

**The leverage ratio** (`risk/leverage.hpp`, LEV30.14 to 30.25). Tier 1 of at least 3 % of

$$
1.4\,\big(\max(V - C, 0) + \text{AddOn}\big),
$$

path by path, $C$ the **cash** variation margin of the day: no margin period (it is a
balance-sheet measure), no initial margin, no independent amount, and a multiplier of one,
so a netting set deep out of the money keeps its whole add-on. The margined maturity factor
is used where it lowers the add-on: LEV30.16 says it "may be used". `XvaInputs::leverage`
fills `XvaReport::leverage` with the profile and its cost at the cost of capital. It is **not
added to the KVA**: the bank holds the larger of the two requirements, for the whole bank,
so a netting set has two costs, one for a bank bound by its leverage and one for a bank
bound by its risk-weighted assets. The second is set at 6/8 of the KVA, the Tier 1 part of
the 8 % (RBC20.1). No buffer on either side.

**Measured** (`qm_xva_capital_figures`,
`benchmarks/results/2026-12-28-154-b6-capital-figures.txt`): an invented market, a 10-year
payer swap of 10 million at par, a financial of investment grade, PD 0.5 %, LGD 45 %;
20 000 paths, 16 384 for the adjoint. Capital of the CVA today, market risk included:

| Hedges | BA-CVA, no CSA | SA-CVA, no CSA | BA-CVA, daily margin | SA-CVA, daily margin |
|---|---|---|---|---|
| none | 100 632 | 167 230 | 30 190 | 16 522 |
| the rate deltas | **118 407** | 152 707 | 30 570 | 16 193 |
| the counterparty's spread | 25 158 | 61 399 | 7 547 | 4 685 |
| both | 42 933 | 46 877 | 7 928 | 4 356 |

The credit hedge is a CDS on the counterparty itself, sized to cancel the stand-alone
charge in BA-CVA (what is left is the floor $\beta = 25\,\%$, MAR50.20) and every tenor in
SA-CVA; its own sensitivity to the rates, which MAR50.37 brings in with the whole
transaction, is left out. The rate vega (32 429 without a CSA) is not hedged. The hedge is capitalised alone:
in a real trading book it nets with the rest.

**SA-CVA over the life of the trade.** SA-CVA's sensitivities exist today; at a future date
they would take an adjoint run inside each scenario. `kva_with_cva_capital()` scales the
projected BA-CVA by the ratio of the two charges, read at a few dates on the netting set
aged along the forward curve, an adjoint run each:

| Years | 0 | 1 | 2 | 3 | 5 | 7 | 9 |
|---|---|---|---|---|---|---|---|
| SA-CVA / BA-CVA, no CSA | 1.66 | 1.48 | 1.44 | 1.38 | 1.18 | 0.99 | 0.82 |
| daily margin | 0.55 | 0.54 | 0.53 | 0.52 | 0.49 | 0.41 | 0.01 |

The ratio falls: today's, held for the whole life, overstates the KVA by 15 % without a CSA
(−144 879 against −125 434) and by 3 % with one (−14 338 against −13 945).

| KVA | BA-CVA | BA-CVA, both hedges | SA-CVA | SA-CVA, both hedges |
|---|---|---|---|---|
| no CSA | −102 628 ± 633 | −66 024 | −125 434 | −60 698 |
| daily margin | −20 158 ± 15 | −10 679 | −13 945 | −8 974 |

Default risk alone is −38 787 and −7 303 of these. The second column holds today's ratio.

**Leverage against risk-based**, Tier 1:

| | leverage, today | risk-based, today | default risk alone | leverage, cost | risk-based, cost |
|---|---|---|---|---|---|
| no CSA | 16 526 | 108 092 | 32 618 | −17 633 ± 95 | −76 971 |
| daily margin | 4 958 | 32 428 | 9 785 | −2 111 ± 1 | −15 118 |

It does not bind here, with or without collateral. At the same exposure it binds when the
risk weight is under 3 %/6 % = 50 %; here the default risk alone weighs 99 %. The netting
sets that make a bank leverage-bound are those with low weights: cleared trades, very good
names, or a counterparty exempt from the CVA charge.

**Checked.** `testCvaHedges.cpp`: the credit class against a second writing of the text,
factor by factor with its own copy of the tables, on 60 random sets of names, related or
not, and indices; a perfect hedge leaves exactly the disallowance; the best ratio is
$1/(1+R)$; the market-risk capital of one factor by hand. `testLeverageProjection.cpp`:
without margin it is $1.4\,(EE + \text{AddOn})$ from the exposure profile; under a perfect
CSA the add-on alone; without margin the EAD is below it at every date (under a CSA it is
above: SA-CCR counts the threshold and the lag of the margin, this measure neither);
initial margin and independent amount change nothing; the error against 40 seeds; an option at each path's moneyness.
The existing tests of SA-CVA and of the projected capital pass unchanged.

**API and page.** Both are off by default and move no other figure (tested).
`capital.leverage_ratio` of a netting-set request adds `capital.leverage`: the exposure, the
Tier 1 capital and its cost next to the Tier 1 part, 6/8, of the risk-based figures; it is
refused without SA-CCR, so for a netting set that holds a script, and above 20,000 paths,
since it keeps one more number per path and date. `cva_hedges` of a sensitivities request
adds `sa_cva.hedged`: the SA-CVA capital by class with a share of each sensitivity offset,
and the market-risk capital the exposure hedges would add under BA-CVA. The page has a
switch for the first, in « Margin and capital », and shows the second fully hedged.

**Left out**: curvature of a hedge by options (SA-CVA sensitivities
do not give it); the counterparty risk of the hedge; internal hedges; the spread of the
ratio between the scenarios of a date; the initial margin posted, an asset of the bank in
the leverage measure; the conditions on the variation margin (LEV30.24: cash, exchanged
daily, not segregated, in a currency of the agreement), which a CSA here does not record and
which are assumed met; written credit derivatives (LEV30.30). The figures are the Basel
text's: the European and British versions were not read for this section. The reduction on
the card refuses the leverage ratio by name.

### 14.35 A script paid on the last date of the grid: controls on the state (#978, 2026-12-28)

**The defect.** §14.33 left the last date of the grid without a control: its discount factor is known
under the engine's measure. A script that pays only then, such as a cash-settled swaption alone in its
netting set, kept the noise of its regression, and under a CSA its EEPE came out up to 59 % too high on
the engine's test market, and up to three times too high on the site's.

**The correction** (`ScriptFutureValue::Control`, `engines/xva/script_future_value.cpp`). Under that
measure $x(T)$ given $x(t)$ is Gaussian, of known mean $m$ and variance $v$. The controls for the last
date are $x(T) - m$, its square less $v$, and eight calls $\max(x(T) - k, 0)$ less their expectation (Bachelier's
formula), with strikes $k$ at eight quantiles of $x(T)$ over the paths of the regime that is fitted. A payoff read off $x(T)$ alone is close
to a fixed combination of calls (static replication, Carr & Madan 1998): almost no noise is left. The
calls enter only at the dates from which nothing is paid before the last one: next to earlier flows they took
off nothing that was measured, for half as much CPU time again. A script with seven variables, the
most allowed, has no column left for them: it keeps the state and its square.

The peak PFE of the 5-year out-of-the-money call is the one figure that moved away from its closed form, from
within 1 % to +0.9 to +2.3 %: a tail of the state that few pilot paths reach.

*The strikes follow the regime.* A first version spread them over the whole pilot. A flag set from the level
of rates (a barrier) makes regimes that hold one side of the states; a call struck on the other side is then
never paid there, only its expectation is left, a function of $x(t)$, and it was taken off the value: up to 12 %
of the mean value at the flag's date. An independent review of the pull request found it;
`ExposureScript.ARegimeOnOneSideOfTheStatesKeepsItsValue` holds it. The same review found that a dozen events
that pay nothing left no column for the calls: the last date's controls now have their place first. With both
corrections the mean value of the review's cases (flags, observations) is within 0.004 of the closed form at every date.

*The first two controls alone were not enough.* They brought the 5-year options within −1 to +8 % on the
engine's test market but left the site's swaption +6 to +19 % above the native one.

**What it gives** (`qm_script_regression_bias terminal`, options on the 10-year zero-coupon bond against
their closed form; 10 000 paths, 40 000 pilot paths, historical measure, cash flows withheld; range over
four seeds; `benchmarks/results/2026-12-28-978-script-last-date.txt`):

| Option | EEPE, before | EEPE, now | Peak PFE, before | Peak PFE, now |
|---|---|---|---|---|
| Put, 5 years, at the money | +10.8 to +41.0 % | −0.06 to +0.20 % | +12.1 to +19.7 % | −0.30 to +0.12 % |
| Put, 5 years, out of the money | +10.6 to +59.5 % | −0.04 to +0.14 % | +11.8 to +30.4 % | −0.02 to +0.04 % |
| Call, 5 years, at the money | +7.3 to +28.8 % | −0.04 to −0.01 % | −0.8 to +0.3 % | −0.29 to +0.90 % |
| Call, 5 years, out of the money | +8.3 to +45.6 % | −0.07 to +0.07 % | −0.5 to +0.9 % | +0.93 to +2.27 % |
| Put, 1 year, at the money | +3.2 to +12.5 % | −0.24 to +0.08 % | −1.5 to +2.2 % | −0.69 to +1.23 % |
| Put, 1 year, out of the money | +3.5 to +14.1 % | −0.36 to +0.24 % | +7.5 to +12.0 % | −0.56 to +0.09 % |
| Call, 1 year, at the money | −0.4 to +5.2 % | +0.08 to +0.13 % | −0.8 to +0.5 % | −0.42 to +0.28 % |
| Call, 1 year, out of the money | −0.2 to +4.4 % | +0.30 to +0.42 % | −1.1 to +1.0 % | −0.39 to −0.06 % |

A payment of zero at year 10 puts the option's date before the last one: it then has the bond controls
only, and −1.4 to +5.8 % remains on the same options. Calls on the state at each date would take that off
too; not done.

**The other scripts** of §14.33 hardly move: at most 0.25 points on the EEPE and 0.25 on the peak PFE
of any of the six seeds.

**The site** (`benchmarks/xva_bermudan_figures.py`, synthetic market, seeds 42, 7 and 2026), a cash-settled
payer swaption, 5 years into 5, written as a script; the bond put of the same file moves alike:

| | Without a CSA, change | With a CSA, change |
|---|---|---|
| Value today | none | none |
| CVA | −0.7 to +0.1 % | −1.7 to −0.1 % |
| KVA | −0.6 to +0.1 % | −0.9 to −0.4 % |
| EPE | 0.0 to +0.5 % | −21.8 to −12.0 % |
| EEPE | −1.5 to −0.3 % | **−68.5 to −40.0 %** |
| Peak PFE | −4.1 to −1.6 % | −45.3 to −27.8 % |

Under the CSA the native swaption with the same terms, whose value until the expiry is the same, has an
EEPE of 3 358, 3 404 and 3 364 for 10 M; the script had 5 622, 10 801 and 7 493 and now has 3 374, 3 404 and
3 375. The swap written as a script moves by 0.01 % at most, and trades that are not scripts not at all.

### 14.36 The historical measure of two currencies, and its fan (#154 M2 and P2, 2026-12-29)

**Status: done.** Before, a netting set in two currencies had the profiles of the pricing measure alone, and
the fan and the surface of the page existed under that measure only.

**The dynamics** (`HistoricalCurrencyDynamics`, `market/historical_rate_dynamics.hpp`):

$$dr_i = a_i(\theta_i - r_i)\,dt + \sigma_i\,dW_i \quad (i = d, f), \qquad dS/S = \mu\,dt + \sigma_S\,dW_S,$$

the three Brownian motions correlated. The exchange rate does not follow $r_d - r_f$: parity prices a forward, it
does not forecast. Each trade is still priced on each path by the risk-neutral model, as in §14.4.

**The estimate** (`estimate_historical_currency_dynamics`). Sampled at a fixed step the process is exactly three
linear regressions whose regressors differ and whose residuals are correlated: the maximum likelihood is Zellner's
iterated generalised least squares (1962), not least squares equation by equation. The covariance of the residuals
is mapped back to $\sigma$ and $\rho$ without a discretisation error. On two rates correlated at 0.95 the standard
error of a mean reversion is under 0.8 times the one estimated alone (test). The observations are weekly: the three
series are fixed at different hours, which biases a correlation of daily moves towards zero.

- **A mean reversion the sample does not measure** ($b \ge 1$, or $a$ below its own standard error) makes the rate
  a random walk from today's level, and the rest is estimated again under it. Otherwise $\theta$ means nothing: on
  the ECB deposit rate since 2004 the estimate is $a = 0.004 \pm 0.08$ with $\theta = 23$ %. This is a guard, not
  a unit-root test, which would ask for close to three standard errors.
- **The drift of the exchange rate is estimated and shown, not used**: $\mu = 0$ unless the request sets it. Meese
  and Rogoff (1983) found no model that beat "no change", and the table shows how little a sample says.

What the public series of the site give (weekly, to 2026-12-25; EFFR and the ECB deposit rate stand here for the
three-month rates the API reads, which the site's routes do not serve; computed once with the binding, by hand):

| Since | $a_d$ | $\theta_d$ | $\sigma_d$ | $a_f$ | $\theta_f$ | $\sigma_f$ | $\mu$, a year | $\sigma_S$ | $\rho_{df}$ |
|---|---|---|---|---|---|---|---|---|---|
| July 2000 | 0.19 ± 0.08 | 1.6 % ± 0.8 | 80 bp | none seen | | 53 bp | 0.8 % ± 1.7 | 8.9 % | 0.14 |
| Sept. 2004 | 0.08 ± 0.08 | 3.1 % ± 2.3 | 74 bp | none seen | | 52 bp | −0.2 % ± 1.8 | 8.5 % | 0.16 |
| Oct. 2016 | 0.13 ± 0.12 | 4.3 % ± 2.4 | 75 bp | none seen | | 55 bp | 0.1 % ± 2.2 | 7.1 % | 0.32 |
| Oct. 2021 | 0.71 ± 0.23 | 4.9 % ± 0.6 | 84 bp | 0.40 ± 0.23 | 3.7 % ± 1.2 | 76 bp | −1.3 % ± 3.2 | 7.4 % | 0.38 |

As in §14.4: the volatilities are known, the long-run levels are not, and they drive the result.

**The dollar rate can revert alone and not here** (checked 2026-12-29, after the first run on the store: 0.11 ± 0.05
for a netting set in dollars, none seen for two currencies). The first reads `DGS3MO` since 1990, the second its weeks
common with the euro rate, since September 2004. It is mostly the window. On the investment rate of the 13-week bill
auctions (TreasuryDirect, weekly), which stands for `DGS3MO` here, the one-currency estimator gives 0.122 ± 0.057 since
1990 and 0.047 ± 0.088 since September 2004; the joint one gives 0.058 ± 0.088 on the shorter window (ECB deposit rate
for the euro one; computed once, by hand). The two samples do not contradict each other: the longer one measures the
reversion better. The guard does the rest: an estimate below its error is dropped for two currencies, where the
one-currency view would still show 0.047. The threshold is close: with EFFR in place of the bill the joint estimate is
0.081 ± 0.079, and is kept. The
page says what "none seen" means.

**Two correlations of the USD and EUR rates are on the page** (2026-12-29: +0.67 with the second currency, +0.11 with
the real-world measure). The first is that of the pricing model, on 5-year rates over three years, the second that of
the 3-month rates since September 2004: other rates and another window. The page says so under the table.

**The simulation** (`ExposureSimulationSettings::historical_currencies`, `CrossCurrencyExposureEngine`). Exact joint
Gaussian steps of $(r_d, r_f, \ln S)$ from today's, on the draws of the pricing run; the cube is undiscounted and
the xVA integrals refuse it. A dollar trade has the cube of the one-currency engine under the same dynamics, bit
for bit. The tests are `tests/testHistoricalCurrencies.cpp`.

**In the API** the dollar rate is the 3-month Treasury yield and the euro rate the ECB's 3-month AAA zero rate
(`EUR.AAA_SPOT_3M`), on their common complete weeks up to the date of the curve, without a gap (the weeks before the last gap are left out), 260 at least. `risk` is then given
for two currencies, `market.historical_currencies` holds the estimate, and `historical` takes `foreign_*`,
`fx_drift` and `fx_volatility`. Without a usable history, or when the second simulation fails, the prices are given as before and
`risk_unavailable` says why. **P2**: `risk` carries the fifteen quantiles of the value, for one currency too; they came out of the same
sort. The page draws the fan and the surface of the measure chosen, and a table of what the scenarios are drawn from.

**No figure shown before moves**: prices, adjustments, capital and the pricing profiles are the same numbers. New are
the real-world view of two currencies, the fan and the surface under that measure, and the table. The time of
`two_currencies` with 20 000 paths goes from 0.85 to 1.17 s, and from 4.5 to 5.3 s with initial margin (four cores,
smallest of three runs). The second cube is drawn once the first is freed. With initial margin both are needed: above
1 GiB together the risk measures are left out with the reason, for the production container has 2 GB.

**Limits**:

- a netting set with a share keeps the pricing measure alone: its expected return is not estimable;
- trades valued by regression (American options and scripts on the exchange rate, which the site does not offer)
  are refused: the pilot would have to cover three factors, as §14.24 does for one;
- the dollar parameters are those of the common sample since 2004, not those of §14.4 since 1990: the same dollar
  swap has not the same real-world profile alone and next to a euro trade;
- the short rates start from the swap curves (SOFR, Euribor or €STR) while the levels are those of government
  rates, some tens of basis points lower. §14.4 has the same gap.

## 15. Tests de propriété

La règle du dépôt (tester des propriétés plutôt que des égalités) s'applique
particulièrement bien ici :

| Propriété | Pourquoi elle est vraie |
|---|---|
| $EE(t) + ENE(t) = EFV(t)$ | identité chemin par chemin |
| $EFV^*(t) = V_0 - $ flux actualisés payés avant $t$ | la valeur actualisée d'un portefeuille est une martingale |
| $EE_{\text{netté}} \le \sum EE_k$ | sous-additivité de $x^+$ |
| $\sum_k$ contributions d'Euler $= EE_{NS}$ | homogénéité de degré 1 |
| option achetée : $CVA = -LGD\,V_0\,PD(0,T)$ | $EE^*$ constante |
| option vendue (prime payée) : $CVA = 0$ | exposition toujours négative |
| hazard nul → CVA nul ; CVA linéaire en $LGD$ à hazard fixé | définition |
| à spread fixé, CVA quasi insensible à $R$ | le hazard compense (triangle du crédit) |
| $CVA_I = DVA_C$ (mêmes données vues des deux côtés) | symétrie du premier défaut |
| EE collatéralisée $\le$ EE non collatéralisée ; croissante en seuil, en MTA, en MPoR | chaque mitigant retire de l'exposition |
| seuil infini = pas de CSA | cas limite |
| $EE_{\text{collat}} \approx 0{,}4\,\sigma\sqrt{MPoR}$ (produit gaussien, seuil nul) | §4.4 |
| IM à 99 % sur la MPoR → $\mathbb{P}(E>0) \le 1\%$ | construction de l'IM |
| exposition par régression = forme fermée (swaps) | ADR-X1 : l'oracle de l'AMC |
| $b = 0$ (WWR) → CVA indépendant au bit près | cas particulier |
| mêmes bits sur 1 / 56 threads, CPU / 1 / 2 GPU | ordre fixe des réductions |
| AAD = différences finies sur nombres aléatoires communs | WP 17 |
| SA-CCR : exemples du BCBS 279 reproduits | texte officiel |
| convergence : erreur MC du CVA en $1/\sqrt N$, pente mesurée en log-log | règle du dépôt |

---

## 16. Données et limites assumées

| Besoin | Ce qu'on a | Limite, à dire dans la doc et l'interface |
|---|---|---|
| Courbes de taux | FRED (Treasury, SOFR) dans la base `data-ingest` ; multi-courbe (WP 21) | pas de cotations OIS / swaps réelles gratuites |
| Vols de swaptions (calibration HW) | transactions de swaptions SOFR publiées par la DTCC, en base depuis le 2026-10-01 (§13.7) | médianes de transactions, échéances ≤ 2 ans, USD seulement ; pas une surface de dealer |
| Crédit des contreparties | OAS ICE BofA par notation et maturité (WP 20) | courbes proxy ; base CDS-obligation et prime de liquidité non corrigées ; pas de CDS single-name |
| Notre propre spread (DVA, FVA) | idem, par la notation qu'on se donne | hypothèse utilisateur |
| Portefeuilles, CSA, contreparties | le portefeuille de l'utilisateur (`portfolio_ledger`) | CSA et contreparties saisis par l'utilisateur ; démonstration sur portefeuilles synthétiques |
| Paramètres SIMM | méthodologie ISDA publique | licence pour tout usage commercial ; pas de tests officiels |
| Paramètres réglementaires | textes BCBS | à revérifier contre le texte primaire à l'implémentation (§ début) |

Règle des données du dépôt : tout passe par la base Postgres de
`data-ingest`, **aucun repli Yahoo Finance** ; une courbe absente est une
erreur explicite.

---

## 17. Aide-mémoire : les chiffres et ratios à connaître

**Formules d'ordre de grandeur (Gregory).**

| Quantité | Valeur |
|---|---|
| EE d'une exposition normale centrée | $\varphi(0)\,\sigma \approx 0{,}40\,\sigma$ |
| PFE 95 % / 99 % normale centrée | $1{,}645\,\sigma$ / $2{,}33\,\sigma$ |
| EE d'un forward | $\approx 0{,}4\,\sigma\sqrt t$ |
| EPE d'un forward | $\approx 0{,}27\,\sigma\sqrt T$ |
| Pic de l'EE d'un swap | vers $T/3$ |
| Facteur de netting | $\sqrt{n + n(n-1)\bar\rho}\,/\,n$ ; $1/\sqrt n$ si indépendance |
| Exposition résiduelle collatéralisée | $\approx 0{,}4\,\sigma_V\sqrt{MPoR}$ ; 10 j → $\approx 8\%$ de $\sigma_V$ |
| Triangle du crédit | $\lambda \approx s / (1 - R)$ |
| CVA en spread | $\approx EPE \times s$ |
| CVA d'une option achetée | $-LGD \times V_0 \times PD(0, T)$ |

**Chiffres réglementaires.**

| Paramètre | Valeur |
|---|---|
| Capital minimal | 8 % des RWA ; CET1 4,5 % ; coussin de conservation 2,5 % |
| $RWA$ | $12{,}5 \times K$ |
| α (IMM et SA-CCR) | 1,4 (IMM : plancher 1,2 si estimé) |
| Horizon de l'EEPE | 1 an |
| Quantile IRB | 99,9 % |
| Corrélation d'actifs IRB | 12 % à 24 %, × 1,25 pour les grandes financières |
| MPoR | 10 j (bilatéral), 5 j (client compensé), 20 j (> 5 000 transactions, collatéral illiquide), doublée après litiges |
| SA-CCR plancher du multiplicateur | 5 % |
| SA-CCR $MF_{\text{margé}}$ | $1{,}5\sqrt{MPoR / 1\text{ an}}$ |
| SA-CCR corrélations des buckets de taux | 1,4 (adjacents), 0,6 (1 et 3) |
| SA-CCR taux d'actualisation de la durée | 5 % |
| BA-CVA | $\rho = 50\%$, $DS = 0{,}65$, $\beta = 0{,}25$ |
| SA-CVA | $m_{CVA} = 1$, $R = 0{,}01$ |
| Raccourci capital CVA | notionnel non compensé ≤ 100 Md€ |
| CCP qualifiée | poids de risque 2 % sur les expositions de transaction |
| IM des dérivés non compensés | 99 %, 10 jours, période de stress incluse |
| Seuil d'IM / MTA | 50 M€ / 500 k€ |
| Dernière phase UMR | AANA > 8 Md€ (septembre 2022) |
| Grille d'IM | taux 1 / 2 / 4 %, crédit 2 / 5 / 10 %, change 6 %, actions et matières premières 15 % |
| Netting de la grille | $0{,}4 + 0{,}6 \times NGR$ |
| IM de CCP | VaR / ES 99 % à 99,7 %, 5 jours |
| Default fund des CCP | Cover 2 |
| Ratio de levier | 3 % |
| Recouvrement CDS standard | 40 % senior, 25 % subordonné |
| Coût du capital (KVA) | 10 à 15 % |
| Pertes CCR 2007-2009 | ~ 2/3 par variation du CVA, ~ 1/3 par défauts |

---

## 18. Bibliographie

**Ouvrages.**

| Référence | Pour quoi |
|---|---|
| ★ Gregory, *The xVA Challenge*, 4ᵉ éd., Wiley 2020 | tout ce document |
| ★ Savine & Andreasen, *Modern Computational Finance: Scripting for Derivatives and xVA*, Wiley 2021 | l'architecture (§13) |
| Savine, *Modern Computational Finance: AAD and Parallel Simulations*, Wiley 2018 | lot X8 |
| Green, *XVA: Credit, Funding and Capital Valuation Adjustments*, Wiley 2015 | FVA, KVA, EDP |
| Brigo, Morini & Pallavicini, *Counterparty Credit Risk, Collateral and Funding*, Wiley 2013 | cadre théorique, WWR |
| Andersen & Piterbarg, *Interest Rate Modeling*, 2010 | Hull-White, AMC |
| Glasserman, *Monte Carlo Methods in Financial Engineering*, 2003 | simulation, régression |

**Articles.**

| Référence | Lot |
|---|---|
| Pykhtin & Zhu, « A guide to modelling counterparty credit risk », *GARP Risk Review*, 2007 | X1 |
| Canabarro & Duffie, « Measuring and marking counterparty risk », 2003 | X1, α |
| Longstaff & Schwartz, « Valuing American options by simulation », *RFS*, 2001 | X4 |
| Andersen, Pykhtin & Sokol, « Rethinking the margin period of risk », *Journal of Credit Risk*, 2017 | X2 |
| Hull & White, « CVA and wrong-way risk », *Financial Analysts Journal*, 2012 | X6 |
| Zellner, "An efficient method of estimating seemingly unrelated regressions and tests for aggregation bias", *JASA*, 1962 | §14.36 |
| Meese & Rogoff, "Empirical exchange rate models of the seventies: do they fit out of sample?", *Journal of International Economics*, 1983 | §14.36 |
| Brigo & Pallavicini, « Counterparty risk under correlation between default and interest rates », 2007 | X6 |
| Fujii & Takahashi, "Derivative pricing under asymmetric and imperfect collateralization and CVA", arXiv:1101.5849, 2011 | cheapest-to-deliver collateral |
| Wolf, Grzelak & Deelstra, "Cheapest-to-deliver collateral: a common factor approach", arXiv:2103.06107, 2021 | cheapest-to-deliver collateral |
| Brigo, Pede & Petrelli, "Multi currency credit default swaps", arXiv:1512.07256, 2015 | jump at default: compensated drift, hazard under the foreign measure |
| Piterbarg, « Funding beyond discounting », *Risk*, 2010 | X5 |
| Burgard & Kjaer, « Partial differential equation representations of derivatives with bilateral counterparty risk and funding costs », *Journal of Credit Risk*, 2011 | X5 |
| Hull & White, « The FVA debate », *Risk*, 2012 | X5 |
| Green & Kenyon, « MVA by replication and regression », *Risk*, 2015 | X5 |
| Anfuso, Aziz, Giltinan & Loukopoulos, « A sound modelling and backtesting framework for forecasting initial margin requirements », *Risk*, 2017 | X5 |
| Green, Kenyon & Dennis, « KVA: capital valuation adjustment by replication », *Risk*, 2014 | X5 |
| Chourdakis, Epperlein, Jeannin & McEwen, « A cross-section across CVA », 2013 | X3 (proxies) |
| Capriotti & Giles, « Fast correlation Greeks by adjoint algorithmic differentiation », *Risk*, 2010 | X8 |

**Textes réglementaires** (à lire dans le cadre consolidé de Bâle,
bis.org/basel_framework) :

| Texte | Contenu |
|---|---|
| CRE52 (BCBS 279, 2014) | SA-CCR, avec exemples chiffrés |
| CRE53 | IMM (EEPE, α, calibration stressée) |
| CRE31 | formule IRB |
| CRE54 | expositions envers les CCP |
| MAR50 (BCBS d507, 2020) | capital CVA : BA-CVA, SA-CVA |
| BCBS-IOSCO, *Margin requirements for non-centrally cleared derivatives* (2015, révisé 2020) | UMR, grille d'IM |
| ISDA SIMM Methodology (version annuelle) et spécification CRIF | §5.3 |
| IFRS 13 | juste valeur, DVA |

---

## 19. Questions d'entretien

> Pourquoi l'EE d'un swap est-elle en cloche et celle d'un cross-currency
> swap croissante ? Pourquoi le netting rapporte-t-il peu sur un portefeuille
> directionnel ? Pourquoi une exposition collatéralisée à seuil nul n'est-elle
> pas nulle, et d'où viennent les pics autour des dates de flux ? Pourquoi
> le DVA est-il retiré du capital ? Comment le FBA recoupe-t-il le DVA ?
> Pourquoi le CVA est-il presque insensible au recouvrement à spread donné ?
> Qu'est-ce qu'α et pourquoi 1,4 ? Comment projeter l'IM future, et comment
> savoir si la projection est bonne ? Comment dériver un $\max(V, 0)$ par
> AAD, et que devient la dérivée à travers une régression ? Pourquoi le
> wrong-way risk casse-t-il la formule $\sum EE \times PD$ ?

---

## 20. Améliorations notées

Ce que les lots X4 à X6 ont laissé de côté ou révélé, pour ne pas le perdre.
Chaque point dit **ce qui manque** et **pourquoi cela compterait**. La même
liste est suivie dans l'issue GitHub #154 ; les lots
sont tous faits (tableau du §14) ; ce qui reste est dans cette liste.

### Décisions du mainteneur

| # | Question | Ce qui en dépend |
|---|---|---|
| D1 | ~~Coder la SIMM taux ou garder la DIM par régression~~ — **tranché par le lot X5b** : la SIMM taux est codée (§14.10) | — |
| D2 | ~~Ingérer des taux de défaut historiques par notation~~ — **tranché** : ingérés depuis l'ESMA, la PD du capital est la fréquence historique (§14.12) | — |
| D3 | ~~Comment présenter $b$~~ — **tranché** : un bouton de scénario, expliqué au survol (§14.12) ; les boutons sont dans la page `/xva` (§14.14) | — |
| D4 | ~~Exposer des transactions en script~~ — **tranché** : exposées, avec un capital par la méthode des modèles internes (§14.12) | — |

### Exposition par régression (X4a, X4b)

| # | Amélioration | Pourquoi |
|---|---|---|
| A1 | Cible de régression moins bruitée : régresser la valeur estimée à la date suivante plutôt que tous les flux futurs, ou une variable de contrôle en forme fermée | c'est le bruit qui limite : 2 % d'écart sur l'EE à 20 000 chemins pilotes, d'où un pilote quatre fois plus gros que la simulation. **Second half done for American options on a share (2026-12-27, §14.21)**: the European closed form is the control, and the standard deviation of the target is divided by 5 to 11. **Options delivered for Bermudans (2026-12-27, §14.24), default unchanged**: `RegressionTarget::ControlVariate` (Bermudans) and `NextDate` (Bermudans and regression twins). Open: the default; scripts keep their realised cash flows |
| A2 | Borne supérieure duale de la règle d'exercice (Andersen-Broadie) | le biais du LSMC n'est borné que par le bas (4,942 pour 4,949 au réseau). **Done (2026-12-27)**: `HullWhiteExposureEngine::exercise_bounds()`; the duality gap is at most 0.09 % of the price on 18 swaptions, the lattice price within two standard errors of the bracket (§14.24). Open: scripts valued in the exposure engine (their price has `lsm_dual_bound`), the API |
| A3 | État d'exercice du bermudan calculé une fois par chemin (`evaluate_path`) au lieu d'être recalculé à chaque date | **Done (2026-11-16)**: `HullWhiteBermudanValue::evaluate_path` finds the exercise date once a path, the same evaluations as `value()`/`cashflow()` (same bits, `ExposureRegression.ABermudansWholePathIsItsDateByDateValues`). A 1Y-into-9Y payer Bermudan, nine dates, 40 000 paths, one thread: 9.0–9.3 s → 3.9 s, of which most is now the pilot's fit (160 000 paths) |
| A4 | Bermudan réglé en espèces ; régresseurs autres que l'état (taux swap résiduel) | couverture des produits ; qualité de la continuation. **First part done (2026-12-21)**: `BermudanSwaption::cash_settled` (key `cash_settled` of a `bermudan` trade in the `xva` binding; the API and the page do not send it yet). Zero-curve, physical-equivalent cash settlement: the codebase has no cash-settled European swaption to follow, so the cash paid on the exercise date is the swap's model value, not the par-yield annuity of the EUR convention; the lattice price is then the physical one. The exercise rule is fitted on the same targets as the physical one; on exercise the path receives that value as one cash flow and the trade is worth nothing afterwards, "identical exposure until the exercise date and then zero exposure thereafter" (Gregory 2020, §11.2.6 note 15). The cash flow's state slope (−G(e, T) per bond) feeds the differential pilot. `ExposureRegression.ACashSettledBermudanHasThePhysicalPriceAndNoExposureAfterExercise`: same paths, same option to the bit before exercise, cash = the physical swap's value at exercise, discounted payoffs equal within 4 standard errors, EE* never above the physical one date by date and zero after the last exercise date; `ACashSettledBermudansWholePathIsItsDateByDateValues` holds `evaluate_path` and the slope (central difference). Open: par-yield cash settlement, regressors other than the state |
| A5 | Scripts : rendre l'état « exercé » de l'évaluateur visible comme régime automatique | aujourd'hui le script doit poser lui-même un drapeau, sinon son exposition après exercice est fausse. **Done (2026-12-21)**: whether the right has been used is read off the evaluator after each event and is a regime of the regression, whatever the script records; `ExposureScript.ExerciseIsARegimeWithoutAFlagInTheScript`: same exposures, to the bit, with and without the flag |
| A6 | Scripts : erreur Monte-Carlo de la valeur d'aujourd'hui ; `forward()` ; scripts actions (le modèle joint existe depuis le lot X14, pour les options européennes) | la valeur d'aujourd'hui d'un script est un prix simulé, sans son erreur. **First part done (2026-12-19)**: `FutureValue::value_today_error()`, `ExposurePaths::trade_values_today_error`, `value_today_error` of `/xva` per trade and for the netting set (the sum of the trades' errors, an upper bound: two scripts share their random numbers), shown as ± on the page. With `exercise()` it is the error of the price under the fitted rule. `ExposureScript.TodaysValueCarriesItsMonteCarloError` holds it to the dispersion over 24 seeds against the swap's closed form. **Equity scripts done (2026-12-28)**: a script on one share in the joint engine, on its own dates (§14.27), `fwd()` on the share included. American options on a share are valued by regression in the joint engine since 2026-12-27, without a script. Open: `forward()` in a SOFR script |
| A7 | Scripts : mémoire de la passe pilote (chemins × événements × variables) hors de la limite du moteur | un script long à sept variables et 200 000 chemins pilotes prend plusieurs centaines de Mo que le moteur ne compte pas. **Done (2026-12-19)**: `FutureValue::fit_memory(paths)` says what a trade's fit works in (a script's flows by date and variables by event, one date's sample and regression; `regression_memory()`), and `HullWhiteExposureEngine::simulate` holds the pilot's two matrices plus the largest fit to `memory_limit_bytes` before it draws the pilot (the trades are fitted one after the other, and the cube is allocated once the pilot is gone). Peak resident memory of five scripts at 20 000 pilot paths, counted / measured: 65 / 64, 67 / 68, 142 / 141, 111 / 116, 147 / 147 MiB; the pilot's matrices alone, the old count, 30 to 79 MiB. `ExposureScript.TheFitsMemoryCountsAgainstTheEnginesLimit` |
| A8 | Pilote sous la mesure historique : la règle de couverture (3 σ du pilote pour 4 σ des scénarios) est une heuristique | à valider sur des dynamiques extrêmes. **Measured (2026-12-27): the rule fails** when the model's mean reversion times the horizon is large (a = 15 %, 20 years), even under ordinary historical dynamics (EE off by 5 % to 13 % of its peak). `PilotCoverage::PerDate` holds 0.8 % on the 72 cases; opt-in, since it moves the PFE and EEPE of the netting sets concerned (§14.24). Open: the default |
| A9 | Courbe de forwards en dents de scie sur les données DTCC (lissage, ou ajustement de la courbe aux transactions) | visible dans Market et dans tout profil d'exposition |
| A10 | The Bermudan's continuation on nodes of the state instead of a regression on a pilot (#946) | no pilot, no noise. **Done (2026-12-28, §14.31)**: at most 7e-4 % of the value off the lattice, six to eight times less CPU; under a CSA the regression overstated the EEPE by 4 % to 39 % against the lattice. Open: two currencies, the pathwise risks |
| A11 | The bias a regression puts in the CVA, invisible in its error bar (#947) | a nested certificate, on demand. **Done (2026-12-28, §14.32)**: 1.2 % at most on five scripts, no better setting found, the defaults stay. Open: several assets |
| A12 | A script's EEPE under a CSA, inflated by the noise of its regression (#956, #978) | bonds as control variates on the regression's targets. **Done (2026-12-28, §14.33 and §14.35)**: a swap as a script within 0.02 % of its closed form instead of +1 to +33 %, other scripts within a few % |

### Marge, financement et capital (X5)

| # | Amélioration | Pourquoi |
|---|---|---|
| B1 | DIM : régresser aussi la **dérive** du mouvement | **Done (2026-11-16, maintainer's decision)**: the move's conditional mean is regressed, then its residual's variance; IM = \|μ\| + z σ. Backtest on fresh paths (10Y payer + 5Y receiver, 20 000 paths): 0.86 % up / 1.02 % down over the profile (0.91 / 1.07 before). On a book under CSA with IM: expected IM +0.7 %, MVA −0.8 %, IM today unchanged |
| B2 | DIM : cas dégénéré après le dernier fixing (mouvement tout en portage) | **Done (2026-11-16)**: with the drift in the margin, and the date's average residual variance standing in where the quadratic is not positive (13 % of the paths at the last quarter), the worst date after the last fixing is exceeded 1.08 % of the time (13 to 40 % before) |
| B3 | DIM dans la mesure historique du rapport (PFE sous marge initiale) | **Done (2026-12-21)**: `historical_exposure(pricing, real_world, inputs)` (`risk/xva_report.hpp`) gives the EE, PFE, EPE and EEPE of the historical scenarios under the report's CSA and initial margin: the DIM is fitted on the pricing cube (the same fit as the report, anchored on today's SIMM when the margin comes from SIMM; SIMM per path falls back to that anchored regression, the historical scenarios carry no SIMM) and read on each historical scenario at its lagged value (`MarginPaths::Independent`). The binding's `risk` block goes through it, so `/xva`'s PFE under initial margin is no longer the variation-margin-only PFE. `XvaReport.InitialMarginShrinksTheHistoricalPfeAndCoversWhatItWasSizedFor`: the margin lowers EE and PFE at every date on the same scenarios; with historical dynamics equal to the pricing model's (a = 3 %, σ = 1 %, θ at the flat 3 % curve), the EEPE left is 5.3 % of the VM-only one under both measures (5.32 % historical, 5.37 % risk-neutral, 10 000 paths), all of it on the coupon dates where the flows paid inside the MPoR are the model (B8), and the 95 % PFE is nil at the other dates under both; at twice the volatility, more than twice the EEPE is left. Without initial margin the figures are those of the former route (`HistoricalExposureWithoutInitialMarginIsTheCollateralisedCubes`) |
| B4 | DIM réajustée pour chaque sous-ensemble (CVA incrémental) : mise en cache ou allocation | 14 s pour le book équilibré sous CSA et marge initiale. **Done (2026-12-19), same bits**: a subset's margin is another function of another value, so there is nothing to cache between subsets in general; what each refit repeated is gone instead. `DynamicInitialMargin::fitted_margin()` reads each path's margin off the fit (no second evaluation, none of P1's noise, which no subset's figure used); the drift and the variance share one pivoted QR per bucket (`BucketedRegressionDesign`, `scripting::ExerciseRegressionDesign`), one factorisation per date instead of two; with two trades the netting set without one is the other alone, two subsets instead of four. `InitialMargin.TheMarginAloneIsTheFittedModelsToTheBit`. The times are to be measured on a quiet machine (`qm_gpu_exposure_bench`, host route) |
| B5 | Capital : delta prudentiel à la monnaie **future**, état d'exercice par chemin | aujourd'hui figé à la monnaie d'aujourd'hui, et l'option échue est portée comme son swap. **Done (2026-12-21)**: `CapitalInputs::option_underlying` carries, per option, the path of its underlying price P (CRE52.40: spot, forward, the forward swap rate of a swaption); when it is given, `projected_capital` computes the SA-CCR add-on path by path, each option's supervisory delta taking the path's P and the time left to its last exercise date (CRE52.42), with the limits of Φ where P + λ <= 0 (a call has no effective notional, a put is its underlying). Past its last exercise date a European is its underlying where it ended in the money and is gone where it did not (`OptionUnderlyingPaths::exercise_by_moneyness`; a Bermudan, which may have been exercised before, stays carried as its swap). The effective maturity of the IRB charge stays the same on every path. Tests `CapitalFutureDelta.*`: today's moneyness gives today's delta and the same profile to 1e-12, the delta is monotone in P and tends to ±1 deep in the money, each path's EAD is SA-CCR's on that path's trades. The exposure engines export the path of P (`ExposureSimulationSettings::option_underlying`, `ExposurePaths::option_underlying`, `FutureValue::underlying_price`): the forward swap rate K + V/A of the swap a European swaption exercises into in the Hull-White engine (on the CPU from the same draws when the values run on the GPU), the spot of an equity or FX option, and a swaption of either currency, in the two-factor engine; the API's SA-CCR capital passes it on (`bind_xva.cpp`), and the KVA's error batches slice it with the paths. A Bermudan exports none and keeps today's moneyness, carried as its swap past its last exercise date: its exercise state on a path is the regression's, which the capital does not read. Tests `CapitalUnderlyingPaths.*`: today's P is the par rate to 1e-12, deterministic paths keep it, the wired capital is SA-CCR's on each path's trades |
| B6 | Capital : risque de marché des couvertures, ratio de levier, SA-CVA sur sensibilités AAD (lot X8) | le KVA ne couvre que le défaut (IRB) et le CVA (BA-CVA réduit). **Done (2026-12-28)**, § « The capital of the CVA hedges, and the leverage ratio » of §14: SA-CVA takes the eligible hedges in every class, the ineligible ones have their market-risk capital, the leverage ratio is projected with its cost, and the KVA can be read with SA-CVA. **Done in the API and on the page** for the leverage ratio and the hedged SA-CVA |
| B7 | FVA sur le collatéral non décalé ; FVA asymétrique récursif (Brigo et al.) ; option du collatéral le moins cher | le financement utilise l'exposition collatéralisée à la MPoR. **First two done (2026-12-28), as an option**: `funding_detail`, § « Funding on the collateral of the day, and the recursive FVA » of §14. **The cheapest-to-deliver collateral (2026-12-28), in the library**: `XvaInputs::collateral_choice`, same section. Left: the default (the report's FCA and FBA keep the lagged exposure); the choice in the API, which needs a cross-currency basis curve |
| B8 | Exposition sous marge initiale avec le traitement « Paid » des flux : pics de coupons | **Done (2026-11-17)**: the page offers the flow treatment of the margin period (Withheld, Paid, Only the bank pays) and, outside Withheld, says that the spikes on the bank's payment dates are the model, which initial margin does not cover |

### SIMM (X5b)

| # | Amélioration | Pourquoi |
|---|---|---|
| S1 | Sensibilités d'un **bermudan** et d'un **script** par chemin (AAD à travers la régression, ou régression des sensibilités) | la SIMM par chemin est refusée dès qu'un netting set en contient un ; l'API retombe sur la régression. **Not opened by X8-A1** (2026-12-27): that lot gives the derivative of an average to today's quotes; SIMM needs, on each path and date, the derivative of the trade's value to that date's curve. **Done (2026-12-28)**: Bermudans (§ #154 S1 below), then scripts on rates (§ #154 S1, scripts) |
| S2 | Sensibilités aux **taux de marché** (jacobienne taux zéro → taux de swap) | la méthodologie le demande (§22) ; l'écart est faible sur une courbe lisse mais non nul. **Done as an option of the library (2026-12-28, § #154 S2 below)**; the default of the site since the same day |
| S3 | Plusieurs devises et sous-courbes, inflation, base de change ; les autres classes de risque | la SIMM codée est celle d'un netting set de taux dans une devise |
| S4 | Parts de chaque transaction sous SIMM par chemin | aujourd'hui calculées avec la régression recalée sur la SIMM |
| S5 | Vega : interpolation dans le cube de vols plutôt que la vol propre de chaque swaption | suffisant tant que le modèle n'a qu'une volatilité |
| S6 | Suivre les versions de l'ISDA (recalibrage annuel) : paramètres en données plutôt qu'en constantes | **Done (2026-12-16)**: risk weights, correlations, concentration thresholds, VRW and HVR are read from `src/risk/simm_parameters/isda-simm-<version>.json` (version, source, paragraphs) by `scripts/gen_simm_parameters.py`, which writes the `constexpr` header `risk/simm_parameters.hpp`: no file is read at run time, and the yearly recalibration (Gregory, *The xVA Challenge*, §9.4.4) is a data change. Same bits: 358 352 SIMM numbers of the tests' portfolios (parameters, 400 random sensitivity sets × 4 currency groups, SIMM on every path of five books, the report's SIMM margins) dumped at `%.17g` before and after are identical; `api/tests/test_simm_parameters.py` checks the header is in sync and that the methodology text names the compiled version |
| S7 | SIMM par chemin sur GPU | 12 × 12 produits par chemin et par date : parallèle par nature ; non fait au lot X7 (voir G5). **Done (2026-12-21, § #281 step 4 below)** |

### Sensibilités par AAD (X8)

| # | Amélioration | Pourquoi |
|---|---|---|
| A1 | **À travers la régression** : bermudans et scripts dans la passe adjointe (coefficients figés, polynômes évalués dans le type générique) | le libellé du lot le demandait ; ces portefeuilles n'ont pas de sensibilités. **Done for Bermudans and American options (2026-12-27)**, last subsection of §14: the regression itself is differentiated, since holding the coefficients still puts the CVA's sensitivities off by 22 % to 226 %, the share's price excepted. Scripts stay out |
| A2 | **Adjoint sur GPU**, par chemin et sans tape, comme la vol locale du WP 19 | l'adjoint sur tape plafonne à 8 threads (cache) ; la carte fait le pricing en 0,2 s |
| A3 | Raccourcir la tape d'un chemin (un nœud par date pour les termes nettés, dérivées recalculées à la passe arrière) | deux mégaoctets par chemin : c'est ce qui empêche le passage à l'échelle |
| A4 | Lisser aussi les sauts du collatéral (MTA, arrondi) | laissés de côté aujourd'hui, avec un avertissement |
| A5 | Jacobiennes de calibration par AAD (formule de swaption et inversion de Bachelier génériques) | elles sont prises par différences centrées de fonctions déterministes |
| A6 | Sensibilités du KVA, de la marge initiale, sous wrong-way risk ; deux courbes | hors périmètre de la passe adjointe. **Done in the library (2026-12-28, § « #154 X8-A6 »)** for the margin by regression, SA-CCR and the internal model, in both engines. **The API too (2026-12-28).** Open: the page, a margin that is SIMM, path-by-path EAD, two curves |
| A7 | Événement d'audit des sensibilités (type ou champs à ajouter au contrat de `quant-platform`) | une requête de sensibilités n'est pas tracée comme une valorisation |
| A8 | SA-CVA : couvertures éligibles, plusieurs contreparties et devises, spreads cotés par échéance | une contrepartie, un spread par notation à toutes les échéances. **Second currency and shares done (2026-12-27, §14.20)**: the interest-rate class has one bucket per currency, the FX and equity classes are fed by the two-factor adjoint. Open: eligible hedges, several counterparties, quoted spreads by tenor, the bucket of a share from its issuer's size, region and sector |
| A9 | The bank's own hazard moves with the rates | the API reads it from the CDS spread of the bank's rating and the curve, but the sensitivities hold it fixed. On an uncollateralised two-swap netting set, the DVA's sensitivity to the 5-year rate, where the CDS's maturity is, comes out 7 % off a full bump (−19,229 against −20,707, next to 2.1 million for the 7-year rate); the unilateral CVA is not concerned |

### Page `/xva` (X9)

| # | Amélioration | Pourquoi |
|---|---|---|
| P1 | Erreur Monte-Carlo du CVA autonome, incrémental et marginal de chaque transaction, et des profils de marge et d'EAD ; bruit de la régression dans l'erreur du MVA | les ajustements du netting set ont la leur (§14.14) ; la part de chaque transaction est affichée sans ; **in part (2026-11-17)**: the stand-alone, incremental and Euler CVA of each trade carry their error when reduced path by path (`TradeContribution::*_error`, G1). **Mostly done (2026-12-16)**: `xva_report` gives every trade's stand-alone, incremental (paired difference, path by path) and marginal CVA its error from the CVA of each path, equal to the engine's reduction `simulate_netting_set` to 1e-9 (`ExposureProgram.TheTradesContributionsAreThoseOfTheReport`, the CPU reference the card is held to); the unilateral CVA has its error, `InitialMargin::expected_error` and `CapitalProfile::expected_ead_error` give the margin and EAD profiles theirs (path by path; the internal-model EAD, a function of the whole profile, by batch means). Seed spread over 24 seeds of 2 000 paths (`XvaReport.TheSharesOfEachTradeAndTheProfilesCarryTheirErrorBetweenSeeds`, standard deviation between seeds over the mean reported error; sampling interval [0.56, 1.44]): the nine shares without a CSA 1.04 to 1.10, unilateral CVA 1.04, SA-CCR EAD at 2y 0.99, internal-model EAD 0.97, SIMM-per-path margin at 2y 1.02, the shares under a CSA with initial margin 0.73 to 0.96. In the API response (fields above); the page has no slot for them and is unchanged. **Left**: the regression's noise. The errors of a regression margin (profile, MVA, shares under initial margin) are conditional on the fitted model; at one date of the profile the regression's own noise dominates between seeds (ratio 15.7 at 2y, about 2 at 5y and 8y; the MVA averages it out, 1.13). Including it needs a refit per batch of paths. **Done (2026-12-17, § #154 P1 below)**: the regression margin's profile and the MVA carry the regression's noise, by the delta method (each path's influence on the fitted coefficients); seed-spread ratios 0.86, 0.69 and 1.15 at 2y, 5y and 8y, MVA 1.03 (96 seeds: 0.94, 0.94, 0.99, 1.11). Left: the trades' shares under initial margin stay conditional on each subset's model (0.73 to 0.96, inside the band) |
| P2 | Quantiles de la valeur sous la mesure historique | l'éventail et la surface n'existent que sous la mesure de pricing. **Done (2026-12-29)**, §14.36 |
| P3 | Termes du CSA réglables (seuil, MTA, période de marge) | **Done (2026-11-17)**: threshold (both sides), minimum transfer amount, margin period of risk and the flows during it, in the URL like the rest of the view (`CsaTerms.tsx`) |
| P4 | Scripts de l'utilisateur dans la page (voir K4) | **Done (2026-11-17)**: `custom` is offered when the URL carries a script; see K4 |
| P5 | Libellés des vues prédéfinies de `SurfaceView` (« Smile », « Term ») | **Done (2026-11-17)**: `SurfaceView` takes `viewLabels`; the exposure surface reads "Over time" and "Across scenarios" |

### Capital par modèle interne et scripts (D2, D4)

| # | Amélioration | Pourquoi |
|---|---|---|
| K1 | **Calibration stressée** de l'EEPE (CRE53.7) : le maximum de l'EEPE courante et de celle d'une période de stress | la règle la demande ; il faut une volatilité de Hull-White calée sur une période de stress. **Done (2026-12-27, §14.22)**: option `capital.stressed`, off by default, both figures reported; the stress window is estimated on the stored rate and credit spread histories. Open: stressed implied volatilities, a second currency or a share, the choice over all the counterparties at once |
| K2 | EAD future **par scénario** (régression de l'EEPE à venir sur l'état) au lieu du profil attendu | le KVA par modèle interne ignore la dispersion du capital futur. **Done (2026-12-27, §14.22)**: option `capital.future_ead = path_by_path`, off by default. The KVA of a ten-year swap costs 0.4 % more without a CSA, 17 % more with one. Open: the greater of the two calibrations in each scenario |
| K3 | Dénominateurs des taux de défaut (cohortes) pour une moyenne pondérée et une catégorie CCC/CC/C | l'ESMA ne les publie pas dans cette vue ; la matrice de transition du CEREP les approche |
| K4 | Scripts de l'utilisateur depuis la page `/scripting` vers `/xva` | **Done (2026-11-17)**: a validated rate script (it reads `df`, no equity underlying, within the API's 4 000 characters) gets a link to `/xva`, the script in the URL as base64url (`shared/xva/scriptLink.ts`), valued as the netting set `custom` |
| K5 | SA-CCR d'un script par une **visite de son arbre** (dates, sens, notionnel) | permettrait de comparer les deux méthodes sur un script ; aucune règle ne dit comment lire le notionnel d'un payoff quelconque |

### GPU (X7)

| # | Amélioration | Pourquoi |
|---|---|---|
| G1 | **Le rapport xVA réduit sur la carte** : le CVA autonome et incrémental de chaque transaction comme autant de netting sets du même lancement | **Done (2026-11-17, #281 step 2)**: `NettingSetRequest::contributions`. The kernel keeps each trade's values (and flows, under a CSA that needs them) per date, nets the 2K subsets from them in the netting set's order -- only the balance after today's call differs between subsets, computed on the host -- and writes per path the subset's weighted sums: trade j alone, and the netting set minus the set without j (the incremental sum, so its error is the paired difference's, smaller than the stand-alone's). Without a CSA, each trade's Euler share Σ a_r D v_j 1{V > 0} too, the shares adding up to the CVA path by path. No initial margin (each subset's margin is its own model: G8). The CPU engine computes the same from the cube and is held to `xva_report` (1e-9); the card to the CPU at the price tolerance (1e-12), same bits on one launch or several, one card or two, and the netting set's own figures unchanged to the bit. `qm_gpu_exposure_bench` (10 trades under a CSA, 198 dates, 50 000 paths): cube from one V100 + `xva_report` on 16 threads 4.23 s (of which the report 3.1 s), on the card 0.093 s on one V100, 0.052 s on two; worst gap 1.5e-14 of the CVA. **Running costs (2026-11-17, #281 step 3)**: `NettingSetRequest::running_weights` (with `running_cost_weights()`) adds the per-path sums of FCA and FBA on U, the value after variation margin and before initial margin (segregated margin funds nothing), their path-by-path sum (the FVA, its error the pair's), and ColVA on the collateral held (`collateral_held()`), as four more sums of the same launch. The CPU engine is held to `xva_report` (1e-9, errors included; an initial margin profile moves neither sum, to the bit); the card to the CPU at the price tolerance, same bits on one launch or several, one card or two, everything else unchanged to the bit. Same bench, 50 000 paths: 0.096 s on one V100 with the contributions (0.099 s without the running costs: within the noise), 0.055 s on two; worst gap to `xva_report` 1.5e-15 relative |
| G2 | Paralléliser `xva_report` sur l'hôte : les `2K + 1` appels à `collateralise` sont indépendants | **Done (2026-11-16)**: `xva_report(paths, inputs, pool)` runs the 2K netting sets of the trades' stand-alone and incremental CVA, and the KVA's batches, as pool tasks, each writing its own slot (same bits, `XvaReport.WorkerThreadsChangeTheTimeNotTheNumbers`). Ten swaps under a CSA with regression initial margin, 20 000 paths: 10.3–11.1 s on one thread, 4.8–5.2 s on four, 3.2–3.6 s on sixteen (server under a load of about 10). What stays serial is the netting set's own margin regression (0.65 s), its collateralisation and statistics (0.3 s) and the collateral paths (0.15 s); each subset still refits its own margin model (B4) |
| G3 | PFE sur la carte (histogramme, ou tri sur la carte) | **Done (2026-11-16, #281 step 1)**: with `NettingSetRequest::distribution` (the default) the kernel keeps each path's value and discount weight per reporting date on the device (one matrix for the netting set, not the cube's one per trade), Thrust sorts each date there, and the host reads the PFE, its error and any quantile off the devices' sorted paths with the CPU's own `weighted_quantiles` -- the CPU's order statistics, the same on one or two cards. 64 510 paths, 198 dates, 10 trades under a CSA: 0.24 s with the PFE against 1.46 s through the cube. When the matrix does not fit the profiles come back alone and `device_note` says so |
| G4 | Transactions par régression sur la carte : évaluer les polynômes par bucket dans le kernel ; puis le pilote lui-même | bermudans et scripts renvoient tout le netting set sur le CPU. **Bermudans done (2026-12-21, § #281 step 5 below)**: the fitted buckets and the exercise rule are evaluated in the kernel, the pilot stays on the host. **Left**: the scripted trades, whose cash flows the script replays, and the pilot itself |
| G5 | SIMM par chemin sur la carte (S7) | la marge SIMM renvoie aussi sur le CPU. **Done (2026-12-21, § #281 step 4 below)** |
| G6 | Mémoire épinglée et pas de remise à zéro du cube rapatrié | 1,7 s pour 2 Gio, contre 0,2 s pour tout le calcul réduit sur la carte |
| G7 | Fusionner les obligations de même échéance dans `bind` (les coupons flottants se télescopent) | **Done (2026-11-16)**: `HullWhiteSwapValue::add_bond` sums the coefficients of a date's bonds of equal maturity before the exponential. `qm_gpu_exposure_bench 0.002` (10 trades, 198 dates): CPU one thread 4.76 → 3.12 s, sixteen 0.75 → 0.48 s; 2 M paths on one V100 0.96 → 0.72 s, two 0.69 → 0.58 s; the CVA moved by 4e-14 relative |
| G8 | Marge initiale par chemin et wrong-way risk dans la réduction | **Initial margin per path done (2026-11-17, #281 step 4)**: `NettingSetRequest::margin_model` carries a `DynamicInitialMargin`, fitted by `HullWhiteExposureEngine::fit_initial_margin()` on a pilot cube drawn on the seed's complement (10 000 to 20 000 paths, on the run's device), exported as plain arrays (`InitialMarginTable`, `risk/initial_margin_path.hpp`) and evaluated in the kernel on each path from the netting set's value at the lagged date, received and posted alike; out come E[D IM] per date with its error and the MVA's per-path sum (`margin_weights`). The CPU engine, given the model fitted on the very cube `xva_report` reads, gives the report's exposure, margin profile and MVA with its error (1e-9); the card the CPU's at the price tolerance, same bits on one launch or several, one card or two. `DynamicInitialMargin::fit` now fits its dates on a pool (same bits; `xva_report` passes its own). `qm_gpu_exposure_bench`, 10 trades under a CSA, 50 000 paths, with FCA / FBA / ColVA / MVA: cube on one V100 + `xva_report` on 16 threads 22–25 s (each of the 2K subsets refits its margin, B4); pilot fit + reduction on the card 1.04 s on one V100, 0.87–0.95 s on two, of which the pilot 1.0 s (2.0 s before the pool: 0.58 s its cube from the device, the rest the fit) and the reduction 0.04 s; MVA −179 100 ± 30 against the host's −179 154 ± 31 (another fit of the same model). Measured, not kept: the regression fitted on the rows without copying them to a vector per row (no gain). **Wrong-way risk in the reduction done (2026-12-17, § #281 G8 below)**: a(t) solved on the card on all the paths, the CVA and DVA under each path's survival and the trades' shares under each subset's own hazard. **Left**: the pilot's cube, which only needs the netted value and flows (one pair of matrices instead of one per trade) |
| G9 | Flux de la période de marge par sommes cumulées | la boucle relit toute la période à chaque date de reporting ; **measured, not adopted (2026-12-15)**: the engine's grid carries each reporting date's lagged date and little else, so a window (t - MPoR, t] holds 1.15 grid dates on average (117 reads for 102 reporting dates, 198 dates, the ten-trade book of `qm_gpu_exposure_bench`): one prefix pass over every date then reads more than the loop. `qm_mpor_flows_bench` (4 000 paths, one thread, minimum of 11 runs): balances and V - C of every path 5.7-5.8 ms by the loop against 6.2-6.3 ms by prefix sums (Withheld and OnlyBankPays, 8-9 % slower); on a grid weekly to the horizon (2 078 dates, 5 windows of 5 dates) prefix sums gain 3-10 %, but no caller builds that grid. The whole step is about 0.3 % of the cube's simulation (20 000 paths: 9.1 s for the cube, 0.11 s for `collateralise`), and S(t) - S(t - MPoR) moves 5-23 % of the values by up to 1e-15 of their size. The card reads the flows from global memory in the same loop: a prefix pass would add n reads and n writes per path for about m saved, so it was not tried there |

### Wrong-way risk (X6)

| # | Amélioration | Pourquoi |
|---|---|---|
| C1 | **Saut au défaut** (devise, sous-jacent) pour les positions collatéralisées | sous CSA le modèle de Hull & White ne donne presque rien : l'exposition est un mouvement, pas un niveau. **Done (2026-12-27)**, for the exchange rate and for each share, with the compensated drift: § « A jump of the exchange rate or a share at the counterparty's default » of §14. Left: an implied or random jump, the volatility calibrated with it, the sensitivities, the page's control |
| C2 | Hazard fonction d'un **facteur de marché** (le niveau des taux) plutôt que de $V$ | « la contrepartie souffre quand les taux montent » serait wrong-way pour un payeur et right-way pour un receveur ; avec $V$, $b > 0$ est wrong-way pour tout le monde. **Done (2026-12-28)**, on request: `XvaInputs::wrong_way_rates`, § « #154 C2 » below; `wrong_way_rates` in the API. Left: the page, the card |
| C3 | Caler $a(t)$ sur l'obligation risquée plutôt que sur la survie moyenne | la moyenne est prise sous la mesure de simulation ; écart du second ordre. **Done otherwise (2026-12-27, #896)**: solved on the CDS of each period; the gap was up to 12 % of the CVA, § « #896 » below |
| C4 | Erreur Monte-Carlo du calage de $a(t)$ dans l'erreur du CVA ; allocation d'Euler sous wrong-way risk | l'erreur affichée ignore le bruit du calage. **Done (2026-12-19 for `xva_report`, 2026-12-20 for `simulate_netting_set` on CPU and card, #781)**, § « #154 C4 » below |
| C5 | Wrong-way risk dans FCA, FBA, MVA, KVA (survie par chemin) et sur le défaut propre (DVA) | seuls le CVA et le DVA voient $b$. **Done (2026-12-28), as an option**: `wrong_way_everywhere`, for the hazard and for the jump of C1, and `own_wrong_way_b` for the bank's own default: § « Wrong-way risk in every adjustment » of §14. The report's other figures do not move. Left: the page, the card, the stressed calibration, the sensitivities |
| C6 | Estimer $b$ sur l'historique | voir D3 |

### Deux devises (X10)

| # | Amélioration | Pourquoi |
|---|---|---|
| M1 | **Vol de change dépendant du temps** (constante par morceaux, calée échéance par échéance) | un seul $\sigma_S$ ne suit pas la structure par terme : 1 point d'écart à 3 mois et à 2 ans. **Done as an option, off by default (2026-12-28, §14.30)**: the exchange rate and each share, one volatility per period, every kept expiry repriced to 1e-10, an expiry that needs a negative variance left out and named; sensitivities per quote. Open: the option as the site's default (it moves the figures), the smile in strike |
| M2 | Mesure historique à trois facteurs (deux taux et le change, estimés ensemble) | les portefeuilles à deux devises n'ont que les profils de la mesure de pricing. **Done (2026-12-29)**, §14.36. Left: a share, trades valued by regression |
| M3 | Sensibilités par AAD à deux devises ; SIMM avec le delta de change et une seconde courbe | refusées aujourd'hui, avec la raison |
| M4 | Swap de devises flottant contre flottant, avec base et remise à niveau du notionnel | c'est le standard de marché ; le fixe contre fixe est l'exemple de manuel. **Done (2026-12-28)**: § « #154 M4 and M6 » below, two netting sets of the page. Left: such a swap booked in a portfolio |
| M5 | Saut du change au défaut de la contrepartie (wrong-way risk, C1) | le multi-devise existe maintenant. **Done (2026-12-27)** with C1 |
| M6 | Deux courbes en EUR (€STR pour actualiser, Euribor pour projeter) | la courbe €STR est en base depuis `data-ingest` #12. **Done (2026-12-28)**, as an option, `euro_two_curves`, off by default (it moves the figures), a switch on the page since 2026-12-29: § « #154 M4 and M6 » below. Left: its sensitivities (X8-A6) |
| M7 | Corrélations implicites | aucune source libre connue (options quanto, swaptions en devise croisée non publiées) |
| M8 | Scripts actions et quanto dans le moteur d'exposition (issue #86) | le modèle joint taux-change existe ; il reste le facteur actions. **One share done (2026-12-28)**: §14.27. Open: a script on several shares, quanto |
| M11 | A second currency and shares in one netting set (#173) | their options were left out of the netting set. **Done (2026-12-28)**: §14.25. Left: a third currency, a share in euros, the options on EUR/USD in the binding and the API |
| M9 | Autres paires que EUR/USD | le fichier porte JPY, MXN, CAD, AUD ; il faut la courbe et les swaptions de la devise |
| M10 | `qm.discount_factors` plat avant le premier pilier : l'aligner sur la courbe du moteur, ou revoir ses appelants (`fx.py`) | **Done (2026-11-17)**: the root was `bootstrap_curve`, which solved under a flat discount factor before its first pillar (a 1Y JGB's 6M coupon at the 1Y factor, the first zero rate y²/4 too low, 0.6 bp at 1.6 %) while the engines read its pillars with flat forwards. It now solves and returns its curve under `CurveExtrapolation::FlatForward`, like the multi-curve bootstrap; `qm.discount_factors` and the credit bindings follow. A flat curve comes back exactly from bonds alone, front and back (`BondsAloneRecoverAFlatCurveExactlyFrontAndBack`). Side fix: the spread bump inside `xva_market_risks` (8e-9) was below the credit bootstrap's bisection noise; at 1e-3 of the spread the adjoint matches the full rebuild to 1e-9 |

### Transverse

| # | Amélioration | Pourquoi |
|---|---|---|
| T1 | Rejeu d'un événement `xva.valuation` (issue #141) | prévu au lot X3, pas branché |
| T2 | ~~Convention de prime des swaptions au-delà de deux ans (issue #142)~~ **fait** : la prime est lue comme payée à l'échéance, la grille va jusqu'à 10 ans | sur les transactions USD d'août à octobre 2026 d'échéance ≥ 5 ans, 72 % sont au niveau que donne la prime actualisée, 6 % au niveau d'une prime payée comptant, 18 % au double (straddles non reconnus, surtout bilatéraux). **Done for that last part (issue #887)**: a row whose premium may be one leg's or both legs' (a call or a put on its own, a one-product straddle on a platform) is left out, and so is a point at half or twice the level of the others; both are counted on the Market page. From 2026-12-14 to 2026-12-24 the fit error goes from 15–23 bp to 3–5 bp in USD and from 22–28 bp to 1–5 bp in EUR, on fewer points (18 to 22 against 21 to 24, 4 to 7 against 10 to 15) |
| T3 | Calage Heston / rough Bergomi dégénéré sur SPY (issue #146) | la page Scripting valorise sous un modèle qui ne redonne pas un forward |
| T4 | Grecques de la swaption dans le workbench de pricing | **Done (2026-11-17)**: DV01, its gamma and the vega of the model priced (normal vol, lognormal vol, SABR α or Hull-White σ), by central differences on the whole chain, strike held, Bermudan included (`SwaptionResult.risk`, and `greeks` per unit). Checked against the ATM Bachelier closed form and payer − receiver = the forward swap. Cost: +7 ms European, +145 ms Bermudan |
| T5 | Temps de réponse de l'API xVA avec régression et marge initiale (5 à 15 s) ; sans régression, 7,6 s à 50 000 chemins après le lot X7 | à surveiller avant la page `/xva` ; voir G1 et G2. **Without initial margin, done (2026-12-21, #281 step 7)**: 0.1 to 1.1 s at 10 000 to 50 000 paths. **With it, done (2026-12-27, #281 step 8)**: 0.3 to 1.1 s at the same paths, from 7.7 to 102 s |

### § #154 P1 — the regression margin's noise in its error (2026-12-17)

**Problem.** `DynamicInitialMargin` fits, date by date, the drift μ(t, V) and the variance σ²(t, V) of the move over the MPoR by least squares on the cube, then reads E[IM(t)] = (1/N) Σ D_p IM(V_p) on the same paths. Its error was the dispersion of D IM over the paths, conditional on the fitted coefficients. But IM(V) is a smooth function of the value, so that dispersion is small, while the coefficients' noise shifts the whole profile of a seed: seed-spread ratio (standard deviation between 24 seeds of 2 000 paths over the mean reported error, the book of `XvaReport.TheSharesOfEachTradeAndTheProfilesCarryTheirErrorBetweenSeeds`) 45.7 at ten days, 11.5 at 6 months, 15.7 at 2y, 2.1 at 5y and 8y. Anchored on today's amount (`im_today`, the API's `regression_on_simm`) it is worse, 23 to 59: the anchor's factor im_today / today_ is an estimate on the paths too.

**Two candidates, measured** (same 24 seeds; "cv" is the relative spread of the reported error itself between seeds):

| method | ratio 2y / 5y / 8y / MVA | cv of the error | cost |
|---|---|---|---|
| refit per batch of paths (20 batches), batch means (Glasserman 2003 §4.5.1, the batching he gives for estimators linked through a common sample statistic) | 0.90 / 0.70 / 1.16 / 1.05 | 15–20 % (19 degrees of freedom) | 20 more fits of N/20 paths, 0.06 s per report at 2 000 paths |
| delta method: each path's influence on the estimate through the fitted coefficients (Glasserman 2003 §4.1.4 eq. 4.26; the sandwich covariance of the least-squares coefficients, White 1980, Tsay 2010 eq. 2.49) | 0.86 / 0.69 / 1.15 / 1.03 | 2–3 % | one more pass over the fit's paths: the fit 0.90 → 1.06 s at 20 000 paths and 66 dates (+17 %) |

Both cover; the delta method is kept: its error uses all the paths instead of 20 batch means, so it is six times steadier from one run to the next, and the estimator itself is untouched. **E[IM], the margin on every path and the MVA are byte-identical** (dumped at %.17g against the base, with and without the anchor and the cash flows); only the errors move.

**The influence.** Per date, with φ the basis of the bucket's polynomial (the standardised powers of the value), e = move − μ̂(V), S = Σ φφ', E = Σ e φφ':

  influence_p = g_β' S⁻¹ φ_p e_p + g_γ' S⁻¹ [φ_p (e_p² − σ̂²_p) − 2 E S⁻¹ φ_p e_p] + g_a (e_p² − a) − log-anchor term,

g_β = Σ D sign(μ̂) φ, g_γ = Σ_{σ̂² > 0} D z φ / (2σ̂), g_a = (1/N) Σ_{σ̂² ≤ 0} D z / (2√a) (the dates' average where the fitted variance is not positive); the third term of g_γ's bracket is how the variance's normal equations move with the drift's coefficients. today_ = z √(mean m₀² · MPoR / t₀) gives each path ½ (m₀² − mean) / mean on log today_: anchored, the regression dates move with −log today_ and the dates still on today's margin not at all; unanchored, those dates are today_ itself. Rank-deficient bases (a value that no longer varies) are solved on the span the pivoted QR kept (complete orthogonal decomposition, threshold 1e-10). The influences sum to zero by the normal equations (`InitialMargin.EvaluatedOnItsOwnPathsTheMarginIsUnchangedAndTheInfluenceHasNoMean`).

**Where it is used.** `DynamicInitialMargin::margin(paths, MarginPaths::Fitted)` on the fitting cube (`xva_report`: the netting set's margin and each subset's): the error is the dispersion of D IM + influence path by path, and `InitialMargin::influence` carries it to the MVA's error (`running_cost_errors` sums D IM + influence over the dates). `margin(paths)` on paths apart from the fit (a backtest, the engine's pilot from `fit_initial_margin`): the fit's variance, Var(influence) / N_fit, is added; `fit_variance(weights)` gives it for a sum over the dates, which `simulate_netting_set` adds to E[D IM]'s error and to the margin sum's on the CPU and on the card alike (the kernel is unchanged: the fit's noise is a property of the pilot, computed on the host). Anchored and with the flows, on the fitting paths and apart: `InitialMargin.TheErrorOfTheProfileHoldsTheRegressionsNoiseBetweenSeeds`.

**Not covered.** The trades' stand-alone and incremental CVA under initial margin keep an error conditional on each subset's margin model (the margin enters through the collateral, not linearly; measured 0.73 to 0.96, inside the band). The bucket edges are taken as fixed (their noise is of a lower order for one bucket, the default). Anfuso et al. (2017) and Caspers et al. (2017) are cited through Gregory (2020 §15.5.4) but are not in the knowledge base.

### § #281 G8 — wrong-way risk in the netting set's reduction, on the card (2026-12-17)

**Problem.** Under wrong-way risk (`XvaInputs::wrong_way_b`, lot X6: the counterparty's hazard λ = exp(a(t) + b V(t)), Hull & White 2012; the intensity approach of Gregory, *The xVA Challenge*, §17.6.3, `gregory-2020-xva-challenge`) the CVA and DVA needed the cube on the host: `wrong_way_survival()` solves a(t) date by date so that the survival averaged over all the paths is the market's, a coupling between paths that a per-path reduction cannot do in one pass, and `xva_report()` repeats the solve for each of the 2K subsets of the trades' shares. 50 000 paths, the ten-trade book of `qm_gpu_exposure_bench` under its CSA (198 dates), b = 1e-6 (the API's "wrong-way" scenario): cube from one V100 + `xva_report` on 16 threads 25.9–32.3 s, of which the report 25.2–31.5 s.

**Design.** `NettingSetRequest::wrong_way` (`NettingSetWrongWay`: b, the counterparty curve, the weights α_r = −LGD_C S_I(t_{r−1}) and β_r = −LGD_I (S_I(t_{r−1}) − S_I(t_r))) adds two per-path sums, Σ_r α_r D max(V, 0)(q_{r−1} − q_r) and Σ_r β_r D min(V, 0) q_{r−1}, q_r the path's survival at reporting date r: the report's CVA and DVA under wrong-way risk with their errors. With `contributions` each subset's hazard is driven by its own value with its own a(t), and the trades' rows are read off these sums (no Euler share: the hazard depends on the whole set, as in the report; C4).

- *CPU (the oracle)*: the cube, `wrong_way_survival()` itself, the sums. Held to `xva_report` at 1e-9, errors included, with and without a CSA, b = 2e-6, −1e-6, 0, and under a dynamic initial margin (`ExposureProgram.TheWrongWayRiskOfTheNettingSetIsThatOfTheReport`, `…UnderInitialMarginAreTheReports`); a(t) equal to the bit.
- *Card*: a first launch writes b V of every path, subset and grid date to the device (S × n × paths doubles, S = 1 + 2K; refused with `GpuUnavailable`, so `Auto` falls back to the CPU with a note, beyond half the free memory); the largest exponent of each (subset, date) is a max reduction (exact in any order); then, date by date, one pass steps every path's survival over the date before and sums Σ q exp(−k t) at the bracket's ends and Σ q t (a start: every path at the mean tilt, below the root by Jensen), and Newton's method on c = a + top runs inside the CPU's bracket [−80, 80], each evaluation tightening it and a step that leaves it replaced by bisection. Partials per logical block by a fixed shared-memory tree, folded on the host in block order: the same bits on one card or two. 198 dates took 981 Newton passes (5 per date, against about 50 bisection passes on the CPU). The netting set's launch then steps each path's survival with the solved exp(c_i) Δt_i and top_i, from values summed as the calibration summed them (products and differences kept apart from FMA). The failures the CPU refuses (a rising survival curve, a b that would put the period's default probability on a handful of paths) are refused with its words.
- *The CPU's own sum.* Measured against the card at 50 000 paths, the report's plain running sum in `wrong_way_survival()` moved a(t) enough to move the CVA by 5.1e-13 and a trade's share by 1.2e-12 of the CVA (over the price tolerance); the card's pairwise sums were the more exact. The sum is now compensated (Neumaier): gaps 3.7e-15 and 2.8e-14. `xva_report`'s wrong-way figures move by that much (below any displayed digit); a(t) CPU vs card 3e-13 to 4.6e-12 relative (was up to 4.1e-11).

**Measured** (`qm_gpu_exposure_bench`, 2026-12-17, both V100s shared with other jobs at 100 % utilisation for most runs, so the card's times vary with them): with contributions and running costs under b = 1e-6, host route 25.9–32.3 s; card 0.23 s on one V100 and 0.16 s on two in the least loaded run, 2.4–3.2 s while other processes held both cards (each of the ~1 200 small synchronous passes then waits for a time slice). Without wrong-way risk every figure of the bench is the same bits as before the change (CVA −67657.670852358322 on the card), and the times are within the run-to-run noise of the shared cards. CPU vs card on the same paths (`GpuExposureTest.TheWrongWayRiskOnTheDeviceIsTheCpus`, five cases with and without a CSA, b = 0 to 4e-6): CVA within 5e-15 relative, the trades' shares within the price tolerance, the same bits on one launch or several, one card or two, run after run; under a dynamic initial margin too. compute-sanitizer memcheck and racecheck clean.


**One host round trip a date (#753, 2026-12-17).** The search's steps moved to card 0: `wrong_way_fold_kernel` folds each pass's partials in the host's block order, card by card, and takes the step (bracket check and start after the first pass, Newton kept in the bracket after the others); a date's Newton passes are queued in rounds of eight that do nothing once every subset is solved, and the host reads the search's state once a round. The bench's 198 dates take 198 host reads (counted), against ~1 200 synchronous passes before. The second card's partials and card 0's parameters go through mapped pinned host memory by DMA queued on each card's stream: the two V100s have no peer access (`nvidia-smi topo`: SYS, peer-to-peer not supported), and a first version with `cudaMemcpyPeerAsync`, which the driver stages through a host buffer, took 0.245 s on two cards. Same bits on one card or two and run after run; a(t) against the CPU unchanged (3.1e-13 to 4.6e-12 relative). Quiet cards: 0.229-0.235 s on one V100 (0.233 before), 0.201-0.204 s on two (0.164 before: the cards' event chain per pass costs more than the host fold of two partial arrays did when nothing else runs). The shared-card case, which this change is for, was not measured (loading the production cards on purpose was declined); memcheck clean.
**Since done.** The API's route goes through it (step 7, below).

### § #154 C4 — the calibration's noise and the Euler allocation under wrong-way risk (2026-12-19)

*Since #896 the constraint is mean_p D_i (q_i − ρ_i q_{i−1}) = 0, ρ_i = S(t_i) / S(t_{i−1}), and the multipliers follow (last section); the formulas below are those of the plain mean.*

**Problem.** a(t) is solved on the paths the CVA is averaged on (mean_p q_i(p) = S(t_i), date after date), but the error was the dispersion of the path losses with a(t) taken as known. Measured over 24 seeds at 2 000 paths on a payer and a receiver swap, b = ±0.1, with and without a CSA, 28 figures (CVA, DVA, each trade's stand-alone, incremental and marginal CVA): dispersion over reported error from 0.35 to 1.97, 10 figures outside the band [0.56, 1.44] (three sampling standard deviations of a dispersion over 24 seeds). For b < 0 without a CSA the displayed error was half the real one; under a CSA nearly three times too large, the calibration cancelling noise that moves with the level of the survival.

**The influence.** The delta method (Glasserman 2003 §4.1.4 eq. 4.26), as for P1. With L_p the path's loss, d_i = ∂L_p/∂q_i, h_i = λ_i Δt_i and y_i the multiplier of the constraint at date i, path p's share is L_p − Σ_i y_i (q_i(p) − S(t_i)), and stationarity in every a_i gives, backward from w_{n+1} = 0,

  y_i = Σ_p (d_i q_i + w_{i+1}) h_i / Σ_p q_i h_i,  w_i = (d_i − y_i) q_i + w_{i+1}.

One pass over the matrix per figure (`hazard_calibration_influence()`). y_i is also ∂CVA/∂S(t_i) through a(t): a bump of the counterparty's curve with a(t) solved again moves the mean by Σ y_i ΔS(t_i), to 1e-6 (`WrongWayRisk.TheCalibrationsMultipliersAreTheDerivativesToTheMarketSurvival`). The shares have no mean (the calibration holds on the sample), so **no value moves**: of the 1.9 million figures dumped at %.17g against the base only the wrong-way errors differ, and the marginal CVA that was NaN. After: 0.68 to 1.26, every figure inside the band (`WrongWayRiskLong.TheErrorsHoldTheCalibrationsNoiseBetweenSeeds`; the CI runs the two worst cases at 500 paths).

**The allocation.** Gregory §15.2.2: the marginal exposure is the derivative with respect to the trade's weight, and the shares add up. Under wrong-way risk without a CSA, trade j's is −LGD Σ_i E[D v_j 1{V > 0} S_I(t_{i−1}) (q_{i−1} − q_i)], the default probability of each scenario that of the whole set and held while the weight moves. It adds up to the CVA exactly and tends to the independent share as b → 0 (`WrongWayRisk.TheMarginalCvasAddUpToTheCva`). Moving the hazard with the weight too would not add up: b is per unit of currency, so the CVA is homogeneous of degree one in the trades and 1/b together, and those derivatives sum to CVA + b ∂CVA/∂b. Still none under a CSA (§15.2.2, note 5).

**The reduction (#781).** `simulate_netting_set` gives the same figures, CPU and card: `NettingSetWrongWay::hazard_noise_in_errors` (true by default) adds the calibration's noise to the errors of the wrong-way CVA, DVA and each subset's rows, and without a CSA each trade's Euler share comes with its own noise (`ExposureProgram.TheWrongWayRiskOfTheNettingSetIsThatOfTheReport`, both settings). On the card the survivals are rebuilt from the exponents the calibration kept, the backward pass runs date by date over every card's paths, and each date's multipliers are one fold on card 0 in fixed card and block order, mirrored to the others without a host synchronisation: the same bits on one card or two, within 1e-15 relative of the CPU (`GpuExposureTest.TheWrongWayRiskOnTheDeviceIsTheCpus`). The memory it adds is (m + 3) values per noisy sum and path, refused (`GpuUnavailable`) past half of what is free.

**Not covered.** At the time, the API's route: since done (#281 step 7).

### § #281 step 6 — the regulatory capital and the KVA in the reduction, on the card (2026-12-21)

**Problem.** The KVA (Gregory, *The xVA Challenge*, §19, `gregory-2020-xva-challenge`: the cost of holding E[K(t)] over the life of the trades) needs the EAD of every path at every date: `projected_capital()` reads the cube of V - C, then once more per batch of paths for the error. Every `/xva` request asks for it, so none could leave the cube.

**Design.** `NettingSetRequest::capital` (`NettingSetCapital`: the `CapitalInputs`, whether each option's delta follows the path, the weights k_r of Σ_r k_r E[D K](t_r)).

- *SA-CCR.* EAD = α (RC + multiplier × AddOn) (CRE52.1). The add-on of the linear trades and of the options read at today's moneyness is the same on every path: `sa_ccr_path_table()` computes it once per reporting date on the host (`CapitalPathTable`). What moves with the path is V - C and the supervisory delta of a European option at its own moneyness (#154 B5), P = K + side × V / A up to the expiry (`program_underlying_price()`), and, after it, whether the swap it exercised into is there. `capital_path_ead()` puts them together and is written once for host and device (`risk/capital_path.hpp`, `risk/regulatory/sa_ccr_path.hpp`), `projected_capital()` included. The kernel writes D EAD per date and the path's weighted sum; the initial margin of the path (`margin_model`) counts as NICA.
- *Internal models method.* The EAD is 1.4 × Effective EPE (CRE53), a function of the expected exposures the launch reduces anyway: no kernel work.
- *Errors.* By batch means over the batches `xva_report()` uses (`error_batches()`, consecutive paths). `batch_sum_kernel` sums each batch cut at the logical blocks, a fixed tree per piece, folded in path order: the same bits for any launch size and one card or two. The same sums give the EPE and the Effective EPE their errors, which the reduction left at zero before.

**Oracle.** `CapitalReduction.*`: the path table against `projected_capital()` at 1e-12, then `simulate_netting_set` against `xva_report` at 1e-9, open, under a CSA and under a dynamic initial margin, by both methods, errors included. `GpuExposureTest.TheCapitalOfEveryPathIsTheCpus`: card against CPU at the price tolerance, the same bits over several launches and on one card or two, every other figure of the launch unchanged to the bit. compute-sanitizer: memcheck clean on that test; racecheck, which takes too long on it, clean on a one-swap request of the API under a CSA with wrong-way risk (step 7), which runs the same kernels.

**Measured** (`qm_gpu_exposure_bench`, both cards idle, ten trades of which two swaptions, CSA, 198 dates, 50 000 paths, contributions and running costs in the same launch):

| | time |
|---|---|
| cube from one V100, then `xva_report` on 16 threads | 14.13 s (report 13.12 s) |
| reduced on one V100, without / with the capital | 0.102 s / 0.105 s |
| reduced on two V100, without / with the capital | 0.072 s / 0.077 s |

The KVA differs from the report's by 1.6e-15 relative, its error by 1.3e-11 (a difference of batch means). The CVA of the bench keeps its bits.

### § #281 step 7 — the API's requests on the card (2026-12-21)

**Route.** `xva_netting_set` (`bindings/python/bind_xva.cpp`) asks `reduced_xva_report()` (`engines/xva/netting_set_report.hpp`) first, for the netting set, for the same paths without the CSA (on the collateralised grid, the lagged dates kept) and for the historical scenarios. It is one route for the whole request: if any of the three cannot be reduced, everything is read off the cube as before. The response says which with `evaluation` (`reduction` or `cube`) and `evaluation_reason`, shown on the page next to the device's reason.

| goes through the reduction | stays on the cube, and what the reason says |
|---|---|
| swaps, European and (since step 5) Bermudan swaptions and fixed cash flows in one currency; with or without a CSA, either treatment of the margin period's flows; (since step 8) initial margin by regression or SIMM; wrong-way risk; SA-CCR or the internal models method; the historical profiles | a scripted trade; a second currency or a share; the CPU requested; no card, or not enough of its memory |

*Initial margin* (on the card since step 8) was not a matter of memory: the report fits the margin on its own paths, and once more for each of the 2K subsets of the trades' shares. The reduction takes a model fitted on a pilot, another estimate of the same margin: the bench's CVA moves from -10 133.54 to -10 151.60, less than one standard error (25.5) but far beyond the tolerance of this step.

**What the reduction was missing.** The unilateral CVA with its error (`unilateral_weights`: one more sum over the positive parts), the trades' values today, the rule of thumb (`cva_rule_of_thumb()`, shared with the report), and a way to ask for the card or nothing (`device_only`): the CPU's own reduction would draw a cube per report where the old route draws one.

**Oracle.** Every field of `XvaReport` is compared, errors, PFE, quantiles and contributions included, at 1e-9 (`expect_same_report()`): `NettingSetReport.TheReportOfTheReductionIsTheReportOfTheCube` on the CPU and `GpuExposureTest.TheReportReducedOnTheDeviceIsTheReportOfTheCpusCube` (card against the CPU's cube, then two cards against one with a tolerance of zero), seven cases. `test_the_figures_reduced_on_the_card_are_those_of_the_cube` compares every number of the JSON response between `device: "cpu"` and `auto`, and two runs of `auto` to the bit. The replay's tolerance is 1e-12 relative on its six figures, which the two routes meet.

**Measured** (the library call of the API, ten trades of which two swaptions, SA-CCR, historical scenarios, both cards idle, best of six; before: the cube's route in one run of the previously installed module, same CVA and KVA to the ten digits printed):

| | 10 000 paths | 50 000 paths |
|---|---|---|
| no CSA | 2.85 → 0.11 s | 15.2 → 0.37 s |
| CSA | 9.07 → 0.26 s | 47.0 → 0.74 s |
| CSA and wrong-way risk | 25.3 → 0.48 s | 120.6 → 1.09 s |

### § #281 step 5 — the Bermudans on the card (2026-12-21)

**What the kernel evaluates.** A Bermudan is a regression of its value while it is held and, on each exercise date, the swap it enters into. `HullWhiteBermudanValue::compile()` now writes both in the flat program: the swaps as trades of `ExposureProgram::entered`, the fitted buckets as the plain arrays the initial margin already used on the card (`utils/bucketed_table.hpp`, one evaluation for the host, the kernel, the margin and the Bermudan). `program_exercised()` reads Longstaff and Schwartz's rule once a path and returns the exercise date, not a yes or no; the kernels do not know what a Bermudan is. Physical and cash settlement, both measures, every reduction of steps 1 to 7.

**What stays on the host.** The pilot and its fit: they give the same regressions whichever device runs the paths, so the device moves no figure. A fit is kept as long as the grid, the pilot's paths, its seed, its dispersion and the measure are the same: the netting set with and without its CSA is fitted once.

**What stays on the cube.** A scripted trade: its regressors are the script's variables, which only a replay of the script on each path gives. The reason says so. The adjoint (`xva_risks`) refuses a scripted trade; Bermudans have been differentiated since #154 X8-A1.

**Oracle.** `ExposureProgram.ABermudanFittedOnItsPilotGivesItsOwnValuesAndCashFlows` (the program against the trade), `AnEngineUsedAgainGivesTheFiguresOfAFreshOne` (the fit kept, to the bit) and `GpuExposureTest.TheBermudansOnTheDeviceAreTheCpus`: values and flows of the cube at 1e-12, then the whole `XvaReport` at 1e-9 on five cases, two cards against one with a tolerance of zero.

**Measured** (step 7's ten trades and a Bermudan 1y into 9y; the library call of the API, two cards, best of three, a load of about 15 on the server; before: one run of the previously installed module, same CVA and KVA to the twelve digits printed):

| | 10 000 paths | 50 000 paths |
|---|---|---|
| no CSA | 4.33 → 1.48 s | 25.1 → 8.2 s |
| CSA | 10.9 → 2.96 s | 61.8 → 16.0 s |
| CSA and wrong-way risk | 23.2 → 3.21 s | not timed before → 17.0 s |

What is left is the pilot, four paths for each path of the run (200 000 at 50 000) and fitted twice, under the pricing measure and under the historical one: moving it to the card is the rest of G4.

### § #281 step 4, end — SIMM per path on the card (2026-12-21)

**What the kernel computes.** `simm_kernel` reads the states the cube's launch has just left on the device and gives the SIMM of the trades taken together, per path and date: `program_simm()` (`engines/xva/simm_program.hpp`) sends each bond of a trade to its own maturity, which the program's sources already held, and an option's vega to the normal volatility its price implies. The SIMM formulas (`risk/simm_math.hpp`) and the Bachelier inversion (`engines/analytic/bachelier.hpp`) are written once, called by the CPU and the kernel; the parameters go to the device as one plain struct built from the data file. It is a kernel of its own, so a cube without SIMM is what it was, to the bit.

**Tolerance.** SIMM is made of risks, and is held to the risks' tolerance (1e-10 of the largest). Swaps alone agree to 1.6e-15. With swaptions the worst gap is 2e-12: the volatility is implied by a time value, the price less the intrinsic value, and 1 + d² multiplies the rounding of a price which is a sum of bonds of the size of the notional.

**Oracle.** `ExposureProgram.TheSimmOfTheProgramIsThatOfTheTradesSensitivities` (against each trade's `sensitivities()`), `GpuExposureTest.TheSimmOfEveryPathOnTheDeviceIsTheCpus` (the CPU's SIMM, one launch or several and one card or two to the bit, then the whole report under that margin at 1e-9), `test_the_simm_of_every_path_on_the_card_is_the_cpus` (the API's figures).

**Measured** (`qm_gpu_exposure_bench`, 10 trades, 198 dates, 50 000 paths, a load of about 30 on the server): the simulation with SIMM 2.87 s on 16 threads, 0.51 s on one V100, 0.41 s on two, of which SIMM itself 1.69, 0.07 and 0.05 s.

**What it does not change.** The API's response time under SIMM. Ten trades under a CSA at 10 000 paths, three pairs of runs under the same load: 8.5 to 11.3 s with the CPU's cube, 8.2 to 10.8 s with the card's, which is the noise. Almost all of it is `xva_report()` on the host, which fits a regression margin for each of the 2K subsets of the trades' shares (B4). Reading that report off the card needs each subset's margin there: done in step 8.

### § #281 step 8 — the initial margin's report on the card (2026-12-27)

**Problem.** A request with initial margin was the last one in a single currency still read off the cube. The report fits a regression margin on its own paths, once for the netting set and once for each of the 2K subsets of the trades' shares, then takes the noise of each fit into the errors. Step 7 left it there because a margin fitted on a pilot is another estimate, away from the report's by more than its tolerance.

**What the card computes.** The same fit, on the same paths.

- *Fit.* For each subset and date: the value at the start of the margin period and the move over the period, sorted by value, cut into the CPU's buckets (`bucket_plan()`, written once), then the sums of powers a polynomial needs. The host solves the small systems (`risk/initial_margin_fit.hpp`), and the card evaluates the fit where the report asks for it.
- *Rank rule.* Normal equations square the condition of the basis. When a pivot falls under 1e-3 of the first, the bucket's rows go to the host and the CPU's own pivoted QR fits them, with its rank rule. Everything else stays on the card.
- *Noise.* The influence of each path on the fitted margin (#154 P1) is written with the CPU's formula (`margin_noise_coefficients()`, shared), so the errors of the CVA, the MVA and the margin's profiles are the report's.
- *Two cards.* They share the dates, not the paths: each draws every path and fits its own dates. The buckets are then the same whatever the number of cards.
- *SIMM.* By regression anchored on today's SIMM, or on every path, for the netting set and each subset, both sides of the margin (§ #824).

**What stays on the cube.** A scripted trade, a second currency or a share, the CPU requested, no card or not enough of its memory. `reduction_obstacle()` is gone with the case it named.

**Oracle.** `margin_report_cases()`: nine cases (regression alone, with today's amounts given, with six cubics, the flows of the margin period paid, wrong-way risk, two trades, anchored on SIMM, SIMM on every path with and without wrong-way risk), every field of the report against the CPU's cube at 1e-9, then two cards against one with a tolerance of zero. `AMarginPeriodPastTheHorizonIsReducedAsTheCube`: a book that ends within the margin period, where nothing is regressed. `test_the_initial_margin_reduced_on_the_card_is_the_cubes` compares every number of the JSON response on eight requests. compute-sanitizer: memcheck clean on two ten-trade requests of the API (regression margin; SIMM with wrong-way risk).

**The fit on an option worth almost nothing** (#899, 2026-12-27). An option alone, days before its expiry, is worth less than 1e-6 on a thousand paths out of 4,873. With several buckets the fit met rounding digits twice there: the buckets ranked those paths on them, and where every move of a bucket is its own drift the fitted variance was zero to rounding, whose sign chose between that zero and the average variance of the date. Between two cubes equal to 1.5e-8, 985 paths of one date had margins up to 1.9e5 apart (six cubics, seed 2026). Now, in `BucketedRegressionDesign` and in the card's fit alike:

- a value below 1e-10 of the date's root mean square is worth nothing (`kWorthless`). When a cut would fall among such values they make one bucket, fitted by its mean (`bucket_plan()`), which the other paths never join, however few: eight live paths of 4,873 pooled with them gave each worthless path a margin of 1,500 (`InitialMargin.TheFewPathsWorthSomethingDoNotMarginTheOthers`);
- a bucket whose mean squared residual is below the square of that floor has the floor for standard deviation: its margin is its drift.

Margins then agree within 1e-4 on amounts of 5e5 under the same noise (`InitialMargin.RoundingNoiseOnAnOptionWorthNothingDoesNotMoveItsMargin`, four seeds, six cubics and four quadratics). **Figures that move**: the stand-alone CVA of a swaption under several buckets (test book, 4,873 paths, seeds 2026, 1, 2 and 3, four quadratics and six cubics):

| | sold swaption | bought swaption |
|---|---|---|
| CSA of `margin_report_cases()`, against before | larger by 23 to 33 % | smaller by 0.1 to 1.1 % |
| CSA of the test above (no threshold, no minimum transfer), against before | smaller by 0.9 to 1.9 % | smaller by 1.9 to 6.2 % |
| the two settings apart under the first CSA, before → now | 5.1 to 6.1 → 0.4 to 0.9 % | 1.4 to 1.9 → 0.6 to 1.1 % |

**Figures that do not**: the netting set's CVA and MVA and the swaps' in the same runs, and everything under one bucket, the margin's default and the site's, to the bit. The six-cubics case of `margin_report_cases()` holds that swaption again. **What is left**: the floor follows the date's own values, so noise of a fixed size still ranks paths on a date where the whole trade is worth little. With 1.5e-8 of noise on a payer swaption struck 5.5 to 6.5 % above par, margins move by up to 1,700, on largest margins of 3e3 to 2e5; with noise in proportion to the values (1e-12), by less than 1e-5.

**Measured** (the library call of the API, ten trades of which two swaptions, SA-CCR, historical scenarios, CSA; best of three warm runs on two cards, a load of about 8 on the server. Before: the module of 987b164a, the card's cube then the report on 16 threads, one or two runs. Under the regression margin the CVA, MVA and KVA are the same to the eight decimals printed; under SIMM the two versions differ by § #824's two-sided margin, so the figures were compared with this version's own CPU route, same eight decimals)

| | 10 000 paths | 50 000 paths |
|---|---|---|
| regression margin | 7.83 → 0.30 s | 51.2 → 0.73 s |
| SIMM on every path | 7.68 → 0.32 s | 50.9 → 0.84 s |
| SIMM and wrong-way risk | 16.0 → 0.49 s | 101.7 → 1.08 s |

### § #824 — The margin posted is not the margin received (2026-12-22)

**The defect.** SIMM was computed once per path, from the bank's sensitivities, and used for the margin the bank collects and for the one it posts. ISDA's *SIMM Governance Framework* states the rule: each party applies the methodology "to the calculation of the SIMM margin they collect from the other", and symmetry means the same approach, not "that the same margin amount be collected". The margin we post is the SIMM of the counterparty's sensitivities, which are ours with the sign changed.

**What differs.** Delta (§7) and vega (§10) are square roots of quadratic forms and concentration factors in |Σ s|: even in the sensitivities. Curvature (§11) is not: θ = min(Σ CVR / Σ|CVR|, 0) and max(Σ CVR + λK, 0) both read the sign of Σ CVR. The holder of an option gains more than it loses in a large move; what the holder collects must cover that gain, and its curvature is charged; what the writer collects covers the holder's loss, which the premium bounds, and its curvature is zero. `simm::two_sided_margin_of` computes both from one set of sums: the second side costs one more λ, not one more SIMM.

**Independent check** (a separate Python calculation: Bachelier prices on the bootstrapped curve, every sensitivity by bump and full repricing, 10 million, 1y into 10y at the money, quotes of 30 September 2026):

| Book | Received, engine | Received, bumps | Posted, engine | Posted, bumps | 99 % gain in 10 days | 99 % loss |
|---|---|---|---|---|---|---|
| 10y payer swap | 487,708 | 487,708 | 487,708 | 487,708 | 379,000 | 396,000 |
| bought swaption | 359,854 | 358,777 | 287,910 | 286,833 | 204,000 | 145,000 |
| sold swaption | 287,910 | 286,833 | 359,854 | 358,777 | 145,000 | 200,000 |

The gap of 0.3 % is the delta: Hull-White's distribution is not exactly normal. The last two columns reprice the trade after a ten-day normal move of rates, volatility unchanged: they show which side needs the larger margin, not its level (SIMM's weights come from a period of stress).

**Who reads which side.** Gregory's signs, as everywhere in this document.

| Figure | Side | Why |
|---|---|---|
| EE, EPE, PFE, Effective EPE, historical PFE | received | our loss if the counterparty defaults is what its margin does not cover |
| CVA, bilateral, unilateral, under wrong-way risk; stand-alone and incremental CVA of the trades | received | same |
| SA-CCR EAD (NICA), EAD of the internal model, KVA | received | the capital is on our exposure; the margin we post is segregated and adds nothing |
| ENE, DVA, also under wrong-way risk | posted | the counterparty's loss is what our margin does not cover |
| MVA and its error | posted | it is the bank that funds what it posts |
| FCA, FBA, ColVA | neither | initial margin is segregated: it funds nothing and earns nothing here |
| Hazard rate of wrong-way risk | neither | it reads the value before margin |
| Sensitivities by AAD (`xva_risks`, `cross_currency_xva_risks`) | neither | they refuse initial margin, as before |

**The regression margin** (§14.9) is |μ| + zσ, a bound on both sides of the move: one amount, unchanged. When it is anchored on today's SIMM (`RegressionOnSimm`, the historical profile, the trades' shares) it now has two anchors, `DimSettings::im_today` and `im_today_posted`. A margin of today entered by hand (`initial_margin_today`) is one figure and still anchors both sides. Two currencies use the regression alone.

**Results** (quotes of 30 September 2026, 5,000 paths, zero thresholds, ten-day margin period of risk, 50 bp of funding spread, BBB counterparty, A own rating; before § #825, which moves the books with options):

| Book | IM received | IM posted | CVA | DVA | FVA | MVA | KVA | Total |
|---|---|---|---|---|---|---|---|---|
| 10y payer swap (the page's default book) | 487,708 | 487,708 | −3.28 | 2.30 | −23 | −9,596 | −2,674 | −12,295 |
| bought swaption | 359,854 | 359,854 → 287,910 | −1.86 | 1.03 | −25 | −5,858 → −5,511 | −1,664 | −7,548 → −7,201 |
| sold swaption | 287,910 | 287,910 → 359,854 | −1.48 | 2.05 → 1.29 | 25 | −5,511 → −5,858 | −1,728 | −7,213 → −7,561 |
| balanced book | 146,537 | 146,537 → 122,723 | −0.91 | 0.48 → 0.49 | −19 | −3,752 → −3,519 | −883 | −4,655 → −4,422 |

Swaps alone, and the books under the regression margin, do not move by a bit; nor do CVA, KVA, EPE and PFE anywhere. The MVA of a sold swaption was 6 % too small in size, that of a bought one 6 % too large: each took the other's, which is the symmetry one expects. Only the option's first year differs, since after the exercise both sides hold a swap. DVA under initial margin is a few units, so its large relative move on a sold option (2.05 → 1.29) carries no money.

**Tests.** The margin posted on a book is the margin received on the opposite book: on one set of sensitivities, to the bit (`tests/testSimm.cpp`), on every path (`SimmPaths.TheMarginPostedOnABookIsTheMarginReceivedOnTheOppositeBook`) and through the report, whose DVA is then the counterparty's CVA (`XvaReport.TheMarginPostedIsWhatTheCounterpartysReportReceives`); swaps alone give one amount; a bought option receives at least what it posts; each figure reads its own side (`EachFigureReadsItsOwnSideOfTheMargin`); CPU against GPU, cube and netting-set kernels. Each place of the fix was removed in turn, ten in all (posted taken for received in the report, in the CPU engine and in the kernel; MVA, DVA or capital on the wrong side; one anchor for both), and at least one test failed each time.

**Cost.** Below what this server can measure, with other work running on it. `qm.xva_netting_set` on one thread, 1,000 paths, best CPU time of five interleaved rounds, before and after: swap 233 and 229 ms, bought swaption 604 and 472 ms, balanced book 1,691 and 1,293 ms; the gaps between rounds of the same build are larger than those. SIMM alone (`qm_gpu_exposure_bench`, 10 trades, 198 dates, 20,000 paths, time with SIMM less time without, one round, the second being disturbed): 0.93 s before and 0.85 s after on 16 threads, 0.07 and 0.09 s on one V100, 0.03 and 0.04 s on two. Memory: one more matrix of doubles, paths × dates, on the host and per launch on the card.

**Records already in the audit trail.** An `xva.valuation` record holds CVA, DVA, EPE and peak PFE. For a netting set with options under SIMM, they may differ from what the engine gives now: the DVA was computed under the wrong margin (#824), and § #825 changes the curvature of the side it charges (all four figures of a book that buys options, the DVA alone of one that sells them). The engine has no switch to bring either defect back. The replay gives both figures of those that moved and says why in `limits`; its outcome is `drifted_code` if the market inputs are the same, `drifted_inputs` if they changed too, as that is read first. New records under initial margin carry the scheme "exact, two-sided margin at standard expiries", which tells them apart. To reproduce an old figure exactly, run the commit the record names.

### § #825 — The curvature is scaled at the standard expiries (2026-12-27)

**The defect.** SIMM's curvature multiplies a vega by SF(t) = ½ min(1, 14 days / t). The engine took t at the option's own expiry, then shared the product between the two standard expiries around it. The text defines the vega risk at the standard expiries, so a CRIF row carries only those: the vega must be shared first, and each share scaled at the expiry it sits on. SF is convex beyond 14 days, so the first order gives the smaller curvature: −22 % at 45 days, −12 % at 9 months, −6 % at 4 years, nothing at a standard expiry (WP 38, B13).

**The fix.** `simm::add_vega` shares the vega and scales each share with `MarginTable::vertex_scale`, computed once per version. CPU and card read the same function. The delta and the vega margin do not move.

**What changes** (quotes of 30 September 2026, 5,000 paths, the setting of § #824's table; "before" is the engine with neither #824 nor #825):

| Book | MVA, before | with #824 | with both | KVA, before | with both | Unilateral CVA, before | with both |
|---|---|---|---|---|---|---|---|
| bought swaption (1y into 10y, 10 million) | −5,858 | −5,511 | −5,511 | −1,664 | −1,654 | −1.99 | −1.97 |
| sold swaption | −5,511 | −5,858 | −5,896 | −1,728 | −1,728 | −1.54 | −1.54 |
| balanced book | −3,752 | −3,519 | −3,519 | −883 | −881 | −0.99 | −0.98 |

The margin of today is the one of § #824's table: the option expires in one year, a standard expiry. The curvature moves on the later dates of the profile, as the expiry falls between two of them, and only for the side the curvature charges: received on a bought option (CVA, KVA), posted on a sold one (MVA). Swaps have no curvature and do not move.

**Memory.** The second margin (#824) is one more matrix under the engine's limit of 4 GiB. By calculation, not measured: at 50,000 paths and 400 dates, a netting set under SIMM may hold 11 trades instead of 12 when their cash flows are kept (23 instead of 24 otherwise).

**Tests.** `SimmPortfolio.AnOptionBetweenTwoTenorsHasTheCurvatureOfItsRows`: random books of options at any expiry, given to the engine and as CRIF rows to `simm_portfolio`, agree on both sides and under both versions; at 45 days the curvature is the one worked out by hand. `Simm.TheFiguresOfABookUnderTheFirstVersion` holds the figure of a separate Python calculation. Both were seen to fail with the former order.

### § #896 — The hazard of wrong-way risk reprices the CDS (2026-12-27)

**The defect.** a(t) was solved so that the plain mean of the paths' survival was S(t). The paths are drawn under the measure of the last date, where the mean of a survival prices nothing: with b > 0 on a payer swap the paths that default are those of high rates, whose discount weights are not the average ones. §14.9 recorded the gap as second order. It is not: the CDS the site reads the counterparty's hazard from came back off its quote (first table).

**The condition now.** With D_i the path's discount weight at t_i, a_i solves

  mean_p D_i q_i / mean_p D_i q_{i−1} = S(t_i) / S(t_{i−1}).

The protection of the period (t_{i−1}, t_i] settled at t_i is worth E[D_i (q_{i−1} − q_i)] and its premium E[D_i q_i]: the ratio fixes the spread of the period's CDS. A CDS over several periods has the mean of these spreads weighted by the risky annuity, so with the flat hazard the site reads from a rating's spread it is repriced (to 1e-6, the steps of the grid being unequal); with a term structure of hazards, to within the weights. The condition holds only ratios of discounted means, so it does not depend on the measure of the simulation. No request measured lost its solution: AAA and BBB counterparties, b = ±10 and ±30, with and without a CSA, 1,000 and 20,000 paths.

**The alternative, not taken.** The ticket proposed the risky bond, mean_p D_i q_i = S(t_i) mean_p D_i, which §14.9 had set aside. Measured on this engine:

- it still misses the CDS: the survivors of b > 0 are the paths of low rates, their bond decays more slowly than P S, and the hazard is raised to make up for it;
- it has no solution on some requests of the page, whose grid has dates a day apart: 1,000 paths, balanced book, ten-day CSA, AAA counterparty, at b = ±10, the page's own scenario; at b = ±30, also for BBB. It is noise: on so few paths the covariance of the survival with the discounting moves from one day to the next by more than the default probability of the day. At 20,000 paths every request measured has a solution.

A bond with recovery holds both legs, so no single rule reprices every credit instrument once default and rates depend on each other. The CDS is the one the site's hazard is read from.

Spread of a CDS on the scenarios, quote at b = 0 of 120.2 bp, lgd 60 %, flat hazard of 2 %, book of `testWrongWayRisk.cpp` (10,000 paths), five and ten years:

| b | Plain mean, before | Risky bond | CDS of each period, now |
|---|---|---|---|
| −0.2 | 105.1 / 108.3 | 115.8 / 109.4 | 120.2 / 120.2 |
| +0.1 | 128.4 / 127.0 | 122.2 / 126.0 | 120.2 / 120.2 |
| +0.2 | 135.0 / 132.3 | 123.9 / 130.2 | 120.2 / 120.2 |

**What moves** (market of 24 December 2026, 50,000 paths, BBB counterparty, b quoted for 10 million; b = 0 does not move):

| Book | b | CVA before | Risky bond | CVA now | Change |
|---|---|---|---|---|---|
| 10-year payer swap | −10 | −7,736 | −7,762 | −8,431 | +9.0 % |
| 10-year payer swap | 10 | −73,362 | −71,237 | −67,719 | −7.7 % |
| 10-year payer swap | 20 | −109,931 | −105,277 | −97,807 | −11.0 % |
| 10-year payer swap, ten-day CSA | −10 | −3,261 | −3,397 | −3,567 | +9.4 % |
| 10-year payer swap, ten-day CSA | 10 | −3,689 | −3,535 | −3,405 | −7.7 % |
| 10-year payer swap, ten-day CSA | 20 | −3,981 | −3,700 | −3,485 | −12.5 % |
| balanced book | −10 | −12,680 | −12,807 | −13,015 | +2.6 % |
| balanced book | 10 | −33,374 | −32,871 | −32,084 | −3.9 % |
| balanced book | 20 | −50,776 | −49,164 | −46,795 | −7.8 % |
| balanced book, ten-day CSA | −10 | −1,005 | −1,017 | −1,034 | +2.9 % |
| balanced book, ten-day CSA | 10 | −1,338 | −1,311 | −1,285 | −4.0 % |
| balanced book, ten-day CSA | 20 | −1,634 | −1,559 | −1,494 | −8.6 % |

One standard error is 0.1 to 0.7 % of the CVA. The DVA moves by less than 2.5 %. The table of ratios in §14.9 was measured under the old condition.

**The errors.** The constraint's share on path p is y_i D_i (q_i − ρ_i q_{i−1}), ρ_i = S(t_i) / S(t_{i−1}), in place of y_i (q_i − S(t_i)) (§ « #154 C4 »); the rest of the backward pass is unchanged. Held to the dispersion between seeds by the same test.

**Card.** The calibration keeps each path's discount weight at every date (one more matrix of n × paths doubles, counted in the memory check), its passes sum D_i q in place of q, and the backward pass takes the new share. Same search, same bracket.

**Tests.** `WrongWayRisk.TheCdsOfEveryPeriodIsRepricedWhateverB`, `TheQuotedCdsIsRepricedUnderWrongWayRisk` (both fail with the old rule and with the risky bond), `AHazardIsFoundOnShortPeriodsForAGoodName` (fails with the risky bond).

**Records already in the audit trail.** An `xva.valuation` recorded under a wrong-way scenario holds the old CVA; its replay says so. A record without one is not concerned.

### § #154 C2 — A hazard that follows the level of rates (2026-12-28)

**Why.** With λ = exp(a(t) + b V(t)) (§14.9), b > 0 is wrong-way for whoever trades: a payer and a receiver swap with the same name both cost more. That describes the trades, not the name. « This borrower suffers when rates rise » is one statement about one name, wrong-way for a payer swap and right-way for a receiver. In Hull & White (2012) the hazard is a function of a variable the simulation generates, and the portfolio's value is the case they work out; here is the other one.

**The model.**

  λ(t) = exp(a(t) + b V(t) + c R(t)),

R(t) the zero-coupon rate of the domestic curve in the scenario over the next τ years, continuously compounded: −ln P(t, t + τ) / τ. c is per unit of rate: 100 bp more multiply the hazard by exp(0.01 c), 1.65 at c = 50. a(t) is solved as before, on the CDS of each period (§ « #896 »), so it absorbs whatever part of R is known today, and only the dispersion of R moves the CVA. The two dependences add up when both are given.

- *The tenor* only sets the unit. With one factor R is a line of the state, of slope G(t, t + τ) / τ, the same at every date: another τ with c rescaled gives the same survivals.
- *The survival is the name's.* With b = 0 each path has one survival whatever is netted. The trades' stand-alone and incremental CVA then read the netting set's, solved once instead of 2K times, and without a CSA the marginal shares are the exact derivatives of the CVA with respect to each trade's weight; under b V they hold the hazard fixed (§ « #154 C4 »).
- *Which rate.* In a set with two currencies, the domestic one. A name that follows the foreign rate is not covered.

**Where.** `ExposureSimulationSettings::rate_level_tenor` keeps R on every path and date (`ExposurePaths::rate_level`, one matrix more), in both engines; `XvaInputs::wrong_way_rates` is c; `HazardDrivers` holds b and c for `wrong_way_survival()`. It reaches what b does: the CVA, the DVA, the trades' shares and their errors, and every adjustment with `wrong_way_everywhere` (§14.28). Off by default. Three trades, with and without CSA and margin, b = 0, 0.1 and −0.05: the 420 figures compared and their errors are the same to the last bit as before the change.

**Measured** (`benchmarks/wrong_way_rates_study.cpp`, output in `benchmarks/results/2026-12-28-154-wrong-way-rates.txt`: 20,000 paths, 10 M a trade, flat 3 % curve, a = 3 %, σ = 1 %, flat hazard of 2 %, LGD 60 %, a bank that never defaults, τ = 5 years). Ratio of the CVA to the independent one:

| Book | independent CVA | c = -100 | c = -50 | c = 50 | c = 100 | b = -10 / 10 M | b = 10 / 10 M |
|---|---|---|---|---|---|---|---|
| 10Y payer | -22306 ± 208 | 0.10 | 0.32 | 2.27 | 3.43 | 0.31 | 2.15 |
| 10Y receiver | -33176 ± 228 | 3.12 | 2.13 | 0.35 | 0.12 | 0.37 | 2.20 |
| payer 10Y, receiver 5Y | -19055 ± 173 | 0.09 | 0.31 | 2.28 | 3.35 | 0.42 | 1.86 |
| 10Y payer, ten-day CSA | -3776 ± 3 | 1.03 | 1.03 | 0.99 | 1.00 | 1.01 | 1.00 |
| 10Y receiver, ten-day CSA | -3815 ± 3 | 1.13 | 1.05 | 0.97 | 0.93 | 0.93 | 1.11 |
| payer 10Y, receiver 5Y, ten-day CSA | -2595 ± 2 | 1.04 | 1.04 | 0.98 | 1.00 | 1.02 | 0.99 |

The standard error of a CVA is 1.3 % of it at most. The sign of c separates the payer from the receiver, where b = 10 per 10 M doubles both. Under a CSA the effect nearly disappears on these swaps, as with b: the exposure is the move of ten days, not a level (§14.23 is the scenario for that). **Not with options**, whose ten-day move depends on where rates are. CVA over the independent one on the demo portfolios of the API, default CSA, test market, 2000 paths (`api/tests/test_xva.py` holds two of them):

| Portfolio | `wrong_way_rates` = 0.5 (c = 50) | -0.5 | `wrong_way_risk` = 10 |
|---|---|---|---|
| single_swap | 0.98 | 1.08 | 0.99 |
| balanced | 1.35 | 0.70 | 1.16 |
| bought_swaption | 1.29 | 0.74 | 1.35 |
| bermudan | 1.46 | 0.55 | 1.28 |
| cancellable | 1.52 | 0.54 | 1.39 |

**Checked** (`tests/testWrongWayRates.cpp`): R reprices today's bonds, E[D(t) exp(−R τ)] = P(0, t + τ), in both engines, and the rest of the cube is the same to the bit; the CDS of every period repriced; two known flows of opposite signs against a quadrature on the state that reads no path (CVA, DVA, unilateral CVA, FCA, FBA; c = ±60, and c with b; both sides); c = 0 to the bit and c → 0; the errors against the dispersion of 24 seeds. Mutations: the sign of c and the rate of the previous date fail the quadrature; leaving out the noise of a(t) fails the seeds.

**Refused by name**: a cube that did not keep R; a jump at default with it (its compensator is a function of time because the hazard is); the reduction on the card (`reduction_obstacle()`), so such a report takes the cube.

**The API.** `wrong_way_rates` on `/api/xva/netting-set` and `/api/xva/portfolio`, per percentage point of the 5-year zero rate: 0.5 is c = 50. Default 0, bounds ±1.5, refused with `jump_at_default`. It adds to `wrong_way_risk`, is recorded in the audit event and replayed, and brings its own paragraph of methodology only when it is asked for. The page does not send it: no figure of the site moves.

**Added after the review.** A report asked of a reduction refuses the option by itself (`xva_report(NettingSetExposure, …)`), where it would have read b alone. The incremental CVA of an only trade against an independent amount the bank posted is checked with b and c. The 24 seeds also hold the errors of the unilateral CVA, FCA and FBA; leaving out the noise of a(t) fails the unilateral CVA there, not the two funding costs, whose share of that noise is too small for the band.

**Left.** The page. The value of c: it is a scenario, not an estimate (C6). The bank's own hazard on rates, although one rise in rates would touch both names. The reduction on the card. A test that the card's cube carries the same R is written (`GpuExposureTest.TheLevelOfRatesComesWithTheDevicesCube`); no CI runs it.

### § #154 S1 — SIMM on every path with a Bermudan (2026-12-28)

**What was missing.** The engine knew a Bermudan's value as a function of the state, not what it owes to each point of the curve, and refused SIMM for a netting set that held one. Neither route named in §20 (adjoint through the regression, regression of the sensitivities) is taken: since #946 the value is on nodes, and so can its sensitivities be, with no noise.

**The curve.** The value is a sum over the bonds of the swaps the rights enter into,

  V(t, x) = Σ_k Σ_j c_kj P(t, T_j) Q^{T_j}(exercised on the k-th right | x),

and each term is the sensitivity to the relative move of P(t, T_j): at an optimal boundary both decisions are worth the same, so moving it changes nothing at first order. It is the European's decomposition (§14.10) over several dates. `BermudanSensitivities` (`engines/xva/bermudan_sensitivities.hpp`) takes the terms back from right to right: closed forms where the right is exercised, Gauss-Legendre against the exact Gaussian transition where it is not, on panels that cross neither the boundary nor an edge of the table. One table per date of the grid, degree 6 on cells graded around the boundaries; a state outside the table is computed directly.

**The volatility.** For the variance ν of the state between t and e, P(e, T) = P(t, T) / P(t, e) exp(−G z − ½ G² ν), z ~ N(0, ν) under the e-forward measure, so a relative move of the volatility over (t, e] moves V by

  P(t, e) E^e[Σ_j A_j(e) (−G_j z − G_j² ν)],

A_j(e) the terms at e: only first derivatives, nothing to regularise at the boundary. That is one sensitivity per interval between rights. SIMM wants them by expiry (§10c), and ISDA's *Risk Data Standards* v1.36 give a Bermudan's vega by expiry and tenor of the swaptions. They are taken to the European swaptions on the same rights, whose relative move is the mean of the intervals' weighted by their shares of its variance: a triangular system, solved in closed form. The vegas add up to the sensitivity to the whole volatility.

**Convention.** The vega is to a relative move of the Hull-White volatility; the European's is Bachelier's at the implied normal volatility. With one right they agree within 2 %, and the deltas to 1e-9.

**Tests** (`tests/testSimmBermudan.cpp`; payer, receiver, 1 % in and out of the money, 2 % volatility with a negative reversion, 20 years, quarterly rights). The terms add up to the lattice's value at any date and state; the deltas are those of a bumped curve and the lattice, to 0.2 % of the largest; the sum of the vegas that of a bumped volatility, to 0.2 %; their split that of a brute-force double sum with two volatilities, to 0.5 %; on a path, the SIMM is that of what is left of the trade priced afresh on the scenario's curve, to 0.2 %, before and after exercise, settled either way.

**Figures** (`benchmarks/bermudan_simm.cpp`, output in `benchmarks/results/2026-12-28-154-bermudan-simm.txt`: synthetic curve near 4 %, a = 3 %, σ = 1 %, notional 10 M, 5,000 paths; margin received):

| Book | Today, regression | Today, SIMM | delta / vega / curvature | At 3 years, regression | At 3 years, SIMM |
|---|---|---|---|---|---|
| swaption 1y x 9y | 140,921 | 327,845 | 217,606 / 50,993 / 59,246 | 175,534 | 179,410 |
| Bermudan 10y nc 1y | 112,473 | 305,434 | 181,736 / 90,033 / 33,665 | 146,472 | 237,170 |
| sold Bermudan | 112,473 | 271,769 | 181,736 / 90,033 / 0 | 146,472 | 216,890 |
| Bermudan less swap | 34,823 | 177,165 | 53,466 / 90,033 / 33,665 | 92,656 | 175,789 |

The regression reads the model's own volatility, SIMM ISDA's stress weights, and only SIMM charges vega and curvature: on a Bermudan it is almost three times the regression.

**Cost.** Building the tables, one thread, 300 dates: 0.15 s with yearly rights on 9 years and 0.5 s with quarterly ones; 2.4 s on 29 years and 860 dates.

**Limits.** On the CPU: the kernel has no such tables, so under `ComputeDevice::Auto` a SIMM run with a Bermudan goes to the CPU and says so, and `Gpu` refuses it. The tables are not counted in `memory_limit_bytes`. One Bermudan of 29 years with quarterly rights on 860 dates takes about 256 MB. A margin only anchored on today's SIMM reads no path: with a Bermudan it now runs on the card, where it was refused. A Bermudan regressed on a pilot (`AmcSettings`) and a script are still refused. The API and the site: § "#154 S1 and S2 — in the API" below.

### § #154 S2 — SIMM on sensitivities to market rates (2026-12-28)

**What the texts ask.** PV01 to the market rates the curve is built from, not to zero rates (methodology 2.8+2512, §22); cash rates at 2w, 1m, 3m, 6m and swap rates from one year on (*Risk Data Standards* v1.36).

**What is computed.** `simm::to_market_rates` (`risk/simm_market_rates.hpp`) solves ∂V/∂z_k = Σ_m ∂V/∂R_m · ∂R_m/∂z_k on the curve of each path and date: simple cash rates, par swaps paying yearly, S = (1 − P(T)) / Σ P(i), the zero rate between two vertices moving linearly as SIMM shares a flow. A rate reads the curve up to its own maturity, so the system is triangular. Vega and curvature do not move.

**Asked for** by `ExposureSimulationSettings::simm_rates`; the default stays `Zero`, to the bit. `Market` runs on the CPU, though the function is written for a kernel too.

**Tests.** The PV01 are those of a curve rebuilt from quotes moved one by one, on three curves (rising, humped, negative), to 1e-4; a 10-year par swap has one sensitivity, its annuity, at 10 years.

**Figures** (same script): margin of today, received.

| Book | Zero rates | Market rates | Change |
|---|---|---|---|
| payer swap 10y | 497,783 | 481,654 | -3.2 % |
| payer swap 7y | 371,203 | 357,334 | -3.7 % |
| swaption 1y x 9y | 327,845 | 321,545 | -1.9 % |
| Bermudan 10y nc 1y | 305,434 | 301,978 | -1.1 % |
| sold Bermudan | 271,769 | 268,313 | -1.3 % |
| Bermudan less swap | 177,165 | 175,762 | -0.8 % |
| 10y less 5y swap | 126,925 | 136,846 | +7.8 % |

The methodology's margin is about 3 % lower on an outright swap at this level of rates, and 8 % higher on the steepener, whose two legs offset less well.

### § #154 S1 and S2 — in the API, and the site's defaults (2026-12-28)

**The defaults move**, by Hadrien's decision of 2026-12-28 on the figures below: under an initial margin, `initial_margin_model: "auto"` gives SIMM to a netting set with a Bermudan (it gave the regression model), and `simm_rates` is `"market"` (SIMM was to zero rates). The regression model and zero rates can still be asked for. A script keeps the regression model. The response names the rates used (`initial_margin.simm_today.rates`), and the methodology text says which they are.

**On the CPU.** SIMM to market rates has no kernel: a margined netting set that ran on the card now runs on the CPU, and the response says so; a request that names `device: "gpu"` is refused unless it asks for `simm_rates: "zero"`, or for the regression model. On 4 CPU cores: 3.8 s for the Bermudan and 8.5 s for the directional book, 20,000 paths, the most the page offers.

**Replay.** `simm_rates` is part of the recorded request. A run recorded before the field existed replays to zero rates, and with the regression model where `auto` chose it for a Bermudan.

**Figures** (`benchmarks/xva_bermudan_simm_figures.py`: synthetic market of the tests, notional of the demo netting sets, CSA with withheld cash flows and initial margin, funding spread 50 bp, 10,000 paths, mean of three seeds, CPU). "SIMM, market rates" is the site now.

| Netting set | Margin model | Received today | Posted today | MVA | CVA | DVA | KVA | Seconds |
|---|---|---|---|---|---|---|---|---|
| Bermudan, 10y, first right at 1y | **the site before** (regression) | 125,575 | 125,575 | -4,131 | -38.2 | 22.6 | -4,041 | 1.3 |
| Bermudan, 10y, first right at 1y | SIMM, zero rates | 316,129 | 276,082 | -5,922 | -1.1 | 0.5 | -2,388 | 1.6 |
| Bermudan, 10y, first right at 1y | SIMM, market rates | 311,592 | 271,545 | -5,683 | -1.7 | 0.9 | -2,468 | 1.8 |
| Cancellable swap 10y | **the site before** (regression) | 179,441 | 179,441 | -3,757 | -20.5 | 5.6 | -4,417 | 1.4 |
| Cancellable swap 10y | SIMM, zero rates | 421,573 | 383,430 | -5,412 | -0.6 | 0.1 | -3,470 | 1.8 |
| Cancellable swap 10y | SIMM, market rates | 408,318 | 370,175 | -5,165 | -0.9 | 0.2 | -3,551 | 1.9 |
| Payer swap 10y | **the site before** (SIMM, zero rates) | 487,708 | 487,708 | -9,705 | -2.5 | 2.3 | -2,795 | 1.3 |
| Payer swap 10y | SIMM, market rates | 467,508 | 467,508 | -9,286 | -3.9 | 3.5 | -2,998 | 1.6 |
| Bought swaption | **the site before** (SIMM, zero rates) | 359,854 | 287,910 | -5,590 | -1.4 | 1.0 | -1,730 | 2.3 |
| Bought swaption | SIMM, market rates | 351,169 | 279,225 | -5,322 | -2.3 | 1.7 | -1,863 | 2.3 |
| Directional book | **the site before** (SIMM, zero rates) | 1,614,209 | 1,614,209 | -38,396 | -6.5 | 8.3 | -12,388 | 3.8 |
| Directional book | SIMM, market rates | 1,539,266 | 1,539,266 | -36,723 | -11.1 | 12.7 | -13,378 | 4.2 |

Under SIMM a netting set with a Bermudan receives 2.3 to 2.5 times the margin of the regression model, and posts 2.1 to 2.2 times it: ISDA's weights are those of a period of stress. The MVA rises by about 43 %, the KVA falls by 41 % (21 % on the cancellable swap), and the CVA, already small under a margin, almost disappears. The run takes 20 to 30 % longer. Market rates take 1 to 5 % off the margin.

### § #154 S1, scripts — SIMM on every path with a script (2026-12-28)

**The method.** One adjoint pass of the script per pilot path (`src/engines/xva/script_sensitivities.hpp`), then a regression of its sensitivities on what its value is regressed on. The script reads the curve at its events only, through df(e, T). Move ln P(t, T) by q(T) with the state's draws held: ln df(e, T) moves by q(T) − q(e), and the discounting of a flow paid at e by q(e). With Π = Σ D_j flow_j and A(e, T) = ∂Π/∂ln df(e, T), the bond to M carries, seen from t,

  Σ_{j>t} D_j flow_j 1{t_j = M} + Σ_{e>t} Σ_T A(e, T) (1{T = M} − 1{e = M}), over D(t).

One pass serves every date t. The amounts are put on SIMM's twelve vertices before the regression: 12 targets for the delta and 12 for the vega, on the same design matrix.

**The volatility.** A relative move of σ between two events moves the state and its variance at the second, and both are carried to the later ones by the model's linear dynamics; their adjoints come from the same pass. That gives a sensitivity per interval, taken to expiries as a Bermudan's. The noise of the interval, its square and its product with the state it starts from have no expectation: they are control variates, without which a swap would show a vega.

**A payoff that jumps.** A pathwise derivative does not see a condition turn: the missing term is E[δ(gap) gap′ (what the path pays if it holds − if not)]. On a path whose gap (lhs − rhs) is within a width h of 0, the script runs again with that comparison turned, and the difference, times a kernel in place of δ, weighs the gap in the adjoint pass (`scripting/branching_evaluator.hpp`). h is 0.2 of the gap's standard deviation over the paths (`ScriptExposureSettings::sensitivity_smoothing`), or the distance to the nearest 16 % of them (those not exactly on the threshold) when it is less, so the units a script is written in do not matter. A threshold written several times in an event, in the same units, is crossed once. A floored variable (`v = max(x, 0)`, then `if v > 0`) stays on its threshold on one side, where its derivative is zero: the other side carries the whole kernel. No value lies between the two branches: a flag is the 0 or 1 it is for the rest of the path. A first version used the fuzzy evaluator; a review found that a flag set to a degree of 0.6 stayed so at every later date, and that its fixed width missed a digital written on a large amount. An exercise decision is held, as for a Bermudan.

**Against the native trades** (`tests/testSimmScript.cpp`; 10 M, 1 to 6 years, 2,000 paths; margin of today):

| Trade | Native | Script |
|---|---|---|
| Swap | 277,323 | 277,408 |
| Swaption | 205,682 | 205,100 |
| Bermudan | 191,354 | 189,912 |

On the paths the swap's margin is within 0.3 % of today's (root mean square) at every date but the fixings, where the script has read its coupon and the native swap still holds it as floating; the averages of the swaption and of the Bermudan are within 2 %. On one path the Bermudan's gap is larger: 0.7 to 1.8 % of today's margin up to nine months, up to 8 % around the rights, the noise and the pieces of a regression. A digital has the delta by vertex and the vega of its closed form, and its margin a year later on the paths; a claim knocked in by a past condition has exactly nothing on the paths where it failed, and the margin of the bonds left within 3 % on the others, whatever the units; two caplets put their vegas on their own expiries; a target redemption has the total delta (3 %) and vega (5 %) of its bumped price.

**Cost.** The simulation takes 2.5 times longer: 0.4 to 1.0 s on the scripts above, one thread. A script with many events pays more: 20.7 s against 5.7 s for a monthly cap of 10 years (2,000 paths, 20,000 pilot paths, one thread). A run without a margin on the same engine pays nothing for it. The paths' derivatives count in the memory limit.

In the API, the 10-year swap written as a script (5,000 paths, 4 cores) takes 7.2 s under SIMM and 3.7 s under the regression model.

**A coupon being fixed.** A script that starts today has its first coupon as a number, the instrument as a rate until its fixing: on the site's 10-year swap demo, today's margin is 422,848 as a script and 467,508 as an instrument. From the fixing on, the expected margins agree within 0.6 % and the MVA within 0.1 %.

**The site** does not move: `auto` still gives the regression model to a netting set with a script. `initial_margin_model: "simm"`, refused until now, is computed.

**Limits.**

- just before a fixing the kernel is wide against what is left to move: on a digital, the average margin is within 2 % until a month before and 5 % the day before, but the margin of one path near the threshold is not reliable in the last weeks (reviewer's measure);
- thresholds of one event closer to each other than the kernel's width are each crossed alone: + 5 % on the delta of an `else if` ladder of 10 bp rungs, under 1 % from 25 bp on, but + 47 % for three thresholds 1 bp apart joined by `and`, or for one threshold written three times in different units; a payoff with a kink at its own condition (`if v > 0 then pays max(v, 0)`) has a delta 3 % too large;
- a condition on a floored variable has a kernel on one side only: on a digital, the average margin is 2 to 3 % low and the error on one path about twice that of the same digital without the floor (reviewer's measure); testing the variable before its floor avoids it;
- a threshold tested in one event both on a variable and on the same variable floored there (`if x > 0 and max(x, 0) > 0`) can lose half of its jump; a condition whose gap is a far constant on more than about five paths in six has a kernel too wide, and a wrong sensitivity;
- a condition that guards an amount with no value on its other side (`if x > 0 then y = sqrt(x)`) is refused by name; `sqrt(max(x, 0))` is accepted;
- a regime of the script that none of the first 20,000 pilot paths is in has no sensitivity;
- a script on a share (`spot_script_future_value.hpp`) has no SIMM: the margin computed here is that of interest rates.

### #154 M4 and M6: the float-for-float cross-currency swap, and two curves in euros (2026-12-28)

Delivered, in the library: `instruments/fx/cross_currency_basis_swap.hpp`, `make_cross_currency_basis_swap()` and `par_cross_currency_basis()` (`src/engines/xva/cross_currency_basis_swap.cpp`), `CrossCurrencyHullWhiteModel::late_payment_convexity()`. The API came after (« In the API » below).

**The product.** Each leg pays a floating rate and a spread in its currency; the spread of the foreign leg is the quoted basis. With `resets`, the domestic (dollar) notional becomes the euro one at the spot of the day at the start of every period, and the difference is paid: the interbank standard for EUR/USD. Legs of a constant notional are the one-currency engine's own trades (a swap whose fixed leg pays nothing, and a notional at maturity), so they keep its sensitivities.

**The resetting leg** is a chain of loans of N_f S(s) from s to e. At t before s, with β the ratio between the growth on the index's curve and on the discount curve, and m the spread:

  V(t) = N_f S(t) P_f(t, s) [ β − 1 + m τ (P_d(t, e) / P_d(t, s)) e^{C(t)} ].

The spread is paid at e on a spot read at s. The forward to s is a martingale under the measure of s, not of e, hence

  C(t) = −∫_t^s σ_d (G_d(u, e) − G_d(u, s)) (ρ_dS σ_S − ρ_df σ_f G_f(u, s) + σ_d G_d(u, s)) du,

deterministic. No regression, no approximation. On one curve and without a spread the loans to come are worth nothing, and only the running one is left.

**Two curves.** `HullWhiteCurveModel` already carried a projection curve at a deterministic basis; the two-currency engine takes it as the foreign model. €STR discounts and makes the forward exchange rate, Euribor sets the coupons. Each leg says which of the two its index is (`FloatingIndex`): a swap on €STR and one on Euribor live in the same netting set. The same pair of curves can carry the market's cross-currency basis: €STR to project, and a discount curve implied by the forward exchange rates. No such quote is in the store, so with €STR as the discount curve the par basis of a €STR swap against SOFR is 0 by construction, and what the market quotes is not reproduced.

**What it changes** (flat curves, dollar 4 %, €STR 2.5 %, Euribor 20 bp above, σ_S 9 %, ten years, quarterly, 100 euros, 50,000 paths, counterparty hazard 2 %, loss 60 %, no collateral):

| Swap | Peak of the expected exposure | CVA |
|---|---|---|
| Constant notional | 28.2, just before maturity | −1.264 ± 0.007 |
| Reset every quarter | 2.3 | −0.125 ± 0.0002 |

On Euribor the par basis is −20.1 bp, and at that basis both figures are the same.

**The grid between two resets.** The exposure starts again from zero at each reset and grows like the square root of the time since. Beyond two years the grid is quarterly: with quarterly resets it held a zero and a peak, and the CVA came out a fifth too small (−0.102, against −0.127 on a weekly grid). The leg now asks for two dates inside each period, at 1/9 and 4/9 of it (`shape_times()`), which leaves 2 %. No other trade has such dates: their grid is unchanged.

**Tests** (`tests/testCrossCurrencyBasisSwap.cpp`). The flows are rebuilt path by path from the factors, as the term sheet states them; every leg is a martingale once its flows are put back, with two curves in both currencies and large spreads; at a reset date the value on a path is today's formula applied to a new swap on that path's curves and spot (1e-9), which checks how the formula moves with both rates and the spot; the convexity is measured on the paths of a spot read at 4 years and paid at 9, and each of its three terms compared with its limit without mean reversion; the default grid is held to a weekly one. Each term was removed in turn (the convexity, β − 1, the dependence on either rate, the fixing) and a test fails each time. The Euribor swaps the projection curve is built from reprice on the engine, discounted on €STR.

**Limits.**

- an overnight index is read as the rate of the period seen from its start, as for the SOFR swaps of the engine: the value is the same up to that date, and differs inside the period;
- a jump at default is refused with a notional reset: the notional in progress would be read on the jumped spot of an earlier date;
- no sensitivities with a notional reset, nor under two curves (M3, X8-A6);
- the domestic leg alone can reset, on the dates of its coupons;
- the choice of index is this swap's alone: a plain euro swap added with `add_foreign()` is on the projection curve, Euribor;
- left: a floating swap booked in a portfolio (its terms, its fixings and its daily marking).

**In the API.** Two netting sets of the page, `cross_currency_floating` and `cross_currency_resets`: the same ten-year swap, Euribor plus the basis against SOFR, quarterly, without and with resets. Each is struck at its par basis in the model (`qm.cross_currency_par_basis`): zero on one euro curve, about minus the gap between the two on two curves. The response gives it (`foreign_spread`), and a warning says that it is not the market's. For SA-CCR both are FX trades up to the final exchange: a reset that shortened the maturity would only lower the add-on. The sensitivities take the first and refuse the second; so does a jump at default. The sensitivities refuse `euro_two_curves` too.

`euro_two_curves`, a field of the request on the xVA page's route and the portfolio's, off by default: the €STR swaps (`NA/Swap OIS EUR`) discount, the Euribor swaps give the projection curve, and each euro swaption is read, and Hull-White calibrated, on the two curves of its day. A valuation date without five tenors of €STR is an error, never a return to one curve; another day of the swaption window without them loses its swaptions, so the option can also change which volatilities the model is fitted on. A trade in euros that ends more than a year after the last €STR swap is refused. Euribor swaps that much longer, and the swaptions on them, are left out with a warning. The audit record names both curves and the replay takes the option from the recorded request. The option off, every figure of `single_swap`, `bermudan`, `fx_forward`, `cross_currency` and `two_currencies`, with and without a CSA for the last three, and the sensitivities of the last, are bit for bit those of before.

What it moves, on the **synthetic** market of the tests (flat Euribor 3.5 %, €STR 20 bp lower, 20,000 paths, 50 bp of funding spread, `scripts/xva_euro_curves.py` run on that store), in USD:

| Netting set | CVA, one curve | CVA, two curves | Change |
|---|---|---|---|
| `fx_forward`, 5 years | −16,456 | −16,621 | +1.0 % |
| `cross_currency`, 10 years | −67,324 | −71,638 | +6.4 % |
| `cross_currency_floating`, 10 years | −62,625 | −67,303 | +7.5 % |
| `cross_currency_resets`, 10 years | −6,717 | −6,776 | +0.9 % |
| `two_currencies` | −18,308 | −17,792 | −2.8 % |

A lower discount curve raises the forward exchange rate, 2 % at ten years for 20 bp: a swap that receives euros at maturity is expected to gain more. On the stored curves of 23 December 2026 (same script, 50 bp of funding spread), with €STR about 30 bp below Euribor (the forward's exposure gives 31):

| Netting set | CVA | FVA |
|---|---|---|
| 5-year forward | +1.5 % | +1.5 % |
| 10-year swap, fixed for fixed | +7.8 % | +19.8 % |
| the same, floating | +8.9 % | +19.4 % |
| the same, notional reset | −1.4 % | from 6 to 224 dollars |
| book in two currencies | −4.9 % | +21.9 % |

The FVA of a swap at par is about proportional to the gap between dollar and euro discount rates, hence its larger move: a calculation from the curves alone gives +20.1 % and +19.4 % for the two constant swaps. On the curves of 30 September the constant swaps move as much (CVA +8.4 % and +9.7 %, FVA +23 %); on 30 June nothing could be computed, for want of EUR/USD options in the store. The FVA of the forward is within its Monte-Carlo error. The peak exposure of the resetting swap moves by +17.8 % on 23 December and +1.3 % on 30 September; the likely cause is the noise of the €STR curve: in DTCC's public file of 23 December, read with `data-ingest`'s parser, its 1-, 7- and 8-year points rest on three trades each, which makes its forwards uneven.

**On the page** (chosen by the maintainer on 29 December): a switch, off by default, in the panel of the second currency. The sensitivities stay under one curve, and the page says so. A portfolio's xVA tab has no such switch. The portfolio's daily marks stay on one curve: with the option, a trade's value in the xVA differs from its mark.

**Tests** (`api/tests/test_xva_two_curves.py`): the Euribor swaps reprice to zero discounted on €STR; the basis against the sum written out on the two curves; a swaption read on two curves against the ratio of the annuities; the record and its replay with and without the option; the refusals.

### The smile between the options on a share (#173, 2026-12-28)

**Status: done.** In the library (#972), then in the API: every netting set of the Portfolio page with options
on a share that has an option chain is valued with it (« On the site » below).

A share has one volatility in the simulation (§14.16), the one that reprices one of its
options. Every other option on it is worth something else than its market price from day one.

**What was rejected: revaluing each option at its own volatility on the paths there are.** Today's
value is then right, and the exposure is not: the share still ends where the one volatility
sends it, so the value leaks away. The mean of the discounted 1Y put 80, bought next to the 2Y call 100
that sets the volatility (index smile below), should be the same at every date:

| | today | 3M | 6M | 9M | 1Y |
|---|---|---|---|---|---|
| one volatility | 0.643 | 0.643 | 0.636 | 0.630 | 0.626 |
| each option at its own | 1.888 | 1.570 | 1.240 | 0.923 | 0.626 |
| the map below | 1.888 | 1.890 | 1.870 | 1.850 | 1.837 |

(20 000 paths: the standard error of the map's last column is about 3 %.) Simulating one share per option at
its own volatility would keep the means, but a call spread could then be worth more than its width.

**What is done** (`models/rates/smile_map.hpp`). For one expiry $T$, let $G$ send each quantile of the
simulated $S(T)$ to the same quantile of the market's law, which the smile gives
(Breeden & Litzenberger 1978). The options of that expiry are written on $G(S(T))$. It is the functional
of a Markov-functional model (Hunt, Kennedy & Pelsser 2000) whose driver is the share already simulated.

- **Every strike is worth its own volatility**, to 0.8 basis point of volatility within two standard
  deviations, for the smile of the tests from one month to five years (1.3 for a stock's at five years, simulated at twice
  its volatility).
- $G$ is linear by piece (about 44), so an option is a **strip of options on the simulated share**: Black's
  formula on every path, a true conditional expectation, hence a martingale. On every path a call
  spread stays within its bounds and call − put = forward.
- A **digital** is struck at $G^{-1}(K)$: it has the slope of the smile (probability to 0.25 %).
- An **American** pays on the share its last date sees, $E[G(S(T)) \mid F_t]\,P_d(t,T)/P_f(t,T)$; its premium is
  regressed as in §14.21. With the same volatility at every strike this share is the lognormal one of that
  volatility at every date, and the price the finite-difference one: 19.190 ± 0.005 against 19.197, simulated at 20 %, quoted at 35 %.
  With a smile it is the American of a share that has the whole smile, **not that of its own implied volatility** (limits).
- On a path a strip is read on a cubic in $\ln F(t,T)$, one per date, within $10^{-5} F$ times the deviation left of it.
- **The simulation's own volatility no longer prices a European.** It still says how fast the smile's
  law is reached: `volatility_term_structure` (§14.30) keeps its use.

**Sensitivities.** $G$ is kept over the forward, so the smile moves with it at fixed moneyness. The quote the
share is calibrated on is taken to move every volatility in the same proportion, and $G$ with them (`SmileMap::at()`): a convention, a
relative shift of the whole smile. Holding $G$ and letting the simulated share alone move, as #972 did, moved each implied volatility
more than that: 1.05 to 1.15 times on an index-like smile (a skew of 10 points per unit of $\ln(K/F)/\sqrt T$), 1.11 to 1.72 times on the
steep one of the tests, from one month to two years, simulated at 18 to 40 %, within 1.5 standard deviations. The vega of a CVA was too
large by as much. No figure of the site was computed so. The tape reads the strips themselves; each adjoint is the bump of the same paths, for Europeans and
Americans, with and without a CSA, and next to a foreign rate that moves. They take two to three times the time of one volatility
(two Europeans and two Americans, 4 000 paths).

**Measured** (`benchmarks/xva_smile_options.cpp`, 20 000 paths, results in
`benchmarks/results/2026-12-28-173-smile-options.txt`), a counterparty at 2 % of hazard, one unit of a share at 100, index smile
(17 % at the money at one year, 38 % at a strike of 50):

| Netting set | value today | CVA, no margin | CVA, daily margin |
|---|---|---|---|
| 2Y call 100 | 12.29 → 12.29 | −0.288 → −0.288 | −0.0209 → −0.0177 |
| 2Y call 100 and 1Y put 80 | 12.93 → 14.18 | −0.296 → −0.310 | −0.0203 → −0.0171 |
| 1Y put spread, +100 −80 | 5.22 → 3.93 | −0.061 → −0.046 | −0.0057 → −0.0050 |
| 1Y +110 call −90 put | 1.78 → 0.17 | −0.035 → −0.032 | −0.0078 → −0.0105 |
| 2Y call 110, sold 3M put 90 | 6.82 → 6.01 | −0.166 → −0.165 | −0.0145 → −0.0144 |
| American puts, 2Y 100 and 1Y 80 | 8.84 → 9.90 | −0.116 → −0.127 | −0.0100 → −0.0136 |

The PFE has the smile's tails: the 97.5 % peak of the 2Y call goes from 69 to 53, that of the margined risk reversal
from 15 to 37, at the settlement of a put whose 97.5 % payoff is now that. Time: up to 1.8 times that of one volatility.

**Limits.**

- **Two expiries see two shares**, equal today. On a path the share of the 2Y options and that of the 1Y ones are
  0.6 % of the spot apart after three months (rms, index), 1.2 % after six, 3.0 % after a year; on a stock 0.6, 1.5 and 4.2 %.
  In the far lower wing the gap is larger. Netting between expiries is therefore approximate; between options of one expiry it is exact.
- **A trade on the simulated share itself is on another share than the options**: a forward, or a script (§14.27). A 1Y call less the put
  less the forward at 100 should be worth nothing on every path; it has a CVA of −0.013 without margin and −0.0045 with (index, the share calibrated on
  the 2Y call), the margined 2Y call having −0.018. The API has no forward on a share; its scripts are concerned.
- **An American depends on the model, not only on the smile.** A 2Y put at 100 on the smile of the tests is worth 11.75 on the map, 11.82 under the
  local volatility of the same smile (finite differences, same exercise dates), 11.92 at its own implied volatility. In the money the map can be
  0.1 to 0.2 above local volatility (review of #972). A volatility quoted from American options does not give their price back exactly.
- Before the expiry the law of the share is the map's, not the smile's of that date. Against a local-volatility simulation of the same smiles
  (`benchmarks/xva_smile_local_vol.py`): at 0.2 year the 2.5 % quantile of the index is 82 % of the forward instead of 77 %, at 0.8 year
  58 % instead of 55 %; for the stock, 71 % instead of 63 % at 0.2 year; the 2.5 % and 97.5 % quantiles of a move over 0.04 year are within 1.0 % of the spot at every date, index and stock, the 1 % quantile within 2.2 %.
- A smile with a butterfly arbitrage is refused, or cut where it starts when that is beyond two standard deviations.
  Quotes past the cut are then ignored and an option there can be far from its own: `SmileMap::range()` says so, and the API names these options.
- Below the last strike read (a probability of 1e-4 when the smile goes that far) the share is linear and can fall under zero.
- The smile follows the simulated deviation to $T$, rates included: the volatility of rates moves the smile of an expiry other than the
  calibration one a little, though its quotes are given (an elasticity of 0.04 at most, 3 months to 5 years).
- Not with a jump at default (§14.23), refused; scripts on a share (§14.27) keep one volatility.

**On the site** (`api/app/option_smiles.py`). For each expiry of the European, American and digital options on a share, the smile of the day
is read at the strikes the map needs (`qm.xva_share_smile`, which also says whether the library accepts it, under the model of the run), and goes to
the run as data: the asset's `smiles`. The valuation and the sensitivities read the same. The volatility of the simulation does not
change, nor do the scenarios. An option alone on its share keeps its value; its exposure moves by the shape of the smile.
One volatility is kept, and said in the warnings, for a share without an option chain, with a jump at default, for an expiry whose
smile the library refuses, and for a script. The response lists the smiles (`market.equities[].option_smiles`) and the audit event holds
their hash and says in its scheme that they were used. There is no switch back.

**Limits on the site.** The forward stays the xVA's own (SOFR curve, one dividend yield), when the Portfolio page takes that of the option
chain: the marks differ (0.7 to 2.6 % for 50 bp a year of carry). An option that hedges a script leaves a residual, one on the smile
and the other not. The sensitivities take about twice as long: on 4 shared cores, 40 Americans on 2 shares and 10 expiries at 20,000
paths go from 98 s to over the route's limit of 120 s (408); 24 options at the default 5,000 paths go from 5 s to 12 s.

Before and after, on the netting sets of the site's demonstration portfolio « equity OTC » and on two made of the same options. The
smiles are those the site showed for the 24 December 2026 snapshot; the rates, credit spreads and correlations are those of the tests, not the day's, so
the differences are to be read, not the levels (dollars, 10,000 paths):

| Netting set | value today | CVA | DVA | exposure at default |
|---|---|---|---|---|
| SPY: 2,000 puts 615, −2,000 calls 750 (June 2027), a swap; margined | 14,830 → 46,482 | −1,639 ± 10 → −1,680 ± 10 | 246 ± 5 → 179 ± 6 | 493,757 → 538,070 |
| AAPL: 3,000 calls 275 (September 2027); margined with a threshold | 257,714 → 257,713 | −2,655 ± 11 → −3,009 ± 11 | 42 ± 1 → 14 ± 1 | 666,298 → 666,297 |
| SPY puts and calls alone, no margin | −89,278 → −57,626 | −37 ± 1 → −38 ± 1 | 329 ± 3 → 222 ± 2 | 364,370 → 383,864 |
| SPY: 2,000 puts 700, −2,000 puts 615, no margin | 31,443 → 23,811 | −151 ± 1 → −115 ± 1 | 0 | 68,388 → 57,703 |

The calls 750 were valued at the volatility of the puts 615, 24.7 %, far above their own: they were 45 % too dear.
On AAPL the call is deep in the money, on the steep part of the smile: at its volatility the share was too dispersed, and the
part of the value under the threshold, which stays exposed, too small.

### § #154 X8-A6 — Sensitivities of the initial margin, of the KVA and under wrong-way risk (2026-12-28)

`xva_risks()` now differentiates two more adjustments, the MVA and the KVA, and the five others under initial margin or with a hazard that follows the value (`src/engines/xva/path_adjustments.hpp`, one-currency and two-factor engines). The initial margin's spread, the cost of capital and the wrong-way parameters b are inputs like the others. A run that asks for none of this returns the same five adjustments and sensitivities as before, to rounding (1.5e-15 at most, relative).

**The difficulty.** The adjoint goes one path at a time. These adjustments hold numbers solved on all the paths: the two regressions of the margin and its scale, the a(t) of the wrong-way hazard, the expected exposure of the internal model. Holding them fixed gives wrong sensitivities; putting all the paths on one tape does not fit in memory.

**The method.** Call c the solved numbers, defined by mean_p g_p(c, θ) = 0, and f_p(c, θ) the adjustment of path p. With y solving mean_p ∂f_p/∂c + y · mean_p ∂g_p/∂c = 0, the total derivative of the adjustment is the mean over the paths of

  ∂/∂θ [ f_p(c, θ) + y · g_p(c, θ) ], with c and y held.

1. A first pass values every path in doubles, fits the regressions, solves a(t) and the expected exposure.
2. A small tape per path, on the margins and the survivals only, gives the sums from which y is solved: one least-squares system per date for the margin, one triangular system for a(t).
3. The adjoint pass differentiates each path's own f_p + y · g_p, checkpointed as before.

With the regression in one bucket, the default, it is exact and not an approximation: the oracle is the same estimator on bumped inputs, each bumped run solving its own c.

**The jump of the margin.** The regression margin is proportional to √u, where u is the fitted variance over its average, and the regression can give u ≤ 0: the report then takes the average, u = 1. A path that crosses zero jumps by a whole margin, which no pathwise derivative sees. Against central differences (20 seeds, 4,096 paths) the sensitivities were off by 1 to 5 %, two to four standard errors. Below k = `margin_smoothing` = 0.05 the root is now (1 − u/k) + (u/k)√u, which joins the two sides without a jump. The differences are then about ten times smaller and within their errors. **What it costs**: the values returned next to the sensitivities are not exactly the report's. How far depends on the book. On 8,192 paths, the book of the tests moves by at most 0.02 %, except its DVA with everything on (0.22 %, a fifth of its standard error); a single swaption moves by 0.4 % on the CVA and 0.3 to 0.55 % on the MVA. On the API's demonstration books, with the internal model, the CVA, the DVA and the KVA move by 0.4 to 1.9 % where there is a swaption, 0.1 % at most on swaps alone (independent review of #1006). An American option alone in its netting set moves more, the more so in the money: on sold puts (expiries of 1 to 5 years, strikes 100 to 120 for a share near 100, three seeds, 2,000 to 20,000 paths), the DVA is up to 10.5 % lower than the valuation's and the MVA up to 24 % away, on adjustments under 20 dollars for 1,000 options. The FBA, which reads no margin, moves by up to 9 % there, so the smoothing is not the only cause; the other is not established. Beside a swap that dominates, the gap is under 0.1 %. The response warns of it. The regression margin on `balanced` moves the CVA by 2.8 % and the DVA by 2.6 % (8,192 paths, review of #1022).

**Swaptions under wrong-way risk.** The exercise of a European swaption is smoothed as well (`exercise_smoothing`, 0.05 standard deviation). On `sold_swaption` without collateral, the CVA of the sensitivities is 0.9 % smaller than the valuation's when default is independent, and 3.3 % with the parameter at 10 or 20 (5,000 paths; 2.1 to 2.7 % at 20,000, three seeds); at −10, right-way, it is 2.1 to 2.6 % larger. With the smoothing at 1e-4 the gap is 0.02 %. The sensitivity to the 5-year rate is the bump of the unsmoothed valuation to about 1.5 % (−44.9 against −44.2 to −44.6 per basis point). The response warns of it (review of #1022). The pricing report itself is not smoothed.

**The errors.** The dispersion of the per-path derivatives leaves out the noise of c and y. Under wrong-way risk it reported 0.18 of the true error on a hazard. The run is now split into eight groups of paths, c and y are solved again on each, and the sensitivity each group gives is a batch. Ratio of the reported error to the dispersion over 16 independent seeds, 8,192 paths (the ratio is itself known to about 18 %):

| Case | Rates, hazards, LGD, spreads, b | Hull-White σ and mean reversion |
|---|---|---|
| margin, internal model | 0.8 to 1.3 | CVA and DVA 1.4 to 2.1, others 0.65 to 1.7 |
| margin, SA-CCR, wrong-way on both sides | 0.7 to 1.8, the counterparty's b 2.2 on the CVA | CVA and DVA **3.2 to 6.5**, others 0.65 to 2.0 |

So under initial margin the error of the CVA's and the DVA's vega is **overstated**, by up to six times: a regression on an eighth of the paths is noisier than an eighth of the noise. It errs on the safe side but should not be read as the precision of these figures. On fewer paths it is worse. The exchange rate's errors are too wide as well on a small set: 3.5 to 8.3 times on a single forward at 8,192 paths, 1.0 to 1.9 on three trades (second and third reviews of #1006).

**Cost.** One thread, 8,192 paths, everything on: 19 s against 4 s for the valuation of the same run; about half of it goes to the errors. With the margin and the internal model, 11 s against 1.6 s. The tests of the plain sensitivities take 2 to 4 % more time than before (4.6 to 4.9 s for the suite, three runs, about the noise).

**A defect found on the way.** The SA-CCR multiplier took the exponential of a large positive number when the portfolio's value is above its collateral, then capped the result at 1: harmless in value, an infinite slope for the adjoint. It now returns 1 first (`risk/regulatory/sa_ccr_path.hpp`). Values do not move. The review of #1006 found the opposite end: a value far below its collateral over the add-on of a swaption about to expire out of the money, which underflows, gave a slope 0 × ∞, and a netting set of swaptions alone had no sensitivities under SA-CCR and a margin. It now returns the floor where the exponential no longer moves it by a bit.

**The exchange rate under SA-CCR.** The notionals of the trades in a second currency enter the capital in dollars, at today's rate. The first version held them fixed, and the KVA's sensitivity to the exchange rate was wrong: −127,158 against −132,381 on a forward without collateral, and of the wrong sign with a margin (+514 against −670). They move twice, in the add-ons and in the weights of the effective maturity. `XvaRiskInputs::capital_follows_spot` says which ones, and an exchange-rate trade without it is refused. The second review of #1006 found it: the C++ tests bumped the rate with the notionals written as constants.

**Tests** (`tests/testXvaRisksMarginCapital.cpp`): ten cases (margin free, margin anchored on two amounts of today, SA-CCR, internal model, wrong-way risk, and their combinations; two of them on two currencies). The values are the pricing report's to 1e-9 without smoothing; every sensitivity is the bump of the run, to 2e-5 of itself plus a floor; the bits do not depend on the threads; the errors are held to the dispersion over 24 seeds under wrong-way risk, and from below only under initial margin. Two Bermudans by regression, with withheld cash flows, pass the bump test too (`testRegressionXvaRisks.cpp`). Eight mutations of the multipliers and of the conditions (one dropped or wrong at a time) each make the bump tests fail.

**Not covered**, refused by name unless said otherwise:

- a margin regression in several buckets. Their edges are order statistics of the paths' values, so they move with the inputs and make the margin jump; the smoothing also undoes the zero variance of a bucket worth nothing. Measured with four buckets on a swaption, the smoothed MVA was off by 44 %, and its sensitivity to the 5-year rate missed those jumps (−19,560 against −13,994 for a bump of 1e-4);
- amounts of today that the report refuses (negative, not finite, or a posted one alone), and an SA-CCR exercise date that is not the expiry simulated;
- a margin that is SIMM, per path or as the regression's anchor. The API's default margin is the SIMM per path for swaps, European swaptions and Bermudans, so its MVA is not the one differentiated here. The amounts of today that anchor the regression are held fixed, not differentiated;
- the internal model path by path, or together with wrong-way risk in every adjustment;
- SA-CCR of Bermudans, and of options in the two-factor engine;
- an audit event.

**In the API (2026-12-28).** `POST /api/xva/sensitivities` takes `capital`, `wrong_way_risk`, `wrong_way_everywhere` and `own_wrong_way_risk`, with the meaning they have in the valuation, and an initial margin by regression. Every row then has `mva` (with an initial margin) and `kva` (with a capital); `others` has the margin's spread, the cost of capital and the wrong-way parameters, these in the unit of the request. Left out, they change nothing: on six requests of sensitivities and nine of valuation, every figure of the response is the same to the last bit, timings apart.

- The figures are those of the margin the valuation shows. Where that one is SIMM per path (`auto` on swaps, European swaptions and Bermudans), the request is refused and names the regression model to ask for. A netting set whose `auto` margin is the regression (a second currency, shares, a script beside other trades) now gets its sensitivities, where it was refused. The choice is made on the whole netting set, the trades the sensitivities leave out included, and so is the choice of the capital's method.
- The margin's spread is the request's `borrowing_spread`, as in the valuation: a move of the bank's funding spread is the sum of the rows « borrowing spread » and « initial margin spread ».
- With `wrong_way_everywhere` and the counterparty's parameter, the unilateral CVA is the scenario's, and so is the SA-CVA capital computed from it; the bank's parameter alone does not reach them. The response says so, as it says that some errors are too wide under initial margin.
- The portfolio's route takes the margin of its netting sets' agreements and, with `cost_of_capital`, the capital of the valuation, the counterparty's sector included; not wrong-way risk.
- A capital whose method is `auto` and is not differentiated (SA-CCR with a Bermudan or an option beside a second factor, the internal model with every adjustment under wrong-way risk) leaves the KVA out and says so; the same method asked for by name is refused.

**On the pages (2026-12-28).** The sensitivities panel offers the MVA and the KVA when the answer has them, next to the four others, and its headline is the adjustment chosen (the CVA first, as before). A second table holds the inputs that are neither a rate, a hazard nor a volatility: losses given default, funding and margin spreads, cost of capital, wrong-way parameter. Both pages ask for the KVA with the valuation's capital. With an initial margin, a control chooses its model (`margin=regression` in the xVA page's address, a field of the agreement in the portfolio's counterparties): the automatic one is the SIMM for most books, whose sensitivities are refused, and the refusal's advice could not be followed from the page. The control's default is the automatic model, so no figure moves. The xVA page's sensitivities follow its wrong-way scenario, which they left out without a word: on the 10-year swap (5,000 paths, the tests' market) under « Wrong-way », their CVA goes from −24,929 to −56,714. With « Independent », the default, nothing moves.

Tests (`api/tests/test_xva_margin_sensitivities.py`): the adjustments are the valuation's, swaptions alone under SA-CCR included; every adjustment's sensitivity to the 5, 7 and 10-year swap rates is that of a bumped quote, the curve, the model and all that the scenarios solve computed again (1e-4, 1e-3 at 5 years), the bank's own hazard held (§20, A9).

### The day of the curves (2026-12-28, #1014)

A netting set was valued on the latest day with a SOFR swap curve, and the euro curve was asked for that same day. On 24 December 2026 the store has a dollar curve and no euro one: every netting set with euros failed. It is now valued on the latest day that has all its curves (SOFR, Euribor, and €STR with `euro_two_curves`), dollar side included, within the seven days already allowed for the dollar curve; the report shows that day and a warning says why. Beyond, it is an error that names the latest day of each curve. A netting set in dollars alone keeps its day. A portfolio's trades are those held on the day of the curves.

Two weeks of holidays also empty the ten-day window the EUR swaptions are read in: the one ending on 28 December 2026 gives one vol point where three are needed, and every netting set with euros failed again (#1028). A day whose window gives fewer than three points is now passed over in the same way, and the warning says that this is the reason. On 28 December the set is valued on the 23rd. The seven-day limit refuses the 23rd from the 31st on. When no day allowed has enough swaptions, the set is valued on the latest day with every curve, and the euro rate is calibrated on a longer window: the shortest that gives three points, up to 21 days; the label and a warning give its start. Stepping back comes first, so this only replaces an error. Replayed on the public files, it covers the holidays of a year earlier, when the ten-day windows ending from 29 December to 5 January gave one or two points; the volatilities are then those of before Christmas for the most part.

`today` now also cuts the dollar curves and swaption trades: a run asked at a past date read the latest curve stored. No route passes `today`, so no page was affected. At a past date these are still the latest stored: the credit spreads of the ratings, the CDS curves of the issuers, and the rate histories behind the real-world measure and the stressed calibration.
