import type { FrtbCapital, FrtbRulesId } from "@/shared/api";
import { formatFixed } from "@/shared/format";
import { DataTable } from "./DataTable";
import { usd } from "./format";

/** The gap to Basel, in percent of Basel's total. */
function gap(c: FrtbCapital, basel: FrtbCapital | undefined): string {
	if (!basel || c.rules === "BASEL" || basel.total === 0) return "";
	const text = formatFixed(100 * Math.abs(c.total / basel.total - 1), 1);
	if (text === "0.0") return "0.0%";
	return `${c.total > basel.total ? "+" : "−"}${text}%`;
}

/** The same portfolio under every text, side by side. */
export function RuleSetTable({
	capital,
	selected,
}: {
	capital: FrtbCapital[];
	selected: FrtbRulesId;
}) {
	const basel = capital.find((c) => c.rules === "BASEL");
	return (
		<DataTable
			label="Five rule sets"
			summary="USD"
			head={["Rule set", "Total", "Sensitivities", "Default", "Gap to Basel"]}
			rows={capital.map((c) => ({
				key: c.rules,
				selected: c.rules === selected,
				cells: [
					c.label,
					usd(c.total),
					usd(c.sensitivities),
					usd(c.default_risk),
					gap(c, basel),
				],
			}))}
			note="The same trades under each text. A plus means that the text asks for more capital than Basel, the international standard the others start from."
		/>
	);
}
