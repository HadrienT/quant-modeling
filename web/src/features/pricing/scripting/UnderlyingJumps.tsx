import type { ModelChoice, Schemas } from "@/shared/api";
import { formatNumber } from "@/shared/format";
import { JUMP_ROWS } from "./jumpParameters";

/** Each underlying's own Bates calibration, a column each. */
export function UnderlyingFits({
	choice,
	name,
}: {
	choice: ModelChoice;
	name: (i: number) => string;
}) {
	const fits = (choice.underlyings ?? []).map((u) => u.jumps);
	const value = (i: number, parameter: string) =>
		fits[i]?.parameters.find((p) => p.name === parameter)?.value;
	return (
		<div className="overflow-x-auto">
			<table className="w-full">
				<thead className="text-ink-muted">
					<tr>
						<th className="text-left font-normal">Bates fit</th>
						{fits.map((_, i) => (
							<th key={i} className="pl-3 text-right font-normal">
								{name(i)}
							</th>
						))}
					</tr>
				</thead>
				<tbody className="text-ink">
					{JUMP_ROWS.bates.map(([parameter, label]) => (
						<tr key={parameter}>
							<td className="text-ink-secondary">{label}</td>
							{fits.map((_, i) => (
								<td key={i} className="pl-3 text-right font-mono">
									{formatNumber(value(i, parameter) ?? NaN, "greek")}
								</td>
							))}
						</tr>
					))}
					<tr>
						<td className="text-ink-secondary">RMSE, implied vol</td>
						{fits.map((f, i) => (
							<td key={i} className="pl-3 text-right font-mono">
								{formatNumber(f?.iv_rmse ?? NaN, "vol")}
							</td>
						))}
					</tr>
				</tbody>
			</table>
		</div>
	);
}

/** How many jumps strike together is an assumption: the price at both ends
 * says what it is worth. */
export function CommonJumps({ used }: { used: Schemas["CommonJumpsUsed"] }) {
	const ends = [
		["No common jump", used.npv_none, used.npv_none_std_error],
		["As many as the fits allow", used.npv_all, used.npv_all_std_error],
	] as const;
	return (
		<div>
			<p className="text-ink-secondary">
				{Math.round(used.share * 100)} % of the rarest jumps strike every
				underlying together ({formatNumber(used.intensity, "plain")} a year).
				Options on single names do not say how many do, so this is an
				assumption. The price at its two ends:
			</p>
			<dl className="mt-1 grid grid-cols-[max-content_minmax(0,1fr)] gap-x-4">
				{ends.map(([label, npv, error]) => (
					<div key={label} className="contents">
						<dt className="text-ink-muted">{label}</dt>
						<dd className="font-mono text-ink">
							{formatNumber(npv, "price")}{" "}
							<span className="text-ink-muted">
								± {formatNumber(error, "price")}
							</span>
						</dd>
					</div>
				))}
			</dl>
		</div>
	);
}
