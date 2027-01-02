import type { FrtbResponse } from "@/shared/api";
import { formatDate, formatFixed, ratePct } from "@/shared/format";
import { Badge } from "@/shared/ui";
import { DataTable } from "./DataTable";
import { provider, usd } from "./format";

export function TradesTable({ trades }: { trades: FrtbResponse["trades"] }) {
	return (
		<DataTable
			label="Trades"
			summary="USD"
			text={2}
			head={["Trade", "Terms", "Value"]}
			rows={trades.map((t) => ({
				key: t.label,
				cells: [
					t.label,
					<span key="terms" className="text-ink-secondary">
						{t.terms}
					</span>,
					usd(t.value),
				],
			}))}
			intro="What the portfolio holds, dealt on the day shown at the market: a swap or a forward is worth nothing on that day."
		/>
	);
}

type MarketInput = FrtbResponse["market"][number];

function level(m: MarketInput): string {
	return m.unit === "price" ? formatFixed(m.value, 4) : ratePct(m.value);
}

export function MarketTable({ market }: { market: MarketInput[] }) {
	return (
		<DataTable
			label="Market data read"
			text={2}
			intro="Every figure above comes from these inputs, stored in the project's database from the source named. One that is old or stands in for another is marked."
			head={["Input", "Source", "Value", "Date"]}
			rows={market.map((m) => ({
				key: m.label,
				cells: [
					<span key="label" className="inline-flex flex-wrap gap-2">
						{m.label}
						{m.status !== "observed" && <Badge>{m.status}</Badge>}
					</span>,
					<span key="source" className="text-ink-secondary">
						{provider(m.source)}
					</span>,
					level(m),
					formatDate(m.as_of),
				],
			}))}
		/>
	);
}
