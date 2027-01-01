import { type PointerEvent, useState } from "react";
import { nearestIndex } from "./format";
import { useChartTheme } from "./theme";

export type ReadoutRow = {
	label: string;
	color: string;
	dashed?: boolean;
	/** One value per point of `x`; null is a hole, read as a dash. */
	values: (number | null | undefined)[];
};

/** Box geometry, px. Text is IBM Plex Mono: 600/1000 em a glyph. */
const ADVANCE = 0.6;
const ROW = 16;
const PAD = 8;
const SWATCH = 18;
const GAP = 12;
const INSET = 4;

/**
 * A vertical bar that follows the pointer (or the finger) over a Cartesian
 * plot, from point to point, and the value of every series there in the top
 * corner away from it. Goes last in the plot, over the lines. It keeps the
 * pointer's state to itself, so that a move does not draw the lines again.
 */
export function CursorReadout({
	x,
	heading,
	rows,
	format,
	xScale,
	yScale,
	innerWidth,
	innerHeight,
}: {
	/** Ascending. */
	x: number[];
	/** What the box says of the point, its date for instance. */
	heading: (i: number) => string;
	rows: ReadoutRow[];
	format: (v: number) => string;
	xScale: (v: number) => number;
	yScale: (v: number) => number;
	innerWidth: number;
	innerHeight: number;
}) {
	const t = useChartTheme();
	const [at, setAt] = useState<number | null>(null);

	const pick = (e: PointerEvent<SVGRectElement>) => {
		if (!x.length) return;
		const box = e.currentTarget.getBoundingClientRect();
		const share = (e.clientX - box.left) / Math.max(box.width, 1);
		const [x0, x1] = [x[0]!, x[x.length - 1]!];
		setAt(nearestIndex(x, x0 + share * (x1 - x0)));
	};

	// The data can change under a still pointer.
	const i = at === null ? null : Math.min(at, x.length - 1);
	return (
		<>
			{i !== null && i >= 0 && (
				<g pointerEvents="none" data-testid="cursor-readout">
					<line
						x1={xScale(x[i]!)}
						x2={xScale(x[i]!)}
						y1={0}
						y2={innerHeight}
						stroke={t.inkMuted}
						strokeWidth={1}
					/>
					{rows.map((r) =>
						r.values[i] == null ? null : (
							<circle
								key={r.label}
								cx={xScale(x[i]!)}
								cy={yScale(r.values[i]!)}
								r={3}
								fill={r.color}
								stroke={t.surface}
							/>
						),
					)}
					<Box
						heading={heading(i)}
						rows={rows.map((r) => ({
							...r,
							text: r.values[i] == null ? "—" : format(r.values[i]!),
						}))}
						onRight={xScale(x[i]!) < innerWidth / 2}
						innerWidth={innerWidth}
					/>
				</g>
			)}
			<rect
				data-testid="cursor-area"
				width={innerWidth}
				height={innerHeight}
				fill="transparent"
				style={{ touchAction: "pan-y" }}
				onPointerDown={pick}
				onPointerMove={pick}
				onPointerLeave={() => setAt(null)}
			/>
		</>
	);
}

function Box({
	heading,
	rows,
	onRight,
	innerWidth,
}: {
	heading: string;
	rows: (ReadoutRow & { text: string })[];
	onRight: boolean;
	innerWidth: number;
}) {
	const t = useChartTheme();
	const glyphs = (texts: string[]) =>
		Math.max(0, ...texts.map((s) => s.length));
	const chars =
		glyphs(rows.map((r) => r.label)) + glyphs(rows.map((r) => r.text));
	const widthAt = (font: number) =>
		2 * PAD + SWATCH + GAP + chars * ADVANCE * font;
	// A phone's plot is narrow: the axes' size there, the site's 11 px elsewhere.
	const font = widthAt(11) <= innerWidth - 2 * INSET ? 11 : 10;
	const width = Math.ceil(widthAt(font));
	const left = onRight ? Math.max(0, innerWidth - width - INSET) : INSET;
	const baseline = (row: number) => PAD + row * ROW + 9;
	const text = { fontSize: font, fontFamily: "var(--font-mono)" };
	return (
		<g transform={`translate(${left},${INSET})`}>
			<rect
				width={width}
				height={2 * PAD + (rows.length + 1) * ROW - 4}
				rx={3}
				fill={t.surface}
				fillOpacity={0.92}
				stroke={t.hairline}
			/>
			<text x={PAD} y={baseline(0)} fill={t.inkMuted} {...text}>
				{heading}
			</text>
			{rows.map((r, k) => (
				<g key={r.label}>
					<line
						x1={PAD}
						x2={PAD + 12}
						y1={baseline(k + 1) - 3.5}
						y2={baseline(k + 1) - 3.5}
						stroke={r.color}
						strokeWidth={2}
						strokeDasharray={r.dashed ? "5 2" : undefined}
					/>
					<text
						x={PAD + SWATCH}
						y={baseline(k + 1)}
						fill={t.inkSecondary}
						{...text}
					>
						{r.label}
					</text>
					<text
						x={width - PAD}
						y={baseline(k + 1)}
						textAnchor="end"
						fill={t.ink}
						{...text}
					>
						{r.text}
					</text>
				</g>
			))}
		</g>
	);
}
