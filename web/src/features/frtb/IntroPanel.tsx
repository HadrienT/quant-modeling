import { Card, PanelHeader } from "@/shared/ui";

const POINTS = [
	[
		"The question",
		"Markets can move sharply, and a borrower can default. Regulators make a bank hold enough capital of its own to absorb the loss. This page computes how much, for a small made-up portfolio. It is neither a price nor a forecast of the loss.",
	],
	[
		"What to choose",
		"A portfolio, then a rule set. The trades stay the same from one rule set to the next, only the rules change: that is what the comparison shows.",
	],
	[
		"The idea to keep",
		"A hedge counts only in part. Two opposite positions do not cancel unless they depend on exactly the same quote, because the rules assume that two close quotes can part in a crisis.",
	],
];

/** What the page answers, for a reader who has never met the rule. */
export function IntroPanel() {
	return (
		<Card className="flex min-w-0 flex-col p-0">
			<PanelHeader label="In plain words" />
			<dl className="grid grid-cols-1 gap-4 p-4 md:grid-cols-3">
				{POINTS.map(([title, text]) => (
					<div key={title} className="flex flex-col gap-1">
						<dt className="text-sm font-semibold text-ink">{title}</dt>
						<dd className="text-sm leading-relaxed text-ink-secondary">
							{text}
						</dd>
					</div>
				))}
			</dl>
		</Card>
	);
}
