import { Area, LinePath } from "@visx/shape";
import { Cartesian, ChartFrame, niceDomain, useChartTheme } from "@/shared/viz";
import { unitValue } from "./model";
import { type Plot, axisValue, plotConvention, xNumber } from "./plots";

type Point = { x: number; y: number; lo: number | null; hi: number | null };

const finite = (v: number | null | undefined): v is number =>
	v != null && Number.isFinite(v);

/** A series' points, holes left as holes: a null splits the line. */
function segments(s: Plot["series"][number]): Point[][] {
	const c = s.chart;
	const out: Point[][] = [[]];
	c.x.forEach((raw, i) => {
		const x = xNumber(raw);
		const y = c.y[i];
		if (x == null || !finite(y)) {
			if (out[out.length - 1]!.length) out.push([]);
			return;
		}
		out[out.length - 1]!.push({
			x,
			y,
			lo: c.lower?.[i] ?? null,
			hi: c.upper?.[i] ?? null,
		});
	});
	return out.filter((seg) => seg.length > 0);
}

const year = (ms: number) => String(new Date(ms).getUTCFullYear());
const month = (ms: number) => new Date(ms).toISOString().slice(0, 7);

/**
 * One plot of the report: its series as the engine gave them, on the unit
 * the engine names, each band shaded under its line. The table view (and its
 * CSV) holds every point, so nothing is only in the drawing.
 */
export function ReportPlot({ plot }: { plot: Plot }) {
	const t = useChartTheme();
	const dated = plot.xUnit === "date";
	const all = plot.series.map(segments);
	const points = all.flat(2);
	const xs = points.map((p) => p.x);
	const ys = points.flatMap((p) => [p.y, p.lo, p.hi]).filter(finite);
	const x0 = Math.min(...xs);
	const x1 = Math.max(...xs);
	const long = x1 - x0 > 2 * 365 * 864e5;
	const color = (i: number) => t.series[i % t.series.length]!;
	const sparse = points.length / Math.max(plot.series.length, 1) <= 40;

	return (
		<ChartFrame
			title={plot.title}
			subtitle={plotConvention(plot)}
			height={240}
			isEmpty={points.length === 0}
			emptyLabel="The engine gave no point for this chart."
			legend={
				plot.series.length > 1 || plot.series[0]!.chart.lower
					? plot.series.map((s, i) => ({
							label: s.chart.lower ? `${s.label}, with its band` : s.label,
							color: color(i),
						}))
					: undefined
			}
			table={{
				columns: [
					"series",
					dated ? "date" : plot.series[0]!.chart.x_unit,
					plot.unit,
					"lower",
					"upper",
				],
				rows: plot.series.flatMap((s) =>
					s.chart.x.map((x, i) => [
						s.label,
						x ?? "",
						s.chart.y[i] ?? "",
						s.chart.lower?.[i] ?? "",
						s.chart.upper?.[i] ?? "",
					]),
				),
			}}
		>
			<Cartesian
				height={240}
				xDomain={x0 === x1 ? [x0 - 1, x1 + 1] : [x0, x1]}
				yDomain={niceDomain(ys)}
				xFormat={dated ? (long ? year : month) : (v) => unitValue("", v)}
				yFormat={(v) => axisValue(plot.unit, v)}
				xLabel={dated ? undefined : plot.series[0]!.chart.x_unit}
				numXTicks={dated ? 5 : 6}
				margin={{ top: 12, right: 20, bottom: 34, left: 56 }}
				zeroLine
			>
				{({ xScale, yScale }) =>
					all.map((segs, i) =>
						segs.map((seg, k) => (
							<g key={`${plot.series[i]!.name}-${k}`}>
								{plot.series[i]!.chart.lower && (
									<Area
										data={seg.filter((p) => finite(p.lo) && finite(p.hi))}
										x={(p) => xScale(p.x)}
										y0={(p) => yScale(p.lo!)}
										y1={(p) => yScale(p.hi!)}
										fill={color(i)}
										fillOpacity={0.18}
									/>
								)}
								<LinePath
									data={seg}
									x={(p) => xScale(p.x)}
									y={(p) => yScale(p.y)}
									stroke={color(i)}
									strokeWidth={1.75}
								/>
								{sparse &&
									seg.map((p) => (
										<circle
											key={p.x}
											cx={xScale(p.x)}
											cy={yScale(p.y)}
											r={2.5}
											fill={color(i)}
										/>
									))}
							</g>
						)),
					)
				}
			</Cartesian>
		</ChartFrame>
	);
}
