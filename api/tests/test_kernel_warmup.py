"""The GPU kernels made ready before anyone asks (WP 27 lot L1b, issue #560):
the known set's seeds are valid requests, the build compiles them without a
GPU, and the start-up warm-up does nothing it should not. (The hand-written catalogue's seeds left with
its routes, WP 36 lot 5: the library seeds below are the ones the site needs.)"""

import dataclasses

import pytest
import quantmodeling as qm

from app import kernel_warmup
from app.schemas import ScriptedProductRequest


def test_off_unless_asked(monkeypatch):
    monkeypatch.delenv("QM_KERNEL_WARMUP", raising=False)
    assert not kernel_warmup.enabled()
    monkeypatch.setenv("QM_KERNEL_WARMUP", "1")
    assert kernel_warmup.enabled()


def test_warm_once_rebuilds_on_the_cpu_and_prices_nothing(monkeypatch):
    # Issue #560: the start-up warm-up takes no GPU memory -- it rebuilds the
    # stale kernels on the CPU (each read from the image's when it has it,
    # QM_KERNEL_BAKED_DIR) and never prices.
    monkeypatch.setattr(qm, "gpu_devices", lambda: ["a card"])
    asked = {}

    def rebuild(**kw):
        asked.update(kw)
        return {"rebuilt": 1}

    monkeypatch.setattr(qm, "rebuild_script_kernels", rebuild)

    def no_pricing(*a, **kw):
        raise AssertionError("the warm-up priced")

    monkeypatch.setattr(qm, "price_script", no_pricing)
    assert kernel_warmup.warm_once()["rebuilt"] == {"rebuilt": 1}
    # Issue #786: without a limit the cache is compiled again in full at each
    # kernel change, scripts nobody prices any more included.
    assert asked == {"max_age_days": kernel_warmup.MAX_AGE_DAYS}
    assert kernel_warmup.MAX_AGE_DAYS > 0


def test_a_cpu_only_server_warms_nothing(monkeypatch):
    monkeypatch.setattr(qm, "gpu_devices", lambda: [])
    assert kernel_warmup.warm_once() == {"rebuilt": {}, "seconds": 0.0}


def test_the_known_set_compiles_without_a_gpu(tmp_path):
    # The production image's build stage (issue #560): a process of its own
    # with QM_KERNEL_COMPILE_ONLY, which compiles and launches nothing else.
    # Only a CUDA build compiles; a CPU-only wheel has no compiler to call.
    import subprocess
    import sys
    from pathlib import Path

    if not qm.gpu_compiled():
        pytest.skip("a CPU-only build of quantmodeling: no kernel compiler")
    code = (
        "import sys, os\n"
        "os.environ['QM_KERNEL_CACHE_DIR'] = sys.argv[1]\n"
        "from app import kernel_warmup as k\n"
        "import quantmodeling\n"
        "seeds = k._library_seeds\n"
        "k._library_seeds = lambda q, today=None, curve=True: [s for s in seeds(q, today, curve)"
        " if s[0].split()[1] == 'european-call'][:2]\n"
        "os.environ['QM_KERNEL_COMPILE_ONLY'] = '70'\n"
        "d = k._compile_share((0, 1, '2026-12-01', True))\n"
        "print(d['seeds'], d['compiled'], len(d['failed']), quantmodeling.gpu_compile_only_arch())\n"
    )
    # The GPUs stay visible: the mode calls no device. Hiding them with
    # CUDA_VISIBLE_DEVICES="" while the driver is loaded makes nvJitLink 12.4
    # refuse to start (error 6); a build stage has no driver at all, and
    # there nvJitLink works.
    env = {**__import__("os").environ, "QM_KERNEL_COMPILE_ONLY": "70"}
    out = subprocess.run(
        [sys.executable, "-c", code, str(tmp_path)],
        cwd=Path(__file__).resolve().parents[1],
        env=env,
        capture_output=True,
        text=True,
        timeout=600,
    )
    assert out.returncode == 0, out.stderr
    seeds, compiled, failed, arch = out.stdout.split()[-4:]
    assert (seeds, compiled, failed, arch) == ("2", "2", "0", "70"), out.stdout
    assert list(tmp_path.glob("*-sm70.qmk"))


