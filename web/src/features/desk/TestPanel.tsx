import type { DeskBook } from "@/shared/api";
import { formatFixed, formatNumber } from "@/shared/format";
import { Badge, Card, PanelHeader } from "@/shared/ui";

/** How much of the year stays unexplained, then the regulator's test on it. */
export function TestPanel({ book }: { book: DeskBook }) {
	const t = book.test;
	const sessions = book.days.length + book.holes.length;
	const partial = book.days.filter((d) => d.notes_left_out > 0).length;
	return (
		<Card className="min-w-0 p-0">
			<PanelHeader label={`Over the last ${sessions} sessions`}>
				{t && (
					<Badge tone={t.passed ? "good" : "critical"}>
						{t.passed ? "● test passed" : "▲ test failed"}
					</Badge>
				)}
			</PanelHeader>
			<div className="flex flex-col gap-4 p-4">
				{t ? (
					<>
						<p className="flex flex-wrap items-baseline gap-x-2">
							<span className="font-mono text-xl text-ink">
								{formatFixed(100 * t.unexplained_share, 0)} %
							</span>
							<span className="text-sm text-ink-secondary">
								of the P&amp;L&apos;s daily moves are unexplained (standard
								deviations)
							</span>
						</p>
						<dl className="grid grid-cols-[minmax(0,1fr)_auto_auto] gap-x-4 gap-y-2 text-sm">
							<Row
								name="Rank correlation, explained and actual"
								value={formatFixed(t.correlation, 3)}
								limit={`above ${formatFixed(t.min_correlation, 2)}`}
							/>
							<Row
								name="Distance between their distributions"
								value={formatFixed(t.distance, 3)}
								limit={`below ${formatFixed(t.max_distance, 2)}`}
							/>
							<Row
								name="Sessions in the test"
								value={formatNumber(t.days, "integer")}
								limit={`of ${sessions}`}
							/>
						</dl>
						<p className="text-xs text-ink-secondary">
							The test looks at ranks and distributions, not at the size of the
							gap: read the share above beside it.
						</p>
					</>
				) : (
					<p className="text-sm text-ink-secondary">
						Too few sessions with a P&amp;L for the attribution test.
					</p>
				)}
				{(book.holes.length > 0 || partial > 0) && (
					<p className="text-xs text-warning">
						{book.holes.length}{" "}
						{book.holes.length === 1 ? "session" : "sessions"} without a
						P&amp;L, {partial} with notes left out. They are often the harder
						ones, so the share is probably too low.
					</p>
				)}
			</div>
		</Card>
	);
}

function Row(p: { name: string; value: string; limit: string }) {
	return (
		<div className="contents">
			<dt className="text-ink-secondary">{p.name}</dt>
			<dd className="text-right font-mono text-ink">{p.value}</dd>
			<dd className="font-mono text-xs leading-5 text-ink-muted">{p.limit}</dd>
		</div>
	);
}
