import type { CsaTerms } from "@/shared/api";
import { Input, Label, Select } from "@/shared/ui";
import { CSA_FIELDS } from "./csaTerms";

/** The terms of a netting set's collateral agreement. */
export function CsaFields({
	csa,
	onChange,
}: {
	csa: CsaTerms;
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
		</div>
	);
}
