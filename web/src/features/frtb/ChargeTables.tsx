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
			intro="Where the first charge comes from. Delta: the charge for moves in rates, spreads, prices or currencies. Vega: for moves in volatility. Curvature: for what options lose in a large shock beyond their delta. A hedge offsets a position only in part, and the classes add up."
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
					The largest of three totals is kept:{" "}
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
			intro="The second charge: what would be lost if the issuers defaulted suddenly. Net long is that loss and net short the gain, before the weights set by the ratings."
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
			note="The hedge benefit is the share of the net short that reduces the charge."
		/>
	);
}
