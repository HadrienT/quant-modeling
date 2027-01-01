import type { ReactNode } from "react";
import type { BacktestOptions } from "@/shared/api";
import { formatDuration, formatNumber, formatSigned } from "@/shared/format";
import { PanelHeader } from "@/shared/ui";
import { GrowthChart } from "@/shared/viz";
import { PNL_PARTS, unusableDates } from "./form";
import { DataSources } from "./DataSources";
import { OptionsJournal } from "./OptionsJournal";
import { UnusableDays } from "./UnusableDays";

/**
 * An option strategy's result: the final equity and its change, the P&L
 * split that adds up to it, the equity curve, the days whose data could not
 * be used, the journal and the conventions the engine ran under.
 */
export function OptionsResults({
	data,
	children,
}: {
	data: BacktestOptions;
	/** Shown right under the equity. */
	children?: ReactNode;
}) {
	const last = data.equity[data.equity.length - 1] ?? 0;
	const change = Object.entries(data.pnl_parts).reduce(
		(sum, [k, v]) => sum + (k === "costs" ? -v : v),
		0,
	);
	const shares = data.underlying_value.some((v) => v !== 0);
	return (
		<div className="flex flex-col gap-4">
			<div className="grid gap-4 md:grid-cols-[minmax(0,1fr)_minmax(0,2fr)]">
				<div className="rounded-md border border-hairline bg-surface">
					<PanelHeader label="Final equity · USD">
						{data.dates.length} closes
					</PanelHeader>
					<div className="flex flex-col gap-1 p-4">
						<span className="font-mono text-xl text-accent">
							{formatNumber(last, "integer")}
						</span>
						<span className="font-mono text-xs text-ink-muted">
							{formatSigned(change, "integer")} over the run
						</span>
					</div>
					<table className="w-full text-sm">
						<tbody>
							{PNL_PARTS.filter(
								([key]) =>
									shares || !["underlying_moves", "dividends"].includes(key),
							).map(([key, label, help]) => (
								<tr key={key} className="border-t border-hairline" title={help}>
									<td className="px-4 py-1.5 text-ink-secondary">{label}</td>
									<td className="px-4 py-1.5 text-right font-mono text-ink">
										{formatSigned(
											key === "costs"
												? -(data.pnl_parts[key] ?? 0)
												: (data.pnl_parts[key] ?? 0),
											"integer",
										)}
									</td>
								</tr>
							))}
						</tbody>
					</table>
				</div>
				<GrowthChart
					title="Equity"
					subtitle={`Cash plus ${shares ? "the shares at their close and " : ""}the options at their mark: the mid, else Black-76 at the last implied vol.`}
					dates={data.dates}
					series={[{ label: "Equity", values: data.equity }]}
					marks={unusableDates(data)}
					marksLabel="Day without usable data"
					tableAtMarks={false}
					yLabel="USD"
					height={300}
				/>
			</div>
			{children}
			<UnusableDays data={data} />
			<OptionsJournal journal={data.journal} />
			<dl className="grid grid-cols-[auto_minmax(0,1fr)] gap-x-4 gap-y-1.5 rounded-md border border-hairline bg-surface p-4 text-sm">
				<dt className="text-ink-muted">Marks</dt>
				<dd className="font-mono text-ink">
					{formatNumber(data.marks.mid ?? 0, "integer")} at the mid,{" "}
					{formatNumber(data.marks.model ?? 0, "integer")} by the model,{" "}
					{formatNumber(data.marks.index ?? 0, "integer")} on the underlying's
					close, {formatNumber(data.marks.carried ?? 0, "integer")} kept from
					the day before
				</dd>
				<dt className="text-ink-muted">Crossed quotes</dt>
				<dd className="font-mono text-ink">
					{formatNumber(data.crossed_quotes, "integer")} read, not used
				</dd>
				<dt className="text-ink-muted">Parity checks</dt>
				<dd className="font-mono text-ink">
					{formatNumber(data.parity_checks, "integer")}
				</dd>
				<dt className="text-ink-muted">Data</dt>
				<dd className="text-ink">
					<DataSources data={data.data} />
				</dd>
				<dt className="text-ink-muted">Engine</dt>
				<dd className="font-mono text-ink">
					quantbacktest {data.engine.version} ·{" "}
					{data.engine.git_sha.slice(0, 7)} · {formatDuration(data.compute_ms)}
				</dd>
				<dt className="text-ink-muted">Conventions</dt>
				<dd className="text-ink-secondary">{data.conventions}</dd>
			</dl>
		</div>
	);
}
