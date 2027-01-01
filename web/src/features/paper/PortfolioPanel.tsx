import type { PaperPortfolio } from "@/shared/api";
import { formatDate, formatNumber, formatSigned } from "@/shared/format";
import { Badge, Card, DeltaBadge, PanelHeader } from "@/shared/ui";

const GAP = {
	none: { tone: "good", text: "same positions" },
	explained: { tone: "warning", text: "gap explained" },
	unexplained: { tone: "critical", text: "gap not explained" },
	not_compared: { tone: "neutral", text: "not compared" },
} as const;

/** One strategy: what it made, how close it is to its limits, what it holds. */
export function PortfolioPanel({
	portfolio: p,
	currency,
}: {
	portfolio: PaperPortfolio;
	currency: string;
}) {
	const profit = p.value === null ? null : p.value - p.capital;
	const gap = p.backtest && GAP[p.backtest.gap];
	return (
		<Card className="min-w-0 p-0">
			<PanelHeader label={<span className="normal-case">{p.name}</span>}>
				<Badge tone={p.suspended ? "critical" : "good"}>
					{p.suspended ? "stopped" : "trading"}
				</Badge>
			</PanelHeader>
			<div className="flex flex-col gap-4 p-4">
				{p.suspended && (
					<p className="text-xs wrap-anywhere text-ink-secondary">
						{p.suspended}
					</p>
				)}
				<div className="grid grid-cols-1 gap-4 sm:grid-cols-2">
					<Figure label={`Value, ${currency}`}>
						<span className="font-mono text-lg text-ink">
							{formatNumber(p.value)}
						</span>
						<span className="text-xs text-ink-muted">
							of {formatNumber(p.capital, "integer")} at the start
						</span>
					</Figure>
					<Figure label={`Profit since the start, ${currency}`}>
						<DeltaBadge value={profit} className="text-lg" />
						<span className="font-mono text-xs text-ink-muted">
							{profit === null
								? "a position has no price"
								: `${formatSigned((100 * profit) / p.capital)} %`}
						</span>
					</Figure>
				</div>
				<Loss
					label="Loss of the day"
					from={p.day_start}
					value={p.value}
					limit={p.max_daily_loss}
				/>
				<Loss
					label="Loss from its highest value"
					from={p.peak}
					value={p.value}
					limit={p.max_drawdown}
				/>
				<Positions positions={p.positions} />
				<div className="flex flex-wrap items-center gap-2 text-xs text-ink-secondary">
					Backtest
					{p.backtest && gap ? (
						<>
							<Badge tone={gap.tone}>{gap.text}</Badge>
							<span className="font-mono">
								{formatDate(p.backtest.checked_on)}
							</span>
							{p.backtest.gap !== "none" && (
								<span className="w-full font-mono text-2xs wrap-anywhere text-ink-muted">
									{p.backtest.detail}
								</span>
							)}
						</>
					) : (
						<Badge>not compared yet</Badge>
					)}
				</div>
			</div>
		</Card>
	);
}

function Figure({
	label,
	children,
}: {
	label: string;
	children: React.ReactNode;
}) {
	return (
		<div className="flex min-w-0 flex-col items-start gap-0.5">
			<span className="text-xs text-ink-secondary">{label}</span>
			{children}
		</div>
	);
}

/** A loss against the limit that stops the strategy, as a share of it. */
function Loss({
	label,
	from,
	value,
	limit,
}: {
	label: string;
	from: number | null;
	value: number | null;
	limit: number | null;
}) {
	const loss =
		from === null || value === null ? null : Math.max(0, from - value);
	const share = loss === null || !limit ? 0 : Math.min(1, loss / limit);
	return (
		<div className="flex flex-col gap-1">
			<div className="flex justify-between gap-3 text-xs">
				<span className="text-ink-secondary">{label}</span>
				<span className="font-mono text-ink">
					{formatNumber(loss, "integer")}{" "}
					<span className="text-ink-muted">
						/ {limit === null ? "no limit" : formatNumber(limit, "integer")}
					</span>
				</span>
			</div>
			<div className="h-1 w-full rounded-sm bg-surface-raised">
				<div
					className={`h-1 rounded-sm ${share >= 1 ? "bg-critical" : share >= 0.75 ? "bg-warning" : "bg-series-1"}`}
					style={{ width: `${100 * share}%` }}
				/>
			</div>
		</div>
	);
}

function Positions({ positions }: { positions: PaperPortfolio["positions"] }) {
	if (positions.length === 0)
		return <p className="text-xs text-ink-secondary">No position.</p>;
	return (
		<div className="overflow-x-auto">
			<table className="w-full text-xs" aria-label="Positions">
				<thead className="text-ink-secondary">
					<tr>
						<th className="py-1 text-left font-medium">Contract</th>
						<th className="py-1 pl-3 text-right font-medium">Quantity</th>
						<th className="py-1 pl-3 text-right font-medium">Price</th>
					</tr>
				</thead>
				<tbody className="font-mono text-ink">
					{positions.map((x) => (
						<tr key={x.contract} className="border-t border-hairline">
							<td className="py-1 whitespace-nowrap">{x.contract}</td>
							<td className="py-1 pl-3 text-right">
								{formatSigned(x.quantity, "integer")}
							</td>
							<td className="py-1 pl-3 text-right">
								{formatNumber(x.mark, "price")}
							</td>
						</tr>
					))}
				</tbody>
			</table>
		</div>
	);
}
