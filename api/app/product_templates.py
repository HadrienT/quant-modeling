"""Term sheet -> payoff script: the structured products of the library as
products with named terms (blueprint/wp/16-scripting.md §8.8).

Each product is one readable script in product_library/*.qms, opening with a
header the site reads:

    # title: Worst-of Phoenix autocall
    # category: Multi-asset
    # underlyings: 3
    # quanto: USD                      (optional: one underlying listed in
                                       another currency, paid in this one)
    # market: rates                    (optional: no stock -- priced on the
                                       government curve, by Hull-White)
    # eps: 0.01                        (optional: the smoothing half-width of
                                       its adjoint greeks as a fraction of the
                                       initial level -- 0.01 smooths over
                                       +- 1 % of s0 (#376) -- measured: WP 26,
                                       qm_gpu_fuzzy_eps_bench)
    # greeks: separate                 (with eps: "joint", one smoothed run
                                       for the price and the greeks; or
                                       "separate", the price unsmoothed and the
                                       greeks from a second, smoothed run; or
                                       "last-step", for a script on
                                       lastStepDigital: its own greeks, except
                                       under the models where they fail
                                       (LAST_STEP_FALLBACK_MODELS), which take
                                       them from the threshold smoothed at eps;
                                       or "knock-out", for a script on
                                       knockOutAbove / Below: the same, the
                                       thresholds the knock-outs stand for;
                                       or "knock-out-separate", for one that
                                       also keeps comparisons: as
                                       "knock-out", with its greeks from a
                                       second run smoothed at eps under
                                       every model;
                                       or, with no eps, "unsmoothed": a
                                       product whose jumps were measured to
                                       cost its unsmoothed adjoint greeks
                                       less than any width does -- the
                                       himalaya, WP 26 § #721)
    # greeks-preintegrated: slv        (optional, with a second greeks run:
                                       the models, among PREINTEGRATED_MODELS,
                                       under which that run integrates the
                                       thresholds instead of smoothing them;
                                       the smoothed run stays the fallback
                                       where the engine refuses. WP 26 § #747)
    # curve: sofr                      (optional, rates only: the USD SOFR
                                       curve of the traded swaps, Hull-White
                                       calibrated to the traded swaptions)
    # source: ...                      (one line per source, at least one)
    # summary: ...
    # param: coupon = 0.025 | percent | Quarterly coupon, % of notional

Every `param` is assigned at the script's first event (`    coupon = 0.025`)
and used by name below, so a term sheet only replaces those numbers: the
script priced is the file, with the investor's terms. Units: `percent` is a
fraction (0.025 = 2.5 %), `amount` a cash amount, `number` a plain number.

Dates: a template is written on fixed dates; render() moves every date by the
same whole number of weeks so that the first one falls a week after the
valuation date (weekdays, and so business days and schedules, are kept).

The same files feed the scripting page's library and the pricing page's
catalog through web/src/shared/products/scripted.gen.json
(scripts/gen_product_library.py, checked by CI).
"""

from __future__ import annotations

import math
import re
from dataclasses import dataclass, field
from datetime import date, timedelta
from functools import lru_cache
from pathlib import Path
from typing import Dict, List, Mapping, Optional, Tuple

from .term_schedule import Schedule
from . import term_schedule

LIBRARY = Path(__file__).with_name("product_library")
LEAD_DAYS = 7
UNITS = ("percent", "amount", "number", "side")

_META = re.compile(
    r"^# (title|category|underlyings|quanto|market|curve|eps|greeks|greeks-preintegrated|parts-models|source|summary): (.+)$"
)
_PARAM = re.compile(r"^# param: (\w+) = (\S+) \| (\w+) \| (.+)$")
_ISO = re.compile(r"\b\d{4}-\d{2}-\d{2}\b")


@dataclass(frozen=True)
class Param:
    name: str
    default: float
    unit: str
    label: str


