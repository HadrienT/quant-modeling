# Model validation files

One file per model and product, written for someone who has never seen the code and must accept or
refuse the model from the file alone.

| File | Model | Product |
|---|---|---|
| [autocall-slv.md](autocall-slv.md) | Heston stochastic local volatility | Athena and phoenix autocalls on one equity index or ETF |
| [local-vol.md](local-vol.md) | Local volatility (Dupire) | European options, American put, barriers, one-touch and Asian call on one equity index or ETF |
| [heston.md](heston.md) | Heston | European options, down-and-in put, forward-start call and capped cliquet on one equity index or ETF |
| [bermudan-hull-white.md](bermudan-hull-white.md) | One-factor Hull-White | Bermudan swaptions in dollars |
| [cva.md](cva.md) | One-factor Hull-White exposure, deterministic hazard rates | CVA and DVA of a netting set of dollar swaps and swaptions, with or without collateral |

## What a file holds, in this order

1. **Decision**: what the author proposes (accept, accept under conditions, refuse), the conditions, and the
   three numbers that matter most. A reader who stops here knows what they would sign.
2. **Scope**: the product, the use, and what is out of scope.
3. **The model**: its equations, its calibration, how it is priced, in enough detail to write it again.
4. **Inputs**: the market it was tested on, and which inputs are not observed.
5. **What the model leaves out**, each omission with its measured size, or the words "not measured".
6. **Tests**: every criterion with its limit, its result, and whether it passes. The failures stay in the table.
7. **Rival models**: what other models give on the same trade, and why each is kept or dismissed.
8. **Greeks** and **stress**: where the numbers stop being usable.
9. **Worst errors found**: ranked, with the issue that follows each one.
10. **Planted mistakes**: errors put in the code on purpose, and which test saw each one. A test that has never
    caught a mistake proves nothing. A planted mistake no test sees is written down as such.
11. **Reserve**: what to hold back for model risk, with its rule and what the rule does not cover.
12. **How to run it again.**

## Rules

- **The challenger shares no code with the model.** It is written from the published formulas, does not import
  `quantmodeling`, and checks itself first against a case with a closed form.
- **No number is typed by hand.** The text is `validation/<file>/document.md`; `validation/render.py` fills it from
  `validation/<file>/results/*.json`, which `validation/<file>/run.py` writes. `api/tests/test_validation_files.py`
  fails when a document and its results differ.
- **Limits are set before the results are read**, and a limit that is missed is reported as missed.
- **A weakness is written as it is**, with an issue when it can be fixed.
- **One market is one market.** A file says which dates it was run on; it does not claim more.

## Adding a file

Create `validation/<name>/` with `challenger.py`, `run.py` (one JSON per section), `tables.py` and `document.md`
(`validation/render.py` finds it), and add it to the table above. `validation/common.py` holds the frozen
market and the library's price.
