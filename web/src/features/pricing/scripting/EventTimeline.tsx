import { useChartTheme, useMeasure } from "@/shared/viz";

type Event = { date: string; t: number };

/**
 * The script's events on one time axis from the valuation date (the
 * direction A mockup's strip under the editor): every event a mark, the
 * last one (the payment) in the second series colour and named. A long schedule (a daily fixing) is drawn as
 * ticks. Labels stay 11 px on screen at any width.
 */
export function EventTimeline({ events }: { events: Event[] }) {
	const t = useChartTheme();
	const [box, { width }] = useMeasure<HTMLDivElement>();
	if (events.length === 0) return null;
	const font = width ? (11 * 800) / width : 11;
	const tmax = Math.max(...events.map((e) => e.t), 1e-9);
	const x = (v: number) => 20 + (v / tmax) * 760;
	const first = events[0]!;
	const last = events[events.length - 1]!;
	const dense = events.length > 40;
	const label = `Events: ${events.length}, from ${first.date} to ${last.date}`;
	return (
		<div ref={box}>
			<svg
				viewBox={`0 0 800 ${24 + 2.2 * font}`}
				className="block h-auto w-full"
				role="img"
				aria-label={label}
			>
				<line x1={20} y1={12} x2={780} y2={12} stroke={t.axis} />
				<circle cx={20} cy={12} r={3.5} fill={t.inkMuted} />
				{events.map((e) =>
					dense ? (
						<line
							key={e.date}
							x1={x(e.t)}
							x2={x(e.t)}
							y1={6}
							y2={18}
							stroke={t.series[0]}
						/>
					) : (
						<rect
							key={e.date}
							x={x(e.t) - 5}
							y={7}
							width={10}
							height={10}
							fill={e === last ? t.series[1] : t.series[0]}
							transform={`rotate(45 ${x(e.t)} 12)`}
						/>
					),
				)}
				<text
					x={20}
					y={24 + font}
					fill={t.inkMuted}
					fontFamily="IBM Plex Mono, monospace"
					fontSize={font}
				>
					valuation
				</text>
				<text
					x={780}
					y={24 + font}
					fill={t.inkSecondary}
					fontFamily="IBM Plex Mono, monospace"
					fontSize={font}
					textAnchor="end"
				>
					{last.date} · t = {last.t.toFixed(3)}
				</text>
			</svg>
		</div>
	);
}
