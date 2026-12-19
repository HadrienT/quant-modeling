import type {
	BacktestReportSection,
	BacktestStrategyReport,
	BacktestStrategyRequest,
} from "@/shared/api";
import { esc, plotSvg } from "./exportSvg";
import {
	confidenceText,
	figureValue,
	humanize,
	intervalText,
	sectionTitle,
	unitValue,
} from "./model";
import { plots } from "./plots";

/**
 * The whole report as one self-contained HTML file: no script, no external
 * resource, light and printable. Its header carries the data fingerprint and
 * the engine's build, the two things that match it to its `backtest.run`
 * audit event, and the request that reproduces it.
 */

const STYLE = `
body{font:13px/1.45 system-ui,sans-serif;color:black;background:white;max-width:980px;margin:24px auto;padding:0 16px}
h1{font-size:20px;margin:0 0 4px}h2{font-size:15px;margin:28px 0 6px;border-bottom:1px solid silver;padding-bottom:4px}
h3{font-size:13px;margin:14px 0 4px}code,td.n,dd{font-family:ui-monospace,monospace}
table{border-collapse:collapse;width:100%;margin:6px 0}th,td{border-bottom:1px solid gainsboro;padding:3px 6px;text-align:right;vertical-align:top}
th:first-child,td:first-child{text-align:left}small,.muted{color:dimgray}figure{margin:10px 0}
dl{display:grid;grid-template-columns:max-content 1fr;gap:2px 12px}dt{color:dimgray}dd{margin:0;word-break:break-all}
.omitted{color:darkred}dl.prose dd{font-family:inherit;word-break:normal}`;

function figures(s: BacktestReportSection): string {
	const rows = Object.entries(s.figures);
	if (rows.length === 0) return "";
	return `<table><tr><th>Figure and convention</th><th>Value</th><th>Interval</th><th>Std. error</th><th>Method</th></tr>${rows
		.map(
			([n, m]) =>
				`<tr><td>${esc(humanize(n))}<br><small>${esc(m.convention)}</small></td><td class="n">${figureValue(m.value)}</td><td class="n">${esc(intervalText(m))} ${m.lower !== m.upper ? confidenceText(m) : ""}</td><td class="n">${m.standard_error ? figureValue(m.standard_error) : ""}</td><td><small>${esc(m.method)}</small></td></tr>`,
		)
		.join("")}</table>`;
}

function tables(s: BacktestReportSection): string {
	return Object.entries(s.tables)
		.map(([name, t]) => {
			const cols = Object.keys(t.values);
			const n = Math.max(0, ...cols.map((c) => t.values[c]!.length));
			const body = Array.from(
				{ length: n },
				(_, r) =>
					`<tr>${cols.map((c) => `<td class="n">${esc(unitValue(t.units[c] ?? "", t.values[c]![r]))}</td>`).join("")}</tr>`,
			).join("");
			return `<h3>${esc(humanize(name))}</h3><small>${esc(t.convention)}</small><table><tr>${cols
				.map(
					(c) =>
						`<th>${esc(humanize(c))}<br><small>${esc(t.units[c] ?? "")}</small></th>`,
				)
				.join("")}</tr>${body}</table>`;
		})
		.join("");
}

const omitted = (s: BacktestReportSection) =>
	Object.entries(s.omitted)
		.map(
			([n, why]) =>
				`<p class="omitted">Omitted: <b>${esc(humanize(n))}</b>: ${esc(why)}</p>`,
		)
		.join("");

const dl = (rows: [string, string][], prose = false) =>
	`<dl${prose ? ' class="prose"' : ""}>${rows.map(([k, v]) => `<dt>${esc(k)}</dt><dd>${esc(v)}</dd>`).join("")}</dl>`;

export function reportHtml(
	report: BacktestStrategyReport,
	request: BacktestStrategyRequest,
	palette: string[],
	generated = new Date(),
): string {
	const e = report.engine;
	const head = dl([
		["Data fingerprint", report.data_fingerprint],
		["Engine", `quantbacktest ${e.version}, commit ${e.git_sha}`],
		["Pricing library", `quantModeling ${e.quantmodeling_sha}`],
		["Assets", report.tickers.join(", ")],
		["Benchmark", report.benchmark_ticker],
		[
			"Data",
			`${report.data.first} to ${report.data.last}, ${report.data.days} days`,
		],
		["Trials of the family", String(report.trials)],
		...Object.entries(report.data.fingerprints).map(
			([k, v]) => [`Fingerprint, ${k}`, v] as [string, string],
		),
		["Exported", generated.toISOString()],
	]);
	const script = report.identity.script;
	const strategy = script
		? `<h3>Strategy script</h3>${dl([["Fingerprint", script.fingerprint]])}<pre>${esc(script.text)}</pre>`
		: "";
	const conventions = dl(
		Object.entries(report.identity.conventions).map(([k, v]) => [
			humanize(k),
			v,
		]),
		true,
	);
	const sections = report.sections
		.map(
			(s, i) =>
				`<h2>${String(i + 1).padStart(2, "0")} ${esc(sectionTitle(s.name))}</h2>${
					s.name === "identity" ? strategy + conventions : ""
				}${
					s.name === "data_quality"
						? report.quality.length
							? report.quality
									.map((q) => `<p>${esc(q.severity)}: ${esc(q.message)}</p>`)
									.join("")
							: "<p>No issue in the data read.</p>"
						: ""
				}${figures(s)}${plots(s.charts)
					.map((p) => plotSvg(p, palette))
					.join("")}${tables(s)}${omitted(s)}`,
		)
		.join("");
	return `<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Strategy report ${esc(report.data_fingerprint.slice(0, 12))}</title><style>${STYLE}</style></head><body><h1>Strategy report</h1><p class="muted">Every figure with its interval and its convention, as the quant-backtest engine returned them (strategy_report, B14). Charts over time are sampled by the engine.</p>${head}${sections}<h2>Request</h2><pre>${esc(JSON.stringify(request, null, 2))}</pre></body></html>`;
}

/** Hands the file to the browser. */
export function downloadReport(html: string, fingerprint: string) {
	const url = URL.createObjectURL(new Blob([html], { type: "text/html" }));
	const a = document.createElement("a");
	a.href = url;
	a.download = `strategy-report-${fingerprint.slice(0, 12)}.html`;
	a.click();
	URL.revokeObjectURL(url);
}
