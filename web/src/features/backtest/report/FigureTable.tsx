import type { BacktestReportSection } from "@/shared/api";
import { confidenceText, figureValue, humanize, intervalText } from "./model";

/** Two columns on a phone (figure, value; the interval and the error under
 * them), four from sm up. */
const GRID =
	"grid grid-cols-[minmax(0,1fr)_auto] gap-x-3 sm:grid-cols-[minmax(0,1fr)_6rem_11rem_6rem]";

/**
 * A section's figures, never one alone: the value, its interval at its
 * confidence level, its standard error, and its convention under its name,
 * as the engine words it. The method that produced each interval is written
 * out under the table, not only on hover.
 */
export function FigureTable({
	figures,
}: {
	figures: BacktestReportSection["figures"];
}) {
	const rows = Object.entries(figures);
	if (rows.length === 0) return null;
	return (
		<div className="flex flex-col gap-2">
			{/* A grid, not a table: on a phone the interval moves under the
			    value instead of squeezing the convention into a narrow column. */}
			<div role="table" className="flex flex-col text-xs">
				<div
					role="row"
					className={`${GRID} hidden border-b border-hairline py-1.5 text-ink-muted sm:grid`}
				>
					<span role="columnheader" className="font-medium">
						Figure and convention
					</span>
					<span role="columnheader" className="text-right font-medium">
						Value
					</span>
					<span role="columnheader" className="text-right font-medium">
						Interval
					</span>
					<span role="columnheader" className="text-right font-medium">
						Std. error
					</span>
				</div>
				{rows.map(([name, m]) => (
					<div
						key={name}
						role="row"
						className={`${GRID} border-b border-hairline/60 py-1.5`}
					>
						<div role="rowheader" className="min-w-0">
							<div className="text-ink">{humanize(name)}</div>
							<div className="text-2xs text-ink-muted">{m.convention}</div>
						</div>
						<span
							role="cell"
							className="text-right font-mono text-ink tabular-nums"
						>
							{figureValue(m.value)}
						</span>
						<span
							role="cell"
							className="col-span-2 text-right font-mono text-2xs text-ink-secondary tabular-nums sm:col-span-1"
						>
							{intervalText(m)}
							{m.lower !== m.upper && (
								<span className="text-ink-muted"> {confidenceText(m)}</span>
							)}
						</span>
						<span
							role="cell"
							className={`col-span-2 text-right font-mono text-2xs text-ink-muted tabular-nums sm:col-span-1 ${m.standard_error ? "" : "max-sm:hidden"}`}
						>
							{m.standard_error ? `± ${figureValue(m.standard_error)}` : "—"}
						</span>
					</div>
				))}
			</div>
			<details className="text-2xs text-ink-muted">
				<summary className="cursor-pointer select-none">
					How each interval was obtained
				</summary>
				<dl className="mt-2 flex flex-col gap-1">
					{rows.map(([name, m]) => (
						<div key={name}>
							<dt className="inline font-medium text-ink-secondary">
								{humanize(name)}.{" "}
							</dt>
							<dd className="inline">{m.method}</dd>
						</div>
					))}
				</dl>
			</details>
		</div>
	);
}

/** A section's omissions: shown, with the engine's reason, never blank. */
export function OmittedList({
	omitted,
}: {
	omitted: BacktestReportSection["omitted"];
}) {
	const rows = Object.entries(omitted);
	if (rows.length === 0) return null;
	return (
		<ul className="flex flex-col gap-1 text-2xs">
			{rows.map(([name, why]) => (
				<li key={name} className="text-ink-secondary">
					<span className="font-mono text-ink-muted">OMITTED</span>{" "}
					<span className="text-ink">{humanize(name)}</span>: {why}
				</li>
			))}
		</ul>
	);
}
