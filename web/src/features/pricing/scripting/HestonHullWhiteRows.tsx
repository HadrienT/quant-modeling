import type { ReactNode } from "react";
import type { Schemas } from "@/shared/api";
import { formatNumber, rateBp } from "@/shared/format";
import { RhoSpotRateRisk } from "./RhoSpotRateRisk";

type Fit = Schemas["HestonHullWhiteFit"];

/** Each parameter's symbol and how its value reads. */
const PARAMETERS: Record<
	string,
	{ label: string; show: (v: number) => string }
> = {
	v0: { label: "v₀ initial variance", show: (v) => variance(v) },
	kappa: { label: "κ mean reversion", show: (v) => formatNumber(v, "greek") },
	theta: { label: "θ long-run variance", show: (v) => variance(v) },
	xi: { label: "ξ vol of vol", show: (v) => formatNumber(v, "greek") },
	rho: { label: "ρ spot / vol", show: (v) => formatNumber(v, "plain") },
	mean_reversion: {
		label: "a rate mean reversion",
		show: (v) => formatNumber(v, "greek"),
	},
	sigma_r: { label: "σ rate vol", show: (v) => rateBp(v) },
	rho_spot_rate: {
		label: "ρ spot / rate",
		show: (v) => formatNumber(v, "plain"),
	},
	rho_variance_rate: {
		label: "ρ variance / rate",
		show: (v) => formatNumber(v, "plain"),
	},
};

function variance(v: number) {
	return `${formatNumber(v, "greek")} (${formatNumber(Math.sqrt(v), "vol")} vol)`;
}

function Row({ label, children }: { label: string; children: ReactNode }) {
	return (
		<>
			<dt className="text-ink-muted">{label}</dt>
			<dd className="min-w-0 text-ink">{children}</dd>
		</>
	);
}

/**
 * The Heston-Hull-White calibration (model='heston_hull_white'): every
 * parameter with its value and where it comes from (fitted to the surface,
 * calibrated to swaptions, typed, historical or a default and why), then
 * the fit error of the approximation the surface was fitted with (H1-HW,
 * linear in v).
 */
export function HestonHullWhiteRows({
	fit,
	curve,
}: {
	fit: Fit;
	curve?: string | null;
}) {
	const [lo, hi] = fit.rho_bounds;
	return (
		<>
			{curve && <Row label="Rates curve">{curve}</Row>}
			{fit.parameters.map((p) => {
				const known = PARAMETERS[p.name];
				return (
					<Row key={p.name} label={known?.label ?? p.name}>
						<span className="font-mono">
							{known ? known.show(p.value) : formatNumber(p.value, "plain")}
						</span>
						<span className="block text-ink-secondary">{p.source}</span>
					</Row>
				);
			})}
			<Row label="Fit to the surface">
				<span className="font-mono">
					RMSE {formatNumber(fit.iv_rmse, "vol")}, worst{" "}
					{formatNumber(fit.iv_worst, "vol")}
				</span>{" "}
				of implied vol, over {fit.n_quotes} points on {fit.n_maturities}{" "}
				maturities, each priced by the H1-HW approximation, linear in v
			</Row>
			<Row label="ρ spot / vol allowed">
				<span className="font-mono">
					{formatNumber(lo, "greek")} to {formatNumber(hi, "greek")}
				</span>{" "}
				(keeps the three correlations consistent)
			</Row>
			<Row label="Feller (2κθ > ξ²)">
				{fit.feller ? "holds" : "does not hold (variance can reach 0)"}
			</Row>
			{fit.rho_spot_rate_risk && (
				<Row label="Price at other ρ spot / rate">
					<RhoSpotRateRisk risk={fit.rho_spot_rate_risk} />
				</Row>
			)}
		</>
	);
}
