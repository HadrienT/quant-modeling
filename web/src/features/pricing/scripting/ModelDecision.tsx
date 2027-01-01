import type { ReactNode } from "react";
import type { ModelChoice } from "@/shared/api";
import { formatDuration, formatNumber } from "@/shared/format";
import { Badge } from "@/shared/ui";
import { HestonHullWhiteRows } from "./HestonHullWhiteRows";
import { JumpRows } from "./JumpRows";
import { isJumpModel } from "./jumpParameters";
import { MODEL_LABELS } from "./modelLabels";
import { UnderlyingsUsed } from "./UnderlyingsUsed";

type Calibration = NonNullable<ModelChoice["calibration"]>;

function Row({ label, children }: { label: string; children: ReactNode }) {
	return (
		<>
			<dt className="text-ink-muted">{label}</dt>
			<dd className="font-mono text-ink">{children}</dd>
		</>
	);
}

/** A variance shown with the volatility it stands for. */
function variance(v: number) {
	return `${formatNumber(v, "greek")} (${formatNumber(Math.sqrt(v), "vol")} vol)`;
}

function HestonRows({ h }: { h: NonNullable<Calibration["heston"]> }) {
	return (
		<>
			<Row label="v₀ initial variance">{variance(h.v0)}</Row>
			<Row label="κ mean reversion">{formatNumber(h.kappa, "greek")}</Row>
			<Row label="θ long-run variance">{variance(h.theta)}</Row>
			<Row label="ξ vol of vol">{formatNumber(h.xi, "greek")}</Row>
			<Row label="ρ spot / vol correlation">{formatNumber(h.rho, "plain")}</Row>
			<Row label="Fit to the surface">
				RMSE {formatNumber(h.iv_rmse, "vol")}, worst{" "}
				{formatNumber(h.iv_worst, "vol")} of implied vol, over {h.n_quotes}{" "}
				points on {h.n_maturities} maturities
			</Row>
			<Row label="Feller (2κθ > ξ²)">
				{h.feller ? "holds" : "does not hold (variance can reach 0)"}
			</Row>
		</>
	);
}

function LeverageRows({ l }: { l: NonNullable<Calibration["leverage"]> }) {
	return (
		<>
			<Row label="Leverage L(K, T)">
				{formatNumber(l.min, "plain")} to {formatNumber(l.max, "plain")}
			</Row>
			<Row label="Held at its floor or cap">
				{formatNumber(l.clamped_share, "rate")} of the grid
				{l.clamped_mass != null &&
					`, ${formatNumber(l.clamped_mass, "rate")} of the probability mass`}{" "}
				(surface not matched there)
			</Row>
			<Row label="Calibration">
				Fokker-Planck PDE, {formatNumber(l.steps_per_year, "integer")} steps a
				year
			</Row>
		</>
	);
}

function RoughRows({ r }: { r: NonNullable<Calibration["rough_bergomi"]> }) {
	return (
		<>
			<Row label="H Hurst exponent">{formatNumber(r.H, "greek")}</Row>
			<Row label="η vol of vol">{formatNumber(r.eta, "greek")}</Row>
			<Row label="ρ spot / vol correlation">{formatNumber(r.rho, "plain")}</Row>
			<Row label="ξ₀(t) forward variance">
				{r.xi_values.map((v) => formatNumber(Math.sqrt(v), "vol")).join(" → ")}{" "}
				(variance-swap curve, as vols
				{r.xi_floored > 0 ? `; ${r.xi_floored} floored` : ""})
			</Row>
			<Row label="Fit to the surface">
				RMSE {formatNumber(r.iv_rmse, "vol")}, worst{" "}
				{formatNumber(r.iv_worst, "vol")} of implied vol, over {r.n_quotes}{" "}
				points on {r.n_maturities} maturities up to six months; Monte-Carlo
				resolution {formatNumber(r.mc_vol_error, "vol")}
			</Row>
		</>
	);
}

type Note = { code: string; message: string };

/** The market notes of a price (market_snapshot.py), by what they describe. */
const NOTE_LABELS: Record<string, string> = {
	european_proxy_surface: "Surface",
	market_carry: "Forward curve",
	discrete_dividends: "Dividends",
	continuous_dividends: "Dividends",
	market_date_shifted: "Market date",
	rate_fallback: "Rate",
	quanto_drift: "Quanto drift",
};

