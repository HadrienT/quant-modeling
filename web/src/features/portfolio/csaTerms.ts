import type { CsaTerms } from "@/shared/api";

/** The amounts and the period of a collateral agreement. */
export const CSA_FIELDS: [keyof CsaTerms & string, string][] = [
	["threshold_counterparty", "Threshold, counterparty"],
	["threshold_bank", "Threshold, bank"],
	["minimum_transfer_amount", "Minimum transfer amount"],
	["margin_period_of_risk_days", "Margin period of risk (business days)"],
];
