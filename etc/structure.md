## 📁 Project Structure — `pricing`

Le module `pricing` implémente une architecture de pricing générique et extensible,
séparant clairement **produits**, **modèles**, **méthodes numériques** et **orchestration**.

---

### 🔧 Build & Tooling

- `CMakeLists.txt`  
  Point d’entrée CMake du module `pricing`.

- `cmake/`  
  Outils CMake partagés.
  - `toolchains/` — toolchains optionnels (clang, gcc, vcpkg, …)
  - `modules/` — helpers et modules `Find*.cmake`

---

### 📦 Public API — `include/pricing/`

En-têtes publics exposant l’API du moteur de pricing.

---

#### 🧱 Core

Types fondamentaux et concepts transverses.

- `core/types.hpp` — `Money`, `Currency`, `Date`, etc.
- `core/timegrid.hpp` — discrétisation temporelle
- `core/results.hpp` — `PriceResult`, Greeks, diagnostics
- `core/exceptions.hpp` — exceptions métier

---

#### 📈 Market

Abstractions de données de marché et conventions financières.

- `market/marketdata.hpp` — interfaces (`MarketDataProvider`)
- `market/curves.hpp` — `DiscountCurve`, `ForwardCurve`
- `market/surfaces.hpp` — `VolSurface`, `VolSmile`
- `market/quotes.hpp` — `Quote`, conventions de cotation
- `market/conventions.hpp` — day count, business day rules
- `market/calendars.hpp` — calendriers

---

#### 🧾 Instruments

Description des produits financiers (payoffs, exercices).

- `instruments/base.hpp` — `Instrument`, `Payoff`, `Exercise`

- `instruments/equity/`
  - `vanilla.hpp` — options européennes / américaines
  - `barrier.hpp`
  - `asian.hpp`
  - `cliquet.hpp`

- `instruments/rates/`
  - `swaption.hpp`
  - `capfloor.hpp`

- `instruments/credit/`
  - `cds.hpp`

---

#### 🧮 Models

Modèles stochastiques ou déterministes sous-jacents.

- `models/base.hpp` — interface modèle (`simulate`, `pde_coeffs`, …)

- `models/equity/`
  - `black_scholes.hpp`
  - `heston.hpp`
  - `localvol.hpp`

- `models/rates/`
  - `hull_white.hpp`

---

#### ⚙️ Engines

Méthodes numériques de pricing.

- `engines/base.hpp` — interface `PricingEngine`

- `engines/mc/` — Monte Carlo
  - `engine.hpp`
  - `rng.hpp`
  - `paths.hpp`
  - `estimators.hpp` — control variates, antithetic, etc.

- `engines/pde/` — méthodes aux dérivées partielles
  - `engine.hpp`
  - `grid.hpp`
  - `schemes.hpp` — CN, implicite, explicite
  - `boundary.hpp`

- `engines/tree/` — arbres et lattices
  - `engine.hpp`
  - `lattice.hpp`

---

#### 🧩 Pricers

Orchestration **Instrument + Model + Engine**.

- `pricers/pricer.hpp` — orchestrateur principal
- `pricers/registry.hpp` — mapping instrument / modèle → engine

- `pricers/adapters/`
  - `equity_vanilla.hpp` — configuration MC/PDE pour ce cas
  - `equity_barrier.hpp`

---

#### 📊 Risk

Outils de risque et analyses de sensibilité.

- `risk/greeks.hpp` — bump-and-reprice, pathwise, adjoint (à venir)
- `risk/scenarios.hpp` — scénarios de stress

---

#### 📥 IO

Chargement et sérialisation des données.

- `io/loaders.hpp` — parsers CSV / JSON
- `io/serializers.hpp`

---

#### 🛠 Utils

Fonctions utilitaires transverses.

- `utils/math.hpp`
- `utils/stats.hpp`
- `utils/logging.hpp`

---

### 🏗 Implementation — `src/`

Implémentations correspondantes aux headers publics, miroir de `include/pricing/`.

*(structure identique : `core/`, `market/`, `instruments/`, `models/`, `engines/`, etc.)*

---

### 🖥 Applications

- `apps/cli/`
  - `main.cpp` — binaire CLI (pricing, calibration, …)

- `apps/examples/`
  - `european_bs_mc.cpp` — exemples rapides / sanity checks
  - `european_bs_pde.cpp`

---

### 🧪 Tests

