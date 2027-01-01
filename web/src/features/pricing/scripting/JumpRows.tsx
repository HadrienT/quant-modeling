import type { ReactNode } from "react";
import type { Schemas } from "@/shared/api";
import { formatNumber } from "@/shared/format";
import { JUMP_ROWS, type JumpModel } from "./jumpParameters";

type Fit = Schemas["JumpFit"];

function Row({ label, children }: { label: string; children: ReactNode }) {
	return (
		<>
			<dt className="text-ink-muted">{label}</dt>
			<dd className="min-w-0 text-ink">{children}</dd>
		</>
	);
}

/** A parameter as it reads: a variance with its vol, a vol and a log-return
 * in %, a Kou rate with the mean jump it stands for. */
function show(name: string, v: number): string {
	if (name === "v0" || name === "theta")
		return `${formatNumber(v, "greek")} (${formatNumber(Math.sqrt(v), "vol")} vol)`;
	if (name === "sigma" || name === "jump_mean" || name === "jump_vol")
		return formatNumber(v, "vol");
	if (name === "jump_prob_up") return formatNumber(v, "rate");
	if (name === "jump_eta_up" || name === "jump_eta_down")
		return `${formatNumber(v, "plain")} (mean ${name === "jump_eta_up" ? "+" : "−"}${formatNumber(1 / v, "vol")})`;
	return formatNumber(v, "greek");
}

/** The columns of the profile: the jumps' own parameters. */
const COLUMNS: Record<string, string> = {
	jump_intensity: "Jumps a year",
	jump_mean: "Mean",
	jump_vol: "Spread",
	jump_prob_up: "Up share",
	jump_eta_up: "η₁",
	jump_eta_down: "η₂",
};

/** The fit with the intensity held at several values. The vanillas hardly
 * tell them apart: what moves between these lines is model risk. */
function Profile({ profile }: { profile: Fit["profile"] }) {
	const names = (profile[0]?.parameters ?? [])
		.map((p) => p.name)
		.filter((n) => n in COLUMNS);
	return (
		<>
			<p className="text-ink-secondary">
				The other parameters refitted with the number of jumps a year held:
				where the error hardly moves, the vanillas do not settle the jumps.
			</p>
			<div className="mt-1 overflow-x-auto">
				<table className="font-mono">
					<thead>
						<tr className="text-ink-muted">
							{names.map((n) => (
								<th key={n} className="py-1 pr-4 text-right font-normal">
									{COLUMNS[n]}
								</th>
							))}
							<th className="py-1 text-right font-normal">RMSE</th>
						</tr>
					</thead>
					<tbody>
						{profile.map((point) => {
							const at = Object.fromEntries(
								point.parameters.map((p) => [p.name, p.value]),
							);
							return (
								<tr
									key={at.jump_intensity}
									className="border-t border-hairline"
								>
									{names.map((n) => (
										<td key={n} className="py-1 pr-4 text-right">
											{n === "jump_mean" || n === "jump_vol"
												? formatNumber(at[n]!, "vol")
												: formatNumber(at[n]!, "plain")}
										</td>
									))}
									<td className="py-1 text-right">
										{formatNumber(point.iv_rmse, "vol")}
									</td>
								</tr>
							);
						})}
					</tbody>
				</table>
			</div>
		</>
	);
}

/** The calibration of a model with jumps (Bates, Merton, Kou): every
 * parameter, the fit's implied-vol error, and how firmly the market sets
 * the jumps. */
export function JumpRows({ model, fit }: { model: JumpModel; fit: Fit }) {
	const values = Object.fromEntries(
		fit.parameters.map((p) => [p.name, p.value]),
	);
	return (
		<>
			{JUMP_ROWS[model].map(([name, label]) => (
				<Row key={name} label={label}>
					<span className="font-mono">{show(name, values[name]!)}</span>
				</Row>
			))}
			<Row label="Fit to the surface">
				<span className="font-mono">
					RMSE {formatNumber(fit.iv_rmse, "vol")}, worst{" "}
					{formatNumber(fit.iv_worst, "vol")}
				</span>{" "}
				of implied vol, over {fit.n_quotes} points on {fit.n_maturities}{" "}
				maturities
				{fit.heston_iv_rmse != null && (
					<>
						; Heston, without jumps,{" "}
						<span className="font-mono">
							{formatNumber(fit.heston_iv_rmse, "vol")}
						</span>
					</>
				)}
			</Row>
			{fit.feller != null && (
				<Row label="Feller (2κθ > ξ²)">
					{fit.feller ? "holds" : "does not hold (variance can reach 0)"}
				</Row>
			)}
			{fit.profile.length > 0 && (
				<Row label="How firm the jumps are">
					<Profile profile={fit.profile} />
				</Row>
			)}
		</>
	);
}
