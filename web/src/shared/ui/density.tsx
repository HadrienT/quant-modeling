import { type ReactNode } from "react";
import {
	type Magnitude,
	ageSeconds,
	formatDuration,
	formatNumber,
	formatRelative,
	formatSigned,
} from "@/shared/format";
import { cn } from "./cn";

/**
 * Numeric-density primitives — blueprint WP 01 §6.
 * These, more than the buttons, give the product its instrument character.
 */

/* ── NumberCell ────────────────────────────────────────────────────────── */
export function NumberCell({
	value,
	magnitude = "plain",
	signed = false,
	className,
	title,
}: {
	value: number | null | undefined;
	magnitude?: Magnitude;
	signed?: boolean;
	className?: string;
	title?: string;
}) {
	const text = signed
		? formatSigned(value, magnitude)
		: formatNumber(value, magnitude);
	return (
		<span
			className={cn(
				"text-right font-mono text-sm text-ink tabular-nums",
				className,
			)}
			title={title}
		>
			{text}
		</span>
	);
}

/* ── Uncertainty ───────────────────────────────────────────────────────── */
export function Uncertainty({
	value,
	stdError,
	magnitude = "price",
	relativeWarnAt = 0.05,
	emphasis = false,
	className,
}: {
	value: number | null | undefined;
	stdError: number | null | undefined;
	magnitude?: Magnitude;
	/** The headline figure of a result: the value large, its error beside it
	 * one step smaller. */
	emphasis?: boolean;
	/** Relative std error above which the display switches to a warning. */
	relativeWarnAt?: number;
	className?: string;
}) {
	if (value == null || Number.isNaN(value)) {
		return <span className="font-mono text-sm text-ink-muted">—</span>;
	}
	const hasError = stdError != null && !Number.isNaN(stdError) && stdError > 0;
	const relative = hasError && value !== 0 ? Math.abs(stdError / value) : 0;
	const noisy = hasError && relative >= relativeWarnAt;
	return (
		<span
			className={cn(
				"font-mono text-sm whitespace-nowrap tabular-nums",
				emphasis && "text-4xl font-medium tracking-tight",
				// The figure a result exists to show: the accent (skill §2).
				noisy ? "text-warning" : emphasis ? "text-accent" : "text-ink",
				className,
			)}
			title={
				noisy
					? `Relative standard error ${(relative * 100).toFixed(1)}% ≥ ${(
							relativeWarnAt * 100
						).toFixed(0)}%`
					: undefined
			}
		>
			{formatNumber(value, magnitude)}
			{hasError && (
				<span
					className={cn(
						"text-ink-muted",
						emphasis && "text-base font-normal tracking-normal",
					)}
				>
					{" "}
					± {formatNumber(stdError, magnitude)}
				</span>
			)}
		</span>
	);
}

/* ── DiscretisationBias ────────────────────────────────────────────────── */
/**
 * The time-step bias of a Monte-Carlo price, next to its standard error,
 * which leaves it out (blueprint WP 26 §9.4): estimated by the multilevel
 * run's bias test or by halving a plain run's steps; 0 for a model simulated
 * exactly between the product's dates. Nothing when not estimated.
 *
 * Halving the steps gives the bias with its own standard error (WP 26 §20):
 * one seed's estimate moves by about as much as the bias on most products,
 * so a value below twice its error is shown as not resolved -- a bound, not
 * a number the estimate cannot back.
 */
export function DiscretisationBias({
	bias,
	error,
	value,
	magnitude = "price",
}: {
	bias: number | null | undefined;
	error?: number | null;
	value: number | null | undefined;
	magnitude?: Magnitude;
}) {
	if (bias == null || Number.isNaN(bias)) return null;
	if (bias === 0) {
		return (
			<span className="font-mono text-2xs text-ink-muted">
				Time-step bias: none (exact simulation between dates)
			</span>
		);
	}
	const relative = value ? Math.abs(bias / value) : 0;
	const pct = (x: number) =>
		value ? ` (${((x / Math.abs(value)) * 100).toFixed(2)} %)` : "";
	if (
		error != null &&
		Number.isFinite(error) &&
		error > 0 &&
		bias < 2 * error
	) {
		return (
			<span
				className="font-mono text-2xs text-ink-muted"
				title="The halved-step estimate is within twice its own standard error: it cannot tell the bias from zero, only bound it"
			>
				Time-step bias: not resolved, below ≈{" "}
				{formatNumber(2 * error, magnitude)}
				{pct(2 * error)}, not in the ±
			</span>
		);
	}
	return (
		<span
			className="font-mono text-2xs text-ink-muted"
			title="Estimated discretisation (time-step) bias: not included in the ± standard error"
		>
			Time-step bias ≈ {formatNumber(bias, magnitude)}
			{error != null && error > 0 && ` ± ${formatNumber(error, magnitude)}`}
			{relative > 0 && ` (${(relative * 100).toFixed(2)} %)`}, not in the ±
		</span>
	);
}

