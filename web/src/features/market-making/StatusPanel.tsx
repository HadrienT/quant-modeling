import type { MakerStatus } from "@/shared/api";
import { formatFixed } from "@/shared/format";
import { Badge, Card, PanelHeader } from "@/shared/ui";
import { utcClock, utcDay } from "./format";

const STATES = {
	running: { tone: "good", label: "● Running" },
	late: { tone: "serious", label: "▲ Late" },
	not_quoting: { tone: "warning", label: "■ Not quoting" },
	not_started: { tone: "neutral", label: "○ Not started" },
} as const;

/** What the state means for the figures below. */
function explain(s: MakerStatus): string {
	const last = s.last_minute;
	const until = last ? `${utcDay(last.ts)}, ${utcClock(last.ts)} UTC` : "";
	switch (s.state) {
		case "running":
			return `It quotes on both sides unless its position is at the limit. Last minute recorded: ${until}.`;
		case "late":
			return `Nothing has been written since ${until}. The figures below stop there; what happened after is unknown.`;
		case "not_quoting":
			return `It sends no order${s.reason ? `: ${s.reason}` : ""}. What it already holds still gains or loses value. Last minute recorded: ${until}.`;
		case "not_started":
			return "The market maker has not run yet: there is no result to show.";
	}
}

/** Whether it runs, and with which settings. */
export function StatusPanel({ status }: { status: MakerStatus }) {
	const { tone, label } = STATES[status.state];
	const s = status.settings;
	const rows: [string, string][] = s
		? [
				["Order size", `${s.order_size} BTC`],
				["Position limit", `±${s.inventory_limit} BTC`],
				["Latency", `${s.latency_ms} ms`],
				["Fee now", `${formatFixed(100 * (status.fee_rate ?? 0), 2)} %`],
				[
					"Traded, 30 days",
					`$${formatFixed((status.volume_30d ?? 0) / 1e6, 2)}M`,
				],
				["Risk aversion", `${s.gamma} per tick`],
				[
					"Quoted width",
					status.quoted_width != null
						? `$${formatFixed(status.quoted_width, 2)}`
						: status.quoted_sides === 1
							? "one side only"
							: "no quote",
				],
				[
					"Measured on",
					status.calibration_date ? utcDay(status.calibration_date) : "—",
				],
			]
		: [];
	return (
		<Card className="p-0">
			<PanelHeader label="Status">
				<Badge tone={tone} role="status">
					{label}
				</Badge>
			</PanelHeader>
			<div className="flex flex-col gap-4 p-4">
				<p className="text-sm text-ink-secondary">{explain(status)}</p>
				{rows.length > 0 && (
					<dl className="grid grid-cols-2 gap-x-6 gap-y-3 sm:grid-cols-4 xl:grid-cols-8">
						{rows.map(([name, value]) => (
							<div key={name} className="flex min-w-0 flex-col gap-0.5">
								<dt className="text-2xs text-ink-muted">{name}</dt>
								<dd className="font-mono text-sm text-ink">{value}</dd>
							</div>
						))}
					</dl>
				)}
			</div>
		</Card>
	);
}
