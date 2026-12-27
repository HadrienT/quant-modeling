"""Compile, without pricing, the GPU kernels a script's Price would run
(issue 626): the Scripting page's Compile button.

The request goes the way of Price -- the same market data, model choice and
calibration, the same device decision -- under a compile-only kernel log
(compute_timing.kernel_log): each GPU run compiles its kernel (or finds it in
the cache) and launches nothing, then the CPU takes that run on a few paths,
so that the request goes on to its next runs (the adjoint after the price,
the second order) and their kernels compile too. The prices of those
stand-in runs are dropped. Three settings change, none of which moves a
kernel's source or the device Price would pick: the path count
(STAND_IN_PATHS), no precision target (its CPU stand-in would size itself to
the target), and 'gpu' asked as 'auto' (an explicit GPU refuses the CPU
stand-in)."""

from __future__ import annotations

import quantmodeling as qm

from . import valuation
from .compute_timing import kernel_log
from .schemas import ComputeDevice, KernelEntry, ScriptCompileResponse, ScriptRequest

#: The stand-in runs' paths: the schema's floor, cheap on the CPU.
STAND_IN_PATHS = 1_000


def _has_gpu() -> bool:
    return bool(getattr(qm, "gpu_compiled", lambda: False)()) and bool(
        list(getattr(qm, "gpu_devices", lambda: [])())
    )


def kernels_asked(entries: list[dict]) -> list[KernelEntry]:
    """The kernels of a compile-only log, each once: a run that asks again
    for a kernel this request already compiled or read finds it loaded, and
    that is no news (a coarse level's kernel, which has its own source, is
    its own compile and stays)."""
    out: list[KernelEntry] = []
    seen: set[str] = set()
    for e in entries:
        if e["outcome"] == "interpreted":
            continue
        if e["outcome"] == "in_memory" and e["kind"] in seen:
            continue
        seen.add(e["kind"])
        out.append(KernelEntry(kind=e["kind"], outcome=e["outcome"], ms=e["ms"]))
    return out


def compile_script(req: ScriptRequest) -> ScriptCompileResponse:
    if not _has_gpu():
        return ScriptCompileResponse(
            gpu=False,
            note="This server has no GPU: Price runs on the CPU, with nothing to compile.",
        )
    if req.device == ComputeDevice.cpu:
        return ScriptCompileResponse(
            gpu=True,
            note="Compute is set to CPU: Price runs no GPU kernel, so there is nothing to compile.",
        )
    stand_in = req.model_copy(
        update={
            "n_paths": STAND_IN_PATHS,
            "precision": None,
            "device": ComputeDevice.auto if req.device is not None else None,
        }
    )
    with kernel_log(compile_only=True) as entries:
        try:
            valuation.PRODUCTS["script"].price(stand_in)
        except qm.GpuUnavailable:
            # a run the CPU could not take over: what it compiled is logged
            pass
    kernels = kernels_asked(entries)
    interpreted = [e for e in entries if e["outcome"] == "interpreted"]
    note = None
    if not kernels and interpreted:
        note = (
            "On the GPU this script runs interpreted, with no kernel to compile ("
            + interpreted[0]["why"]
            + ")."
        )
    elif not kernels:
        note = (
            "Price runs these settings on the CPU (the server's choice for this "
            "model and these greeks): there is no GPU kernel to compile."
        )
    elif all(k.outcome != "compiled" for k in kernels):
        note = (
            "Every kernel was already compiled: Price will not wait for a compilation."
        )
    return ScriptCompileResponse(
        gpu=True,
        kernels=kernels,
        compile_ms=sum(k.ms for k in kernels if k.outcome == "compiled"),
        note=note,
    )
