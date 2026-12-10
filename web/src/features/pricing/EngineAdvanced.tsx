import type { ComputeDevice } from "@/shared/api";
import { ToggleChip } from "@/shared/ui";

/**
 * The engine panel's Advanced row for a Monte-Carlo script (skill §6.3,
 * issue 430): closed by default, its values in one mono line. The greeks are
 * always the adjoint's, on the price's own paths; the second order adds
 * gamma, vanna and volga, central differences of those adjoint risks: more
 * adjoint runs on the same paths, hence a longer pricing. No ratio is shown:
 * the one measured on 2026-12-10 ran on a loaded server and varied too much.
 */
export function EngineAdvanced({
	secondOrder,
	onSecondOrder,
	device,
}: {
	secondOrder: boolean;
	onSecondOrder: (on: boolean) => void;
	device: ComputeDevice;
}) {
	const rng = device === "cpu" ? "PCG32" : "Philox on GPU, PCG32 on CPU";
	return (
		<details className="group rounded-sm border border-control-border bg-surface">
			<summary className="flex h-control cursor-pointer list-none items-center gap-2 px-3 text-sm text-ink max-sm:h-control-lg">
				<span
					className="text-ink-muted transition-transform group-open:rotate-90"
					aria-hidden="true"
				>
					▸
				</span>
				<span className="font-semibold">Advanced</span>
				<span className="truncate font-mono text-2xs text-ink-muted">
					adjoint greeks · {secondOrder ? "2nd" : "1st"} order
				</span>
			</summary>
			<div className="flex flex-col gap-3 border-t border-control-border p-3 text-xs text-ink-secondary">
				<div className="flex flex-col gap-1">
					<span>Greeks</span>
					<span className="font-mono text-2xs text-ink-muted">
						adjoint (AAD), on the price&apos;s own paths
					</span>
				</div>
				<div className="flex flex-col gap-1.5">
					<span>Second order</span>
					<div>
						<ToggleChip
							pressed={secondOrder}
							onChange={onSecondOrder}
							title="Central differences of the adjoint risks: spot ± 1 %, vol ± 25 bp, each pair on the same points"
						>
							Gamma, vanna, volga
						</ToggleChip>
					</div>
					<span className="text-2xs text-ink-muted">
						Bumped adjoint runs on the same paths: a longer pricing. A
						stochastic-vol model has gamma alone: it has no single vol to bump.
					</span>
				</div>
				<div className="flex flex-col gap-1">
					<span>Random numbers</span>
					<span className="font-mono text-2xs text-ink-muted">{rng}</span>
				</div>
			</div>
		</details>
	);
}
