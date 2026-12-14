"""The GPU kernels made ready before anyone asks (WP 27 lot L1b, issue #560):
the known set's seeds are valid requests, the build compiles them without a
GPU, and the start-up warm-up does nothing it should not. (The hand-written catalogue's seeds left with
its routes, WP 36 lot 5: the library seeds below are the ones the site needs.)"""

import pytest
import quantmodeling as qm

from app import kernel_warmup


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
    monkeypatch.setattr(qm, "rebuild_script_kernels", lambda: {"rebuilt": 1})

    def no_pricing(*a, **kw):
        raise AssertionError("the warm-up priced")

    monkeypatch.setattr(qm, "price_script", no_pricing)
    assert kernel_warmup.warm_once()["rebuilt"] == {"rebuilt": 1}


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


def test_every_library_product_is_seeded_with_its_terms_as_data(monkeypatch):
    # Each product of the script library (but the rates products, on the
    # CPU), under each model the GPU runs it with, as the pricing page asks for it; never a CPU-only run (nothing
    # to compile), always with its numbers as terms (one kernel for every
    # term sheet).
    from app import product_templates

    seeds = kernel_warmup._library_seeds(qm)
    labels = [label for label, _ in seeds]
    assert len(set(labels)) == len(labels)
    for slug, t in product_templates.templates().items():
        mine = [label for label in labels if label.split()[1] == slug]
        if t.market == "rates" or "exercise(" in t.script:
            # Hull-White on the curve, and Longstaff-Schwartz, run on the
            # CPU: no kernel to build
            assert not mine, slug
            continue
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
    assert "library up-and-out-call slv aad smoothed at 3" in head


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
    assert seen == {"black_scholes", "local_vol", "heston", "slv"}
