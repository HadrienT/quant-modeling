import { Fragment, useState } from "react";
import { ChevronRight, Trash2 } from "lucide-react";
import type { Instrument, PositionMark } from "@/shared/api";
import { Badge, Button, DeltaBadge, NumberCell } from "@/shared/ui";
import { MarkInputs } from "./MarkInputs";
import { ModelTooltip } from "./ModelTooltip";
import { STATUS_TONE, worstStatus } from "./markStatus";

const HEAD = [
	"Instrument",
	"Qty",
	"Avg cost",
	"Mark",
	"Market value",
	"Unrealised",
	"Realised",
	"Day P&L",
	"Inputs",
	"",
];

/**
 * Open positions marked to market, and closed ones still carrying realised
 * P&L. Local-currency columns (average cost, mark) are per unit; the others
 * are totals in the base currency. A row opens to show every market input
 * of its mark, with where it came from.
 */
export function HoldingsTable({
	positions,
	instruments = [],
	base,
	onTrade,
	onDelete,
	readOnly = false,
}: {
	positions: PositionMark[];
	/** the ledger's instruments: a derivative's terms open the workbench */
	instruments?: Instrument[];
	base: string;
	readOnly?: boolean;
	onTrade: (p: PositionMark, side: "buy" | "sell") => void;
	/** a position booked by mistake: all its trades go */
	onDelete: (p: PositionMark) => void;
}) {
	const [open, setOpen] = useState<string | null>(null);
	const [showClosed, setShowClosed] = useState(false);
	const closed = positions.filter((p) => p.quantity === 0).length;
	const rows = showClosed
		? positions
		: positions.filter((p) => p.quantity !== 0);

	return (
		<div className="flex flex-col gap-1.5">
			<div className="overflow-x-auto rounded-md border border-hairline bg-surface">
				<table className="w-full text-xs">
					<thead>
						<tr className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
							{HEAD.map((h, i) => (
								<th key={i} className="p-2 text-right first:text-left">
									{h}
									{[
										"Market value",
										"Unrealised",
										"Realised",
										"Day P&L",
									].includes(h) && ` (${base})`}
								</th>
							))}
						</tr>
					</thead>
					<tbody>
						{rows.map((p) => (
							<Fragment key={p.instrument_id}>
								<tr className="border-t border-hairline hover:bg-surface-raised">
									<td className="p-2 text-left text-ink">
										<span className="inline-flex items-center gap-1.5">
											<button
												type="button"
												aria-expanded={open === p.instrument_id}
												className="inline-flex items-center gap-1 text-left"
												onClick={() =>
													setOpen(
														open === p.instrument_id ? null : p.instrument_id,
													)
												}
											>
												<ChevronRight
													className={`size-3 transition-transform ${open === p.instrument_id ? "rotate-90" : ""}`}
												/>
												{p.label}
												{p.quantity < 0 && <Badge tone="warning">short</Badge>}
											</button>
											<ModelTooltip position={p} />
										</span>
									</td>
									<td className="p-2 text-right">
										<NumberCell value={p.quantity} className="text-xs" />
									</td>
									<td className="p-2 text-right">
										<NumberCell
											value={p.quantity ? p.average_cost : null}
											className="text-xs"
										/>{" "}
										<span className="text-ink-muted">{p.currency}</span>
									</td>
									<td className="p-2 text-right">
										<NumberCell value={p.mark} className="text-xs" />
									</td>
									<td className="p-2 text-right">
										<NumberCell
											value={p.market_value_base}
											className="text-xs"
										/>
									</td>
									<td className="p-2 text-right">
										<DeltaBadge value={p.unrealised_base} className="text-xs" />
									</td>
									<td className="p-2 text-right">
										<DeltaBadge value={p.realised_base} className="text-xs" />
									</td>
									<td className="p-2 text-right">
										<DeltaBadge value={p.day_pnl_base} className="text-xs" />
										{p.day_pnl_since && (
											<div className="font-mono text-2xs text-ink-muted">
												since {p.day_pnl_since}
											</div>
										)}
									</td>
									<td className="p-2 text-right">
										{p.note && p.mark == null ? (
											<Badge tone="critical">no mark</Badge>
										) : (
											<Badge tone={STATUS_TONE[worstStatus(p.inputs)]}>
												{worstStatus(p.inputs)}
											</Badge>
										)}
									</td>
									<td className="p-2 text-right whitespace-nowrap">
										{!readOnly && (
											<>
												<Button
													size="sm"
													variant="ghost"
													onClick={() => onTrade(p, "buy")}
												>
													Buy
												</Button>
												<Button
													size="sm"
													variant="ghost"
													onClick={() => onTrade(p, "sell")}
												>
													Sell
												</Button>
												<button
													type="button"
													aria-label={`Delete position ${p.label}`}
													title="Delete (booked by mistake)"
													className="ml-1 rounded p-1 align-middle text-ink-muted hover:text-critical"
													onClick={() => onDelete(p)}
												>
													<Trash2 className="size-3.5" />
												</button>
											</>
										)}
									</td>
								</tr>
								{open === p.instrument_id && (
									<tr className="bg-surface-raised">
										<td colSpan={HEAD.length} className="p-3">
											<MarkInputs
												position={p}
												instrument={instruments.find(
													(i) => i.id === p.instrument_id,
												)}
											/>
										</td>
									</tr>
								)}
							</Fragment>
						))}
					</tbody>
				</table>
			</div>
			{closed > 0 && (
				<button
					type="button"
					className="self-start text-2xs text-ink-muted hover:text-ink"
					onClick={() => setShowClosed((v) => !v)}
				>
					{showClosed ? "Hide" : "Show"} {closed} closed position(s)
				</button>
			)}
		</div>
	);
}