@dataclass(frozen=True)
class Template:
    slug: str
    title: str
    category: str
    underlyings: int
    sources: tuple
    summary: str
    params: tuple
    #: The file, header included.
    text: str
    #: The file without its metadata lines: what an editor shows.
    script: str = field(repr=False)
    #: Payment currency of a quanto (one underlying listed in another
    #: currency, priced on `underlyings` with `currency`); None otherwise.
    quanto: str | None = None
    #: "rates": the script reads no stock, only the curve (df(), fwdRate());
    #: priced by Hull-White fitted to the currency's government curve.
    market: str = "equity"
    #: The curve of a rates product: "government" (the currency's, chosen
    #: on the request) or "sofr" (USD SOFR from the swaps DTCC published,
    #: Hull-White calibrated to the swaptions traded with them: swaps and
    #: swaptions, rates_derivatives.sofr_hull_white).
    curve: str = "government"
    #: The smoothing half-width of its adjoint greeks (None: none), as a
    #: fraction of the product's initial level s0 -- every library script
    #: compares a spot to `level * s0` -- so that it smooths the same share
    #: of the move on a $20 stock as on a $700 one (#376): the ramp's width
    #: is eps * s0 (width()). And how the price is
    #: taken: "joint" from the smoothed run (its bias measured below half an
    #: error), "separate" from a second, unsmoothed run (WP 26 §5, #226
    #: follow-up), or "last-step" (smoothed_last_step).
    eps: float | None = None
    greeks: str = "joint"
    #: Signed parts (#369 L2b): (+1 or -1, script), the product's price
    #: their signed sum -- a knock-in as the vanilla less the knock-out,
    #: E[1{hit} f] = E[f] - E[1{alive} f], since the paths a knock-out's
    #: conditioned step simulates never touch the barrier. Written after the
    #: script in "# part: +" / "# part: -" sections, the same terms and the
    #: same dates; the Price page's Monte-Carlo prices them (render_parts),
    #: every other use reads `script`, the product as one hard script.
    parts: tuple = ()
    #: The models the parts are priced under (`# parts-models: heston`,
    #: #380); empty: every model. Under the others the Price page prices
    #: `script`, the hard script, as before.
    parts_models: tuple = ()
    #: The models whose greeks run is preintegrated, not smoothed
    #: (`# greeks-preintegrated: slv`, #747); empty: none.
    preintegrated_models: tuple = ()

    @property
    def on_performances(self) -> bool:
        """Whether its `# eps:` is a width on performances: a product on
        several underlyings compares each spot to its own initial level as
        spot(i) / s_i (a worst-of, an altiplano's barrier, a himalaya's
        best), so one width serves every asset whatever its price and is
        eps itself (template_width, #721). A product on one underlying
        compares its spot to `level * s0`: eps * s0 (#376)."""
        return self.underlyings > 1


_PART = re.compile(r"^# part: ([+-])\s*(.*)$")
#: A script's `if ... then` conditions, and a level times an initial
#: fixing inside one (a multi-asset template's check, #721).
_CONDITION = re.compile(r"\bif\b(.*?)\bthen\b")
_LEVEL_TIMES_S0 = re.compile(r"\*\s*s\d+\b")

#: A part priced by its closed form rather than its Monte Carlo (#380):
#: `# closed-form: <kind> <strike>[; units <units>]` inside the part, kind
#: `call` or `put` (units x max(+-(S(T) - strike), 0)) or `stock` (units x
#: S(T), no strike), paid on the part's last date; strike and units are
#: expressions in the part's terms and s0 (+ - * / and parentheses). The
#: script below it stays the oracle its test prices by Monte Carlo.
_CLOSED_FORM = re.compile(r"^[^\S\n]*# closed-form: (\w+)([^\n]*)$", re.M)
_UNITS = re.compile(r"units\s+(\S.*)")
CLOSED_FORM_KINDS = ("call", "put", "stock")


def closed_form_of(part: str) -> Optional[Tuple[str, str, str]]:
    """(kind, strike expression, units expression) of a part's
    `# closed-form:` line, or None."""
    # split by hand rather than by one pattern for the whole line
    for m in _CLOSED_FORM.finditer(part):
        strike, semicolon, rest = m.group(2).partition(";")
        units = _UNITS.fullmatch(rest.strip()) if semicolon else None
        if units or not semicolon:
            return m.group(1), strike.strip() or "0", units.group(1) if units else "1"
    return None


def evaluate(expr: str, names: Mapping[str, float]) -> float:
    """An arithmetic expression of a closed-form line: numbers, names,
    + - * / and parentheses, nothing else."""
    import ast
    import operator

    ops = {
        ast.Add: operator.add,
        ast.Sub: operator.sub,
        ast.Mult: operator.mul,
        ast.Div: operator.truediv,
    }

    def ev(n):
        if isinstance(n, ast.Expression):
            return ev(n.body)
        if isinstance(n, ast.Constant) and isinstance(n.value, (int, float)):
            return float(n.value)
        if isinstance(n, ast.Name):
            if n.id not in names:
                raise ValueError(f"closed-form: unknown name {n.id}")
            return float(names[n.id])
        if isinstance(n, ast.BinOp) and type(n.op) in ops:
            return ops[type(n.op)](ev(n.left), ev(n.right))
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, ast.USub):
            return -ev(n.operand)
        raise ValueError(f"closed-form: unsupported expression {expr!r}")

    return ev(ast.parse(expr, mode="eval"))


