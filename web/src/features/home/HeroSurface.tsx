import { useMemo, useState } from "react";
import { Link } from "@tanstack/react-router";
import { sequentialColor } from "@/shared/styles/tokens";
import { useNavPages } from "@/shared/session";
import { cn } from "@/shared/ui";
import { useChartTheme, useMeasure } from "@/shared/viz";
import { SSVI } from "./ssvi";
import { type View, surfaceLines } from "./surfaceLines";

const VIEWS: { key: View; label: string }[] = [
	{ key: "3d", label: "3D" },
	{ key: "smile", label: "Smile" },
	{ key: "term", label: "Term" },
];

const PCT = new Intl.NumberFormat("en", {
	style: "percent",
	maximumFractionDigits: 0,
});

/**
 * The home page's model surface as the direction A mockup draws it (WP 35
 * lot 7): a wireframe in SVG, coloured by implied vol on the sequential ramp,
 * with a smile and a term-structure view. Computed in the browser, no API
 * call and no three.js; labelled for what it is, a model and not market data.
 */
export default function HeroSurface() {
	const [view, setView] = useState<View>("3d");
	const t = useChartTheme();
	const { isShown } = useNavPages();
	const plot = useMemo(() => surfaceLines(view), [view]);
	// Labels stay 11 px on screen whatever the figure's width: the viewBox
	// scales the drawing, the font size undoes it.
	const [box, { width }] = useMeasure<HTMLDivElement>();
	const font = 11 * (width ? Math.max(1, 640 / width) : 1);
	return (
		<figure className="m-0 flex flex-col rounded-md border border-hairline bg-surface">
			<div className="flex min-w-0 flex-wrap items-center gap-x-3 gap-y-1 border-b border-hairline px-4 py-2.5 text-xs">
				<span className="font-semibold text-ink">SSVI implied volatility</span>
				<span className="hidden font-mono text-ink-muted sm:inline">
					ρ {SSVI.rho} · η {SSVI.eta} · γ {SSVI.gamma} · ATM{" "}
					{PCT.format(SSVI.atmVol)}
				</span>
				<div role="tablist" aria-label="View" className="ml-auto flex gap-3">
					{VIEWS.map((v) => (
						<button
							key={v.key}
							type="button"
							role="tab"
							aria-selected={view === v.key}
							onClick={() => setView(v.key)}
							className={cn(
								"border-b py-0.5 transition-colors",
								view === v.key
									? "border-accent text-accent"
									: "border-transparent text-ink-muted hover:text-ink",
							)}
						>
							{v.label}
						</button>
					))}
				</div>
			</div>
			<div ref={box}>
				<svg
					viewBox="0 0 640 420"
					className="block h-auto w-full"
					role="img"
					aria-label={plot.label}
				>
					{plot.grid.map((d, i) => (
						<path key={i} d={d} fill="none" stroke={t.axis} strokeWidth={1} />
					))}
					{plot.segments.map((s, i) => (
						<path
							key={i}
							d={s.d}
							fill="none"
							stroke={sequentialColor(0.15 + 0.85 * s.level, t)}
							strokeWidth={1.5}
						/>
					))}
					{plot.text.map((l) => (
						<text
							key={l.s}
							x={l.x}
							y={l.y}
							textAnchor={l.anchor}
							fill={t.inkMuted}
							fontFamily="IBM Plex Mono, monospace"
							fontSize={font}
						>
							{l.s}
						</text>
					))}
				</svg>
			</div>
			<figcaption className="flex flex-wrap items-center gap-x-4 gap-y-1 border-t border-hairline px-4 py-2.5 text-2xs text-ink-muted">
				<span className="flex items-center gap-1.5 font-mono">
					{plot.scale[0]}
					<span className="flex h-1.5 w-20" aria-hidden="true">
						{Array.from({ length: 10 }, (_, i) => (
							<span
								key={i}
								className="flex-1"
								style={{
									background: sequentialColor(0.15 + 0.85 * (i / 9), t),
								}}
							/>
						))}
					</span>
					{plot.scale[1]}
				</span>
				<span>
					A model surface, not market data: SSVI (Gatheral &amp; Jacquier,
					2014), inside the paper&apos;s no-arbitrage bound.
					{isShown("/market") && (
						<>
							{" "}
							Real chains are on{" "}
							<Link
								to="/market"
								search={{ tab: "vol" }}
								className="text-ink-secondary underline-offset-2 hover:underline"
							>
								Market
							</Link>
							.
						</>
					)}
				</span>
			</figcaption>
		</figure>
	);
}
