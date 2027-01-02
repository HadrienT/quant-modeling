import type { FrtbPortfolios } from "@/shared/api";
import { Badge, Card, PanelHeader } from "@/shared/ui";

export const TRUST_ID = "frtb-trust";

/**
 * Where the figures come from and how far they were checked: one row per
 * check, with what it found and what it cannot show, then the texts. Served
 * with the portfolios, so it is there even when a capital is not.
 */
export function TrustPanel({ info }: { info: FrtbPortfolios }) {
	return (
		<Card
			id={TRUST_ID}
			className="flex min-w-0 scroll-mt-20 flex-col p-0"
			role="region"
			aria-label="How far to trust these figures"
		>
			<PanelHeader label="How far to trust these figures" />
			<p className="max-w-prose p-4 text-sm leading-relaxed text-ink">
				{info.verdict}
			</p>
			<dl className="text-sm leading-relaxed">
				{info.checks.map((c) => (
					<div
						key={c.what}
						className="grid grid-cols-1 gap-x-6 gap-y-2 border-t border-hairline px-4 py-3 lg:grid-cols-3"
					>
						<dt className="flex min-w-0 flex-col items-start gap-1">
							<span className="font-medium text-ink">{c.what}</span>
							<span className="text-xs text-ink-muted">
								Against: {c.against}
							</span>
							<Badge>Rule sets: {c.covers}</Badge>
						</dt>
						<dd className="min-w-0 text-ink">{c.result}</dd>
						<dd className="min-w-0 text-ink-secondary">
							<span className="font-medium">What it leaves open. </span>
							{c.limit}
						</dd>
					</div>
				))}
			</dl>
			<div className="flex flex-col gap-2 border-t border-hairline p-4">
				<h3 className="text-xs font-medium text-ink-secondary">
					Texts and evidence
				</h3>
				<ul className="grid grid-cols-1 gap-x-6 gap-y-2 text-sm sm:grid-cols-2 sm:gap-y-0 lg:grid-cols-3">
					{info.sources.map((s) => (
						<li key={s.url}>
							<a
								className="inline-flex min-h-control-lg items-center text-accent hover:underline sm:min-h-control-sm"
								href={s.url}
								target="_blank"
								rel="noreferrer"
							>
								{s.title}
							</a>
						</li>
					))}
				</ul>
			</div>
		</Card>
	);
}
