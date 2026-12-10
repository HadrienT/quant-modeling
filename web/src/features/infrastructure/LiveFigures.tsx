import { SectionLabel } from "@/shared/ui";
import type { InfrastructureResponse } from "@/shared/api";

const COMPACT = new Intl.NumberFormat("en", {
	notation: "compact",
	maximumFractionDigits: 1,
});
const INT = new Intl.NumberFormat("en");

function Tile({
	label,
	value,
	hint,
}: {
	label: string;
	value: string;
	hint: string;
}) {
	return (
		<div className="flex flex-col gap-1 rounded-lg border border-hairline bg-surface p-4">
			<SectionLabel>{label}</SectionLabel>
			<span className="font-mono text-2xl font-semibold text-ink tabular-nums">
				{value}
			</span>
			<span className="text-2xs text-ink-secondary">{hint}</span>
		</div>
	);
}

/**
 * The live figures (issue 404): aggregates only, each from a query the API
 * ran in the last five minutes; one no query backs shows "—".
 */
export function LiveFigures({
	data,
}: {
	data: InfrastructureResponse | undefined;
}) {
	const ds = data?.datasets ?? [];
	const rows = ds.every((d) => d.rows_estimate == null)
		? null
		: ds.reduce((s, d) => s + (d.rows_estimate ?? 0), 0);
	const dates = ds
		.map((d) => d.last_date)
		.filter((d): d is string => !!d)
		.sort();
	const chains = ds.find((d) => d.source === "options-chain-iv")?.tickers;
	return (
		<div className="grid grid-cols-2 gap-3 md:grid-cols-3 xl:grid-cols-6">
			<Tile
				label="Datasets"
				value={data ? String(ds.length) : "—"}
				hint="one Airflow DAG each"
			/>
			<Tile
				label="Market data"
				value={rows == null ? "—" : `≈ ${COMPACT.format(rows)}`}
				hint="rows, Postgres's statistics estimate"
			/>
			<Tile
				label="Latest data"
				value={dates.at(-1) ?? "—"}
				hint="the freshest table's last date"
			/>
			<Tile
				label="Option chains"
				value={chains == null ? "—" : String(chains)}
				hint="underlyings priced on today's surface"
			/>
			<Tile
				label="Audited valuations"
				value={
					data?.audited_valuations == null
						? "—"
						: INT.format(data.audited_valuations)
				}
				hint="pricing.valuation events, append-only"
			/>
			<Tile
				label="Build"
				value={data?.commit ?? "—"}
				hint={
					data
						? `figures of ${data.as_of.slice(11, 16)} UTC`
						: "API unreachable"
				}
			/>
		</div>
	);
}
