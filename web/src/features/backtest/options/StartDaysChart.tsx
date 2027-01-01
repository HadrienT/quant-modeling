import type { BacktestOptionStarts } from "@/shared/api";
import { formatDate, ratePct } from "@/shared/format";
import { Cartesian, ChartFrame, niceDomain, useChartTheme } from "@/shared/viz";

const DAY_MS = 86_400_000;

/** The growth of each run against its first day: one dot a run, the run shown
 * on the page apart from the others. */
export function StartDaysChart({ data }: { data: BacktestOptionStarts }) {
	const t = useChartTheme();
	const first = Date.parse(data.starts[0]!);
	const days = data.starts.map((d) => (Date.parse(d) - first) / DAY_MS);
	const percents = data.growth.map((g) => g * 100);
	const [own, others] = [t.series[1]!, t.series[0]!];
	return (
		<ChartFrame
			title="Growth by first day"
			subtitle={`Each run from ${formatDate(data.measured_from)} to ${formatDate(data.measured_to)}.`}
			height={220}
			legend={[
				{ label: "This run", color: own },
				{ label: "Started later", color: others },
			]}
			table={{
				columns: ["First day", "Growth"],
				rows: data.starts.map((d, i) => [d, ratePct(data.growth[i], 2)]),
			}}
		>
			<Cartesian
				height={220}
				xDomain={[-0.5, days[days.length - 1]! + 0.5]}
				yDomain={niceDomain(percents)}
				xLabel="First day, calendar days after this run's"
				yLabel="Growth, %"
			>
				{({ xScale, yScale }) =>
					// The run of the page last, over the others.
					percents
						.map((p, i) => (
							<circle
								key={data.starts[i]}
								cx={xScale(days[i]!)}
								cy={yScale(p)}
								r={i === 0 ? 5 : 3.5}
								fill={i === 0 ? own : others}
							/>
						))
						.reverse()
				}
			</Cartesian>
		</ChartFrame>
	);
}