/** One row of the model's definition list: label column muted. */
function Item({ label, children }: { label: string; children: ReactNode }) {
	return (
		<div className="grid border-t border-hairline first:border-t-0 sm:col-span-2 sm:grid-cols-subgrid">
			<dt className="px-4 pt-2.5 text-ink-muted sm:pb-2.5">{label}</dt>
			<dd className="min-w-0 px-4 pt-1 pb-2.5 text-ink sm:pt-2.5">
				{children}
			</dd>
		</div>
	);
}

/**
 * Which model priced the script, why, what was calibrated for it and the
 * market it read (skill §7.4): one definition list, not a stack of prose
 * cards. Every number is a reported calibration output, not an estimate;
 * `notes` are the price's information notes (surface, forward curve,
 * dividends, market date), each on its own row.
 */
export function ModelDecision({
	choice,
	notes = [],
}: {
	choice: ModelChoice;
	notes?: readonly Note[];
}) {
	const cal = choice.calibration;
	const auto = choice.requested === "auto";
	const jumps = isJumpModel(choice.model) ? cal?.jumps : null;
	const fitted =
		cal?.heston || cal?.rough_bergomi || cal?.heston_hull_white || jumps;
	return (
		<section
			aria-label="Pricing model"
			className="rounded-md border border-hairline bg-surface"
		>
			<dl className="grid grid-cols-1 text-sm sm:grid-cols-[minmax(6rem,max-content)_minmax(0,1fr)]">
				<Item label="Model">
					<span className="flex flex-wrap items-center gap-2">
						<span className="font-medium">{MODEL_LABELS[choice.model]}</span>
						<Badge
							tone={auto ? "accent" : "neutral"}
							title={auto ? "chosen automatically" : "chosen by hand"}
						>
							{auto ? "AUTO" : "BY HAND"}
						</Badge>
					</span>
					{(auto ||
						choice.model === "hull_white" ||
						choice.model === "heston_hull_white") && (
						<span className="mt-1 block text-xs text-ink-secondary">
							{choice.reason}
						</span>
					)}
				</Item>
				{choice.underlyings && (
					<Item label="Underlyings">
						<UnderlyingsUsed choice={choice} />
					</Item>
				)}
				{notes.map((n) => (
					<Item key={n.code} label={NOTE_LABELS[n.code] ?? "Note"}>
						<span className="text-ink-secondary">{n.message}</span>
					</Item>
				))}
				{cal && (
					<Item label="Calibration">
						<details open={Boolean(fitted)}>
							<summary className="cursor-pointer text-ink-secondary">
								{cal.ticker} option chain of {cal.snapshot}
								{fitted &&
									` · ${formatDuration(cal.seconds * 1000)}, once per snapshot`}
							</summary>
							{cal.heston_hull_white ? (
								<dl className="mt-2 grid grid-cols-[max-content_minmax(0,1fr)] gap-x-4 gap-y-1 text-2xs">
									<HestonHullWhiteRows
										fit={cal.heston_hull_white}
										curve={cal.rates_curve}
									/>
								</dl>
							) : jumps && isJumpModel(choice.model) ? (
								<dl className="mt-2 grid grid-cols-[minmax(0,auto)_minmax(0,1fr)] gap-x-4 gap-y-1 text-2xs">
									<JumpRows model={choice.model} fit={jumps} />
								</dl>
							) : cal.rough_bergomi ? (
								<dl className="mt-2 grid grid-cols-[max-content_1fr] gap-x-4 gap-y-1 text-2xs">
									<RoughRows r={cal.rough_bergomi} />
								</dl>
							) : cal.heston ? (
								<dl className="mt-2 grid grid-cols-[max-content_1fr] gap-x-4 gap-y-1 text-2xs">
									<HestonRows h={cal.heston} />
									{cal.leverage && <LeverageRows l={cal.leverage} />}
								</dl>
							) : (
								<p className="mt-2 text-2xs text-ink-secondary">
									SVI slices per maturity, then the Dupire local-vol grid.
								</p>
							)}
						</details>
					</Item>
				)}
			</dl>
		</section>
	);
}
