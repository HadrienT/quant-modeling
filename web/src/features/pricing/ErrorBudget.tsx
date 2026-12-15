import { formatNumber } from "@/shared/format";
import { cn } from "@/shared/ui";

/**
 * A Monte-Carlo price's two errors on one scale (skill §7.1, the direction A
 * mockup): the statistical ± (one standard error) and the time-step bias,
 * which more paths do not reduce and which is not in the ±. A bias the
 * halved-step estimate cannot tell from zero is drawn faded at its bound.
 */
export function ErrorBudget({
	stdError,
	bias,
	biasError,
	value,
	intervalNote,
}: {
	stdError: number | null | undefined;
	bias: number | null | undefined;
	biasError: number | null | undefined;
	value: number;
	/** what the 1σ means when it comes from replicates (issue 494) */
	intervalNote?: string | null;
}) {
	const se = stdError != null && stdError > 0 ? stdError : null;
	const hasBias = bias != null && Number.isFinite(bias);
	if (se == null && !hasBias) return null;
	const be = biasError != null && biasError > 0 ? biasError : null;
	const resolved = hasBias && bias !== 0 && !(be != null && bias! < 2 * be);
	const shown = !hasBias || bias === 0 ? 0 : resolved ? bias! : 2 * be!;
	const scale = Math.max(se ?? 0, Math.abs(shown)) || 1;
	const pct = (x: number) =>
		value ? `${((Math.abs(x) / Math.abs(value)) * 100).toFixed(2)} %` : "";
	return (
		<div className="flex flex-col gap-2">
			<div className="grid grid-cols-[max-content_minmax(0,1fr)_max-content] items-center gap-x-4 gap-y-2 font-mono text-2xs">
				{se != null && (
					<Row
						label="statistical (1σ)"
						width={se / scale}
						tone="bg-series-1"
						value={`± ${formatNumber(se, "price")}`}
					/>
				)}
				{hasBias && bias !== 0 && (
					<Row
						label="time-step bias"
						width={Math.abs(shown) / scale}
						tone={resolved ? "bg-series-2" : "bg-series-2/35"}
						value={
							resolved
								? `${formatNumber(bias!, "price")}${be != null ? ` ± ${formatNumber(be, "price")}` : ""}`
								: `below ≈ ${formatNumber(2 * be!, "price")}`
						}
					/>
				)}
			</div>
			<p className="text-xs text-ink-secondary">
				{!hasBias
					? "Statistical error only: this engine reports no time-step bias."
					: bias === 0
						? "No time-step bias: the simulation is exact between dates."
						: resolved
							? `The bias (${pct(bias!)} of the price) is not in the ±: finer time steps reduce it, more paths do not.`
							: `The bias is below what the halved-step estimate can resolve (≈ ${pct(2 * be!)} of the price); it is not in the ±.`}
				{se != null && intervalNote && ` ${intervalNote}`}
			</p>
		</div>
	);
}

function Row({
	label,
	width,
	tone,
	value,
}: {
	label: string;
	width: number;
	tone: string;
	value: string;
}) {
	return (
		<>
			<span className="text-ink-muted">{label}</span>
			<span className="h-1.5 rounded-xs bg-surface-raised">
				<span
					className={cn("block h-full rounded-xs", tone)}
					style={{ width: `${Math.max(2, width * 100)}%` }}
				/>
			</span>
			<span className="text-right text-ink-secondary">{value}</span>
		</>
	);
}
