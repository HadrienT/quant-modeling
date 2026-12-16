import { useState } from "react";
import type { DistributionResponse } from "@/shared/api/types";
import { formatNumber, formatSigned, ratePct } from "@/shared/format";
import { SmileFitChart } from "@/shared/viz";
import { haganGap, sabrReferenceSeries, smileSeries } from "./distribution";

/** One tab per vanilla smile, then the forward smile. */
function tabs(data: DistributionResponse) {
	const spot = data.smiles.map((s) => ({
		key: `spot-${s.time}`,
		label: `${s.time.toFixed(2)}y`,
		smile: s,
		forward: false,
	}));
	const fs = data.forward_smile;
	return fs
		? [
				...spot,
				{
					key: "forward",
					label: `Forward ${fs.start.toFixed(2)}y → ${(fs.start + fs.time).toFixed(2)}y`,
					smile: fs,
					forward: true,
				},
			]
		: spot;
}

/**
 * Does the model reprice the market? (WP 29) Out-of-the-money options priced
 * on the paths, inverted with Black-76, with a 95% band from their standard
 * errors, against the stored SVI surface at the same moneyness. The forward
 * smile -- options on S_T / S_t1 -- is what the model says about tomorrow's
 * smile; today's market cannot quote it.
 */
/** SABR with beta < 1 absorbs paths at 0: the ratio is undefined there, so
 * the forward smile is the one of the paths alive at the start date. */
function absorbedNote(absorbed: number | undefined): string {
	return absorbed
		? `; ${ratePct(absorbed, 1)} of the paths absorbed at 0 by the start date, the smile is that of the others`
		: "";
}

export function SmilePanel({ data }: { data: DistributionResponse }) {
	const all = tabs(data);
	const [key, setKey] = useState(all[all.length > 1 ? all.length - 2 : 0]?.key);
	const cur = all.find((x) => x.key === key) ?? all[0];
	if (!cur) return null;
	const noMarket =
		!cur.forward && !cur.smile.market_iv && data.market
			? data.model === "sabr"
				? "SABR simulates the forward to the last date: only that date is the market's."
				: "Outside the stored surface's quoted maturities."
			: null;
	return (
		<section className="flex flex-col gap-2">
			<div className="flex flex-wrap gap-1" role="tablist">
				{all.map((x) => (
					<button
						key={x.key}
						type="button"
						role="tab"
						aria-selected={x.key === cur.key}
						className={`rounded px-2.5 py-1 font-mono text-xs ${
							x.key === cur.key
								? "bg-accent text-accent-ink"
								: "border border-hairline text-ink-secondary"
						}`}
						onClick={() => setKey(x.key)}
					>
						{x.label}
					</button>
				))}
			</div>
			<SmileFitChart
				title={cur.forward ? "Forward smile" : "Implied volatility smile"}
				subtitle={
					cur.forward
						? `Options on S(${(cur.smile.start + cur.smile.time).toFixed(2)}) / S(${cur.smile.start.toFixed(2)}), strikes as a multiple of the forward ratio${absorbedNote(cur.smile.absorbed)}`
						: (noMarket ??
							`Maturity ${cur.smile.time.toFixed(2)}y, strikes as K / F(0, t); bands are 95% Monte Carlo intervals`)
				}
				series={[
					...smileSeries(cur.smile),
					...(cur.forward ? [] : sabrReferenceSeries(cur.smile)),
				]}
			/>
			{!cur.forward && <SabrReference data={data} smile={cur.smile} />}
		</section>
	);
}

/** What the SABR reference lines are, with their accuracy and sources
 * (issue 632): the PDE's measured error (issue 500) and the expansion's
 * worst gap to it at this maturity. */
function SabrReference({
	data,
	smile,
}: {
	data: DistributionResponse;
	smile: DistributionResponse["smiles"][number];
}) {
	const grid = data.sabr_pde_grid;
	if (!grid || !smile.pde_iv) return null;
	const gap = haganGap(smile);
	return (
		<p className="text-2xs text-ink-muted">
			SABR 2D PDE: finite differences in (F, ln α), grid{" "}
			<span className="font-mono">{grid.join(" × ")}</span>, no expansion,
			within <span className="font-mono">0.8 bp</span> of vol on its benchmarks
			(exact ρ = 0 price, BENCHOP-SLV; issue 500); a doubled grid moves the vols
			shown by <span className="font-mono">2.9 bp</span> at most in our checks
			to 20 years, and strikes priced below 10⁻⁶ of the forward are left out
			(issue 632). Hagan 2002 is an expansion in ν²T
			{gap && (
				<>
					: here{" "}
					<span className="font-mono">
						{formatSigned(gap.gap * 1e4, "plain")} bp
					</span>{" "}
					off the PDE at K / F{" "}
					<span className="font-mono">
						{formatNumber(gap.moneyness, "plain")}
					</span>
				</>
			)}
			. Sources: Hagan et al. 2002, Managing smile risk; Antonov &amp; Spector
			2012, Advanced analytics for the SABR model.
		</p>
	);
}