def fuzzy_self_referencing_flags(script: str, valuation_date: date) -> List[str]:
    """The flags a fuzzy run of `script` tests in the condition of an `if`
    that assigns them (#743, #755): `if alive = 1 and spot() >= b then ...
    alive = 0`. The C++ analyzer's fact
    (ScriptAnalysis::fuzzy_self_referencing_flags, detail::FuzzyFlagScan),
    read off the parsed script, the one check the Scripting page's warning
    uses too (#752).

    Smoothed (fuzzy), a discrete test of a 0 / 1 flag is a degree equal to
    the flag (DomainProcessor::discrete_band) and the `if` blends what its
    branches assign with the condition's degree, `and` being a min: the
    branch that resets the flag removes min(alive, d) * alive instead of
    d * alive. A path the smoothing half redeemed at one date and well above
    the level at the next keeps alive * (1 - alive) instead of 0 and goes on
    paying -- a price bias of the order of the width, not of its square.
    Written as Savine's smoothed barrier (Modern Computational Finance,
    2018, §6.3: payoff = alive * payoff), the flows paid times the flag and
    the flag reset under the spot's condition alone, the product is the
    same and the smoothing exact to the second order. A flag set under
    `call()` / `exercise()` alone stays crisp and is not reported.
    """
    import quantmodeling as qm

    analysis = qm.validate_script(script, valuation_date.isoformat(), "ACT/365F")
    return list(analysis["analysis"]["fuzzy_self_referencing_flags"])


