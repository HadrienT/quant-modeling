import type {
	BacktestReportSection,
	BacktestStrategyReport,
} from "@/shared/api";
import { DataTable } from "./DataTable";
import { FamilyCounts } from "./FamilyCounts";
import { FigureTable, OmittedList } from "./FigureTable";
import { IdentityDetails } from "./IdentityDetails";
import { ReportPlot } from "./ReportPlot";
import { SECTIONS, sectionTitle } from "./model";
import { plots } from "./plots";

/** Sections the page completes from the report's other fields. */
const SPECIAL = new Set(["identity", "validation", "data_quality"]);

/** Why the validation section is empty with one trial (ADR-016): the
 * corrections need every trial of the research family, which the trial
 * ledger records. In a family, the API says what it counted. */
function OneTrial({ report }: { report: BacktestStrategyReport }) {
	if (report.trials > 1) return null;
	return (
		<p className="rounded-sm border border-hairline bg-surface-raised p-2 text-xs text-ink-secondary">
			This report counts <span className="font-mono text-ink">1</span> trial.{" "}
			{report.family
				? "Its research family holds no other distinct trial on this run's periods yet (the counts above)."
				: "The run was made outside a research family (a visitor's run, or one not recorded as a trial: sign in and press Run backtest to have it counted in your trial ledger), so there is no other trial to compare it with."}{" "}
			The deflated Sharpe ratio, the reality check and the other corrections for
			the search need every trial of the same research question, and a
			correction computed on one trial would look corrected while it is not, so
			the engine omits them. The Overfitting tab runs them on a grid.
		</p>
	);
}

function Quality({ report }: { report: BacktestStrategyReport }) {
	if (report.quality.length === 0)
		return (
			<p className="text-xs text-ink-secondary">
				The engine found no issue in the data it read.
			</p>
		);
	return (
		<ul className="flex flex-col gap-1 text-xs">
			{report.quality.map((q) => (
				<li key={q.message} className="text-ink-secondary">
					<span
						className={`font-mono text-2xs uppercase ${q.severity === "error" ? "text-critical" : "text-warning"}`}
					>
						{q.severity}
					</span>{" "}
					{q.ticker && <span className="font-mono text-ink">{q.ticker} </span>}
					{q.message} ({q.count})
				</li>
			))}
		</ul>
	);
}

/**
 * One section of the report, in one panel: its figures, its charts, its
 * tables and what it omits, each as the engine gave it. A section is drawn
 * from the contract's shape, whatever it holds.
 */
export function SectionPanel({
	index,
	section,
	report,
}: {
	index: number;
	section: BacktestReportSection;
	report: BacktestStrategyReport;
}) {
	const charts = plots(section.charts);
	const tables = Object.entries(section.tables);
	const counts = [
		[Object.keys(section.figures).length, "figure"],
		[charts.length, "chart"],
		[tables.length, "table"],
		[Object.keys(section.omitted).length, "omitted"],
	] as const;
	const summary = counts
		.filter(([n]) => n > 0)
		.map(([n, w]) =>
			w === "omitted" ? `${n} omitted` : `${n} ${w}${n > 1 ? "s" : ""}`,
		)
		.join(" · ");

	return (
		<section
			id={`report-${section.name}`}
			aria-label={sectionTitle(section.name)}
			className="flex min-w-0 flex-col rounded-md border border-hairline bg-surface"
		>
			<header className="flex flex-wrap items-baseline justify-between gap-2 border-b border-hairline px-4 py-2">
				<div className="flex flex-col">
					<h3 className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
						{String(index + 1).padStart(2, "0")} {sectionTitle(section.name)}
					</h3>
					{SECTIONS[section.name] && (
						<p className="text-xs text-ink-secondary">
							{SECTIONS[section.name]!.about}
						</p>
					)}
				</div>
				<span className="font-mono text-2xs text-ink-muted">{summary}</span>
			</header>
			<div className="flex flex-col gap-4 p-4">
				{section.name === "identity" && <IdentityDetails report={report} />}
				{section.name === "validation" && (
					<>
						<FamilyCounts report={report} />
						<OneTrial report={report} />
					</>
				)}
				{section.name === "data_quality" && <Quality report={report} />}
				<FigureTable figures={section.figures} />
				{charts.length > 0 && (
					<div
						className={`grid grid-cols-1 gap-3 ${charts.length > 1 ? "lg:grid-cols-2" : ""}`}
					>
						{charts.map((p) => (
							<ReportPlot key={p.key} plot={p} />
						))}
					</div>
				)}
				{tables.map(([name, table]) => (
					<DataTable key={name} name={name} table={table} />
				))}
				<OmittedList omitted={section.omitted} />
				{!summary && !SPECIAL.has(section.name) && (
					<p className="text-xs text-ink-muted">
						The engine returned nothing for this section, and listed nothing as
						omitted.
					</p>
				)}
			</div>
		</section>
	);
}
