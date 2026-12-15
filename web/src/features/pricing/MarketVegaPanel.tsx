import { useMemo } from "react";
import { formatNumber } from "@/shared/format";
import { Button, Methodology, SectionLabel } from "@/shared/ui";
import { SurfaceView } from "@/shared/viz";
import { type MarketVega, useMarketVega, vegaSurface } from "./marketVega";
import {
	HESTON_READING,
	LOCAL_VOL_READING,
	MARKET_VEGA_DOC,
	MARKET_VEGA_LEAD,
} from "./marketVegaDoc";

const pm = (v: number, se: number) =>
	`${formatNumber(v, "greek")} ± ${formatNumber(se, "greek")}`;

/**
 * Vega by quoted option: the product's sensitivity to each quoted implied
 * vol, under local vol through the AAD, the Dupire formula and each smile's
 * fit (lot 17h), under Heston through its parameter risks and its
 * calibration (issue 653). On request: a few seconds of computation on
 * the CPU, a fraction of a second on the GPU (the per-path adjoint of
 * blueprint WP 19 §6), which the Compute picker chooses.
 */
export function MarketVegaPanel({ body }: { body: unknown }) {
	const q = useMarketVega();
	return (
		<div className="flex flex-col gap-3">
			<Button
				size="sm"
				variant="secondary"
				className="w-fit"
				disabled={q.isPending}
				onClick={() => q.mutate(body)}
			>
				{q.isPending
					? "Differentiating through the calibration…"
					: "Vega by quoted option"}
			</Button>
			<p className="max-w-prose text-2xs text-ink-muted">{MARKET_VEGA_LEAD}</p>
			<Methodology
				id="market-vega-doc"
				title="What is the vega by quoted option?"
				sections={MARKET_VEGA_DOC}
			/>
			{q.error && <p className="text-sm text-critical">{q.error.message}</p>}
			{q.data && <Result v={q.data} />}
		</div>
	);
}

function Result({ v }: { v: MarketVega }) {
	const grid = useMemo(() => vegaSurface(v), [v]);
	const top = [...v.quotes]
		.sort((a, b) => Math.abs(b.vega) - Math.abs(a.vega))
		.slice(0, 12);
	return (
		<div className="flex flex-col gap-3 rounded-md border border-hairline bg-surface p-4">
			<div className="flex flex-wrap items-baseline gap-x-6 gap-y-1">
				<SectionLabel>
					{v.ticker} {v.model === "heston" ? "Heston fit" : "chain"} of{" "}
					{v.snapshot} · on {v.device === "gpu" ? "GPU" : "CPU"}
				</SectionLabel>
				<span className="text-sm text-ink">
					Parallel vega{" "}
					<span className="font-mono">
						{pm(v.total_vega, v.total_std_error)}
					</span>{" "}
					per vol point, over {v.quotes.length} quotes
				</span>
			</div>
			<SurfaceView
				grid={grid}
				mode="divergent"
				title="Vega by maturity and moneyness"
				height={360}
			/>
			<div className="grid grid-cols-1 gap-4 lg:grid-cols-2">
				<table className="text-2xs">
					<thead className="text-ink-muted uppercase">
						<tr>
							<th className="text-left">Maturity</th>
							<th className="text-right">Vega / vol pt</th>
							<th className="text-right">Quotes</th>
						</tr>
					</thead>
					<tbody className="font-mono tabular-nums">
						{v.maturities.map((m) => (
							<tr key={m.ttm}>
								<td>{m.ttm.toFixed(3)}y</td>
								<td className="text-right">{pm(m.vega, m.std_error)}</td>
								<td className="text-right">{m.n_quotes}</td>
							</tr>
						))}
					</tbody>
				</table>
				<table className="text-2xs">
					<thead className="text-ink-muted uppercase">
						<tr>
							<th className="text-left">Largest quotes</th>
							<th className="text-right">Implied vol</th>
							<th className="text-right">Vega / vol pt</th>
						</tr>
					</thead>
					<tbody className="font-mono tabular-nums">
						{top.map((r, i) => (
							<tr key={i}>
								<td>
									{r.ttm.toFixed(2)}y · K {formatNumber(r.strike, "plain")}
								</td>
								<td className="text-right">
									{formatNumber(r.implied_vol, "vol")}
								</td>
								<td className="text-right">{pm(r.vega, r.std_error)}</td>
							</tr>
						))}
					</tbody>
				</table>
			</div>
			<p className="text-2xs text-ink-muted">
				{v.method} {v.model === "heston" ? HESTON_READING : LOCAL_VOL_READING}
			</p>
			{(v.notes ?? []).map((n) => (
				<p key={n} className="text-2xs text-ink-muted">
					{n}
				</p>
			))}
		</div>
	);
}
