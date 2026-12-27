import { type ReactNode, useId } from "react";
import { AxisBottom, AxisLeft } from "@visx/axis";
import { GridColumns, GridRows } from "@visx/grid";
import { Group } from "@visx/group";
import { scaleLinear } from "@visx/scale";
import { tickStep } from "./format";
import { useChartTheme } from "./theme";
import { useMeasure } from "./useMeasure";

/** Axis geometry, px: tick length, the gap between the tick labels and
 * the x-axis title, the font size of both, and room for descenders. */
const TICK = 8;
const LABEL_GAP = 4;
const FONT = 10;
const DESCENT = 4;
/** The y-axis title, rotated: its ascenders reach left of the baseline
 * (Arial's ascent, 0.905 em, rounded up), and the gap from the tick labels
 * holds its descenders (0.212 em) plus the x title's 4 px. Tick labels are
 * IBM Plex Mono, 600/1000 em a glyph, ending Y_DX px left of the tick
 * (visx's Text applies its dx as its nested svg's x: measured in Chromium,
 * issue 720). */
const ASCENT = 10;
const Y_GAP = 6;
const Y_DX = 2;
const MONO_ADVANCE = 0.6 * FONT;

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
	xTickValues,
	numYTicks = 5,
	zeroLine = false,
	children,
}: {
	height?: number;
	margin?: { top: number; right: number; bottom: number; left: number };
	xDomain: [number, number];
	yDomain: [number, number];
	xFormat?: (v: number) => string;
	/** A y tick label; `step` is the step between ticks, for formatters
	 * that take their precision from it (`percentTick`). */
	yFormat?: (v: number, step: number) => string;
	xLabel?: string;
	yLabel?: string;
	numXTicks?: number;
	/** Where the x ticks go, instead of the linear scale's own (`dateTicks`). */
	xTickValues?: number[];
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
	const xMargin = xLabel
		? { ...marginIn, bottom: Math.max(marginIn.bottom, xTitleBottom) }
		: marginIn;
	// visx sets the y title's baseline 36 px left of the axis by default:
	// over tick labels wider than 26 px and past a 44 px left margin, which
	// clipped it (issue 717). The offset follows the widest tick label, and
	// the margin grows to hold the title's ascenders.
	const yTicks = scaleLinear({ domain: yDomain }).ticks(numYTicks);
	const yStep = tickStep(yDomain, numYTicks);
	const yTickFormat = yFormat
		? (v: number) => yFormat(v, yStep)
		: scaleLinear({ domain: yDomain }).tickFormat(numYTicks);
	const yTickWidth =
		Math.max(0, ...yTicks.map((v) => String(yTickFormat(v)).length)) *
		MONO_ADVANCE;
	const yLabelOffset = Y_DX + yTickWidth + Y_GAP;
	const yMargin = yLabel
		? {
				...xMargin,
				left: Math.max(xMargin.left, TICK + yLabelOffset + ASCENT),
			}
		: xMargin;
	// x tick labels are centred on their tick: the first and last can sit on
	// the plot's edges, so the side margins hold half of each (issue 720: the
	// last label, "10y", was cut).
	const xTicks =
		xTickValues ?? scaleLinear({ domain: xDomain }).ticks(numXTicks);
	const xTickFormat =
		xFormat ?? scaleLinear({ domain: xDomain }).tickFormat(numXTicks);
	const halfLabel = (v: number | undefined) =>
		v === undefined
			? 0
			: Math.ceil((String(xTickFormat(v)).length * MONO_ADVANCE) / 2);
	const margin = {
		...yMargin,
		left: Math.max(yMargin.left, halfLabel(xTicks[0])),
		right: Math.max(yMargin.right, halfLabel(xTicks[xTicks.length - 1])),
	};
	const clipId = `plot${useId().replace(/[^a-zA-Z0-9_-]/g, "")}`;
	const [ref, { width, measured }] = useMeasure<HTMLDivElement>();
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

	// Hidden (measured at zero width): keep the box measured, draw nothing.
	if (measured && width === 0) return <div ref={ref} className="w-full" />;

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
						tickValues={xTickValues}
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
						tickValues={xTickValues}
						stroke={t.axis}
						tickStroke={t.axis}
						// A function's props replace visx's defaults, its centring
						// among them (issue 720: labels began at their tick).
						tickLabelProps={() => ({
							...tickLabel,
							textAnchor: "middle",
						})}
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
						tickLabelProps={() => ({
							...tickLabel,
							textAnchor: "end",
							dx: -Y_DX,
						})}
						tickFormat={yFormat ? (v) => yFormat(Number(v), yStep) : undefined}
						tickLength={TICK}
						label={yLabel}
						labelOffset={yLabelOffset}
						labelProps={{ fill: t.inkMuted, fontSize: FONT }}
					/>
				</Group>
			</svg>
		</div>
	);
}
