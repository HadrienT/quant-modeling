import type { FrtbEvidence } from "@/shared/api";
import { Card, PanelHeader, SectionLabel } from "@/shared/ui";
import { SourceLink } from "./SourceLink";

export const EVIDENCE_ID = "frtb-evidence";

/** What each comparison of the calculation found, and what none of them shows. */
export function EvidencePanel({ evidence }: { evidence: FrtbEvidence }) {
	return (
		<section
			id={EVIDENCE_ID}
			aria-label="How far to trust these figures"
			className="scroll-mt-16"
		>
			<Card className="flex min-w-0 flex-col p-0">
				<PanelHeader label="How far to trust these figures" />
				<dl>
					{evidence.checks.map((c) => (
						<div
							key={c.question}
							className="grid grid-cols-1 gap-x-6 gap-y-1 border-b border-hairline p-4 md:grid-cols-2"
						>
							<dt className="flex flex-col gap-1">
								<span className="text-sm text-ink-secondary">{c.question}</span>
								<span className="text-sm font-semibold text-ink">
									{c.result}
								</span>
							</dt>
							<dd className="flex flex-col gap-1 text-sm leading-relaxed text-ink-secondary">
								{c.detail}
								<SourceLink url={c.url}>{c.source}</SourceLink>
							</dd>
						</div>
					))}
				</dl>
				<div className="flex flex-col gap-2 p-4">
					<SectionLabel>What this does not prove</SectionLabel>
					<ul className="flex list-disc flex-col gap-1 pl-4 text-sm leading-relaxed text-ink-secondary">
						{evidence.limits.map((l) => (
							<li key={l}>{l}</li>
						))}
					</ul>
				</div>
			</Card>
		</section>
	);
}
