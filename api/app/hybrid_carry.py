"""The equity carry of the hybrid models (issue 635, item 2; decision of
2026-12-15).

model='hull_white' and 'heston_hull_white' discount and simulate their rates
on a Hull-White curve (the government curve by default), and Heston is
calibrated at the option market's own forwards. With a flat dividend yield q
the hybrids' equity forward S e^{-qT} / P(0, T) is the government curve's,
not the market's: on SPY the gap reached 1.9 vol points at 4 years
(benchmarks/heston_forward_gap.py). The rates stay where they are; the
equity takes a deterministic carry term structure q(T) (implied repo plus
dividend) such that

    S e^{-q(T) T} / P(0, T) = F_mkt(T)

at every pillar of the market's forward curve (each accepted chain expiry,
and the ex-dividend pillars the forward curve carries between them), so
q(T) T = ln(S P(0, T) / F_mkt(T)). The C++ model reads it as a carry
"discount" curve C(T) = e^{-q(T) T} = F_mkt(T) P(0, T) / S.

Between pillars: linear in q(T) T, i.e. log-linear in C -- a piecewise-flat
forward carry. It is the dividend-and-repo curve's usual interpolation: each
segment's carry is the one the two neighbouring forwards imply, a quote only
moves its own two segments, ∫q is exact on any simulation grid, and it is
DiscountCurve's own interpolation (models/hybrid/*). Before the first pillar
the first q, beyond the last one the last observed q(T), flat
(CurveExtrapolation::FlatZeroRate) -- with a warning when the product lives
past it, naming the last expiry used.

Under QM_OPTION_DATA=legacy the stored chain has no forward: the hybrids
keep the stored dividend yield on the Hull-White curve, as before, and a
warning says so (the least surprising choice: the legacy source's own carry,
named rather than silently replaced).
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field
from datetime import timedelta
from typing import Dict, List, Optional, Sequence, Tuple

#: A product's last date may sit this far past the last expiry (rounding of
#: day counts) before the flat extension is reported.
_HORIZON_SLACK = 0.5 / 365.0


def curve_log_discount(
    times: Sequence[float], dfs: Sequence[float], flat_rate: float, t: float
) -> float:
    """ln P(0, t) on the hybrid's curve exactly as the C++ factory builds it
    (script_model_factory.hpp): the flat `flat_rate` when there is no pillar,
    else DiscountCurve(times, dfs, CurveExtrapolation::FlatForward) --
    log-linear between pillars, from (0, 1) to the first, the last
    segment's forward past the last."""
    if t <= 0.0:
        return 0.0
    if not times:
        return -flat_rate * t
    n = len(times)
    if t <= times[0]:
        return math.log(dfs[0]) * t / times[0]
    if t >= times[-1]:
        if n == 1:
            f = -math.log(dfs[0]) / times[0]
        else:
            f = -(math.log(dfs[-1]) - math.log(dfs[-2])) / (times[-1] - times[-2])
        return math.log(dfs[-1]) - f * (t - times[-1])
    for i in range(1, n):
        if t <= times[i]:
            w = (t - times[i - 1]) / (times[i] - times[i - 1])
            return (1.0 - w) * math.log(dfs[i - 1]) + w * math.log(dfs[i])
    raise AssertionError("unreachable")


def carry_log_factor(times: Sequence[float], dfs: Sequence[float], t: float) -> float:
    """ln C(t) = -q(t) t on the carry curve as the C++ model reads it
    (CurveExtrapolation::FlatZeroRate): log-linear between pillars, the
    first pillar's q before it, the last one's beyond."""
    if t <= 0.0:
        return 0.0
    if t <= times[0]:
        return math.log(dfs[0]) * t / times[0]
    if t >= times[-1]:
        return math.log(dfs[-1]) * t / times[-1]
    for i in range(1, len(times)):
        if t <= times[i]:
            w = (t - times[i - 1]) / (times[i] - times[i - 1])
            return (1.0 - w) * math.log(dfs[i - 1]) + w * math.log(dfs[i])
    raise AssertionError("unreachable")


