"""Issue #479, GPU part 2: the same trades marked and hedged day after day under each surface.

Trades with fixed dates and levels. Each day: price and greeks (adjoint, first and second order)
on the day's market. From one day to the next, the P&L of the mark is explained by
  time    the trade revalued a day later on yesterday's local vol and forwards, rolled;
  spot    delta dS + gamma dS^2 / 2 around that forward;
  vol     (a) one parallel move: the change of the at-the-money implied vol at the trade's last
              date, with vega, vanna and volga; (b) every node of the local vol: sum of
              dV/dsigma_loc x change of sigma_loc at the same strike and calendar date.
What is left is unexplained."""

import json
import os
import sys
import time
from datetime import date

import numpy as np

import surf479 as s

qm = s.qm
PATHS = int(os.environ.get("PATHS", str(1 << 18)))
DEVICE = os.environ.get("DEVICE", "gpu")
S0 = float(os.environ.get("S0", "0"))


def trades(S):
    ko = (
        lambda lvl, side: f"schedule(2027-01-04, 2027-05-28, 1D, US, F)\n    knockOut{side}({lvl * S})\n\n"
    )
    return {
        "put 95% Mar27": f"2027-03-19\n    pays max({0.95 * S} - spot(), 0)\n",
        "call ATM Jun27": f"2027-06-01\n    pays max(spot() - {S}, 0)\n",
        "DO put 100/80 Jun27": ko(0.8, "Below")
        + f"2027-06-01\n    knockOutBelow({0.8 * S})\n    pays max({S} - spot(), 0)\n",
        "UO call 100/115 Jun27": ko(1.15, "Above")
        + f"2027-06-01\n    knockOutAbove({1.15 * S})\n    pays max(spot() - {S}, 0)\n",
        "autocall 18m": "".join(
            f"{d}\n    knockOutAbove({S}, {1000 * (1 + 0.04 * i)})\n\n"
            for i, d in ((1, "2027-06-01"), (2, "2027-12-01"))
        )
        + f"2028-06-01\n    pays 1120 * lastStepDigital({S}) + 1000 * (lastStepDigital({0.7 * S}) - "
        f"lastStepDigital({S})) + {1000 / S} * ({0.7 * S} * (1 - lastStepDigital({0.7 * S})) - "
        f"lastStepPut({0.7 * S}))\n",
        "fwd start Mar27->Sep27": "2027-03-01\n    k = spot()\n\n2027-09-01\n    pays max(spot() - k, 0)\n",
        "cliquet 4x3m": "2027-01-04\n    ref = spot()\n    total = 0\n\n2027-04-01  2027-07-01  2027-10-01\n"
        "    total = total + min(max(spot() / ref - 1, 0), 0.03)\n    ref = spot()\n\n2028-01-04\n"
        "    total = total + min(max(spot() / ref - 1, 0), 0.03)\n    pays 1000 * total\n",
    }


LAST = {
    "put 95% Mar27": "2027-03-19",
    "call ATM Jun27": "2027-06-01",
    "DO put 100/80 Jun27": "2027-06-01",
    "UO call 100/115 Jun27": "2027-06-01",
    "autocall 18m": "2028-06-01",
    "fwd start Mar27->Sep27": "2027-09-01",
    "cliquet 4x3m": "2028-01-04",
}


def world(m):
    c = m.curve_kwargs()
    return dict(
        day=m.valuation_date,
        spot=m.spot,
        rate=m.rate,
        div=m.dividend,
        K=np.array(m.K_grid),
        T=np.array(m.T_grid),
        sig=np.array(m.sigma_loc_flat).reshape(len(m.K_grid), -1),
        ft=np.array(c["forward_times"]),
        f=np.array(c["forwards"]),
        df=np.array(c["forward_dfs"]),
    )


def interp_curve(w, t):
    lf = np.interp(t, np.r_[0, w["ft"]], np.log(np.r_[w["spot"], w["f"]]))
    ld = np.interp(t, np.r_[0, w["ft"]], np.log(np.r_[1.0, w["df"]]))
    return np.exp(lf), np.exp(ld)


def rolled(w, day):
    """Yesterday's world a few days on: the spot on its forward, nothing else moved."""
    dt = (day - w["day"]).days / 365.0
    F, D = interp_curve(w, dt)
    keep, kt = w["ft"] > dt + 1e-9, w["T"] > dt + 1e-9
    return dict(
        w,
        day=day,
        spot=float(F),
        T=w["T"][kt] - dt,
        sig=w["sig"][:, kt],
        ft=w["ft"][keep] - dt,
        f=w["f"][keep],
        df=w["df"][keep] / D,
    )


