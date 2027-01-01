import type { CsaTerms, NettingSet } from "@/shared/api";
import { DEFAULT_CSA } from "@/shared/portfolio";

/**
 * The agreements a netting set usually has. The name is a label: the
 * collateral terms are what the xVA reads, so a choice sets both and they
 * cannot contradict each other.
 */
export type Agreement = {
	/** saved with the netting set, and shown on its card */
	name: string;
	/** in the menu: short enough for a phone */
	label: string;
	csa: CsaTerms | null;
	help: string;
};

/** A threshold to start from, in currency units: to be edited, not a norm. */
const THRESHOLD = 1_000_000;

export const AGREEMENTS: Agreement[] = [
	{
		name: "ISDA, uncollateralised",
		label: "ISDA, no collateral",
		csa: null,
		help: "Trades net into one amount if the counterparty defaults, and nobody posts collateral. Usual for a company hedging its business. The highest CVA.",
	},
	{
		name: "ISDA with CSA: variation margin",
		label: "CSA: variation margin",
		csa: DEFAULT_CSA,
		help: "Each day, the side that owes money posts collateral for what the trades are worth. Usual between banks and funds. What is left at risk is the move since the last payment.",
	},
	{
		name: "ISDA with CSA: variation margin above a threshold",
		label: "CSA: margin above a threshold",
		csa: {
			...DEFAULT_CSA,
			threshold_counterparty: THRESHOLD,
			threshold_bank: THRESHOLD,
		},
		help: "The same, but collateral is posted only for the part above an agreed amount, the threshold. What is below stays at risk.",
	},
	{
		name: "ISDA with CSA: variation and initial margin",
		label: "CSA: variation + initial margin",
		csa: { ...DEFAULT_CSA, initial_margin: true },
		help: "Each side also posts an extra buffer, which covers the move after a default. Required between large financial firms. The lowest CVA, at the price of funding the margin.",
	},
];

export const OTHER_HELP =
	"Type your own name. It is only a label: the collateral terms below are what the xVA is computed on.";

/**
 * The usual agreement a saved netting set has: same name, same kind of
 * collateral. Undefined for a name of the reader's own, or for a name its
 * collateral contradicts: it is then shown as saved, under "Other".
 */
export function agreementOf(n: NettingSet): Agreement | undefined {
	return AGREEMENTS.find(
		(a) =>
			a.name === n.name &&
			!a.csa === !n.csa &&
			!!a.csa?.initial_margin === !!n.csa?.initial_margin,
	);
}
