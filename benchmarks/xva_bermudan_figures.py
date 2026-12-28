"""The xVA figures of the site for a Bermudan and a script, on the test market of
api/tests/test_xva.py: run at two commits to compare them (issue #946,
blueprint/wp/23-xva.md section 14.31).

    PYTHONPATH=. python benchmarks/xva_bermudan_figures.py --out before.json
    PYTHONPATH=. python benchmarks/xva_bermudan_figures.py --against before.json

Needs the `quantmodeling` module of the commit measured, and pytest (the test
market is a fixture). Eleven cases: the "bermudan" and "cancellable" demo netting
sets without a CSA, the first again under a CSA whose cash flows are withheld,
a swap written as a script, then the native swap, without and with it
(issue #956), and two options written as scripts that pay only on their last
date, alone in their netting set, without and with it (issue #978);
10 000 paths, three seeds each. No figure of a real market.
"""

import argparse
import datetime
import json
import sys
import tempfile
from pathlib import Path

import pytest

CSA = {"cashflows": "withheld"}


def _year(k: int) -> str:
    """Year k of a script on the test market, whose curve is dated AS_OF."""
    return (datetime.date(2026, 9, 30) + datetime.timedelta(days=365 * k)).isoformat()


# The right, in five years, to the value of a payer swap of 10 M over the five
# years after, settled in cash; and to sell a zero-coupon bond of year 10.
_ANNUITY = " + ".join(f"df({_year(k)})" for k in range(6, 11))
SWAPTION = f"{_year(5)}\n    pays 10000000 * max(1 - df({_year(10)}) - 0.0495 * ({_ANNUITY}), 0)\n"
BOND_PUT = f"{_year(5)}\n    pays 10000000 * max(0.785 - df({_year(10)}), 0)\n"

CASES = {
    "bermudan": {"portfolio": "bermudan"},
    "cancellable": {"portfolio": "cancellable"},
    "bermudan, CSA": {"portfolio": "bermudan", "csa": CSA},
    "swap as a script": {"portfolio": "scripted_swap"},
    "swap as a script, CSA": {"portfolio": "scripted_swap", "csa": CSA},
    "cash-settled swaption as a script": {
        "portfolio": "custom",
        "scripts": [{"script": SWAPTION}],
    },
    "cash-settled swaption as a script, CSA": {
        "portfolio": "custom",
        "scripts": [{"script": SWAPTION}],
        "csa": CSA,
    },
    "bond put as a script": {"portfolio": "custom", "scripts": [{"script": BOND_PUT}]},
    "bond put as a script, CSA": {
        "portfolio": "custom",
        "scripts": [{"script": BOND_PUT}],
        "csa": CSA,
    },
    "native swap": {"portfolio": "single_swap"},
    "native swap, CSA": {"portfolio": "single_swap", "csa": CSA},
}
SEEDS = (42, 7, 2026)

# Run by pytest for the `store` fixture, the synthetic market of the tests.
RUNNER = """
import json
from api.tests.test_xva import client, store
from benchmarks.xva_bermudan_figures import CASES, SEEDS, figures

def test_figures(store):
    out = {{}}
    for name, case in CASES.items():
        for seed in SEEDS:
            r = client.post(
                "/api/xva/netting-set",
                json={{"paths": 10000, "seed": seed, "borrowing_spread": 0.005, **case}},
            )
            assert r.status_code == 200, r.text
            out[f"{{name}}, seed {{seed}}"] = figures(r.json())
    with open({path!r}, "w") as f:
        json.dump(out, f)
"""


def figures(body: dict) -> dict:
    a, risk = body["adjustments"], body["risk"]
    value = lambda x: x["value"] if isinstance(x, dict) else x
    return {
        "value today": body["value_today"],
        "CVA": value(a["cva"]),
        "DVA": value(a["dva"]),
        "KVA": value(a["kva"]),
        "EPE": risk["epe"],
        "EEPE": risk["eepe"],
        "peak PFE": max(risk["pfe"]),
    }


def measure() -> dict:
    with tempfile.TemporaryDirectory() as d:
        path = str(Path(d) / "figures.json")
        test = Path(d) / "test_figures.py"
        test.write_text(RUNNER.format(path=path))
        code = pytest.main(
            ["-q", "-p", "no:cacheprovider", "--rootdir", d, str(test)],
            plugins=[],
        )
        if code != 0:
            sys.exit(int(code))
        return json.loads(Path(path).read_text())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--against", help="the output of an earlier run")
    parser.add_argument("--out", help="write the figures there")
    args = parser.parse_args()
    now = measure()
    if args.out:
        Path(args.out).write_text(json.dumps(now, indent=1))
    before = json.loads(Path(args.against).read_text()) if args.against else None
    for case, values in now.items():
        print(case)
        for name, v in values.items():
            line = f"  {name:12s} {v:16.2f}"
            if before:
                b = before[case][name]
                line += f"   before {b:16.2f}"
                if b:
                    line += f"   {100.0 * (v / b - 1.0):+7.2f} %"
            print(line)
