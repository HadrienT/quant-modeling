"""Cost of the page's default local-vol request (multilevel) per surface and product, each capped at CAP s."""

import json, os, subprocess, sys, time
import exotics479 as x, surf479 as s

CAP = float(os.environ.get("CAP", "60"))


def worker(tk, day, name, start):
    m = s.build(tk, day)[name]["market"]
    s.use(m)
    print("ready", flush=True)
    for row, slug, terms, mat in x.PRODUCTS[start:]:
        try:
            p, sec = x.run(
                tk,
                m.valuation_date,
                "local_vol",
                slug,
                terms,
                mat,
                n_paths=50000,
                greeks_method="none",
            )
            print(
                json.dumps(
                    dict(
                        ticker=tk,
                        day=day,
                        surface=name,
                        row=row,
                        sec=sec,
                        npv=p.npv,
                        se=p.mc_std_error,
                        diag=p.diagnostics,
                    )
                ),
                flush=True,
            )
        except Exception as e:
            print(
                json.dumps(
                    dict(ticker=tk, day=day, surface=name, row=row, error=str(e)[:200])
                ),
                flush=True,
            )


def main():
    import selectors

    tk, day, out = sys.argv[1], sys.argv[2], open(sys.argv[3], "w")
    for name in os.environ.get("SURFACES", ",".join(s.NAMES)).split(","):
        i = 0
        while i < len(x.PRODUCTS):
            q = subprocess.Popen(
                [sys.executable, __file__, "-w", tk, day, name, str(i)],
                stdout=subprocess.PIPE,
                text=True,
                bufsize=1,
            )
            assert q.stdout.readline().strip() == "ready"
            while i < len(x.PRODUCTS):
                sel = selectors.DefaultSelector()
                sel.register(q.stdout, 1)
                if not sel.select(CAP):
                    q.kill()
                    q.wait()
                    out.write(
                        json.dumps(
                            dict(
                                ticker=tk,
                                day=day,
                                surface=name,
                                row=x.PRODUCTS[i][0],
                                over_cap=CAP,
                            )
                        )
                        + "\n"
                    )
                    out.flush()
                    i += 1
                    break
                l = q.stdout.readline()
                if not l:
                    raise SystemExit(f"worker died at {name} {i}")
                out.write(l)
                out.flush()
                i += 1
            else:
                q.wait()


if __name__ == "__main__":
    (
        worker(sys.argv[2], sys.argv[3], sys.argv[4], int(sys.argv[5]))
        if sys.argv[1] == "-w"
        else main()
    )
