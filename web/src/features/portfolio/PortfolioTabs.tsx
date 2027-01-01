import { useMemo, useState } from "react";
import type { Portfolio, PortfolioSnapshot, PositionMark } from "@/shared/api";
import { type Ledger, aggregateRisk } from "@/shared/portfolio";
import { Tabs, TabsContent, TabsList, TabsTrigger } from "@/shared/ui";
import { CounterpartiesTab } from "./CounterpartiesTab";
import { DeletePositionDialog } from "./DeletePositionDialog";
import { HoldingsTable } from "./HoldingsTable";
import { PnlHistory } from "./PnlHistory";
import { RiskPanel } from "./RiskPanel";
import { StressPanel } from "./StressPanel";
import { VarPanel } from "./VarPanel";
import type { TradePreset } from "./TradeForm";
import { TransactionsTable } from "./TransactionsTable";
import { XvaTab } from "./XvaTab";

/**
 * Positions, the journal, the P&L through time, risk per underlying, the
 * counterparties the over-the-counter trades face, and the xVA of their
 * netting sets.
 */
export function PortfolioTabs({
	pf,
	snap,
	readOnly = false,
	onTrade,
	onDelete,
	onDeletePosition,
	onSave,
}: {
	pf: Portfolio;
	snap: PortfolioSnapshot | undefined;
	/** a demo: nothing that edits the ledger is shown */
	readOnly?: boolean;
	onTrade: (preset: TradePreset) => void;
	onDelete: (tradeId: string) => void;
	onDeletePosition: (instrumentId: string) => void;
	/** absent for a read-only portfolio */
	onSave?: (ledger: Ledger) => void;
}) {
	const [tab, setTab] = useState("positions");
	const [deleting, setDeleting] = useState<PositionMark | null>(null);
	const positions = useMemo(() => snap?.positions ?? [], [snap]);
	const instruments = useMemo(() => pf.instruments ?? [], [pf]);
	const risk = useMemo(
		() => aggregateRisk(positions, instruments),
		[positions, instruments],
	);
	const currencies = useMemo(
		() =>
			Object.fromEntries(positions.map((p) => [p.instrument_id, p.currency])),
		[positions],
	);

	const tradesOf = (id: string | undefined) =>
		(pf.transactions ?? []).filter((t) => t.instrument_id === id).length;

	return (
		<Tabs value={tab} onValueChange={setTab}>
			<DeletePositionDialog
				position={deleting}
				trades={tradesOf(deleting?.instrument_id)}
				onCancel={() => setDeleting(null)}
				onConfirm={() => {
					if (deleting) onDeletePosition(deleting.instrument_id);
					setDeleting(null);
				}}
			/>
			<TabsList>
				<TabsTrigger value="positions">Positions</TabsTrigger>
				<TabsTrigger value="transactions">
					Transactions ({pf.transactions?.length ?? 0})
				</TabsTrigger>
				<TabsTrigger value="history">P&L history</TabsTrigger>
				<TabsTrigger value="risk">Risk</TabsTrigger>
				<TabsTrigger value="counterparties">
					Counterparties ({pf.counterparties?.length ?? 0})
				</TabsTrigger>
				<TabsTrigger value="xva">xVA</TabsTrigger>
			</TabsList>
			<TabsContent value="positions">
				<HoldingsTable
					positions={positions}
					instruments={pf.instruments ?? []}
					base={pf.base_currency}
					readOnly={readOnly}
					onDelete={setDeleting}
					onTrade={(p, side) => {
						const instrument = instruments.find(
							(i) => i.id === p.instrument_id,
						);
						if (!instrument) return;
						// Prefilled to close the position; any quantity can be typed.
						const closing =
							(side === "sell" && p.quantity > 0) ||
							(side === "buy" && p.quantity < 0);
						onTrade({
							instrument,
							side,
							quantity: closing ? Math.abs(p.quantity) : 1,
						});
					}}
				/>
			</TabsContent>
			<TabsContent value="transactions">
				<TransactionsTable
					trades={pf.transactions ?? []}
					instruments={instruments}
					currencies={currencies}
					readOnly={readOnly}
					onDelete={onDelete}
				/>
			</TabsContent>
			<TabsContent value="history">
				<PnlHistory pf={pf} />
			</TabsContent>
			<TabsContent value="risk">
				<div className="flex flex-col gap-6">
					<RiskPanel risk={risk} base={pf.base_currency} />
					{(pf.transactions?.length ?? 0) > 0 && (
						<>
							<StressPanel pf={pf} />
							<VarPanel pf={pf} />
						</>
					)}
				</div>
			</TabsContent>
			<TabsContent value="counterparties">
				<CounterpartiesTab pf={pf} onSave={onSave} />
			</TabsContent>
			<TabsContent value="xva">
				<XvaTab
					pf={pf}
					readOnly={readOnly}
					onOpenCounterparties={() => setTab("counterparties")}
				/>
			</TabsContent>
		</Tabs>
	);
}