def parse(slug: str, text: str, check_smoothing: bool = True) -> Template:
    """A library product from its .qms text. `check_smoothing`: refuse a
    flag tested in the `if` that resets it (#743, #755), a check the
    quantmodeling module runs; only the catalog generator, which writes what
    the site shows and runs without the wheel (the CI job api-contract),
    leaves it to the API's start and pytest, which run it on every
    template."""
    meta: Dict[str, str] = {}
    sources: List[str] = []
    params: List[Param] = []
    body: List[str] = []
    parts: List[tuple] = []
    for line in text.splitlines():
        m, p = _META.match(line), _PARAM.match(line)
        if (q := _PART.match(line)) is not None:
            parts.append((1 if q.group(1) == "+" else -1, []))
        elif parts:
            parts[-1][1].append(line)
        elif p:
            name, default, unit, label = p.groups()
            if unit not in UNITS:
                raise ValueError(f"{slug}: unknown unit '{unit}' for {name}")
            params.append(Param(name, float(default), unit, label.strip()))
        elif m and m.group(1) == "source":
            sources.append(m.group(2).strip())
        elif m:
            meta[m.group(1)] = m.group(2).strip()
        else:
            body.append(line)
    while body and re.fullmatch(r"#?\s*", body[0]):
        body.pop(0)
    t = Template(
        slug=slug,
        title=meta["title"],
        category=meta["category"],
        underlyings=int(meta["underlyings"]),
        sources=tuple(sources),
        summary=meta["summary"],
        params=tuple(params),
        text=text,
        script="\n".join(body) + "\n",
        quanto=meta.get("quanto"),
        market=meta.get("market", "equity"),
        curve=meta.get("curve", "government"),
        eps=float(meta["eps"]) if "eps" in meta else None,
        greeks=meta.get("greeks", "joint"),
        parts=tuple(
            (sign, "\n".join(lines).strip("\n") + "\n") for sign, lines in parts
        ),
        parts_models=tuple(
            m.strip() for m in meta.get("parts-models", "").split(",") if m.strip()
        ),
        preintegrated_models=tuple(
            m.strip()
            for m in meta.get("greeks-preintegrated", "").split(",")
            if m.strip()
        ),
    )
    if t.greeks not in GREEKS_MODES:
        raise ValueError(f"{slug}: greeks must be one of {', '.join(GREEKS_MODES)}")
    if t.greeks.startswith("knock-out") and (
        t.eps is None or "knockOut" not in t.script
    ):
        raise ValueError(
            f"{slug}: greeks '{t.greeks}' needs eps and knockOutAbove / knockOutBelow"
        )
    if t.greeks == "unsmoothed" and t.eps is not None:
        raise ValueError(f"{slug}: greeks 'unsmoothed' takes no eps")
    if t.greeks == "last-step" and (t.eps is None or "lastStepDigital" not in t.script):
        raise ValueError(f"{slug}: greeks 'last-step' needs eps and lastStepDigital")
    if t.preintegrated_models and (
        t.eps is None
        or t.greeks == "joint"
        or t.underlyings != 1
        or not set(t.preintegrated_models) <= set(PREINTEGRATED_MODELS)
    ):
        raise ValueError(
            f"{slug}: greeks-preintegrated names models among "
            f"{', '.join(PREINTEGRATED_MODELS)}, on one underlying, for a product "
            "whose greeks come from a second run smoothed at eps"
        )
    if t.eps is not None and not t.eps > 0:
        raise ValueError(f"{slug}: eps must be positive")
    if t.eps is not None and t.on_performances:
        # its width is eps itself (template_width): every condition must
        # compare performances spot(i) / s_i, never a spot to `level * s_i`,
        # whose units are asset i's price (#721)
        for cond in _CONDITION.findall(t.script):
            if _LEVEL_TIMES_S0.search(cond):
                raise ValueError(
                    f"{slug}: on several underlyings, a smoothed condition compares "
                    f"performances (spot(i) / s_i), not `level * s_i`: {cond.strip()}"
                )
    span = lambda s: (min(_ISO.findall(s)), max(_ISO.findall(s)))  # noqa: E731
    if t.parts_models and not t.parts:
        raise ValueError(f"{slug}: parts-models without parts")
    for sign, part in t.parts:
        if (c := closed_form_of(part)) is not None and c[0] not in CLOSED_FORM_KINDS:
            raise ValueError(f"{slug}: closed-form kind is one of {CLOSED_FORM_KINDS}")
        # render dates every part from its first date and stretches it to
        # its last: the parts must span the script's dates exactly
        if not _ISO.findall(part) or span(part) != span(t.script):
            raise ValueError(
                f"{slug}: a part must start and end on the script's first and last dates"
            )
    if t.market not in ("equity", "rates"):
        raise ValueError(f"{slug}: unknown market '{t.market}'")
    if t.curve not in ("government", "sofr"):
        raise ValueError(f"{slug}: unknown curve '{t.curve}'")
    if t.curve != "government" and t.market != "rates":
        raise ValueError(f"{slug}: a curve is for a rates product (# market: rates)")
    for prm in t.params:
        if not _assignment(prm.name).search(t.script):
            raise ValueError(f"{slug}: param {prm.name} is never assigned")
    # Every library script may run smoothed (its greeks under `# eps:`, or
    # the Scripting page's fuzzy switch): none may test a flag in the `if`
    # that resets it (#743). Checked on the script as rendered at its
    # default terms, dated from its own first date, and on each part.
    if not check_smoothing:
        return t
    first = min(date.fromisoformat(d) for d in _ISO.findall(t.script))
    for code in (t.script, *(part for _, part in t.parts)):
        rendered = _render_text(t, code, {}, first, LEAD_DAYS, None, None, None)
        for flag in fuzzy_self_referencing_flags(rendered, first):
            raise ValueError(
                f"{slug}: flag '{flag}' is tested in the condition of an `if` that "
                f"assigns it; smoothed, that is a bias of the order of the width: "
                f"pay the flows times '{flag}' and reset it under the other "
                "conditions alone (fuzzy_self_referencing_flags)"
            )
    return t


def _assignment(name: str) -> "re.Pattern[str]":
    return re.compile(rf"^([^\S\n]+{re.escape(name)} = )(\S+)$", re.M)


#: Whether templates() runs parse's smoothing check, which needs the
#: quantmodeling module. True everywhere but scripts/gen_product_library.py,
#: which writes the catalog the site shows without the wheel (the CI job
#: api-contract); the API's start and pytest run the check on every template.
CHECK_SMOOTHING = True


@lru_cache(maxsize=1)
def templates() -> Dict[str, Template]:
    return {
        p.stem: parse(p.stem, p.read_text(encoding="utf-8"), CHECK_SMOOTHING)
        for p in sorted(LIBRARY.glob("*.qms"))
    }


def get(slug: str) -> Template:
    try:
        return templates()[slug]
    except KeyError:
        raise ValueError(
            f"unknown scripted product '{slug}' (known: {', '.join(templates())})"
        ) from None


def _fmt(x: float) -> str:
    return repr(float(x)) if not float(x).is_integer() else str(int(x))


