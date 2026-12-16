import { type ReactNode, useId } from "react";
import { AxisBottom, AxisLeft } from "@visx/axis";
import { GridColumns, GridRows } from "@visx/grid";
import { Group } from "@visx/group";
import { scaleLinear } from "@visx/scale";
import { useChartTheme } from "./theme";
import { useMeasure } from "./useMeasure";

/** Axis geometry, px: tick length, the gap between the tick labels and
 * the x-axis title, the font size of both, and room for descenders. */
const TICK = 8;
const LABEL_GAP = 4;
const FONT = 10;
const DESCENT = 4;

/**
 * Themed, responsive cartesian frame. Charts pass scale factories and a render
 * function; axes, grid and margins are handled once (WP 06 §3 — write the
 * shared frame BEFORE the first chart, not after the third).
 */
export function Cartesian({
	height = 280,
	margin: marginIn = { top: 12, right: 16, bottom: 28, left: 44 },
	xDomain,
	yDomain,
	xFormat,
	yFormat,
	xLabel,
	yLabel,
	numXTicks = 6,
	numYTicks = 5,
	zeroLine = false,
	children,
}: {
	height?: number;
	margin?: { top: number; right: number; bottom: number; left: number };
	xDomain: [number, number];
	yDomain: [number, number];
	xFormat?: (v: number) => string;
	yFormat?: (v: number) => string;
	xLabel?: string;
	yLabel?: string;
	numXTicks?: number;
	numYTicks?: number;
	zeroLine?: boolean;
	children: (args: {
		xScale: (v: number) => number;
		yScale: (v: number) => number;
		innerWidth: number;
		innerHeight: number;
	}) => ReactNode;
}) {
	const t = useChartTheme();
	// visx puts the x-axis title's baseline TICK + LABEL_GAP + 2 * FONT
	// below the axis (tick, tick label, then the title's own size), 36 px
	// with its defaults: below most charts' bottom margin (28-34), which
	// clipped the title (issue 711). The gap is tightened and the margin grown
	// to hold the title and its descenders, whatever the chart passes.
	const xTitleBottom = TICK + LABEL_GAP + 2 * FONT + DESCENT;
	const margin = xLabel
		? { ...marginIn, bottom: Math.max(marginIn.bottom, xTitleBottom) }
		: marginIn;
	const clipId = `plot${useId().replace(/[^a-zA-Z0-9_-]/g, "")}`;
	const [ref, { width }] = useMeasure<HTMLDivElement>();
	const w = width || 640;
	const innerWidth = Math.max(0, w - margin.left - margin.right);
	const innerHeight = Math.max(0, height - margin.top - margin.bottom);

	const xScale = scaleLinear({ domain: xDomain, range: [0, innerWidth] });
	const yScale = scaleLinear({
		domain: yDomain,
		range: [innerHeight, 0],
	});

	const tickLabel = {
		fill: t.inkMuted,
		fontSize: FONT,
		fontFamily: "var(--font-mono)",
	};

	return (
		<div ref={ref} className="w-full">
			<svg width={w} height={height} role="img">
				<defs>
					<clipPath id={clipId}>
						{/* A few pixels of slack keep a marker on the domain's edge whole. */}
						<rect
							x={-4}
							y={-4}
							width={innerWidth + 8}
							height={innerHeight + 8}
						/>
					</clipPath>
				</defs>
				<Group left={margin.left} top={margin.top}>
					<GridRows
						scale={yScale}
						width={innerWidth}
						numTicks={numYTicks}
						stroke={t.hairline}
						strokeWidth={1}
					/>
					<GridColumns
						scale={xScale}
						height={innerHeight}
						numTicks={numXTicks}
						stroke={t.hairline}
						strokeWidth={1}
					/>
					{zeroLine && yDomain[0] < 0 && yDomain[1] > 0 && (
						<line
							x1={0}
							x2={innerWidth}
							y1={yScale(0)}
							y2={yScale(0)}
							stroke={t.axis}
							strokeWidth={1}
						/>
					)}
					{/* A domain that leaves outliers out (niceDomain's clipOutliers)
					    must not let their lines run over the axes. */}
					<g clipPath={`url(#${clipId})`}>
						{children({
							xScale: (v: number) => xScale(v) ?? 0,
							yScale: (v: number) => yScale(v) ?? 0,
							innerWidth,
							innerHeight,
						})}
					</g>
					<AxisBottom
						top={innerHeight}
						scale={xScale}
						numTicks={numXTicks}
						stroke={t.axis}
						tickStroke={t.axis}
						tickLabelProps={() => tickLabel}
						tickFormat={xFormat ? (v) => xFormat(Number(v)) : undefined}
						tickLength={TICK}
						label={xLabel}
						labelOffset={LABEL_GAP}
						labelProps={{ fill: t.inkMuted, fontSize: FONT }}
					/>
					<AxisLeft
						scale={yScale}
						numTicks={numYTicks}
						stroke={t.axis}
						tickStroke={t.axis}
						tickLabelProps={() => ({ ...tickLabel, textAnchor: "end", dx: -2 })}
						tickFormat={yFormat ? (v) => yFormat(Number(v)) : undefined}
						label={yLabel}
						labelProps={{ fill: t.inkMuted, fontSize: 10 }}
					/>
				</Group>
			</svg>
		</div>
	);
}
