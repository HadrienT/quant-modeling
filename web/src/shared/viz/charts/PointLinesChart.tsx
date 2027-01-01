import { Circle, Line, LinePath } from "@visx/shape";
import { Cartesian } from "../Cartesian";
import { ChartFrame } from "../ChartFrame";
import { niceDomain } from "../format";
import { useChartTheme } from "../theme";

export type PointValue = {
	value: number | null | undefined;
	lower?: number | null;
	upper?: number | null;
};
export type PointLine = { label: string; points: PointValue[] };

/**
 * A few figures measured at the same settings (a risk, a cost and their total
 * by number of rebalancings): one dot per setting with its interval, joined by
 * straight segments. The settings are evenly spaced whatever their values, so
 * that each one is readable; the axis names them.
 */
export function PointLinesChart({
	settings,
	settingLabel,
	lines,
	mark,
	title,
	subtitle,
	xLabel,
	yLabel,
	height = 280,
}: {
	settings: string[];
	/** The settings' column in the table view. */
	settingLabel: string;
	lines: PointLine[];
	/** A setting singled out by a vertical line, with what it is. */
	mark?: { index: number; label: string };
	title?: string;
	subtitle?: string;
	xLabel?: string;
	yLabel?: string;
	height?: number;
}) {
	const t = useChartTheme();
	const color = (i: number) => t.series[i % t.series.length]!;
	const values = lines.flatMap((l) =>
		l.points
			.flatMap((p) => [p.value, p.lower, p.upper])
			.filter((v): v is number => v != null),
	);
	const last = settings.length - 1;
	const markEnd = mark != null && mark.index > last / 2;
	return (
		<ChartFrame
			title={title}
			subtitle={subtitle}
			isEmpty={values.length === 0}
			height={height}
			legend={lines.map((l, i) => ({ label: l.label, color: color(i) }))}
			table={{
				columns: [settingLabel, ...lines.map((l) => l.label)],
				rows: settings.map((s, i) => [
					s,
					...lines.map((l) => l.points[i]?.value?.toFixed(3) ?? "n/a"),
				]),
			}}
		>
			<Cartesian
				height={height}
				margin={{ top: 20, right: 20, bottom: 34, left: 48 }}
				xDomain={[-0.2, last + 0.2]}
				yDomain={niceDomain([0, ...values])}
				xTickValues={settings.map((_, i) => i)}
				xFormat={(i) => settings[i] ?? ""}
				xLabel={xLabel}
				yLabel={yLabel}
			>
				{({ xScale, yScale, innerHeight }) => (
					<>
						{mark && (
							<g>
								<Line
									from={{ x: xScale(mark.index), y: 0 }}
									to={{ x: xScale(mark.index), y: innerHeight }}
									stroke={t.inkMuted}
									strokeDasharray="2 3"
								/>
								<text
									x={xScale(mark.index) + (markEnd ? -6 : 6)}
									y={4}
									textAnchor={markEnd ? "end" : "start"}
									fill={t.inkSecondary}
									fontSize={11}
								>
									{mark.label}
								</text>
							</g>
						)}
						{lines.map((l, k) => {
							const points = l.points
								.map((p, i) => ({ ...p, i }))
								.filter((p) => p.value != null);
							return (
								<g key={l.label}>
									<LinePath
										data={points}
										x={(p) => xScale(p.i)}
										y={(p) => yScale(p.value!)}
										stroke={color(k)}
										strokeWidth={1.75}
									/>
									{points.map((p) => (
										<g key={p.i}>
											{p.lower != null && p.upper != null && (
												<Line
													from={{ x: xScale(p.i), y: yScale(p.lower) }}
													to={{ x: xScale(p.i), y: yScale(p.upper) }}
													stroke={color(k)}
													strokeWidth={1.25}
												/>
											)}
											<Circle
												cx={xScale(p.i)}
												cy={yScale(p.value!)}
												r={3.5}
												fill={color(k)}
											/>
										</g>
									))}
								</g>
							);
						})}
					</>
				)}
			</Cartesian>
		</ChartFrame>
	);
}
