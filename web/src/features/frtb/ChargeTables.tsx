import type { FrtbCapital } from "@/shared/api";
import { formatFixed } from "@/shared/format";
import { DataTable } from "./DataTable";
import { RISK_CLASS, usd, words } from "./format";

/** Delta, vega and curvature of each risk class, in the binding scenario. */
export function ClassTable({ capital: c }: { capital: FrtbCapital }) {
	const rows = c.classes.filter((k) => k.delta || k.vega || k.curvature);
	const sum = (f: (k: FrtbCapital["classes"][number]) => number) =>
		c.classes.reduce((total, k) => total + f(k), 0);
	const total = c.scenarios.find((s) => s.scenario === c.binding_scenario);
	const binding = c.binding_scenario.toLowerCase();
	return (
		<DataTable
			label="Sensitivities, by risk class"
			summary={`${binding} correlations`}
			head={["Risk class", "Delta", "Vega", "Curvature", "Sum"]}
			rows={rows.map((k) => ({
				key: k.risk_class,
				cells: [
					RISK_CLASS[k.risk_class] ?? words(k.risk_class),
					usd(k.delta),
					usd(k.vega),
					usd(k.curvature),
					usd(k.delta + k.vega + k.curvature),
				],
			}))}
			total={[
				"Total",
				usd(sum((k) => k.delta)),
				usd(sum((k) => k.vega)),
				usd(sum((k) => k.curvature)),
				usd(total?.total ?? 0),
			]}
			note={
				<>
					Delta is the exposure to the quotes, vega to their volatility, and
					curvature what an option loses in a large move beyond its delta. The
					classes add up: no text lets one offset another. The sum is made under
					three sets of correlations and the largest is kept:{" "}
					{c.scenarios
						.map((s) => `${s.scenario.toLowerCase()} ${usd(s.total)}`)
						.join(", ")}
					.
					{c.multiplier !== 1 &&
						` This text then multiplies it by ${formatFixed(c.multiplier, 1)}.`}
				</>
			}
		/>
	);
}

/** The default risk charge, bucket by bucket. */
export function DefaultRiskTable({ capital: c }: { capital: FrtbCapital }) {
	return (
		<DataTable
			label="Default risk"
			summary="USD"
			head={["Bucket", "Net long", "Net short", "Hedge benefit", "Charge"]}
			rows={
				c.default_buckets.length
					? c.default_buckets.map((b) => ({
							key: b.bucket,
							cells: [
								words(b.bucket),
								usd(b.net_long),
								usd(b.net_short),
								formatFixed(b.hedge_benefit_ratio, 3),
								usd(b.requirement),
							],
						}))
					: [{ key: "none", cells: ["No issuer", "0", "0", "—", "0"] }]
			}
			note="Net long and net short are the losses and the gains if every issuer defaulted, before the weights of their ratings. A position and its hedge on the same issuer are netted first. The hedge benefit ratio is the share of the gains left that reduces the charge."
		/>
	);
}
