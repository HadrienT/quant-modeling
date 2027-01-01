"""The hedges frozen for the backtest on S&P 500 options (WP 25, M11).

    python -m qmml.historical_hedge bank --out DIR --workers 4
    python -m qmml.historical_hedge train --out DIR --cost 0.0005 --seed 101
    python -m qmml.historical_hedge histories --out DIR --first 0 --count 100
    python -m qmml.historical_hedge freeze --out DIR

Everything here is simulated: no market data is read. `freeze` writes what the
study `learned-hedge` of quant-research takes: `models.json` (the rules and
networks), `fixture.json` (a few paths and the positions expected on them), and
`histories.npz`, the gains of every rule on histories as long as the real one,
from which that study computes what its test can find.
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path

import numpy as np
import torch

from . import risk
from .learned_hedge import TrainingSettings, batch_cvar
from .stochastic_vol import YEAR, VolPaths, World, bank, draw_world, surface
from .twin import DTYPE
from .vol_aware_hedge import (
    FittedRule,
    VolBand,
    delta,
    edges,
    fit,
    follow,
    leland,
    premium,
    scaled_pnl,
    size,
    whalley_wilmott,
)

SESSIONS = 63
LIFE = SESSIONS / YEAR
COSTS = ("0.0001", "0.0005", "0.002")
SEEDS = (101, 102, 103, 104, 105)
BANKS = {"train": (20270101, 600, 1600), "tune": (20270102, 120, 1500)}
BANKS["test"] = (20270103, 120, 1500)
HISTORY_SEED, MONTHS, STEP = 20270104, 200, 21
NETWORK = TrainingSettings(
    iterations=1500, batch_paths=2048, lr=0.02, final_lr=1e-4, warmup=100, clip=1.0
)
RULE = TrainingSettings(
    iterations=600, batch_paths=2048, lr=0.05, final_lr=1e-4, warmup=100, clip=1.0
)
WIDTHS = [round(-2.0 + 0.125 * i, 3) for i in range(21)]  # -log(aversion) / 3

# An E-mini S&P 500 future, in index points: tick, vol above which the spread is
# wider than a tick, tick of the calendar spread, fees of one side ($2.25 for $50
# a point). Sources: quant-research, studies/learned-hedge/protocol, section 5.
TICK, TICK_VOL, ROLL_TICK, FEES = 0.25, 0.16, 0.05, 0.045
# Mean close of the S&P 500 by year, 2010 to 2026, rounded (Cboe).
LEVELS = [1140, 1268, 1379, 1644, 1931, 2061, 2095, 2449, 2746, 2913, 3218, 4273]
LEVELS += [4099, 4284, 5428, 6217, 7298]
FIRST_MONTH = 3  # the first option of the test expires in April 2010


def times(sessions: int = SESSIONS) -> torch.Tensor:
    return torch.arange(sessions + 1, dtype=DTYPE) / YEAR


def load(out: Path, name: str) -> VolPaths:
    f, vols = torch.load(out / f"{name}.pt", mmap=True)
    return VolPaths(times(), f, vols)


def pnl(rule, market: VolPaths, cost: float, chunk: int = 20_000) -> torch.Tensor:
    count = market.spots.shape[0]
    with torch.no_grad():
        parts = [
            scaled_pnl(rule, market.take(torch.arange(i, min(i + chunk, count))), cost)
            for i in range(0, count, chunk)
        ]
    return torch.cat(parts)


def network(cost: float, state=None) -> VolBand:
    net = VolBand(cost, LIFE)
    if state is not None:
        net.load_state_dict(state)
    return net


def history(number: int) -> VolPaths:
    """One world followed for the length of the real sample: an at-the-money
    option sold every month, neighbours sharing their sessions."""
    rng = np.random.default_rng([HISTORY_SEED, number])
    w: World = draw_world(rng)
    smile, substeps = surface(w, SESSIONS), 4
    n, dt = (MONTHS - 1) * STEP + SESSIONS, 1.0 / (YEAR * 4)
    drawn = rng.standard_normal((n, substeps, 3))
    jumps = rng.poisson(w.jumps * dt, (n, substeps))
    drift, other = w.jumps * w.jump_mean() * dt, math.sqrt(1.0 - w.rho**2)
    x, v = 0.0, w.theta
    logs, variances = [x], [v]
    for i in range(n):
        for j in range(substeps):
            a, b, g = drawn[i, j]
            k, root = jumps[i, j], math.sqrt(max(v, 0.0) * dt)
            x += -0.5 * root**2 + root * a + w.mu * k + w.delta * math.sqrt(k) * g
            x -= drift
            v += w.kappa * (w.theta - max(v, 0.0)) * dt
            v += w.xi * root * (w.rho * a + other * b)
        logs.append(x)
        variances.append(max(v, 0.0))
    rows = np.arange(MONTHS)[:, None] * STEP + np.arange(SESSIONS + 1)
    f = np.array(logs)[rows]
    f = f - f[:, :1]
    left = np.arange(SESSIONS, 0, -1)
    vols = smile(left, np.array(variances)[rows[:, :-1]], -f[:, :-1])
    return VolPaths(times(), torch.as_tensor(np.exp(f)), torch.as_tensor(vols))


def dated_pnl(rule, market: VolPaths, points: float = FEES) -> torch.Tensor:
    """P&L over `size` of the monthly options of whole histories, each trade
    billed as an E-mini future of that year: half a spread that widens with the
    vol, `points` of fees, and one roll a quarter."""
    with torch.no_grad():
        book = follow(rule, market, 0.0)
    count = market.spots.shape[0]
    month = torch.arange(count) % MONTHS + FIRST_MONTH  # of expiry, 0 in January 2010
    level = torch.tensor(LEVELS, dtype=DTYPE)[(month // 12).clamp(max=len(LEVELS) - 1)]
    spread = TICK * torch.clamp(market.vols / TICK_VOL, min=1.0)
    held = book.positions
    moved = torch.diff(held, dim=1, prepend=torch.zeros_like(held[:, :1])).abs()
    paid = ((0.5 * spread + points) * moved).sum(1)
    # The third Friday of the last quarterly expiry is 21 or 42 sessions before
    # the option's end, and the roll 6 sessions earlier; none in a quarterly month.
    late = (month + 1) % 3
    for k in (1, 2):
        roll = (late == k).to(DTYPE) * held[:, SESSIONS - 21 * k - 6].abs()
        paid = paid + roll * (0.5 * ROLL_TICK + 2.0 * points)
    # The strike is the index at the sale: points over the level are strikes.
    return (book.pnl + premium(market) - paid / level) / size(market)


def tuned_band(out: Path, cost: float) -> float:
    """Whalley & Wilmott's width of lowest CVaR on the tuning markets."""
    market = load(out, "tune")
    values = [
        risk.cvar(pnl(whalley_wilmott(cost, g), market, cost), 0.95).value
        for g in WIDTHS
    ]
    best = int(np.argmin(values))
    if best in (0, len(WIDTHS) - 1):
        raise RuntimeError("the best width is at the end of the grid")
    return WIDTHS[best]


