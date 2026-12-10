import { useMemo, useState } from "react";
import { AlertTriangle } from "lucide-react";
import {
	useCleanedIvSurface,
	useLocalVolSurface,
	useRawIvSurface,
} from "@/shared/api";
import { Badge, Metric, MetricRow, SectionLabel } from "@/shared/ui";
import { ErrorState } from "@/shared/ui/states";
import {
	SmileChart,
	SurfaceView,
	checkArbitrage,
	coverage,
	rawIvSurfaceToGrid,
	cleanedIvSurfaceToGrid,
	localVolSurfaceToGrid,
	zAt,
	holeFraction,
} from "@/shared/viz";

type Stage = "raw" | "cleaned" | "localvol";

/**
 * Data-quality drill-down, split out of the desk-style delta matrix that's
 * VolTab's primary view now (a trader reads delta buckets and RR/BF, not a
 * strike-indexed 3D surface -- see VolTab's docstring). This is the tool a
 * quant reaches for to see WHY the matrix looks the way it does: one
 * surface at a time along the raw -> SVI -> Dupire pipeline (in that order
 * -- Dupire's local-vol grid is computed FROM the SVI fit, closed-form, see
 * market/dupire_from_svi.hpp, not the other way around), a smile cut, and
 * an arbitrage-violation list -- "Raw" defaults off (it's the genuinely
 * sparse, unfitted listed grid, "holes are the information", a diagnostic
 * view, not a trading one).
 */
export function SurfaceDiagnostics({ ticker }: { ticker: string }) {
	const [stage, setStage] = useState<Stage>("cleaned");
	const raw = useRawIvSurface(ticker || null);
	const cleaned = useCleanedIvSurface(ticker || null);
	const local = useLocalVolSurface(ticker || null);

	const rawGrid = useMemo(
		() => (raw.data ? rawIvSurfaceToGrid(raw.data) : null),
		[raw.data],
	);
	const cleanedGrid = useMemo(
		() => (cleaned.data ? cleanedIvSurfaceToGrid(cleaned.data) : null),
		[cleaned.data],
	);
	const localGrid = useMemo(
		() => (local.data ? localVolSurfaceToGrid(local.data) : null),
		[local.data],
	);

	const active =
		stage === "raw" ? rawGrid : stage === "cleaned" ? cleanedGrid : localGrid;

	const violations = useMemo(
		() => (cleanedGrid ? checkArbitrage(cleanedGrid) : []),
		[cleanedGrid],
	);

	const smile = useMemo(() => {
		if (!active) return [];
		const midT = Math.floor(active.y.length / 2);
		return [
			{
				label: `T = ${active.y[midT]!.toFixed(2)}y`,
				x: Array.from(active.x),
				iv: Array.from(active.x, (_, xi) => {
					const v = zAt(active, xi, midT);
					return Number.isNaN(v) ? null : v;
				}),
			},
		];
	}, [active]);

	if (cleaned.error)
		return (
			<ErrorState error={cleaned.error} onRetry={() => cleaned.refetch()} />
		);

	return (
		<div className="flex flex-col gap-4">
			<div className="flex items-center gap-2">
				<SectionLabel>
					raw quotes → cleaning → smoothed IV → Dupire → local vol
				</SectionLabel>
			</div>

			<div className="flex gap-1">
				{(["raw", "cleaned", "localvol"] as Stage[]).map((s) => (
					<button
						key={s}
						type="button"
						onClick={() => setStage(s)}
						className={
							"h-control-sm rounded-sm border px-2.5 text-xs whitespace-nowrap max-sm:h-control-lg " +
							(stage === s
								? "border-accent bg-accent-soft font-semibold text-accent"
								: "border-control-border text-ink-secondary hover:text-ink")
						}
					>
						{s === "raw" ? "Raw" : s === "cleaned" ? "SVI" : "Dupire"}
					</button>
				))}
			</div>

			<SurfaceView
				grid={active ?? undefined}
				title={`${ticker} — ${stage === "raw" ? "Raw implied vol (holes are the information)" : stage === "cleaned" ? "SVI-fitted implied vol" : "Dupire local vol"}`}
			/>

			<SmileChart title="Smile (mid-maturity slice)" slices={smile} />

			{/* Data-quality panel — the part most projects avoid */}
			<div className="rounded-md border border-hairline bg-surface p-4">
				<h3 className="mb-2 text-sm font-medium text-ink">Data quality</h3>
				{cleaned.data && (
					<MetricRow className="border-0 bg-transparent p-0">
						<Metric
							label="Clean quotes"
							value={String(cleaned.data.n_clean_quotes)}
						/>
						<Metric
							label="Grid coverage"
							value={
								cleanedGrid
									? `${(coverage(cleanedGrid) * 100).toFixed(0)}%`
									: "—"
							}
						/>
						<Metric
							label="Raw surface holes"
							value={
								rawGrid ? `${(holeFraction(rawGrid) * 100).toFixed(0)}%` : "—"
							}
						/>
						<Metric
							label="Arbitrage flags"
							value={String(violations.length)}
							footnote="on total variance w = σ²T"
						/>
					</MetricRow>
				)}
				{cleaned.data && (
					<p className="mt-2 text-xs text-ink-secondary">
						{cleaned.data.cleaning_summary}
					</p>
				)}
				{violations.length > 0 && (
					<ul className="mt-2 flex flex-col gap-1">
						{violations.slice(0, 6).map((v, i) => (
							<li
								key={i}
								className="flex items-center gap-1.5 text-xs text-warning"
							>
								<AlertTriangle className="size-3.5" />
								<Badge tone="warning">{v.kind}</Badge>
								{v.detail}
							</li>
						))}
					</ul>
				)}
			</div>
		</div>
	);
}