def test_a_compile_that_reaches_no_kernel_fails_the_build(monkeypatch, tmp_path):
    # A known set where every run "needs no kernel" means the compiler never
    # started (a CPU-only module, nvJitLink under CUDA_VISIBLE_DEVICES=):
    # the image's build must stop rather than bake an empty set.
    def none_compiled(arch, jobs, curve=True, today=None):
        return {
            "seeds": 3,
            "compiled": 0,
            "nothing": ["a: nvJitLink could not start"] * 3,
            "failed": [],
            "kernels": 0,
            "seconds": 0.0,
        }

    # main() points QM_KERNEL_CACHE_DIR at --out: restored after the test
    monkeypatch.setenv("QM_KERNEL_CACHE_DIR", str(tmp_path))
    monkeypatch.setattr(kernel_warmup, "compile_known_set", none_compiled)
    assert kernel_warmup.main(["--compile", "--out", str(tmp_path)]) == 1

    def some_compiled(arch, jobs, curve=True, today=None):
        return {**none_compiled(arch, jobs), "compiled": 2, "nothing": ["c: CPU"]}

    monkeypatch.setattr(kernel_warmup, "compile_known_set", some_compiled)
    assert kernel_warmup.main(["--compile", "--out", str(tmp_path)]) == 0


def test_every_library_product_is_seeded_with_its_terms_as_data(monkeypatch):
    # Each product of the script library (but the rates products, on the
    # CPU), under each model the GPU runs it with, as the pricing page asks
    # for it (its terms and maturity, page_requests.json); never a CPU-only run (nothing
    # to compile), always with its numbers as terms (one kernel for every
    # term sheet).
    from app import product_templates

    seeds = kernel_warmup._library_seeds(qm)
    labels = [label for label, _ in seeds]
    assert len(set(labels)) == len(labels)
    for slug, t in product_templates.templates().items():
        mine = [label for label in labels if label.split()[1] == slug]
        if t.market == "rates":
            # Hull-White on the curve runs on the CPU: no kernel to build
            assert not mine, slug
            continue
        # Early exercise is seeded too: the Pricing page prices it on the GPU
        # (a compiled script with its regression), and the known set missed
        # it while it was skipped here (issue #560's coverage check, 43 of
        # the page's 219 requests compiled live, 2026-12-14).
        assert mine, slug
        if t.eps is not None:
            # the page's adjoint run is smoothed at the product's width
            assert any(f"smoothed at {t.eps:g}" in label for label in mine), slug
        if t.underlyings == 1:
            # Heston and SLV always run on the GPU
            assert any(" heston " in label for label in mine), slug
            assert any(" slv " in label for label in mine), slug
    calls = []
    monkeypatch.setattr(
        qm, "price_script", lambda *a, **kw: calls.append(kw) or {"npv": 0.0}
    )
    for _, price in seeds:
        price()
    assert all(kw["terms_as_parameters"] for kw in calls)
    assert all(kw["device"] != "cpu" for kw in calls)


def test_the_pages_default_runs_come_first():
    # what the Price page asks first -- the adjoint run (smoothed where the
    # product has a width) under the models `auto` picks -- is compiled
    # before any other variant
    labels = [label for label, _ in kernel_warmup._library_seeds(qm)]
    first_other = next(
        i
        for i, label in enumerate(labels)
        if "second order" in label or label.split()[2] not in ("local_vol", "slv")
    )
    head = labels[:first_other]
    assert head and all(" aad" in l or " none" in l for l in head)
    assert "library up-and-out-call slv aad smoothed at 0.01" in head


def test_one_seed_per_model_prices():
    # The seeds' synthetic inputs are valid requests (on the CPU without a GPU).
    seen = set()
    for label, price in kernel_warmup._library_seeds(qm):
        _, slug, model, *variant = label.split()
        if model in seen or slug != "asian-call":
            continue
        seen.add(model)
        result = price()
        assert result["npv"] == result["npv"], label  # not NaN
    assert seen == {"black_scholes", "local_vol", "heston", "slv", "rough_bergomi"}


def test_the_seeds_render_the_pages_own_term_sheets(monkeypatch):
    # The number of a script's dates is its kernel's: a product seeded with
    # the template's default maturity compiles a kernel the Pricing page
    # never reads (issue #560's coverage check). Every product the page
    # sends is seeded with the script its own terms and maturity render.
    from datetime import date

    from app import pricing_service as ps
    from app import product_templates
    from app.schemas import ScriptedProductRequest

    today = date(2026, 12, 1)
    scripts = {}
    monkeypatch.setattr(
        qm,
        "price_script",
        lambda script, *a, **kw: scripts.setdefault(script, True) or {"npv": 0.0},
    )
    for _, price in kernel_warmup._library_seeds(qm, today):
        price()
    for slug, terms in kernel_warmup._page_terms().items():
        if product_templates.get(slug).market == "rates":
            continue  # Hull-White on the curve: no kernel, no seed
        req = ScriptedProductRequest(product=slug, ticker="WARMUP", **terms)
        page = ps.render_term_sheet(req, today, start=today)
        assert page in scripts, slug


