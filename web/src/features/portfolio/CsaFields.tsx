import type { CsaTerms } from "@/shared/api";
import { Input, Label, Select } from "@/shared/ui";
import { CSA_FIELDS } from "./csaTerms";

/** The terms of a netting set's collateral agreement. */
export function CsaFields({
	csa,
	fixedMargin = false,
	onChange,
}: {
	csa: CsaTerms;
	/** the agreement chosen already says whether initial margin is posted */
	fixedMargin?: boolean;
	onChange: (csa: CsaTerms) => void;
}) {
	return (
		<div className="grid grid-cols-2 gap-3 sm:grid-cols-5">
			{CSA_FIELDS.map(([k, label]) => (
				<label key={k} className="flex flex-col gap-1">
					<Label>{label}</Label>
					<Input
						type="number"
						min={0}
						step="any"
						value={Number(csa[k])}
						onChange={(e) => onChange({ ...csa, [k]: Number(e.target.value) })}
					/>
				</label>
			))}
			{!fixedMargin && (
				<label className="flex items-center gap-2 text-sm text-ink">
					<input
						type="checkbox"
						checked={csa.initial_margin}
						onChange={(e) =>
							onChange({ ...csa, initial_margin: e.target.checked })
						}
					/>
					Initial margin, both ways
				</label>
			)}
			{csa.initial_margin && (
				<label className="flex flex-col gap-1">
					<Label>Margin model</Label>
					<Select
						value={csa.initial_margin_model}
						onChange={(e) =>
							onChange({
								...csa,
								initial_margin_model: e.target
									.value as CsaTerms["initial_margin_model"],
							})
						}
					>
						<option value="auto">Automatic</option>
						<option value="simm">ISDA SIMM</option>
						<option value="regression">Regression</option>
					</Select>
				</label>
			)}
			{csa.initial_margin && (
				<p className="col-span-full text-xs text-ink-secondary">
					ISDA SIMM covers interest-rate trades in dollars only. The
					sensitivities need the regression: with SIMM they are refused.
				</p>
			)}
			<p className="col-span-full max-w-3xl text-xs leading-relaxed text-ink-secondary">
				Threshold: the amount owed before any collateral is posted. Minimum
				transfer: smaller payments are not made. Margin period of risk: the days
				between the last payment of a defaulting side and the close-out.
			</p>
		</div>
	);
}