def value(script, w, greeks, spot=None):
    sp = w["spot"] if spot is None else spot
    r = qm.price_script(
        script,
        sp,
        w["rate"],
        w["div"],
        0.0,
        w["day"].isoformat(),
        n_paths=PATHS,
        seed=11,
        sampler="sobol",
        greeks_method="aad" if greeks else "none",
        model="local_vol",
        K_grid=list(w["K"]),
        T_grid=list(w["T"]),
        sigma_loc_flat=list(w["sig"].ravel()),
        steps_per_year=252,
        device=DEVICE,
        rng="philox",
        second_order=greeks,
        terms_as_parameters=False,
        forward_times=list(w["ft"]),
        forwards=list(w["f"] * (sp / w["spot"])),
        forward_dfs=list(w["df"]),
    )
    return r


def lvol(r, w):
    out = np.zeros_like(w["sig"])
    for x in r["risks"]:
        if x["label"].startswith("lvol["):
            i, j = x["label"][5:-1].split(",")
            out[int(i), int(j)] = x["value"]
    return out


def at(w, K, T):
    """sigma_loc of world w at (K, T), linear in both, flat outside: the engines' own reading."""
    from scipy.interpolate import RegularGridInterpolator as R

    f = R((w["K"], w["T"]), w["sig"])
    KK, TT = np.meshgrid(
        np.clip(K, w["K"][0], w["K"][-1]),
        np.clip(T, w["T"][0], w["T"][-1]),
        indexing="ij",
    )
    return f((KK, TT))


def atm_vol(m, last):
    t = (date.fromisoformat(last) - m.valuation_date).days / 365.0
    sl = sorted(
        (x["ttm"], s.g.svi_w(x, 0.0))
        for x in m.svi_slices
        if x.get("converged") and x["in_surface"]
    )
    return float(np.sqrt(np.interp(t, [a for a, _ in sl], [b for _, b in sl]) / t))


def main():
    tk = os.environ.get("TICKER", "SPY")
    days = os.environ["DAYS"].split(",")
    names = os.environ.get(
        "SURFACES", ",".join(n for n in s.NAMES if n != "essvi_h")
    ).split(",")
    S = S0 or round(s.build(tk, days[0], ("essvi",))["essvi"]["market"].spot)
    out = open(os.environ.get("OUT", "explain479.jsonl"), "a")
    only = os.environ.get("ONLY")
    for name in names:
        prev = {}
        for day in days:
            m = s.build(tk, day, tuple(dict.fromkeys(["essvi", *names])))[name][
                "market"
            ]
            w = world(m)
            for tr, script in trades(S).items():
                if only and tr not in only.split(","):
                    continue
                t0 = time.perf_counter()
                try:
                    r = value(script, w, True)
                except Exception as e:
                    out.write(
                        json.dumps(
                            dict(
                                ticker=tk,
                                surface=name,
                                day=day,
                                trade=tr,
                                error=str(e)[:300],
                            )
                        )
                        + "\n"
                    )
                    prev.pop(tr, None)
                    continue
                k = r["greeks"]
                d = dict(
                    ticker=tk,
                    surface=name,
                    day=day,
                    trade=tr,
                    spot=m.spot,
                    npv=r["npv"],
                    se=r["mc_std_error"],
                    sec=time.perf_counter() - t0,
                    atm=atm_vol(m, LAST[tr]),
                    **{
                        x: k.get(x)
                        for x in (
                            "delta",
                            "gamma",
                            "vega",
                            "vanna",
                            "volga",
                            "delta_std_error",
                            "gamma_std_error",
                            "vega_std_error",
                        )
                    },
                )
                lv = lvol(r, w)
                d["vega"] = float(lv.sum())  # a parallel move of the local vol
                if tr in prev:
                    p, pw, plv = prev[tr]
                    rw = rolled(pw, w["day"])
                    dt = (w["day"] - pw["day"]).days / 365.0
                    base = value(script, rw, False)["npv"]
                    dS = w["spot"] - rw["spot"]
                    dv = d["atm"] - p["atm"]
                    move = at(w, pw["K"], pw["T"] - dt) - pw["sig"]
                    move[:, pw["T"] <= dt] = 0.0
                    d.update(
                        pnl=d["npv"] - p["npv"],
                        time=base - p["npv"],
                        dS=dS,
                        dvol=dv,
                        spot_pnl=p["delta"] * dS + 0.5 * p["gamma"] * dS**2,
                        par=p["vega"] * dv
                        + p["vanna"] * dS * dv
                        + 0.5 * p["volga"] * dv**2,
                        buckets=float(np.sum(plv * move)),
                        ddelta=d["delta"] - p["delta"],
                        gamma_dS=p["gamma"] * dS,
                    )
                prev[tr] = (d, w, lv)
                out.write(json.dumps(d) + "\n")
                out.flush()


if __name__ == "__main__":
    main()
