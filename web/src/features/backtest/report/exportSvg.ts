import { unitValue } from "./model";
import { type Plot, xNumber } from "./plots";

/**
 * A plot of the report as a standalone SVG string, for the HTML export: no
 * script, no stylesheet, so the file opens anywhere and prints. The same
 * series and bands as the page, drawn plainly; holes stay holes.
 */

export const esc = (s: string) =>
	s
		.replace(/&/g, "&amp;")
		.replace(/</g, "&lt;")
		.replace(/>/g, "&gt;")
		.replace(/"/g, "&quot;");

const W = 720;
const H = 220;
const M = { top: 10, right: 12, bottom: 24, left: 70 };

const finite = (v: number | null | undefined): v is number =>
	v != null && Number.isFinite(v);

type P = [number, number];

/** The runs of consecutive indices where `ok` holds: a hole splits them. */
function spans(n: number, ok: (i: number) => boolean): number[][] {
	const out: number[][] = [[]];
	for (let i = 0; i < n; i++) {
		if (ok(i)) out[out.length - 1]!.push(i);
		else if (out[out.length - 1]!.length) out.push([]);
	}
	return out.filter((r) => r.length > 0);
}

export function plotSvg(plot: Plot, palette: string[]): string {
	const series = plot.series.map((s) => ({
		...s,
		xs: s.chart.x.map(xNumber),
	}));
	const xs = series.flatMap((s) => s.xs).filter(finite);
	const ys = series
		.flatMap((s) => [
			...s.chart.y,
			...(s.chart.lower ?? []),
			...(s.chart.upper ?? []),
		])
		.filter(finite);
	if (xs.length === 0 || ys.length === 0) return "<p>No point.</p>";
	let [x0, x1, y0, y1] = [
		Math.min(...xs),
		Math.max(...xs),
		Math.min(...ys),
		Math.max(...ys),
	];
	if (x0 === x1) [x0, x1] = [x0 - 1, x1 + 1];
	if (y0 === y1) [y0, y1] = [y0 - 1, y1 + 1];
	const iw = W - M.left - M.right;
	const ih = H - M.top - M.bottom;
	const sx = (x: number) => (M.left + ((x - x0) / (x1 - x0)) * iw).toFixed(1);
	const sy = (y: number) =>
		(M.top + (1 - (y - y0) / (y1 - y0)) * ih).toFixed(1);
	const line = (r: P[]) =>
		r.map(([x, y], i) => `${i ? "L" : "M"}${sx(x)},${sy(y)}`).join("");
	const dated = plot.xUnit === "date";
	const xLabel = (x: number) =>
		dated ? new Date(x).toISOString().slice(0, 10) : unitValue("", x);

	const parts: string[] = [];
	series.forEach((s, i) => {
		const color = palette[i % palette.length]!;
		const { lower, upper } = s.chart;
		if (lower && upper) {
			// The band where both of its edges exist, split where one does not.
			for (const r of spans(
				s.xs.length,
				(i) => finite(s.xs[i]) && finite(lower[i]) && finite(upper[i]),
			)) {
				const hi = r.map((i) => [s.xs[i]!, upper[i]!] as P);
				const lo = r.map((i) => [s.xs[i]!, lower[i]!] as P).reverse();
				const path = `${line(hi)}${lo.map(([x, y]) => `L${sx(x)},${sy(y)}`).join("")}Z`;
				parts.push(
					`<path d="${path}" fill="${color}" fill-opacity="0.18" stroke="none"/>`,
				);
			}
		}
		for (const r of spans(
			s.xs.length,
			(i) => finite(s.xs[i]) && finite(s.chart.y[i]),
		)) {
			const pts = r.map((i) => [s.xs[i]!, s.chart.y[i]!] as P);
			parts.push(
				`<path d="${line(pts)}" fill="none" stroke="${color}" stroke-width="1.5"/>`,
			);
		}
	});
	const zero =
		y0 < 0 && y1 > 0
			? `<line x1="${M.left}" x2="${W - M.right}" y1="${sy(0)}" y2="${sy(0)}" stroke="gray" stroke-width="0.5"/>`
			: "";
	const text = (
		x: number | string,
		y: number | string,
		s: string,
		anchor = "start",
	) =>
		`<text x="${x}" y="${y}" text-anchor="${anchor}" font-size="10" fill="dimgray">${esc(s)}</text>`;
	const legend = plot.series
		.map(
			(s, i) =>
				`<span style="color:${palette[i % palette.length]}">■</span> ${esc(s.label)}`,
		)
		.join(" &nbsp; ");
	return `<figure><figcaption><b>${esc(plot.title)}</b> <small>(${esc(plot.unit)})</small><br><small>${legend}</small></figcaption><svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ${W} ${H}" width="100%" role="img" aria-label="${esc(plot.title)}"><rect x="${M.left}" y="${M.top}" width="${iw}" height="${ih}" fill="none" stroke="silver" stroke-width="0.5"/>${zero}${parts.join("")}${text(M.left - 4, M.top + 8, unitValue(plot.unit, y1), "end")}${text(M.left - 4, H - M.bottom, unitValue(plot.unit, y0), "end")}${text(M.left, H - 8, xLabel(x0))}${text(W - M.right, H - 8, xLabel(x1), "end")}</svg></figure>`;
}