@dataclass(frozen=True)
class HybridCarry:
    """The carry the hybrid is priced on: `times` and `factors` C(t_i)
    (empty under legacy, where the scalar `dividend` stays), and the
    warnings the response carries."""

    times: Tuple[float, ...] = ()
    factors: Tuple[float, ...] = ()
    dividend: float = 0.0
    warnings: List[Dict] = field(default_factory=list)

    def kwargs(self) -> Dict[str, List[float]]:
        """price_script's carry_times / carry_dfs."""
        if not self.times:
            return {}
        return {"carry_times": list(self.times), "carry_dfs": list(self.factors)}

    def q(self, t: float) -> float:
        """q(t): the carry rate to t, -ln C(t) / t."""
        return -carry_log_factor(self.times, self.factors, t) / t


def implied_carry(
    spot: float,
    forward_times: Sequence[float],
    forwards: Sequence[float],
    curve_times: Sequence[float],
    curve_dfs: Sequence[float],
    flat_rate: float,
) -> Tuple[Tuple[float, ...], Tuple[float, ...]]:
    """The carry pillars C(t_i) = F_mkt(t_i) P(0, t_i) / S, so that
    S C(t_i) / P(0, t_i) = F_mkt(t_i) on the hybrid's own curve."""
    if not forward_times:
        raise ValueError("no market forward to imply the carry from")
    factors = tuple(
        f * math.exp(curve_log_discount(curve_times, curve_dfs, flat_rate, t)) / spot
        for t, f in zip(forward_times, forwards)
    )
    return tuple(forward_times), factors


def of_market(
    market,
    model: str,
    curve_times: Sequence[float],
    curve_dfs: Sequence[float],
    flat_rate: float,
    horizon: Optional[float],
) -> HybridCarry:
    """The hybrid's carry on a ticker's market: the market's forward curve
    under chain_iv, the stored dividend yield under legacy (with a warning).
    `horizon`: the product's last date in years from the market date, to
    report a flat extension past the last expiry."""
    curve = getattr(market, "curve", None)
    if curve is None or not curve.times:
        return HybridCarry(
            dividend=market.dividend,
            warnings=[
                {
                    "code": "hybrid_carry_flat_dividend",
                    "severity": "warning",
                    "message": (
                        f"model='{model}': the stored option data "
                        f"(QM_OPTION_DATA={getattr(market, 'option_data', 'legacy')}) "
                        "carries no forward, so the equity is carried at the stored "
                        f"dividend yield q = {market.dividend:.4%} on the rates "
                        "curve, F(T) = S e^{-qT} / P(0, T), not at the option "
                        "market's forwards the Heston smile was fitted around."
                    ),
                }
            ],
        )
    pillars = [(t, f) for t, f in zip(curve.times, curve.forwards) if t > 0.0]
    times, factors = implied_carry(
        market.spot,
        [t for t, _ in pillars],
        [f for _, f in pillars],
        curve_times,
        curve_dfs,
        flat_rate,
    )
    carry = HybridCarry(times, factors, 0.0, [])
    last = times[-1]
    if horizon is not None and horizon > last + _HORIZON_SLACK:
        expiry = market.valuation_date + timedelta(days=round(last * 365.0))
        carry.warnings.append(
            {
                "code": "hybrid_carry_beyond_last_expiry",
                "severity": "warning",
                "message": (
                    f"model='{model}': the product runs to {horizon:.2f}y, past the "
                    f"last option expiry with a market forward ({expiry.isoformat()}, "
                    f"{last:.2f}y). The equity carry (implied repo and dividend) is "
                    f"held flat beyond it at q = {carry.q(last):.4%}, its value to "
                    "that expiry."
                ),
            }
        )
    return carry
