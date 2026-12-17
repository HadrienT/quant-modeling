import type { PricingResult } from "@/shared/api";
import { Uncertainty } from "@/shared/ui/density";

export type SecondOrderBlock = NonNullable<PricingResult["second_order"]>;

/** An underlying's name from its spot label: "spot[i]" is the i-th ticker. */
function assetName(label: string, names: string[]): string {
	const m = /^spot\[(\d+)\]$/.exec(label);
	const i = m ? Number(m[1]) : 0;
	return names[i] ?? (m ? `spot(${i})` : "Spot");
}

/** A value within two standard errors of zero: noise, said so. */
function Cell({ value, error }: { value: number; error: number }) {
	return (
		<td className="px-2 py-1 text-right whitespace-nowrap">
			<Uncertainty value={value} stdError={error} magnitude="greek" />
			{Math.abs(value) <= 2 * error && (
				<span className="ml-1 text-2xs text-ink-muted">n.s.</span>
			)}
		</td>
	);
}

const label =
	"py-1 font-mono text-2xs font-normal tracking-wide text-ink-muted uppercase";
const head = `${label} whitespace-nowrap`;

/**
 * The second order of a product on several underlyings (issue 696): the
 * gamma matrix d²V / dS_i dS_j, diagonal and cross terms, then each asset's
 * vanna and volga against its own vol (or a parallel shift of its own
 * local-vol grid). Central differences of the adjoint's first-order risks,
 * each with its standard error; a cross term is the mean of its two
 * estimates, so the matrix is symmetric.
 */
export function GammaMatrix({
	block,
	names,
}: {
	block: SecondOrderBlock;
	names: string[];
}) {
	const assets = block.labels.map((l) => assetName(l, names));
	const vanna = block.vanna ?? null;
	const volga = block.volga ?? null;
	return (
		<div aria-label="Gamma matrix" className="flex flex-col gap-3">
			<h3 className={label}>
				Second order · gamma matrix,{" "}
				<span className="normal-case">d²V / dS_i dS_j</span>, per 1.00 of each
				spot
			</h3>
			<div className="overflow-x-auto">
				<table className="text-sm">
					<thead>
						<tr className="text-left">
							<th className={`${head} pr-2`} scope="col">
								<span className="sr-only">Underlying</span>
							</th>
							{assets.map((a) => (
								<th key={a} scope="col" className={`${head} px-2 text-right`}>
									{a}
								</th>
							))}
						</tr>
					</thead>
					<tbody>
						{assets.map((a, i) => (
							<tr key={a} className="border-t border-hairline">
								<th
									scope="row"
									className="sticky left-0 bg-surface py-1 pr-2 text-left font-normal text-ink"
								>
									{a}
								</th>
								{assets.map((b, j) => (
									<Cell
										key={b}
										value={block.gamma[i]![j]!}
										error={block.gamma_std_error[i]![j]!}
									/>
								))}
							</tr>
						))}
					</tbody>
				</table>
			</div>
			{vanna && volga && (
				<h3 className={label}>
					Second order · each asset, against its own vol
				</h3>
			)}
			{vanna && volga && (
				<div className="overflow-x-auto">
					<table className="text-sm">
						<thead>
							<tr className="text-left">
								<th className={`${head} pr-2`} scope="col">
									<span className="sr-only">Underlying</span>
								</th>
								<th scope="col" className={`${head} px-2 text-right`}>
									Vanna
								</th>
								<th scope="col" className={`${head} px-2 text-right`}>
									Volga
								</th>
							</tr>
						</thead>
						<tbody>
							{assets.map((a, i) => (
								<tr key={a} className="border-t border-hairline">
									<th
										scope="row"
										className="sticky left-0 bg-surface py-1 pr-2 text-left font-normal text-ink"
									>
										{a}
									</th>
									<Cell
										value={vanna[i]!}
										error={block.vanna_std_error?.[i] ?? 0}
									/>
									<Cell
										value={volga[i]!}
										error={block.volga_std_error?.[i] ?? 0}
									/>
								</tr>
							))}
						</tbody>
					</table>
				</div>
			)}
			<p className="text-2xs text-ink-muted">
				Gamma: d delta_i / d spot_j, per 1.00 of each spot; a cross term is the
				mean of its two estimates (bump i read on delta j, bump j on delta i).
				{vanna &&
					" Vanna: d vega_i / d spot_i; volga: d vega_i / d vol_i, against the asset's own vol (or a parallel shift of its own local-vol surface), per 1.00 of vol (÷100 for one vol point)."}{" "}
				n.s.: within two standard errors of zero.
			</p>
		</div>
	);
}
