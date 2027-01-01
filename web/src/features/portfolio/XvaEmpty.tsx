import { Link } from "@tanstack/react-router";
import type { Portfolio } from "@/shared/api";
import { netQuantities } from "@/shared/portfolio";
import { useNavPages } from "@/shared/session";
import { Button } from "@/shared/ui";

/**
 * The xVA tab of a portfolio with no open trade under a netting set: why
 * there is nothing to compute, and the next step. Shares alone need a
 * derivative first; derivatives facing no one need a counterparty.
 */
export function XvaEmpty({
	pf,
	readOnly,
	onOpenCounterparties,
}: {
	pf: Portfolio;
	readOnly: boolean;
	onOpenCounterparties: () => void;
}) {
	const { isShown } = useNavPages();
	const held = netQuantities(pf.transactions ?? []);
	const open = (pf.instruments ?? []).filter(
		(i) => i.spec.kind !== "equity" && (held.get(i.id) ?? 0) !== 0,
	).length;
	const why =
		open === 0
			? "xVA is computed on derivatives traded over the counter, and this portfolio holds none: a listed share faces no counterparty."
			: `This portfolio holds ${open} open derivative${open > 1 ? "s" : ""}, but none faces a counterparty.`;
	const next = readOnly
		? "This demo is read-only: copy it to your portfolios to add what is missing."
		: open === 0
			? "Create a counterparty in the Counterparties tab, then book a library product or a rate or FX trade under one of its netting sets."
			: "In the Counterparties tab, create a counterparty or add the examples, then choose the netting set of each derivative in the table at the bottom.";

	return (
		<div className="flex max-w-3xl flex-col items-start gap-3 text-sm leading-relaxed text-ink-secondary">
			<p>
				{why} {next}
				{isShown("/xva") && (
					<>
						{" "}
						To see the adjustments first on preset netting sets, open the{" "}
						<Link to="/xva" className="text-accent hover:underline">
							xVA page
						</Link>
						.
					</>
				)}
			</p>
			{!readOnly && (
				<Button size="sm" onClick={onOpenCounterparties}>
					Open Counterparties
				</Button>
			)}
		</div>
	);
}