def rules(out: Path, cost: str) -> dict[str, list]:
    c = float(cost)
    fitted = FittedRule(c)
    fitted.load_state_dict(torch.load(out / f"fitted-{cost}.pt"))
    nets = [network(c, torch.load(out / f"net-{cost}-{s}.pt")) for s in SEEDS]
    return {
        "delta": [delta],
        "leland": [leland(c, 1.0 / YEAR)],
        "band": [whalley_wilmott(c, tuned_band(out, c))],
        "fitted": [fitted],
        "network": nets,
    }


def _layers(net: VolBand) -> list[dict]:
    return [
        {"weight": x.weight.tolist(), "bias": x.bias.tolist()} for x in net.net.linears
    ]


def _fixture(found: dict[str, dict[str, list]], market: VolPaths) -> dict:
    """Edges of every band on a few paths, to check another implementation."""
    out = {"forward": market.spots.tolist(), "vol": market.vols.tolist(), "costs": {}}
    for cost, named in found.items():
        out["costs"][cost] = {}
        for name, seeds in named.items():
            with torch.no_grad():
                low, high = edges(seeds[0], market)
                gain = scaled_pnl(seeds[0], market, float(cost))
            out["costs"][cost][name] = {
                "low": low.tolist(),
                "high": high.tolist(),
                "gain": gain.tolist(),
            }
    return out


