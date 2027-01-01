import { LinePath } from "@visx/shape";
import { Cartesian } from "../Cartesian";
import { ChartFrame } from "../ChartFrame";
import { useChartTheme } from "../theme";

export type ArrivalRate = {
	distance: number;
	measured: number | null;
	low: number | null;
	high: number | null;
	model: number | null;
};

const TICKS = [0.1, 1, 10, 100];
const rate = (v: number) =>
	v >= 1 ? `${+v.toPrecision(3)}` : v.toPrecision(2);

/**
 * How often an order reaches a given distance from the mid, on log-log axes:
 * the measures with their intervals, and the exponential law the quotes
 * assume. A measured rate of zero has no place on a log axis: it is in the
 * table. The law is cut where it leaves the range of the measures.
 */
export function ArrivalRateChart({
	rates,
	decay,
	title,
	subtitle,
	isLoading,
	error,
	onRetry,
}: {
	rates: ArrivalRate[];
	/** Of the law, per unit of distance. */
	decay: number | null;
	title: string;
	subtitle?: string;
	isLoading?: boolean;
	error?: unknown;
	onRetry?: () => void;
}) {
	const t = useChartTheme();
	const height = 260;
	const shown = rates.filter((r) => r.measured != null && r.measured > 0);
	const log = Math.log10;
	const lowest = Math.min(...shown.map((r) => r.measured!));
	const floor = Math.floor(log(lowest));
	const top = Math.ceil(
		log(Math.max(...shown.map((r) => Math.max(r.high ?? 0, r.measured!)))),
	);
	const first = shown.find((r) => r.model != null);
	const x0 = log(shown[0]?.distance ?? 0.1);
	const x1 = log(shown[shown.length - 1]?.distance ?? 100);
	const law =
		first && decay != null
			? Array.from({ length: 80 }, (_, i) => {
					const x = x0 + ((x1 - x0) * i) / 79;
					const away = 10 ** x - first.distance;
					return [x, log(first.model!) - decay * away * Math.LOG10E] as const;
				}).filter(([, y]) => y >= floor)
			: [];
	const cell = (v: number | null) => (v == null ? "—" : rate(v));

	return (
		<ChartFrame
			title={title}
			subtitle={subtitle}
			isLoading={isLoading}
			error={error}
			onRetry={onRetry}
			isEmpty={shown.length === 0}
			height={height}
			legend={[
				{ label: "Measured, 95 % interval", color: t.series[0]! },
				{ label: "Law the quotes assume", color: t.series[1]! },
			]}
			table={{
				columns: ["Distance, $", "Measured", "Low", "High", "Law"],
				rows: rates.map((r) => [
					r.distance,
					cell(r.measured),
					cell(r.low),
					cell(r.high),
					cell(r.model),
				]),
			}}
		>
			<Cartesian
				height={height}
				xDomain={[x0 - 0.1, x1 + 0.1]}
				yDomain={[floor, top]}
				xTickValues={TICKS.map(log).filter(
					(x) => x >= x0 - 0.1 && x <= x1 + 0.1,
				)}
				numYTicks={Math.max(1, top - floor)}
				xFormat={(v) => `$${+(10 ** v).toPrecision(2)}`}
				yFormat={(v) => (Number.isInteger(v) ? rate(10 ** v) : "")}
				xLabel="Distance from the mid"
				margin={{ top: 8, right: 20, bottom: 44, left: 48 }}
			>
				{({ xScale, yScale }) => (
					<>
						<LinePath
							data={law}
							x={(d) => xScale(d[0])}
							y={(d) => yScale(d[1])}
							stroke={t.series[1]}
							strokeWidth={1.75}
						/>
						{shown.map((r) => {
							const x = xScale(log(r.distance));
							const y = (v: number) => yScale(Math.max(log(v), floor));
							return (
								<g key={r.distance}>
									<title>
										{`$${r.distance}: ${cell(r.measured)} (${cell(r.low)} to ${cell(r.high)}), law ${cell(r.model)}`}
									</title>
									{r.high != null && r.low != null && (
										<line
											x1={x}
											x2={x}
											y1={y(r.high)}
											y2={y(r.low)}
											stroke={t.series[0]}
											strokeWidth={2}
											opacity={0.55}
										/>
									)}
									<circle
										cx={x}
										cy={y(r.measured!)}
										r={4.5}
										fill={t.series[0]}
										stroke={t.surface}
										strokeWidth={1.5}
									/>
								</g>
							);
						})}
					</>
				)}
			</Cartesian>
		</ChartFrame>
	);
}
