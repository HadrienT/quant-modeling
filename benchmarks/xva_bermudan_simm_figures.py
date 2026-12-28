"""The site's figures of the netting sets with a Bermudan, by margin model, on
the test market of api/tests/test_xva.py (blueprint/wp/23-xva.md, § #154 S1/S2).

    PYTHONPATH=. python benchmarks/xva_bermudan_simm_figures.py

The regression model, SIMM to zero rates, then SIMM to market rates, which `auto`
gives. Before 2026-12-28 `auto` was the first for a Bermudan, the second for swaps
and European swaptions. CSA with withheld cash flows and initial margin, funding spread 50
bp, 10 000 paths, three seeds averaged, on the CPU. No figure of a real market.
Needs the `quantmodeling` module, and pytest (the test market is a fixture).
"""

import json
import sys
import tempfile
from pathlib import Path

import pytest

CSA = {"cashflows": "withheld", "initial_margin": True}
CASES = ("bermudan", "cancellable", "single_swap", "bought_swaption", "directional")
MODELS = {
    "regression": ("regression", "zero"),
    "SIMM zero": ("simm", "zero"),
    "SIMM market": ("simm", "market"),
}
SEEDS = (42, 7, 2026)

# Run by pytest for the `store` fixture, the synthetic market of the tests.
RUNNER = """
import json, time
from api.tests.test_xva import client, store
from benchmarks.xva_bermudan_simm_figures import CASES, CSA, MODELS, SEEDS, figures

def test_figures(store):
    out = {{}}
    for case in CASES:
        for name, (model, rates) in MODELS.items():
            runs = []
            for seed in SEEDS:
                start = time.perf_counter()
                r = client.post(
                    "/api/xva/netting-set",
                    json={{
                        "paths": 10000, "seed": seed, "portfolio": case,
                        "borrowing_spread": 0.005, "simm_rates": rates,
                        "csa": {{**CSA, "initial_margin_model": model}},
                    }},
                )
                assert r.status_code == 200, r.text
                runs.append({{**figures(r.json()), "seconds": time.perf_counter() - start}})
            out[f"{{case}} | {{name}}"] = {{
                k: sum(x[k] for x in runs) / len(runs) for k in runs[0]
            }}
    with open({path!r}, "w") as f:
        json.dump(out, f)
"""


def figures(body: dict) -> dict:
    a, margin = body["adjustments"], body["initial_margin"]
    return {
        "received": margin["today"],
        "posted": margin["posted_today"],
        "MVA": a["mva"],
        "CVA": a["cva"]["value"],
        "DVA": a["dva"]["value"],
        "KVA": a["kva"],
    }


def measure() -> dict:
    with tempfile.TemporaryDirectory() as d:
        path = str(Path(d) / "figures.json")
        test = Path(d) / "test_figures.py"
        test.write_text(RUNNER.format(path=path))
        code = pytest.main(["-q", "-p", "no:cacheprovider", "--rootdir", d, str(test)])
        if code != 0:
            sys.exit(int(code))
        return json.loads(Path(path).read_text())


if __name__ == "__main__":
    now = measure()
    columns = list(next(iter(now.values())))
    print(f"{'':32s}" + "".join(f"{c:>12s}" for c in columns))
    for case, values in now.items():
        print(f"{case:32s}" + "".join(f"{values[c]:12.2f}" for c in columns))