def align_dates(script: str, valuation_date: date, lead_days: int = LEAD_DAYS) -> str:
    """Moves every date by whole weeks so that the first falls `lead_days`
    to `lead_days` + 6 days after the valuation date (whole weeks keep every
    date on its weekday)."""
    dates = [date.fromisoformat(d) for d in _ISO.findall(script)]
    if not dates:
        return script
    gap = (valuation_date + timedelta(days=lead_days) - min(dates)).days
    weeks = -(-gap // 7)  # ceiling
    if weeks == 0:
        return script
    shift = timedelta(weeks=weeks)
    return _ISO.sub(lambda m: (date.fromisoformat(m[0]) + shift).isoformat(), script)


def start_on(script: str, start: date) -> str:
    """Moves every date by the same number of days so that the first is
    `start` (the Price page's library products start on the valuation date,
    their first fixing today's spot). Dates may then fall on a weekend: the
    simulation runs on calendar time, and a schedule() still adjusts its own
    dates."""
    dates = [date.fromisoformat(d) for d in _ISO.findall(script)]
    if not dates:
        return script
    shift = start - min(dates)
    return _ISO.sub(lambda m: (date.fromisoformat(m[0]) + shift).isoformat(), script)


def _weekday(d: date) -> date:
    """A Saturday or a Sunday rolled to the Monday after."""
    return d + timedelta(days=(7 - d.weekday()) % 7) if d.weekday() >= 5 else d


def span_years(slug: str) -> float:
    """The template's length: its last date from its first, in years."""
    dates = [date.fromisoformat(d) for d in _ISO.findall(get(slug).script)]
    return (max(dates) - min(dates)).days / 365.25


def stretch(script: str, years: float) -> str:
    """Every date moved away from the first in proportion, so that the last
    falls `years` after it; a weekend date rolls to the Monday after. A
    schedule() keeps its frequency (a two-year quarterly autocall gets eight
    observations), a written date keeps its place in the product's life."""
    dates = sorted({date.fromisoformat(d) for d in _ISO.findall(script)})
    if len(dates) < 2 or not years > 0:
        return script
    first, span = dates[0], (dates[-1] - dates[0]).days
    target = round(years * 365.25)
    moved: Dict[date, date] = {}
    last = first
    for d in dates:
        n = _weekday(first + timedelta(days=round((d - first).days * target / span)))
        if d != first and n <= last:  # shrunk onto its predecessor: keep the order
            n = _weekday(last + timedelta(days=1))
        moved[d] = n
        last = n
    return _ISO.sub(lambda m: moved[date.fromisoformat(m[0])].isoformat(), script)


#: Rates products whose dates are their coupons': the script is written for
#: the asked length (and expiry) rather than stretched, every period a year.
RATES_GENERATED = ("interest-rate-swap", "european-swaption", "bermudan-swaption")


def _add_years(d: date, years: float) -> date:
    whole = int(years)
    if abs(years - whole) < 1e-9:
        try:
            return d.replace(year=d.year + whole)
        except ValueError:  # 29 February
            return d.replace(year=d.year + whole, day=28)
    return d + timedelta(days=round(years * 365.25))


def _rates_body(slug: str, first: date, tenor: int, expiry: float) -> str:
    """The script of a swap or a swaption on annual periods, its terms the
    template's assignments (filled by render)."""
    t = get(slug)
    head = [first.isoformat()] + [f"    {p.name} = {_fmt(p.default)}" for p in t.params]
    if slug == "interest-rate-swap":
        # Fixed at the reset, paid at the end of the period (issue #803): the
        # exposure engine sees each flow on its own date.
        d = [_weekday(_add_years(first, i)) for i in range(tenor + 1)]
        out = head + [f"    fixing = 1 / df({d[1].isoformat()}) - 1"]
        for i in range(1, tenor + 1):
            s, e = d[i - 1].isoformat(), d[i].isoformat()
            out += [
                "",
                e,
                f"    pays side * notional * (fixing - fixed_rate * yf({s}, {e}))",
            ]
            if i < tenor:
                out.append(f"    fixing = 1 / df({d[i + 1].isoformat()}) - 1")
        return "\n".join(out) + "\n"
    x = _weekday(_add_years(first, expiry))
    e = [_weekday(_add_years(x, j)) for j in range(tenor + 1)]
    end = e[-1].isoformat()

    def annuity(k: int) -> str:
        return " + ".join(
            f"yf({e[j - 1].isoformat()}, {e[j].isoformat()}) * df({e[j].isoformat()})"
            for j in range(k + 1, tenor + 1)
        )

    out = head
    if slug == "european-swaption":
        out += [
            "",
            e[0].isoformat(),
            f"    annuity = {annuity(0)}",
            f"    swap = 1 - df({end}) - strike * annuity",
            "    pays notional * max(side * swap, 0)",
        ]
    else:
        for k in range(tenor):
            out += [
                "",
                e[k].isoformat(),
                f"    value = side * (1 - df({end}) - strike * ({annuity(k)}))",
                "    if value > 0 and exercise(value) then",
                "        pays notional * value",
                "    endIf",
            ]
    return "\n".join(out) + "\n"


SWAPTIONS = ("european-swaption", "bermudan-swaption")


def physically_settled(slug: str, script: str) -> str:
    """A rendered swaption script as the contract a portfolio holds (issue
    #809): exercising enters the swap, whose coupons are then fixed at each
    reset and paid at the end of each period, as the library's swap does.

    The library's own script pays the swap's value on the exercise date: the
    expectation of those coupons, seen from that date. It is the same price
    with a Monte-Carlo error about six times smaller for the European (95
    against 15 on 178,000 at 100,000 paths), hence what the Pricing page
    simulates; but it leaves no exposure after the exercise."""
    if slug not in SWAPTIONS:
        raise ValueError(f"'{slug}' is not a swaption of the library")
    lines = [x for x in script.splitlines() if x.strip() and x.lstrip()[0] != "#"]
    headers = [i for i, x in enumerate(lines) if not x[0].isspace()]
    first = [x.rstrip() for x in lines[: headers[1]]]
    e = [lines[headers[1]].strip()]
    e += sorted(set(re.findall(r"df\((\d{4}-\d{2}-\d{2})\)", script)))
    tenor = len(e) - 1
    bermudan = slug == "bermudan-swaption"
    out = first + ["    entered = 0"]
    for k in range(tenor + 1):
        out += ["", e[k]]
        if k:
            out.append(
                "    pays entered * side * notional * "
                f"(fixing - strike * yf({e[k - 1]}, {e[k]}))"
            )
        if k < tenor and (k == 0 or bermudan):
            annuity = " + ".join(
                f"yf({e[j - 1]}, {e[j]}) * df({e[j]})" for j in range(k + 1, tenor + 1)
            )
            out += [
                f"    value = side * (1 - df({e[-1]}) - strike * ({annuity}))",
                f"    if value > 0{' and exercise(value)' if bermudan else ''} then",
                "        entered = 1",
                "    endIf",
            ]
        if k < tenor:
            out.append(f"    fixing = 1 / df({e[k + 1]}) - 1")
    return "\n".join(out) + "\n"


def render(
    slug: str,
    terms: Mapping[str, float],
    valuation_date: date,
    lead_days: int = LEAD_DAYS,
    maturity: float | None = None,
    expiry: float | None = None,
    start: date | None = None,
    schedule: Optional[Schedule] = None,
) -> str:
    """The product's script with the given terms (the others at their
    defaults), dated to start a week after `valuation_date` -- or, booked in
    a portfolio (lead_days = 0), within the week that starts on the trade
    date; or exactly on `start`.

    `maturity` (years): the product's length -- its dates stretched from the
    first (stretch); for a swap or a swaption, the swap's length in whole
    years, written period by period, and `expiry` the years to the
    swaption's (first) exercise.

    `schedule`: its dates given by the term sheet (term_schedule.py, WP 36):
    an end date (in place of `maturity`, with `start`), the observations as
    a frequency or as dates, the written dates one for one."""
    t = get(slug)
    return _render_text(
        t, t.script, terms, valuation_date, lead_days, maturity, expiry, start, schedule
    )


def render_parts(
    slug: str,
    terms: Mapping[str, float],
    valuation_date: date,
    lead_days: int = LEAD_DAYS,
    maturity: float | None = None,
    expiry: float | None = None,
    start: date | None = None,
    schedule: Optional[Schedule] = None,
) -> List[tuple]:
    """The product's signed parts (Template.parts), each rendered as render
    renders the script: (sign, script). Empty for a product of one script."""
    t = get(slug)
    return [
        (
            sign,
            _render_text(
                t,
                s,
                terms,
                valuation_date,
                lead_days,
                maturity,
                expiry,
                start,
                schedule,
                part=True,
            ),
        )
        for sign, s in t.parts
    ]


def _render_text(
    t,
    script,
    terms,
    valuation_date,
    lead_days,
    maturity,
    expiry,
    start,
    schedule=None,
    part=False,
):
    slug = t.slug
    schedule = schedule if schedule is not None and not schedule.is_empty() else None
    if schedule is not None:
        if t.market == "rates":
            raise ValueError(
                f"'{slug}' is a rates product: its dates are its coupons', set by "
                "`maturity` and `expiry`"
            )
        if schedule.end is not None:
            if maturity is not None:
                raise ValueError(
                    "give the product's length as `maturity` or `end`, not both"
                )
            if start is None:
                raise ValueError("an end date needs the product's start date")
            if not schedule.end > start:
                raise ValueError(
                    f"the end {schedule.end} is not after the start {start}"
                )
            maturity = (schedule.end - start).days / 365.25
        term_schedule.check(term_schedule.layout(t.script), schedule, slug)
    names = {p.name for p in t.params}
    unknown = set(terms) - names
    if unknown:
        raise ValueError(
            f"'{slug}' has no term {', '.join(sorted(unknown))} "
            f"(its terms: {', '.join(sorted(names)) or 'none'})"
        )
    if slug in RATES_GENERATED and (maturity is not None or expiry is not None):
        tenor = int(round(maturity)) if maturity is not None else 5
        if not 1 <= tenor <= 30 or (
            maturity is not None and abs(maturity - tenor) > 1e-9
        ):
            raise ValueError("the swap's length is a whole number of years, 1 to 30")
        if expiry is not None and not 0 < expiry <= 30:
            raise ValueError("the expiry is between 0 and 30 years")
        first = min(date.fromisoformat(d) for d in _ISO.findall(t.script))
        script = _rates_body(slug, first, tenor, 1.0 if expiry is None else expiry)
    elif maturity is not None:
        if not 0 < maturity <= 30:
            raise ValueError("the maturity is between 0 and 30 years")
        script = stretch(script, maturity)
    for p in t.params:
        value = float(terms.get(p.name, p.default))
        if not math.isfinite(value):
            raise ValueError(f"term {p.name} must be a finite number")
        script = _assignment(p.name).sub(
            lambda m, v=value: m.group(1) + _fmt(v), script, count=1
        )
    script = (
        start_on(script, start)
        if start
        else align_dates(script, valuation_date, lead_days)
    )
    if schedule is not None:
        script = term_schedule.apply(script, schedule, slug, part=part)
    if t.market != "rates" and (maturity is not None or schedule is not None):
        # a length or a frequency of its own leaves a schedule's first date
        # off its grid: a stub of a few days
        script = term_schedule.snap(script)
    return script


def catalog() -> List[dict]:
    """What the site shows of every product (the generated JSON)."""
    from . import method_coverage

    return [
        {
            "slug": t.slug,
            "title": t.title,
            "category": t.category,
            "underlyings": t.underlyings,
            "sources": list(t.sources),
            "summary": t.summary,
            "params": [
                {"name": p.name, "default": p.default, "unit": p.unit, "label": p.label}
                for p in t.params
            ],
            "script": t.script,
            "maturity": round(span_years(t.slug), 4),
            **(
                {"schedule": term_schedule.describe(t.script)}
                if t.market != "rates"
                else {}
            ),
            "methods": method_coverage.methods(t.slug),
            "defaultMethod": method_coverage.default_method(t.slug),
            **(
                {"preintegrated": list(t.preintegrated_models)}
                if t.preintegrated_models
                else {}
            ),
            **({"quanto": t.quanto} if t.quanto else {}),
            **({"market": t.market} if t.market != "equity" else {}),
            **({"curve": t.curve} if t.curve != "government" else {}),
        }
        for t in templates().values()
    ]


__all__ = [
    "Param",
    "Template",
    "align_dates",
    "catalog",
    "fuzzy_self_referencing_flags",
    "get",
    "parse",
    "physically_settled",
    "render",
    "Schedule",
    "span_years",
    "start_on",
    "stretch",
    "width",
]


#: The models with jumps (jump_models.py): a step is a mixture of lognormal
#: laws, so neither a last step nor a knock-out is conditioned on.
JUMP_MODELS = ("bates", "merton", "kou")

#: The models with no closed form over a step: a lastStepDigital there is the
#: simulated spot's own jump, whose path-by-path derivative is zero, and
#: `fuzzy`, which smooths comparisons, does not reach it.
HARD_LAST_STEP_MODELS = ("hull_white", "heston_hull_white", *JUMP_MODELS)

#: The models under which lastStepDigital's adjoint greeks fail (#372).
#: Heston and SLV: the probability over the last step divides by that step's
#: volatility, sqrt(v), which a calibrated variance that breaks Feller brings
#: near zero, so the greeks have infinite variance (SPY: a delta of 0.39 +-
#: 0.23 then 0.18 +- 0.02, against 0.25 to 0.27 smoothed). Rough
#: Bergomi's are unbiased since #949 (its variance is lognormal, 1 / sqrt(v)
#: has every moment) but about two to three times noisier than smoothed at the
#: library's width, 3 % of the spot, whose bias they do not repay at the
#: default maturity: at one year, 50,000 Sobol paths, one run's eta 5.33 +-
#: 0.38 against 5.26 +- 0.13. At three months the ramp costs 15 % of the eta
#: (3.64 against 4.28), nothing on the delta. The models of
#: HARD_LAST_STEP_MODELS: the delta reads zero (#975).
LAST_STEP_FALLBACK_MODELS = ("heston", "slv", "rough_bergomi", *HARD_LAST_STEP_MODELS)

#: The models that cannot condition their step on a knock-out (#369): the
#: Hull-White models and those with jumps, whose step into a date is not
#: lognormal given the path, and rough Bergomi, which refuses knockOutAbove /
#: Below. A library product with a knock-out is priced on the thresholds there.
KNOCK_OUT_THRESHOLD_MODELS = (
    "rough_bergomi",
    "hull_white",
    "heston_hull_white",
    *JUMP_MODELS,
)

#: The models a library product's greeks run may be preintegrated under
#: (Template.preintegrated_models, #747): the two whose greeks are smoothed for
#: want of a finite variance, and which the site offers on one underlying.
PREINTEGRATED_MODELS = ("heston", "slv")


#: The library's greeks modes (Template.greeks).
GREEKS_MODES = (
    "joint",
    "separate",
    "last-step",
    "knock-out",
    "knock-out-separate",
    "unsmoothed",
)


def width(eps: float, s0: float) -> float:
    """The ramp's half-width, in the units of the spot, of a library
    product whose `# eps:` is `eps` (a fraction of its initial level) and
    whose initial level is `s0`. At s0 = 100 it is the absolute width the
    headers held before #376, to the bit."""
    if not (s0 > 0 and math.isfinite(s0)):
        raise ValueError(f"the initial level must be a positive number, not {s0}")
    return eps * s0


def template_width(t: Template, s0: float) -> float:
    """The ramp's half-width of library product `t` started at the initial
    level `s0`, in the units its conditions compare: eps * s0 in units of
    the spot for a product on one underlying (#376), eps itself for one on
    several, whose conditions compare performances (Template.on_performances,
    #721; `s0` is then unused)."""
    if t.on_performances:
        return width(t.eps, 1.0)
    return width(t.eps, s0)


def smoothed_last_step(script: str, eps: float) -> str:
    """The script with each lastStepDigital(K[, i]) written as the threshold
    it stands for, smoothed over [K - eps, K + eps] like fuzzy's call spread
    (eps the half-width in units of the spot: width() for a library product):
    smooth(spot([i]) - (K), eps); and each lastStepCall / lastStepPut as its
    payoff on that smoothed threshold, (S - K) smooth(S - K, eps) and
    (K - S) smooth(K - S, eps), whose gamma the same width bounds. Its price
    moves by O(eps^2); its pathwise greeks stay bounded whatever the model's
    last step. Comments are left as they are."""
    lines = []
    for line in script.splitlines(keepends=True):
        code, hash_, comment = line.partition("#")
        for name, form in _LAST_STEP_SMOOTHED.items():
            code = _smooth_last_step(code, eps, name, form)
        lines.append(code + hash_ + comment)
    return "".join(lines)


#: Each last-step quantity's threshold form: S the spot, K the level.
_LAST_STEP_SMOOTHED = {
    "lastStepDigital(": "smooth({S} - ({K}), {e})",
    "lastStepCall(": "({S} - ({K})) * smooth({S} - ({K}), {e})",
    "lastStepPut(": "(({K}) - {S}) * smooth(({K}) - {S}, {e})",
}


def _smooth_last_step(code: str, eps: float, name: str, form: str) -> str:
    out, pos = [], 0
    while (start := code.find(name, pos)) >= 0:
        i, depth, commas = start + len(name), 1, []
        while depth:
            if i >= len(code):
                raise ValueError(f"{name[:-1]}: unbalanced parentheses")
            c = code[i]
            depth += (c == "(") - (c == ")")
            if c == "," and depth == 1:
                commas.append(i)
            i += 1
        first = start + len(name)
        bounds = [first - 1, *commas, i - 1]
        parts = [code[a + 1 : b].strip() for a, b in zip(bounds, bounds[1:])]
        spot = f"spot({parts[1]})" if len(parts) > 1 else "spot()"
        # the width in full: eps * s0 is any number since #376
        out.append(code[pos:start] + form.format(S=spot, K=parts[0], e=_fmt(eps)))
        pos = i
    return "".join(out) + code[pos:]
