import { formatDuration } from "@/shared/format";
import { cn } from "./cn";

/** The server's phases of one pricing (PricingResponse.timings). */
export type ComputeTimings = {
	market_ms: number;
	calibration_ms: number;
	engine_ms: number;
	/** Compiling the script's GPU kernels (absent from older responses). */
	compile_ms?: number;
	other_ms: number;
};

/** The GPU kernels a pricing compiled or found (PricingResponse.kernels). */
export type KernelReport = {
	compiled: number;
	read_from_cache: number;
	in_memory: number;
	compile_ms: number;
};

type Segment = {
	key: string;
	label: string;
	ms: number;
	swatch: string;
	help: string;
};

/**
 * Where a pricing's server time went: market data read from the database,
 * the model's calibration, the engine alone (the Monte-Carlo run, or the
 * closed form) and the rest. The phases are exclusive, so the bar's segments
 * add up to the compute time.
 */
export function ComputeBreakdown({
	timings,
	engine,
	kernels,
	className,
}: {
	timings: ComputeTimings | null | undefined;
	/** What the run did with its GPU kernels: a compile is named (WP 35 §7.2). */
	kernels?: KernelReport | null;
	/** The request's engine ("mc", "analytic"…), which names the engine phase. */
	engine?: string | null;
	className?: string;
}) {
	if (!timings) return null;
	const segments: Segment[] = [
		{
			key: "market",
			label: "Market data",
			ms: timings.market_ms,
			swatch: "bg-series-1",
			help: "Reading spot, option chain, dividend or curves from the database, and preparing them.",
		},
		{
			key: "calibration",
			label: "Calibration",
			ms: timings.calibration_ms,
			swatch: "bg-series-4",
			help: "Fitting the model to that data (vol surface, Heston / SLV leverage, Hull-White). Near zero when the server's cache already holds it.",
		},
		{
			key: "engine",
			label: engineLabelOf(engine),
			ms: timings.engine_ms,
			swatch: "bg-series-3",
			help: "The numerical method alone, its adjoint greeks included.",
		},
		{
			key: "compile",
			label: "Kernel compile",
			ms: timings.compile_ms ?? 0,
			swatch: "bg-series-2",
			help: "Compiling the script's GPU kernels (NVRTC and nvJitLink): once per script and model, the next runs read them from the cache.",
		},
		{
			key: "other",
			label: "Other",
			ms: timings.other_ms,
			swatch: "bg-ink-muted",
			help: "Script parsing, model choice and server glue.",
		},
	];
	const total = segments.reduce((s, x) => s + x.ms, 0);
	if (total <= 0) return null;
	// The engine is always listed (it is the question this answers); the
	// others only when they took a measurable time.
	const listed = segments.filter((s) => s.key === "engine" || s.ms >= 0.05);
	const summary = listed
		.map((s) => `${s.label} ${formatDuration(s.ms)}`)
		.join(", ");

	return (
		<div className={cn("mt-2 flex flex-col gap-1", className)}>
			<div
				role="img"
				aria-label={`Server time ${formatDuration(total)}: ${summary}`}
				className="flex h-1.5 w-full overflow-hidden rounded-xs bg-surface-raised"
			>
				{segments.map((s) =>
					s.ms > 0 ? (
						<div
							key={s.key}
							className={cn("h-full", s.swatch)}
							style={{ width: `${(100 * s.ms) / total}%` }}
							title={`${s.label}: ${formatDuration(s.ms)}`}
						/>
					) : null,
				)}
			</div>
			<ul className="flex flex-wrap gap-x-3 gap-y-0.5 font-mono text-2xs text-ink-muted tabular-nums">
				{listed.map((s) => (
					<li key={s.key} className="flex items-center gap-1" title={s.help}>
						<span
							aria-hidden
							className={cn("inline-block size-1.5 rounded-full", s.swatch)}
						/>
						<span className="text-ink-secondary">{s.label}</span>
						{formatDuration(s.ms)}
					</li>
				))}
			</ul>
			{kernels && kernels.compiled > 0 && (
				<p className="text-xs text-ink-secondary">
					{kernels.compiled === 1
						? "This run compiled its GPU kernel"
						: `This run compiled ${kernels.compiled} GPU kernels`}{" "}
					in{" "}
					<span className="font-mono tabular-nums">
						{formatDuration(kernels.compile_ms)}
					</span>
					: a one-off cost, the next runs of this script read{" "}
					{kernels.compiled === 1 ? "it" : "them"} from the cache.
				</p>
			)}
		</div>
	);
}

/** The engine phase's name for a request's `engine` field. */
function engineLabelOf(engine: string | null | undefined): string {
	switch (engine) {
		case "mc":
			return "Monte Carlo";
		case "analytic":
			return "Closed form";
		case "pde":
			return "PDE";
		case "binomial":
		case "trinomial":
			return "Tree";
		default:
			return "Engine";
	}
}