def test_compile_page_goes_on_past_each_compiled_kernel(monkeypatch):
    # Issue #560: the page's requests on the real market, compile-only. A
    # run whose kernel is now compiled raises KernelsCompiledOnly; it is
    # priced again on the CPU on a few paths so that the service reaches
    # the request's next runs (its parts, the Euler risks after a QE price),
    # whose kernels then compile too. Nothing is launched on a GPU.
    from app import pricing_service

    monkeypatch.setattr(qm, "gpu_compile_only_arch", lambda: 70)
    calls = []

    def fake_price_script(*args, **kw):
        calls.append(dict(kw, n_paths=args[9] if len(args) > 9 else kw.get("n_paths")))
        if kw.get("device") != "cpu":
            raise qm.KernelsCompiledOnly("compile only: compiled")
        return {"npv": 1.0}

    def fake_service(req):
        # two runs a request, as Heston's QE price then Euler risks
        for _ in range(2):
            qm.price_script(
                "s",
                100.0,
                0.0,
                0.0,
                0.2,
                "2026-12-01",
                "ACT/365F",
                False,
                0.01,
                50000,
                device="auto",
                mlmc_eps=0.01,
            )

    monkeypatch.setattr(qm, "price_script", fake_price_script)
    monkeypatch.setattr(pricing_service, "price_scripted_product", fake_service)
    monkeypatch.setattr(
        kernel_warmup,
        "page_requests",
        lambda: (
            "european-call",
            [
                {
                    "product": "european-call",
                    "model": "auto",
                    "body": {"product": "european-call", "ticker": "SPY"},
                }
            ],
        ),
    )
    done = kernel_warmup.compile_page()
    assert done["requests"] == 1 and done["compiled"] == 2 and not done["failed"]
    gpu, stand_ins = calls[0::2], calls[1::2]
    assert all(c["device"] == "auto" and c["n_paths"] == 50000 for c in gpu)
    assert all(
        c["device"] == "cpu"
        and c["n_paths"] == kernel_warmup.STAND_IN_PATHS
        and c["mlmc_eps"] == 0.0
        for c in stand_ins
    )
    assert qm.price_script is fake_price_script  # put back


def test_compile_page_does_not_depend_on_the_days_calibration(monkeypatch):
    # Issue #934: SPY's surface of 2026-12-25 held 3.13 % of the mass at the
    # leverage's cap, SLV was refused (#881) and the page's 39 SLV requests
    # compiled nothing, deployment after deployment.
    from app import market_snapshot, pricing_service, stochastic_vol
    from test_heston_greeks_step import TODAY, frozen_spy

    market = frozen_spy()
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a, **k: market)
    monkeypatch.setattr(market_snapshot, "snapshot_date", lambda *a, **k: TODAY)
    clamped = dataclasses.replace(
        kernel_warmup.stand_in_calibration(market), leverage_clamped_mass=0.0313
    )
    monkeypatch.setattr(stochastic_vol, "calibrate", lambda m: clamped)
    refused = stochastic_vol.calibrate_slv
    with pytest.raises(stochastic_vol.CalibrationRefused):
        refused(market)

    monkeypatch.setattr(qm, "gpu_compile_only_arch", lambda: 70)
    real, kernels = qm.price_script, []

    def compile_only(*args, **kw):
        if kw.get("device") != "cpu":
            kernels.append((args[13], args[12]))  # the model, the greeks method
            raise qm.KernelsCompiledOnly("compile only: compiled")
        return real(*args, **kw)

    monkeypatch.setattr(qm, "price_script", compile_only)
    product, requests = kernel_warmup.page_requests()
    slv = [
        r
        for r in requests
        if r["product"] == "athena-autocall" and r["model"] in ("slv", "auto")
    ]
    assert len(slv) == 2
    monkeypatch.setattr(kernel_warmup, "page_requests", lambda: (product, slv))
    done = kernel_warmup.compile_page()
    assert done["failed"] == []
    assert "3.13%" in done["stand_ins"]["SPY"]
    assert {("slv", "none"), ("slv", "aad")} <= set(kernels)

    # the service itself still refuses, before and after
    assert stochastic_vol.calibrate_slv is refused
    with pytest.raises(ValueError, match="cannot be calibrated"):
        pricing_service.price_scripted_product(
            ScriptedProductRequest.model_validate(
                next(r["body"] for r in slv if r["model"] == "slv")
            )
        )


def test_compile_page_refuses_a_process_that_would_launch(monkeypatch):
    monkeypatch.setattr(qm, "gpu_compile_only_arch", lambda: 0)
    with pytest.raises(RuntimeError, match="compile-only"):
        kernel_warmup.compile_page()
