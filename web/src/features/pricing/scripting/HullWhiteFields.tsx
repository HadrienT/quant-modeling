import { Field, LabelText, Segmented, Select } from "@/shared/ui";
import type { HullWhiteInputs } from "./hullWhite";

const CURRENCIES: HullWhiteInputs["currency"][] = ["USD", "EUR", "GBP", "JPY"];

/** The short rate of the Hull-White model: fitted to the currency's
 * government discount curve from the database, its mean reversion, its vol
 * and its correlation with the equity. df() in the script reads it. With
 * `variance` (Heston-Hull-White) the equity-rate correlation may be the
 * historical estimate, and the variance-rate correlation is asked too. */
export function HullWhiteFields({
	value,
	onChange,
	variance = false,
}: {
	value: HullWhiteInputs;
	onChange: (v: HullWhiteInputs) => void;
	variance?: boolean;
}) {
	const historical = variance && Boolean(value.rho_historical);
	const set = (patch: Partial<HullWhiteInputs>) =>
		onChange({ ...value, ...patch });
	return (
		<fieldset className="grid grid-cols-2 gap-3">
			<legend className="col-span-full mb-1 font-mono text-2xs tracking-wide text-ink-muted uppercase">
				Hull-White short rate
			</legend>
			<label className="flex flex-col gap-1 text-sm">
				<LabelText>Government curve</LabelText>
				<Select
					className="w-full"
					value={value.currency}
					onChange={(e) =>
						set({ currency: e.target.value as HullWhiteInputs["currency"] })
					}
				>
					{CURRENCIES.map((c) => (
						<option key={c} value={c}>
							{c}
						</option>
					))}
				</Select>
			</label>
			<Field
				label="Mean reversion a"
				type="number"
				step="0.01"
				min={0}
				max={1}
				value={value.mean_reversion}
				onChange={(e) => set({ mean_reversion: Number(e.target.value) })}
			/>
			<Field
				label="Rate vol σ (bp)"
				type="number"
				step="5"
				min={0}
				value={Math.round((value.sigma ?? 0.01) * 1e4 * 100) / 100}
				onChange={(e) => set({ sigma: Number(e.target.value) / 1e4 })}
			/>
			{variance && (
				<div className="col-span-full flex flex-col gap-1 text-sm">
					<LabelText>Equity-rate correlation from</LabelText>
					<Segmented
						fill
						label="Equity-rate correlation from"
						value={historical ? "historical" : "typed"}
						onChange={(v) => set({ rho_historical: v === "historical" })}
						options={[
							{
								value: "historical",
								label: "Weekly history",
								title:
									"The ticker's weekly returns against the 5-year yield's weekly changes over two years",
							},
							{ value: "typed", label: "Typed value" },
						]}
					/>
				</div>
			)}
			{!historical && (
				<Field
					label="Equity-rate correlation"
					type="number"
					step="0.1"
					min={-1}
					max={1}
					value={value.rho}
					onChange={(e) => set({ rho: Number(e.target.value) })}
				/>
			)}
			{variance && (
				<Field
					label="Variance-rate correlation"
					type="number"
					step="0.1"
					min={-1}
					max={1}
					value={value.rho_variance ?? 0}
					onChange={(e) => set({ rho_variance: Number(e.target.value) })}
				/>
			)}
			{variance && (
				<p className="col-span-full text-2xs text-ink-muted">
					No traded instrument implies the equity-rate correlation: it defaults
					to its two-year weekly history (Bouzoubaa &amp; Osseiran 2010,
					§20.1.1). The variance-rate correlation defaults to 0, as no history
					of the variance exists; any other value makes the Heston fit
					approximate (Grzelak &amp; Oosterlee 2011, H1-HW linear in v). Heston is then
					fitted to the ticker&apos;s surface under these rates.
				</p>
			)}
		</fieldset>
	);
}
