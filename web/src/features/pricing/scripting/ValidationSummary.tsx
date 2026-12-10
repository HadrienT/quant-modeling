import { Link } from "@tanstack/react-router";
import { encodeScript, isRateScript } from "@/shared/xva";
import { EventTimeline } from "./EventTimeline";
type ValidateResult = {
	events: Array<{ date: string; t: number }>;
	variables: string[];
	analysis: {
		n_underlyings: number;
		nonlinear_in_spot: boolean;
		spot_threshold_test: boolean;
		path_dependent: boolean;
	};
};

/** Up to this many events are listed inline; beyond, they fold away. */
const INLINE_EVENTS = 8;

/** Median gap between consecutive events, in calendar days, and its name. */
function spacing(events: ValidateResult["events"]): string | null {
	if (events.length < 3) return null;
	const gaps = events
		.slice(1)
		.map((e, i) => (e.t - events[i]!.t) * 365.25)
		.sort((a, b) => a - b);
	const d = gaps[Math.floor(gaps.length / 2)]!;
	const name =
		d <= 1.6
			? "daily"
			: d <= 8
				? "weekly"
				: d <= 35
					? "monthly"
					: d <= 100
						? "quarterly"
						: d <= 200
							? "semi-annual"
							: "annual";
	return `median spacing ${d < 10 ? d.toFixed(1) : Math.round(d)} days (${name})`;
}

/** What a successful "Validate" resolved to — before spending a Monte-Carlo
 * on it. A daily schedule has hundreds of events: they are summarised in one
 * line and folded, so the form's buttons and the price stay in view. */
export function ValidationSummary({
	result,
	script,
}: {
	result: ValidateResult;
	script?: string;
}) {
	const a = result.analysis;
	const ev = result.events;
	const depends = [
		a.nonlinear_in_spot && { tag: "smile", why: "nonlinear in spot" },
		a.spot_threshold_test && { tag: "skew", why: "a spot-level trigger" },
		a.path_dependent && { tag: "forward smile", why: "path-dependent" },
		a.n_underlyings > 1 && {
			tag: `${a.n_underlyings} underlyings`,
			why: "correlation",
		},
	].filter((d): d is { tag: string; why: string } => !!d);
	const gap = spacing(ev);
	const dates = (
		<ul className="grid grid-cols-2 gap-x-4 font-mono text-ink-secondary sm:grid-cols-3">
			{ev.map((e) => (
				<li key={e.date}>
					{e.date} <span className="text-ink-muted">t={e.t.toFixed(3)}</span>
				</li>
			))}
		</ul>
	);
	return (
		<div className="flex flex-col gap-2 border-b border-hairline bg-surface py-3 text-2xs lg:px-4">
			<div className="flex flex-wrap items-center gap-x-3 gap-y-1 font-mono">
				<span className="text-good">✓ parsed</span>
				<span className="text-ink-secondary">
					{ev.length} event{ev.length === 1 ? "" : "s"}
					{ev.length > 0 && ` · ${ev[0]!.date} → ${ev[ev.length - 1]!.date}`}
					{gap && ` · ${gap}`}
					{result.variables.length > 0 &&
						` · ${result.variables.length} variable${result.variables.length === 1 ? "" : "s"}: ${result.variables.join(", ")}`}
				</span>
				<span className="flex flex-wrap items-center gap-1.5 sm:ml-auto">
					<span className="text-ink-muted">price depends on</span>
					{depends.length ? (
						depends.map((d) => (
							<span
								key={d.tag}
								title={d.why}
								className="rounded-xs border border-control-border px-1.5 text-ink-secondary"
							>
								{d.tag}
							</span>
						))
					) : (
						<span className="text-ink-secondary">forwards only</span>
					)}
				</span>
			</div>
			<EventTimeline events={ev} />
			{ev.length <= INLINE_EVENTS ? (
				dates
			) : (
				<details>
					<summary className="cursor-pointer text-ink-muted">
						Show all {ev.length} dates
					</summary>
					<div className="mt-1 max-h-40 overflow-y-auto">{dates}</div>
				</details>
			)}
			{script && isRateScript(script, a.n_underlyings) && (
				<p className="text-ink-secondary">
					A rate script:{" "}
					<Link
						to="/xva"
						search={{ portfolio: "custom", script: encodeScript(script) }}
						className="text-accent hover:underline"
					>
						see its exposure and xVA as a netting set
					</Link>
					.
				</p>
			)}
		</div>
	);
}
