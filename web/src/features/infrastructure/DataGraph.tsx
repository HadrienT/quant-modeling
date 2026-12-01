import { useMemo, useState } from "react";
import type { InfrastructureDataset } from "@/shared/api";
import { REPOS } from "./topology";

const ROW = 44;
const TOP = 30;
const COMPACT = new Intl.NumberFormat("en", {
	notation: "compact",
	maximumFractionDigits: 1,
});

/** The page a consumer belongs to: "Pricing: the spot" -> "Pricing". */
const page = (consumer: string) => consumer.split(":")[0]!.trim();

const rowsLabel = (d: InfrastructureDataset) =>
	d.rows_estimate == null ? "—" : `≈ ${COMPACT.format(d.rows_estimate)} rows`;

function layout(datasets: InfrastructureDataset[]) {
	const providers = [...new Set(datasets.map((d) => d.provider))];
	const pages = [...new Set(datasets.flatMap((d) => d.consumers.map(page)))];
	const height = TOP + datasets.length * ROW;
	const spread = (n: number, i: number) =>
		TOP + ((i + 0.5) * (height - TOP)) / n;
	return {
		height: height + 10,
		providerY: new Map(
			providers.map((p, i) => [p, spread(providers.length, i)]),
		),
		pageY: new Map(pages.map((p, i) => [p, spread(pages.length, i)])),
		rowY: (i: number) => TOP + i * ROW + ROW / 2,
	};
}

const link = (x1: number, y1: number, x2: number, y2: number) =>
	`M${x1},${y1} C${(x1 + x2) / 2},${y1} ${(x1 + x2) / 2},${y2} ${x2},${y2}`;

/**
 * Every dataset (issue 404): its public source, its Airflow DAG and table,
 * and the pages and models that read it, with its live last date and size.
 * Hover a dataset to follow it. Below md, a list.
 */
export function DataGraph({ datasets }: { datasets: InfrastructureDataset[] }) {
	const [hover, setHover] = useState<string | null>(null);
	const L = useMemo(() => layout(datasets), [datasets]);
	const ingest = REPOS.ingest.color;
	const on = (d: InfrastructureDataset) => hover === null || hover === d.source;

	return (
		<>
			<div className="hidden overflow-hidden rounded-lg border border-hairline bg-surface md:block">
				<svg
					viewBox={`0 0 1000 ${L.height}`}
					className="h-auto w-full"
					role="img"
					aria-label="Data sources, their DAGs and tables, and what reads them"
				>
					{["Public source", "Airflow DAG → table", "Read by"].map((t, i) => (
						<text
							key={t}
							x={[210, 490, 790][i]}
							y={16}
							textAnchor={["end", "middle", "start"][i] as "end"}
							fontSize={11}
							fill="var(--color-ink-muted)"
						>
							{t.toUpperCase()}
						</text>
					))}
					{datasets.map((d, i) => {
						const y = L.rowY(i);
						const alpha = on(d) ? 0.55 : 0.08;
						return (
							<g
								key={`l-${d.source}`}
								opacity={alpha}
								style={{ transition: "opacity 200ms" }}
							>
								<path
									d={link(215, L.providerY.get(d.provider)!, 300, y)}
									fill="none"
									stroke={ingest}
									strokeWidth={1.4}
								/>
								{d.consumers.map((c) => (
									<path
										key={c}
										d={link(680, y, 780, L.pageY.get(page(c))!)}
										fill="none"
										stroke="var(--color-accent)"
										strokeWidth={1.2}
									/>
								))}
							</g>
						);
					})}
					{[...L.providerY].map(([p, y]) => (
						<text
							key={p}
							x={210}
							y={y + 4}
							textAnchor="end"
							fontSize={11}
							fill="var(--color-ink-secondary)"
						>
							{p.length > 34 ? `${p.slice(0, 33)}…` : p}
						</text>
					))}
					{datasets.map((d, i) => {
						const y = L.rowY(i);
						return (
							<g
								key={d.source}
								onMouseEnter={() => setHover(d.source)}
								onMouseLeave={() => setHover(null)}
								opacity={on(d) ? 1 : 0.35}
								className="cursor-default"
							>
								<title>{`${d.label}\n${d.table} · DAG ${d.dag}\n${d.cadence}\n${d.consumers.join("\n")}`}</title>
								<rect
									x={300}
									y={y - ROW / 2 + 4}
									width={380}
									height={ROW - 8}
									rx={7}
									fill="var(--color-surface-raised)"
									stroke={ingest}
									strokeWidth={hover === d.source ? 2 : 0.8}
								/>
								<text
									x={312}
									y={y - 3}
									fontSize={12}
									fontWeight={600}
									fill="var(--color-ink)"
								>
									{d.label.length > 40 ? `${d.label.slice(0, 39)}…` : d.label}
								</text>
								<text
									x={312}
									y={y + 12}
									fontSize={10}
									fill="var(--color-ink-muted)"
									fontFamily="var(--font-mono, monospace)"
								>
									{d.table}
								</text>
								<text
									x={670}
									y={y - 3}
									textAnchor="end"
									fontSize={10}
									fill="var(--color-ink-secondary)"
								>
									{d.last_date ?? "—"}
								</text>
								<text
									x={670}
									y={y + 12}
									textAnchor="end"
									fontSize={10}
									fill="var(--color-ink-muted)"
								>
									{d.tickers != null ? `${d.tickers} tickers · ` : ""}
									{rowsLabel(d)}
								</text>
							</g>
						);
					})}
					{[...L.pageY].map(([p, y]) => (
						<text
							key={p}
							x={790}
							y={y + 4}
							fontSize={11}
							fill="var(--color-ink-secondary)"
						>
							{p}
						</text>
					))}
				</svg>
			</div>
			<ul className="flex flex-col gap-2 md:hidden">
				{datasets.map((d) => (
					<li
						key={d.source}
						className="rounded-md border border-hairline p-3 text-sm"
						style={{ borderLeft: `3px solid ${ingest}` }}
					>
						<div className="font-semibold text-ink">{d.label}</div>
						<div className="font-mono text-2xs text-ink-muted">
							{d.provider} → {d.dag} → {d.table}
						</div>
						<div className="text-2xs text-ink-secondary">
							{d.cadence} · last {d.last_date ?? "—"} · {rowsLabel(d)}
						</div>
						<div className="text-2xs text-ink-muted">
							Read by: {d.consumers.join(", ")}
						</div>
					</li>
				))}
			</ul>
		</>
	);
}