- `tests/CMakeLists.txt`
- `tests/unit/` — tests unitaires
- `tests/integration/` — tests end-to-end

---

### 📦 Third-party

- `third_party/`  
  Dépendances vendorisées (optionnel, sinon via vcpkg / conan).

---

## Annex — the tree as a listing (formerly `etc/structure.txt`)

The same target layout as one listing, with the source and test files the
sections above leave out (merged by issue #378 C2).

```text
pricing/
  CMakeLists.txt
  README.md
  cmake/
    toolchains/                 # optionnel (clang, gcc, vcpkg, etc.)
    modules/                    # Find*.cmake, helpers

  include/
    pricing/
      core/
        types.hpp               # Money, Currency, Date, etc.
        timegrid.hpp
        results.hpp             # PriceResult, Greeks, diagnostics
        exceptions.hpp

      market/
        marketdata.hpp          # interfaces (abstract classes) MarketDataProvider
        curves.hpp              # DiscountCurve, ForwardCurve
        surfaces.hpp            # VolSurface/VolSmile abstractions
        quotes.hpp              # Quote, conventions de quoting
        conventions.hpp         # daycount, calendars, business day rules
        calendars.hpp

      instruments/
        base.hpp                # Instrument, Payoff, Exercise
        equity/
          vanilla.hpp           # EuropeanOption, AmericanOption
          barrier.hpp
          asian.hpp
          cliquet.hpp
        rates/
          swaption.hpp
          capfloor.hpp
        credit/
          cds.hpp

      models/
        base.hpp                # Model interface: simulate, pde_coeffs, etc.
        equity/
          black_scholes.hpp
          heston.hpp
          localvol.hpp
        rates/
          hull_white.hpp

      engines/
        base.hpp                # PricingEngine interface
        mc/
          engine.hpp
          rng.hpp
          paths.hpp
          estimators.hpp        # control variates, antithetic, etc.
        pde/
          engine.hpp
          grid.hpp
          schemes.hpp           # CN, implicit, explicit
          boundary.hpp
        tree/
          engine.hpp
          lattice.hpp

      pricers/
        pricer.hpp              # orchestrateur: instrument + model + engine
        registry.hpp            # mapping instrument/model -> engine
        adapters/
          equity_vanilla.hpp    # build PDE grid or MC config for that case
          equity_barrier.hpp

      risk/
        greeks.hpp              # bump-and-reprice / pathwise / adjoint (plus tard)
        scenarios.hpp

      io/
        loaders.hpp             # CSV/JSON parsers
        serializers.hpp

      utils/
        math.hpp
        stats.hpp
        logging.hpp

  src/
    core/
      types.cpp
      timegrid.cpp
      results.cpp
      exceptions.cpp

    market/
      marketdata.cpp
      curves.cpp
      surfaces.cpp
      quotes.cpp
      conventions.cpp
      calendars.cpp

    instruments/
      base.cpp
      equity/
        vanilla.cpp
        barrier.cpp
        asian.cpp
        cliquet.cpp
      rates/
        swaption.cpp
        capfloor.cpp
      credit/
        cds.cpp

    models/
      base.cpp
      equity/
        black_scholes.cpp
        heston.cpp
        localvol.cpp
      rates/
        hull_white.cpp

    engines/
      base.cpp
      mc/
        engine.cpp
        rng.cpp
        paths.cpp
        estimators.cpp
      pde/
        engine.cpp
        grid.cpp
        schemes.cpp
        boundary.cpp
      tree/
        engine.cpp
        lattice.cpp

    pricers/
      pricer.cpp
      registry.cpp
      adapters/
        equity_vanilla.cpp
        equity_barrier.cpp

    risk/
      greeks.cpp
      scenarios.cpp

    io/
      loaders.cpp
      serializers.cpp

    utils/
      math.cpp
      stats.cpp
      logging.cpp

  apps/
    cli/
      main.cpp                  # binaire CLI (pricing, calibration, etc.)
    examples/
      european_bs_mc.cpp         # démos rapides / sanity checks
      european_bs_pde.cpp

  tests/
    CMakeLists.txt
    unit/
      test_payoff.cpp
      test_curves.cpp
      test_black_scholes_mc.cpp
      test_black_scholes_pde.cpp
    integration/
      test_end_to_end_equity_vanilla.cpp

  third_party/
    # optionnel : dépendances vendorisées (sinon vcpkg/conan)
```
