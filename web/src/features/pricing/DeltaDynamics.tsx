import { Badge, Methodology } from "@/shared/ui";
import { DYNAMICS_NOTE, type SmileDynamics } from "./deltaDynamics";
import { DELTA_DYNAMICS_DOC } from "./deltaDynamicsDoc";

/** The smile dynamics a delta or gamma row assumes, next to its name. */
export function DynamicsBadge({
	dynamics,
}: {
	dynamics: SmileDynamics | null | undefined;
}) {
	if (!dynamics) return null;
	return (
		<Badge tone="neutral" className="ml-2" title={dynamics.holds}>
			{dynamics.label}
		</Badge>
	);
}

/**
 * Under the greeks: what the label means, why the tabs' deltas differ, and
 * the sourced explanation behind a disclosure (issue 559). The tooltip of
 * the badge repeats the first sentence, so nothing is hover-only.
 */
export function DeltaDynamicsNote({ dynamics }: { dynamics: SmileDynamics }) {
	return (
		<div className="flex flex-col gap-2">
			<p className="text-2xs text-ink-muted">
				<span className="font-mono text-ink-secondary">{dynamics.label}</span>:{" "}
				{dynamics.holds} {DYNAMICS_NOTE}
			</p>
			<Methodology
				id="delta-dynamics-doc"
				title="Why does the delta change with the tab?"
				sections={DELTA_DYNAMICS_DOC}
			/>
		</div>
	);
}
