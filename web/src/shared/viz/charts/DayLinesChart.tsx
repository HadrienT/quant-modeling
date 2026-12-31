import { type PointerEvent, useState } from "react";
import { curveStepAfter } from "@visx/curve";
import { LinePath } from "@visx/shape";
import { Cartesian } from "../Cartesian";
import { ChartFrame } from "../ChartFrame";
import { niceDomain } from "../format";
import { useChartTheme } from "../theme";

export type DayLine = {
	label: string;
	/** One value per time; null is a hole. */
	y: (number | null)[];
	/** Which colour of the series palette, kept when a line comes or goes. */
	color: number;
};

const HOUR = 3_600_000;
/** Times further apart than this are not joined: nothing was recorded there. */
const HOLE = 2.5 * 60_000;

const hhmm = (ms: number) => new Date(ms).toISOString().slice(11, 16);

/** The runs of consecutive known points of a line. */
function segments(time: number[], y: (number | null)[]): [number, number][][] {
	const out: [number, number][][] = [];
	let last = -Infinity;
	time.forEach((t, i) => {
		const v = y[i];
		if (v == null) {
			last = -Infinity;
			return;
		}
		if (t - last > HOLE) out.push([]);
		out[out.length - 1]!.push([t, v]);
		last = t;
	});
	return out;
}

/**
 * Lines over one UTC day, minute by minute, on the whole day's axis so that a
 * day in progress shows how far it has gone. A hole is a gap. The values under
 * the pointer (or the finger), the last ones otherwise, are read above the plot.
 */
export function DayLinesChart({
	start,
	time,
	lines,
	format,
	axisFormat = format,
	step = false,
	height = 220,
	title,
	subtitle,
	isLoading,
	error,
	onRetry,
}: {
	/** Midnight UTC, ms. */
	start: number;
	/** ms, ascending. */
	time: number[];
	lines: DayLine[];
	format: (v: number) => string;
	/** The ticks of the y axis, when they need less precision. */
	axisFormat?: (v: number) => string;
	/** A quantity that changes by jumps (a position). */
	step?: boolean;
	height?: number;
	title: string;
	subtitle?: string;
	isLoading?: boolean;
	error?: unknown;
	onRetry?: () => void;
}) {
	const t = useChartTheme();
	const [hover, setHover] = useState<number | null>(null);
	const at =
		hover === null ? time.length - 1 : Math.min(hover, time.length - 1);
	const values = lines
		.flatMap((l) => l.y)
		.filter((v): v is number => v != null);
	const color = (l: DayLine) => t.series[l.color]!;
	const text = (v: number | null | undefined) => (v == null ? "—" : format(v));

	const pick = (e: PointerEvent<SVGRectElement>) => {
		const box = e.currentTarget.getBoundingClientRect();
		const ms =
			start + ((e.clientX - box.left) / Math.max(box.width, 1)) * 24 * HOUR;
		let best = 0;
		time.forEach((x, i) => {
			if (Math.abs(x - ms) < Math.abs(time[best]! - ms)) best = i;
		});
		setHover(best);
	};

	return (
		<ChartFrame
			title={title}
			subtitle={subtitle}
			isLoading={isLoading}
			error={error}
			onRetry={onRetry}
			isEmpty={values.length === 0}
			emptyLabel="Nothing was recorded on this day."
			height={height}
			table={{
				columns: ["UTC", ...lines.map((l) => l.label)],
				rows: time.map((x, i) => [hhmm(x), ...lines.map((l) => text(l.y[i]))]),
			}}
		>
			<ul className="flex flex-wrap gap-x-4 gap-y-1 pb-2 font-mono text-2xs text-ink-secondary">
				<li className="text-ink-muted">
					{time.length > 0 && `${hhmm(time[at]!)} UTC`}
				</li>
				{lines.map((l) => (
					<li key={l.label} className="flex items-center gap-1.5">
						<span
							className="h-0.5 w-3"
							style={{ background: color(l) }}
							aria-hidden="true"
						/>
						{l.label} <span className="text-ink">{text(l.y[at])}</span>
					</li>
				))}
			</ul>
			<Cartesian
				height={height}
				xDomain={[start, start + 24 * HOUR]}
				yDomain={niceDomain(values, { includeZero: true })}
				xTickValues={[0, 6, 12, 18, 24].map((h) => start + h * HOUR)}
				xFormat={(v) => (v === start + 24 * HOUR ? "24:00" : hhmm(v))}
				yFormat={axisFormat}
				zeroLine
				margin={{ top: 8, right: 16, bottom: 24, left: 56 }}
			>
				{({ xScale, yScale, innerWidth, innerHeight }) => (
					<>
						{lines.map((l) =>
							segments(time, l.y).map((s) => (
								<LinePath
									key={`${l.label}${s[0]![0]}`}
									data={s}
									x={(d) => xScale(d[0])}
									y={(d) => yScale(d[1])}
									stroke={color(l)}
									strokeWidth={1.75}
									curve={step ? curveStepAfter : undefined}
								/>
							)),
						)}
						{hover !== null && time.length > 0 && (
							<line
								x1={xScale(time[at]!)}
								x2={xScale(time[at]!)}
								y1={0}
								y2={innerHeight}
								stroke={t.inkMuted}
								strokeWidth={1}
							/>
						)}
						<rect
							width={innerWidth}
							height={innerHeight}
							fill="transparent"
							style={{ touchAction: "pan-y" }}
							onPointerDown={pick}
							onPointerMove={pick}
							onPointerLeave={() => setHover(null)}
						/>
					</>
				)}
			</Cartesian>
		</ChartFrame>
	);
}
