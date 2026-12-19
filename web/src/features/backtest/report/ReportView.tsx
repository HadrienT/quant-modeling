import { Download } from "lucide-react";
import {
	type BacktestStrategyReport,
	type BacktestStrategyRequest,
	useBacktestReport,
} from "@/shared/api";
import { formatDuration } from "@/shared/format";
import { Button } from "@/shared/ui";
import { ChartSkeleton, ErrorState } from "@/shared/ui/states";
import { chartTheme } from "@/shared/viz";
import type { RunFamily } from "../family/useResearchFamily";
import { downloadReport, reportHtml } from "./exportHtml";
import { humanize, sectionTitle } from "./model";
import { PromotePanel } from "./PromotePanel";
import { SectionPanel } from "./SectionPanel";

/** Every omission of the report in one list, by section: what the reader
 * does not see, and why. */
function AllOmitted({ report }: { report: BacktestStrategyReport }) {
	const rows = Object.entries(report.omitted);
	return (
		<section
			aria-label="Omitted metrics"
			className="flex flex-col rounded-md border border-hairline bg-surface"
		>
			<header className="border-b border-hairline px-4 py-2">
				<h3 className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
					{String(report.sections.length + 1).padStart(2, "0")} Omitted metrics
				</h3>
				<p className="text-xs text-ink-secondary">
					Every metric the report does not give, with the engine's reason.
				</p>
			</header>
			<ul className="flex flex-col gap-1 p-4 text-xs">
				{rows.length === 0 && (
					<li className="text-ink-secondary">Nothing was omitted.</li>
				)}
				{rows.map(([key, why]) => {
					const [section = "", name = key] = key.split(/\.(.*)/);
					return (
						<li key={key} className="text-ink-secondary">
							<span className="text-ink">
								{sectionTitle(section)} · {humanize(name)}
							</span>
							: {why}
						</li>
					);
				})}
			</ul>
		</section>
	);
}

/**
 * The strategy report of quant-backtest (B14, ADR-016): the engine returns
 * every figure with its interval and convention and every chart as series,
 * and this view draws them, one panel per section in the engine's order.
 * Asked for when the tab opens: it runs the strategy again with the report,
 * and records nothing (issue 764). In a family, the report is that of the
 * trial the run already is, on every trial so far; a run that is not a trial
 * yet gets a report outside the family, and the page says so.
 */
export function ReportView({
	request,
	family,
}: {
	request: BacktestStrategyRequest;
	family: RunFamily;
}) {
	const result = useBacktestReport(family.ready ? request : null, family.id);
	const report = result.data;
	if (result.error)
		return <ErrorState error={result.error} onRetry={() => result.refetch()} />;
	if (!report) return <ChartSkeleton />;
	const e = report.engine;

	return (
		<div className="flex flex-col gap-4">
			<div className="flex flex-col gap-3 rounded-md border border-hairline bg-surface px-4 py-3 md:flex-row md:items-center md:justify-between">
				<div className="flex min-w-0 flex-col gap-0.5">
					<span className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
						Strategy report · {report.sections.length} sections ·{" "}
						{formatDuration(report.compute_ms)}
					</span>
					<span className="font-mono text-xs break-all text-ink">
						data {report.data_fingerprint}
					</span>
					<span className="font-mono text-2xs text-ink-muted">
						quantbacktest {e.version} · {e.git_sha.slice(0, 12)} · quantModeling{" "}
						{e.quantmodeling_sha.slice(0, 12)}
					</span>
				</div>
				<Button
					variant="secondary"
					size="sm"
					className="shrink-0"
					onClick={() =>
						downloadReport(
							reportHtml(report, request, chartTheme().series),
							report.data_fingerprint,
						)
					}
				>
					<Download className="size-3.5" />
					Export HTML
				</Button>
			</div>
			{family.id != null && !report.family && !result.isPlaceholderData && (
				<p className="rounded-sm border border-hairline bg-surface-raised p-2 text-xs text-ink-secondary">
					Not recorded: this run is not a trial of the research family, so its
					report is made outside the family and corrects for no search. Press
					Run backtest to record it; the report then counts every trial.
				</p>
			)}
			<PromotePanel report={report} />
			<nav
				aria-label="Report sections"
				className="flex gap-1 overflow-x-auto pb-1 whitespace-nowrap md:flex-wrap"
			>
				{report.sections.map((s) => (
					<a
						key={s.name}
						href={`#report-${s.name}`}
						className="rounded-sm border border-hairline px-2 py-1 text-xs text-ink-secondary hover:bg-surface-raised hover:text-ink"
					>
						{sectionTitle(s.name)}
					</a>
				))}
			</nav>
			{report.sections.map((s, i) => (
				<SectionPanel key={s.name} index={i} section={s} report={report} />
			))}
			<AllOmitted report={report} />
		</div>
	);
}
