import { useMemo } from "react";
import type { ProductDescriptor } from "@/shared/products";
import { type ComputeDevice, deviceLabel, usePricing } from "@/shared/api";
import { replicatesNote } from "@/shared/format";
import {
	ComputeBreakdown,
	ComputeTime,
	EngineTag,
	Freshness,
	NumberCell,
	Provenance,
	SectionLabel,
	Uncertainty,
} from "@/shared/ui";
import { ErrorState, MetricRowSkeleton } from "@/shared/ui/states";
import { DeltaDynamicsNote } from "./DeltaDynamics";
import { smileDynamics } from "./deltaDynamics";
import { GreeksTable } from "./GreeksTable";
import { McAccuracy } from "./McAccuracy";
import { MissingGreeks } from "./MissingGreeks";
import { pricingBody } from "./requestBody";
import { CurveRisks, PILLAR } from "./scripting/CurveRisks";
import { ScriptGreeks } from "./scripting/ScriptGreeks";
import { secondOrderRefusal } from "./scripting/secondOrderRefusal";
import { SettlementPanel } from "./SettlementPanel";

type Result = NonNullable<ReturnType<typeof usePricing>["data"]> & {
	model_choice?: {
		model?: string;
		calibration?: unknown;
		rates_calibration?: unknown;
		underlyings?: { ticker?: string | null }[] | null;
	} | null;
};

/** Whether the price rests on the database's market (a ticker's chain,
 * close and dividend, or the traded rates) rather than typed inputs. */
function fromMarket(r: Result): boolean {
	const c = r.model_choice;
	return !!(
		c?.calibration ||
		c?.rates_calibration ||
		c?.underlyings?.some((u) => u.ticker)
	);
}

/** The underlyings' tickers, spot(0) first, to name their greeks. */
function underlyingNames(r: Result, values: Record<string, unknown>): string[] {
	const used = r.model_choice?.underlyings?.map((u) => u.ticker ?? "");
	if (used?.some(Boolean)) return used as string[];
	// typed underlyings have no name: spot(i)
	if (values.source === "typed") return [];
	return String(values.tickers ?? "")
		.split(/[\s,;]+/)
		.filter(Boolean)
		.map((t) => t.toUpperCase());
}

/**
 * The panel that carries the screen's credibility (WP 07 §4): price WITH its
 * standard error, greeks with theirs, EngineTag / Provenance / Freshness,
 * diagnostics shown, bond analytics. MC convergence is
 * in the Diagnostics section below (WP 28, lot U3).
 */
export function ResultsPanel({
	descriptor,
	values,
	engine,
	device = "cpu",
	onSecondOrder,
}: {
	descriptor: ProductDescriptor;
	values: Record<string, unknown>;
	engine: string;
	device?: ComputeDevice;
	/** turns gamma, vanna and volga on or off (issue 430) */
	onSecondOrder?: (on: boolean) => void;
}) {
	const body = useMemo(
		() => pricingBody(descriptor, values, engine, device),
		[descriptor, values, engine, device],
	);
	const q = usePricing({ endpoint: descriptor.endpoint ?? null, body });

	const isMc = engine === "mc";

	if (q.isLoading) return <MetricRowSkeleton />;
	if (q.error)
		return <ErrorState error={q.error} onRetry={() => q.refetch()} />;
	if (!q.data) return null;

	const r = q.data;
	const g = r.greeks;
	const rates = descriptor.scripted?.market === "rates";
	const dynamics = smileDynamics({
		engine,
		model: r.model_choice?.model,
		rates,
		typed: values.source === "typed",
	});
	const hasDelta =
		g?.delta != null || (r.risks ?? []).some((x) => /^spot/.test(x.label));
	// every date past: the settlement, not a price (WP 36)
	if (r.settlement)
		return (
			<SettlementPanel settlement={r.settlement} diagnostics={r.diagnostics} />
		);

	return (
		<div className="flex flex-col gap-4">
			<div className="rounded-sm border border-hairline bg-surface">
				<div className="flex flex-wrap items-center justify-between gap-2 border-b border-hairline px-4 py-2">
					<SectionLabel>Present value</SectionLabel>
					<div className="flex flex-wrap items-center gap-1.5">
						<EngineTag engine={engine} />
						{isMc && descriptor.gpu && (
							<EngineTag engine={`on ${deviceLabel(r)}`} />
						)}
						<Provenance
							source={
								values.source !== "typed" &&
								(descriptor.scripted || fromMarket(r))
									? "market"
									: "manual"
							}
						/>
					</div>
				</div>
				<div className="flex flex-col gap-3 px-4 py-4">
					<div className="flex flex-wrap items-end justify-between gap-x-6 gap-y-2">
						<Uncertainty
							value={r.npv}
							stdError={isMc ? r.mc_std_error : null}
							magnitude="price"
							emphasis
						/>
						<div className="flex flex-col items-end gap-0.5">
							<Freshness at={Date.now()} />
							<ComputeTime
								computeMs={r.compute_ms}
								roundTripMs={r.round_trip_ms}
							/>
						</div>
					</div>
					<ComputeBreakdown
						timings={r.timings}
						engine={engine}
						kernels={r.kernels}
					/>
					{isMc && <McAccuracy r={r} />}
					{r.diagnostics && (
						<details className="text-2xs text-ink-muted">
							<summary className="cursor-pointer select-none">
								Engine details
							</summary>
							<p className="mt-1 font-mono break-words">{r.diagnostics}</p>
						</details>
					)}
				</div>
			</div>

			{(r.risks ?? []).some((x) => !PILLAR.test(x.label)) ? (
				<ScriptGreeks
					risks={r.risks ?? []}
					names={underlyingNames(r, values)}
					dynamics={dynamics}
					method={isMc ? undefined : "central bumps of the closed form"}
					intervalNote={isMc ? replicatesNote(r.diagnostics) : null}
					secondOrder={
						r.second_order_method
							? {
									greeks: r.greeks,
									method: r.second_order_method,
									block: r.second_order,
								}
							: undefined
					}
					footer={
						isMc &&
						descriptor.scripted &&
						descriptor.scripted.market !== "rates" && (
							<MissingGreeks
								descriptor={descriptor}
								asked={values.second_order === true}
								priced={!!r.second_order_method}
								refused={secondOrderRefusal(r.diagnostics ?? "")}
								onSecondOrder={onSecondOrder}
							/>
						)
					}
				/>
			) : (
				<GreeksTable
					greeks={g as Record<string, number | null | undefined>}
					rates={rates}
					bumped={r.bumped_greeks ?? []}
					sameDraws={isMc}
					dynamics={dynamics}
					intervalNote={isMc ? replicatesNote(r.diagnostics) : null}
				/>
			)}
			{dynamics && hasDelta && <DeltaDynamicsNote dynamics={dynamics} />}
			{/* a closed form on the curve: its exact rho by expiry (WP 32 F6) */}
			{(r.risks ?? []).every((x) => PILLAR.test(x.label)) && (
				<CurveRisks pillars={r.risks ?? []} exact on="canvas" />
			)}

			{r.bond_analytics &&
				Object.values(r.bond_analytics).some((v) => v != null) && (
					<div className="grid grid-cols-2 gap-3 rounded-sm border border-hairline bg-surface p-4 text-sm sm:grid-cols-4">
						{Object.entries(r.bond_analytics).map(([k, v]) => (
							<div key={k} className="flex flex-col">
								<SectionLabel>{k.replace(/_/g, " ")}</SectionLabel>
								<NumberCell value={v as number} magnitude="plain" />
							</div>
						))}
					</div>
				)}
		</div>
	);
}
