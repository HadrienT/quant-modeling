import { useState } from "react";
import type { ApiError, XvaQuoteRisk, XvaSensitivities } from "@/shared/api";
import { Button, Methodology, Segmented, WarningList } from "@/shared/ui";
import { ChartSkeleton, ErrorState } from "@/shared/ui/states";
import { Figure } from "./Explained";
import { type RiskKey, riskOf, signed, tenorLabel } from "./format";
import { SaCvaTable } from "./SaCvaTable";
import { SecondFactorTable } from "./SecondFactorTable";
import { SensitivityBars } from "./SensitivityBars";

const ADJUSTMENTS: { value: RiskKey; label: string }[] = [
	{ value: "cva", label: "CVA" },
	{ value: "dva", label: "DVA" },
	{ value: "fca", label: "FCA" },
	{ value: "fba", label: "FBA" },
	{ value: "mva", label: "MVA" },
	{ value: "kva", label: "KVA" },
];

/** The dollar rate model's own inputs: "domestic" beside a second factor. */
const DOLLAR_MODEL = /^(domestic )?Hull-White /;

const swaptionLabel = (r: XvaQuoteRisk) =>
	`${tenorLabel(r.expiry)} into ${tenorLabel(r.tenor)}`;

/**
 * The sensitivities of the adjustments to every market quote, by adjoint
 * differentiation: one more simulation, run on demand. A netting set the
 * adjoint does not cover says why instead of showing numbers.
 *
 * The page owns the query (the xVA page's portfolios, or a netting set of
 * one's own portfolio): it is disabled until `asked`.
 */
export function SensitivitiesPanel({
	query,
	asked,
	onAsk,
	id = "xva-sensitivities-methodology",
}: {
	query: {
		data: XvaSensitivities | undefined;
		error: ApiError | null;
		refetch: () => unknown;
	};
	asked: boolean;
	onAsk: () => void;
	/** of the methodology panel: unique on the page */
	id?: string;
}) {
	const [chosen, setAdjustment] = useState<RiskKey>("cva");
	const data = query.data;

	if (!asked)
		return (
			<div className="flex flex-col items-start gap-3 rounded-sm border border-hairline bg-surface p-4">
				<p className="text-sm text-ink-secondary">
					How much does each adjustment move when a swap rate, a swaption
					volatility or a credit spread moves? All of them come out of one more
					simulation, read backwards: adjoint differentiation.
				</p>
				<Button onClick={onAsk}>Compute the sensitivities</Button>
			</div>
		);
	if (query.error)
		return <ErrorState error={query.error} onRetry={() => query.refetch()} />;
	if (!data) return <ChartSkeleton />;
	// The MVA with an initial margin, the KVA where it is covered.
	const offered = ADJUSTMENTS.filter((a) => data.adjustments[a.value] != null);
	const shown = offered.find((a) => a.value === chosen) ?? offered[0]!;
	const adjustment = shown.value;
	const total = data.adjustments[adjustment]!;
	const others = data.others.filter((r) => riskOf(r, adjustment).value !== 0);
	const euroRates = data.foreign_swap_rates ?? [];
	const euroVols = data.foreign_swaption_vols ?? [];
	const twoCurrencies = euroRates.length > 0;

	return (
		<div className="flex flex-col gap-5">
			<WarningList warnings={data.warnings} />
			<div className="grid grid-cols-2 gap-2 sm:grid-cols-4">
				<Figure
					label={shown.label}
					value={signed(total.value)}
					note={`± ${Math.round(total.error)}`}
				/>
				<Figure
					label="Cost of every sensitivity"
					value={`${data.cost_ratio.toFixed(1)} valuations`}
					note={`${data.seconds_adjoint.toFixed(2)} s against ${data.seconds_valuation.toFixed(3)} s`}
				/>
				<Figure
					label="By bumping instead"
					value={`${data.bump_valuations} valuations`}
					note={`${data.inputs} inputs, moved both ways`}
				/>
				<Figure
					label="Paths"
					value={data.paths.toLocaleString("en-US")}
					note={`${data.threads} threads`}
				/>
			</div>
			<div className="flex flex-wrap items-center gap-2 text-xs text-ink-secondary">
				<span>Sensitivity of</span>
				<Segmented
					label="Adjustment"
					options={offered}
					value={adjustment}
					onChange={setAdjustment}
				/>
				<span className="text-ink-muted">
					per basis point of the quote, ± its Monte-Carlo error
				</span>
			</div>
			<div className="grid gap-6 lg:grid-cols-2">
				<SensitivityBars
					title={twoCurrencies ? "Par swap rates, USD" : "Par swap rates"}
					risks={data.swap_rates}
					adjustment={adjustment}
					label={(r) => tenorLabel(r.tenor)}
				/>
				{twoCurrencies && (
					<SensitivityBars
						title="Par swap rates, EUR"
						risks={euroRates}
						adjustment={adjustment}
						label={(r) => tenorLabel(r.tenor)}
					/>
				)}
				<SensitivityBars
					title={
						twoCurrencies
							? "Swaption volatilities, USD"
							: "Swaption volatilities"
					}
					risks={data.swaption_vols}
					adjustment={adjustment}
					label={swaptionLabel}
				/>
				{twoCurrencies && (
					<SensitivityBars
						title="Swaption volatilities, EUR"
						risks={euroVols}
						adjustment={adjustment}
						label={swaptionLabel}
					/>
				)}
				<p className="text-xs text-ink-muted lg:col-span-2">
					A swaption volatility is the median of the trades counted beside it,
					not a dealer's quote: the fewer the trades, the looser the hedge it
					stands for.
				</p>
				<SensitivityBars
					title="Counterparty credit spread"
					risks={data.counterparty_spreads}
					adjustment={adjustment}
					label={(r) => tenorLabel(r.tenor)}
				/>
				<SensitivityBars
					title={twoCurrencies ? "Model inputs, USD" : "Model inputs"}
					risks={data.model_risks.filter((r) => DOLLAR_MODEL.test(r.label))}
					adjustment={adjustment}
					label={(r) => r.label.replace(DOLLAR_MODEL, "")}
				/>
			</div>
			<SecondFactorTable
				risks={data.second_factor ?? []}
				adjustment={adjustment}
			/>
			<SecondFactorTable
				title="Losses given default, spreads and capital"
				risks={others}
				adjustment={adjustment}
			/>
			<SaCvaTable sa={data.sa_cva} />
			<Methodology
				id={id}
				title="How the sensitivities are computed"
				sections={data.methodology}
			/>
		</div>
	);
}