def freeze(out: Path) -> None:
    test, found = load(out, "test"), {c: rules(out, c) for c in COSTS}
    models, table = {"costs": {}, "seeds": list(SEEDS)}, {}
    for cost, named in found.items():
        models["costs"][cost] = {
            "band": named["band"][0].weights[3].item(),
            "fitted": named["fitted"][0].weights.tolist(),
            "networks": [_layers(net) for net in named["network"]],
        }
        table[cost] = {}
        for name, seeds in named.items():
            runs = [pnl(rule, test, float(cost)) for rule in seeds]
            table[cost][name] = {
                "cvar95": [risk.cvar(x, 0.95).value for x in runs],
                "cvar99": [risk.cvar(x, 0.99).value for x in runs],
                "deviation": [x.std().item() for x in runs],
                "mean": [x.mean().item() for x in runs],
            }
    (out / "models.json").write_text(json.dumps(models))
    (out / "simulated.json").write_text(json.dumps(table, indent=1))
    few = test.take(torch.arange(0, 180_000, 45_000))
    (out / "fixture.json").write_text(json.dumps(_fixture(found, few)))
    parts = [torch.load(p) for p in sorted(out.glob("history-*.pt"))]
    f, vols = (torch.cat([p[i] for p in parts]) for i in (0, 1))
    market, gains = VolPaths(times(), f, vols), {}
    for cost, named in found.items():
        for name, seeds in named.items():
            runs = torch.stack([pnl(rule, market, float(cost)) for rule in seeds])
            gains[f"{cost} {name}"] = runs.reshape(len(seeds), -1, MONTHS).numpy()
            if cost == COSTS[0]:
                runs = torch.stack([dated_pnl(rule, market) for rule in seeds])
                gains[f"dated {name}"] = runs.reshape(len(seeds), -1, MONTHS).numpy()
    np.savez_compressed(out / "histories.npz", **gains)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("action", choices=["bank", "train", "histories", "freeze"])
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--workers", type=int, default=1)
    parser.add_argument("--cost", choices=COSTS)
    parser.add_argument("--seed", type=int, help="a network; none: the fitted rule")
    parser.add_argument("--first", type=int, default=0)
    parser.add_argument("--count", type=int, default=50)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    if args.action == "bank":
        for name, (seed, worlds, paths) in BANKS.items():
            drawn = bank(seed, worlds, paths, SESSIONS, workers=args.workers)
            torch.save(drawn, args.out / f"{name}.pt")
    elif args.action == "train":
        cost, market = float(args.cost), load(args.out, "train")
        if args.seed is None:
            rule, settings = FittedRule(cost), RULE
            name = f"fitted-{args.cost}.pt"
        else:
            rule = network(cost)
            settings = TrainingSettings(**{**vars(NETWORK), "seed": args.seed})
            name = f"net-{args.cost}-{args.seed}.pt"
        fit(rule, market, cost, batch_cvar(0.95), settings)
        torch.save(rule.state_dict(), args.out / name)
    elif args.action == "histories":
        drawn = [history(i) for i in range(args.first, args.first + args.count)]
        pair = torch.cat([h.spots for h in drawn]), torch.cat([h.vols for h in drawn])
        torch.save(pair, args.out / f"history-{args.first:04d}.pt")
    else:
        freeze(args.out)


if __name__ == "__main__":
    main()
