import type { ReactNode } from "react";
import type { PricingResult } from "@/shared/api";
import { Badge } from "@/shared/ui";
import { Uncertainty } from "@/shared/ui/density";
import type { SmileDynamics } from "../deltaDynamics";
import { DynamicsBadge } from "../DeltaDynamics";
import { CurveRisks, PILLAR } from "./CurveRisks";
import { SecondOrderNote, SecondOrderRows } from "./SecondOrderGreeks";
import { describe } from "./scriptRiskNames";

type Risk = NonNullable<PricingResult["risks"]>[number];

/** A local-vol or leverage grid node: one sensitivity per (strike, date),
 * `lvol[a:i,j]` for underlying a of several. */
const GRID = /^(lvol|leverage)\[(?:(\d+):)?\d+,\d+\]$/;

/** The grid nodes' risks summed per surface (per underlying): the price's
 * move per unit of vol when the whole surface shifts in parallel. */
function surfaces(grid: Risk[], names: string[]) {
	const by = new Map<string, { value: number; nodes: number; kind: string }>();
	for (const r of grid) {
		const m = GRID.exec(r.label)!;
		const key = m[2] ?? "0";
		const cur = by.get(key) ?? { value: 0, nodes: 0, kind: m[1]! };
		cur.value += r.value;
		cur.nodes += 1;
		by.set(key, cur);
	}
	return [...by.entries()].map(([k, v]) => ({
		name: `${v.kind === "lvol" ? "Local-vol surface" : "Leverage"}${
			by.size > 1 || names.length > 1
				? ` · ${names[Number(k)] ?? `spot(${Number(k)})`}`
				: ""
		}`,
		...v,
	}));
}

/**
 * The sensitivities of a scripted price to every parameter of its model,
 * from one adjoint Monte-Carlo run (blueprint WP 17), each with its standard
 * error. A value within two standard errors of zero is marked: it is noise,
 * not a greek. Parameters whose sensitivity is exactly zero are named apart
 * rather than tabulated as "0".
 */
export function ScriptGreeks({
	risks,
	zeroDeltaNote,
	secondOrder,
	names = [],
	footer,
	dynamics,
	method = "adjoint, same paths as the price",
	intervalNote,
}: {
	risks: Risk[];
	/** the underlyings' tickers, spot(0) first, to name their greeks */
	names?: string[];
	/** why a delta can be exactly zero here, said when it is */
	zeroDeltaNote?: string;
	/** gamma, vanna and volga when the request asked for them, and how */
	secondOrder?: { greeks: PricingResult["greeks"]; method: string };
	/** what the table leaves out and how to get it (the Pricing page's) */
	footer?: ReactNode;
	/** the smile dynamics delta and gamma assume (issue 559) */
	dynamics?: SmileDynamics | null;
	/** how they were computed, in the heading (a closed form's bumps) */
	method?: string;
	/** what a std error means when it comes from replicates (issue 494) */
	intervalNote?: string | null;
}) {
	const grid = risks.filter((r) => GRID.test(r.label));
	// An equity forward curve's pillars (a dividend yield among them) go to
	// their own table; a Hull-White curve's zero rates stay rows.
	const onCurve = risks.some((r) => r.label.startsWith("div_yield["));
	const isPillar = (r: Risk) => onCurve && PILLAR.test(r.label);
	const pillars = risks.filter(isPillar);
	const scalars = risks.filter((r) => !GRID.test(r.label) && !isPillar(r));
	const zero = scalars.filter((r) => r.value === 0 && r.std_error === 0);
	const rows = scalars.filter((r) => !zero.includes(r));
	return (
		<section
			aria-label="Greeks"
			className="flex flex-col gap-2 rounded-md border border-hairline bg-surface p-4"
		>
			<h2 className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
				Greeks · {method}
			</h2>
			<table className="w-full text-sm">
				<thead>
					<tr className="text-left font-mono text-2xs tracking-wide text-ink-muted uppercase">
						<th className="py-1 pr-2 font-normal">Sensitivity to</th>
						<th className="px-2 py-1 text-right font-normal">
							Value ± std error
						</th>
						<th className="hidden py-1 pl-2 font-normal sm:table-cell">Unit</th>
					</tr>
				</thead>
				<tbody>
					{rows.map((r) => {
						const [name, unit] = describe(r.label, names);
						const noise = Math.abs(r.value) <= 2 * r.std_error;
						return (
							<tr key={r.label} className="border-t border-hairline">
								<td className="py-1 pr-2 text-ink">
									{name}
									{/^spot(\[\d+\])?$/.test(r.label) && (
										<DynamicsBadge dynamics={dynamics} />
									)}
									{noise && (
										<Badge tone="neutral" className="ml-2">
											not significant
										</Badge>
									)}
									<span className="block text-2xs text-ink-muted sm:hidden">
										{unit}
									</span>
								</td>
								<td className="px-2 py-1 text-right">
									<Uncertainty
										value={r.value}
										stdError={r.std_error}
										magnitude="greek"
									/>
								</td>
								<td className="hidden py-1 pl-2 text-2xs text-ink-secondary sm:table-cell">
									{unit}
								</td>
							</tr>
						);
					})}
					{surfaces(grid, names).map((s) => (
						<tr key={s.name} className="border-t border-hairline">
							<td className="py-1 pr-2 text-ink">
								{s.name}, parallel shift
								<Badge tone="neutral" className="ml-2">
									{s.nodes} nodes
								</Badge>
							</td>
							<td className="px-2 py-1 text-right">
								<Uncertainty
									value={s.value}
									stdError={null}
									magnitude="greek"
								/>
							</td>
							<td className="hidden py-1 pl-2 text-2xs text-ink-secondary sm:table-cell">
								per 1.00 of vol on every node (÷100 for one vol point); the sum
								of the nodes&apos; adjoint risks
							</td>
						</tr>
					))}
				</tbody>
				{secondOrder && (
					<SecondOrderRows greeks={secondOrder.greeks} dynamics={dynamics} />
				)}
			</table>
			{secondOrder && <SecondOrderNote {...secondOrder} />}
			{intervalNote && (
				<p className="text-2xs text-ink-muted">{intervalNote}</p>
			)}
			<CurveRisks pillars={pillars} />
			{zero.length > 0 && (
				<p className="text-2xs text-ink-muted">
					Exactly zero, so not tabulated:{" "}
					{zero.map((r) => describe(r.label, names)[0]).join(", ")}. Either the
					parameter does not enter this price, or the payoff jumps and nothing
					smooths it (see the warning, if any).
					{zeroDeltaNote &&
						zero.some((r) => /^spot(\[\d+\])?$/.test(r.label)) &&
						` ${zeroDeltaNote}`}
				</p>
			)}
			{grid.length > 0 && (
				<p className="text-2xs text-ink-muted">
					The model has no single vol to take a vega to: its {grid.length} grid
					nodes each have a risk, summed above as the vega to a parallel shift
					of the surface (its error is not shown: the nodes&apos; errors are
					correlated).
				</p>
			)}
			{footer}
		</section>
	);
}