/* ── DeltaBadge ────────────────────────────────────────────────────────── */
export function DeltaBadge({
	value,
	magnitude = "plain",
	className,
}: {
	value: number | null | undefined;
	magnitude?: Magnitude;
	className?: string;
}) {
	if (value == null || Number.isNaN(value)) {
		return <span className="font-mono text-sm text-ink-muted">—</span>;
	}
	const up = value > 0;
	const flat = value === 0;
	return (
		<span
			className={cn(
				"inline-flex items-center gap-1 font-mono text-sm tabular-nums",
				flat ? "text-ink-muted" : up ? "text-pnl-up" : "text-pnl-down",
				className,
			)}
		>
			<span aria-hidden="true">{flat ? "→" : up ? "▲" : "▼"}</span>
			{formatSigned(value, magnitude)}
		</span>
	);
}

/* ── Metric / MetricRow ────────────────────────────────────────────────── */
export function Metric({
	label,
	value,
	unit,
	change,
	footnote,
	className,
}: {
	label: string;
	value: ReactNode;
	unit?: string;
	change?: ReactNode;
	footnote?: ReactNode;
	className?: string;
}) {
	return (
		<div className={cn("flex flex-col gap-1", className)}>
			<span className="text-2xs font-medium tracking-wide text-ink-muted uppercase">
				{label}
			</span>
			<span className="flex items-baseline gap-1.5">
				<span className="font-mono text-xl text-ink">{value}</span>
				{unit && <span className="text-xs text-ink-secondary">{unit}</span>}
			</span>
			{change && <span className="text-xs">{change}</span>}
			{footnote && <span className="text-2xs text-ink-muted">{footnote}</span>}
		</div>
	);
}

export function MetricRow({
	children,
	className,
}: {
	children: ReactNode;
	className?: string;
}) {
	return (
		<div
			className={cn(
				"grid gap-4 rounded-md border border-hairline bg-surface p-4 sm:grid-cols-2 lg:grid-cols-3 xl:grid-cols-5",
				className,
			)}
		>
			{children}
		</div>
	);
}

/* ── Freshness ─────────────────────────────────────────────────────────── */
export function Freshness({
	at,
	label = "calculated",
	staleAfterSeconds = 300,
	now,
	className,
}: {
	at: string | number | Date | null | undefined;
	label?: string;
	staleAfterSeconds?: number;
	now?: number;
	className?: string;
}) {
	const age = ageSeconds(at, now);
	const stale = age != null && age > staleAfterSeconds;
	return (
		<span
			className={cn(
				"inline-flex items-center gap-1 text-2xs",
				stale ? "text-warning" : "text-ink-muted",
				className,
			)}
			title={stale ? "Older than the staleness threshold" : undefined}
		>
			{stale && <span aria-hidden="true">⚠</span>}
			{label} {formatRelative(at, now)}
		</span>
	);
}

/* ── Provenance ────────────────────────────────────────────────────────── */
export function Provenance({
	source,
	className,
}: {
	source: "market" | "manual";
	className?: string;
}) {
	const market = source === "market";
	return (
		<span
			className={cn(
				"inline-flex items-center gap-1 rounded-xs border px-1.5 py-0.5 text-2xs font-medium",
				market
					? "border-series-3 text-series-3"
					: "border-hairline text-ink-secondary",
				className,
			)}
		>
			<span aria-hidden="true">{market ? "◆" : "✎"}</span>
			{market ? "market" : "manual"}
		</span>
	);
}

/* ── EngineTag ─────────────────────────────────────────────────────────── */
const ENGINE_LABELS: Record<string, string> = {
	analytic: "analytic",
	mc: "Monte-Carlo",
	monte_carlo: "Monte-Carlo",
	pde: "PDE",
	binomial: "binomial",
	tree: "tree",
};

export function EngineTag({
	engine,
	className,
}: {
	engine: string;
	className?: string;
}) {
	return (
		<span
			className={cn(
				"inline-flex items-center rounded-xs bg-surface-raised px-1.5 py-0.5 text-2xs font-medium text-ink-secondary",
				className,
			)}
		>
			{ENGINE_LABELS[engine] ?? engine}
		</span>
	);
}

/* ── ComputeTime ───────────────────────────────────────────────────────── */
/**
 * How long a result took: the server's compute time (the engine call alone)
 * and, when known, the round trip seen by the browser.
 */
export function ComputeTime({
	computeMs,
	roundTripMs,
	className,
}: {
	computeMs: number | null | undefined;
	roundTripMs?: number | null;
	className?: string;
}) {
	if (computeMs == null && roundTripMs == null) return null;
	return (
		<span
			className={cn(
				"font-mono text-2xs text-ink-muted tabular-nums",
				className,
			)}
			title="Compute: wall time of the pricing on the server (engine call only). Round trip: from the request leaving the browser to the response parsed, network and queueing included."
		>
			{computeMs != null && <>computed in {formatDuration(computeMs)}</>}
			{computeMs != null && roundTripMs != null && " · "}
			{roundTripMs != null && <>{formatDuration(roundTripMs)} round trip</>}
		</span>
	);
}
