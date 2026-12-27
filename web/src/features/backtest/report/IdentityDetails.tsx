import type { BacktestStrategyReport } from "@/shared/api";
import { humanize } from "./model";

const plain = (v: unknown): string =>
	v == null
		? "none"
		: typeof v === "object"
			? Object.entries(v as Record<string, unknown>)
					.map(([k, x]) => `${k} ${plain(x)}`)
					.join(", ")
			: String(v);

function Rows({ rows }: { rows: [string, string][] }) {
	return (
		<dl className="grid grid-cols-1 gap-x-4 gap-y-1 text-xs sm:grid-cols-[minmax(0,14rem)_minmax(0,1fr)]">
			{rows.map(([k, v]) => (
				<div key={k} className="contents">
					<dt className="text-ink-muted">{k}</dt>
					<dd className="font-mono break-all text-ink">{v}</dd>
				</div>
			))}
		</dl>
	);
}

/**
 * The identity of a report: the data fingerprint that also names its
 * `backtest.run` audit event, the strategy as a script, the engine's build, every setting used, the
 * conventions of the run, and the days it had no portfolio.
 */
export function IdentityDetails({
	report,
}: {
	report: BacktestStrategyReport;
}) {
	const id = report.identity;
	const days = id.undefined_days;
	return (
		<div className="flex flex-col gap-3">
			<Rows
				rows={[
					["Data fingerprint", report.data_fingerprint],
					["Assets", report.tickers.join(", ")],
					["Benchmark", `${report.benchmark_ticker}, dividends reinvested`],
					[
						"Engine",
						`quantbacktest ${report.engine.version}, commit ${report.engine.git_sha}`,
					],
					[
						"Pricing library",
						`quantModeling ${report.engine.quantmodeling_sha}`,
					],
					[
						"Days without a portfolio",
						`${days.count} (rule: ${days.rule})${days.dates.length ? `: ${days.dates.join(", ")}` : ""}`,
					],
					["Trials of the family", String(report.trials)],
				]}
			/>
			{id.script && (
				<details className="text-2xs text-ink-muted">
					<summary className="cursor-pointer select-none">
						Strategy script
					</summary>
					<div className="mt-2 flex flex-col gap-2">
						<Rows rows={[["Fingerprint", id.script.fingerprint]]} />
						<pre className="overflow-x-auto rounded-sm border border-hairline bg-surface-raised p-2 font-mono text-xs text-ink">
							{id.script.text}
						</pre>
						<p className="whitespace-pre-line">{id.script.read_back}</p>
					</div>
				</details>
			)}
			<details className="text-2xs text-ink-muted">
				<summary className="cursor-pointer select-none">
					Fingerprint of each table read
				</summary>
				<div className="mt-2">
					<Rows rows={Object.entries(report.data.fingerprints)} />
				</div>
			</details>
			<details className="text-2xs text-ink-muted">
				<summary className="cursor-pointer select-none">
					Every setting of the report
				</summary>
				<div className="mt-2">
					<Rows
						rows={Object.entries(id.settings).map(([k, v]) => [
							humanize(k),
							plain(v),
						])}
					/>
				</div>
			</details>
			<details className="text-2xs text-ink-muted" open>
				<summary className="cursor-pointer select-none">
					Conventions of the run
				</summary>
				<dl className="mt-2 flex flex-col gap-1">
					{Object.entries(id.conventions).map(([k, v]) => (
						<div key={k}>
							<dt className="inline font-medium text-ink-secondary">
								{humanize(k)}.{" "}
							</dt>
							<dd className="inline">{v}</dd>
						</div>
					))}
				</dl>
			</details>
		</div>
	);
}
