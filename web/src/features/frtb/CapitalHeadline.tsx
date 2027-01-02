import type { FrtbCapital, FrtbResponse, FrtbTextCheck } from "@/shared/api";
import { formatDate, formatDuration, formatFixed } from "@/shared/format";
import { Badge, Card, PanelHeader } from "@/shared/ui";
import { EVIDENCE_ID } from "./EvidencePanel";
import { SourceLink } from "./SourceLink";
import { inForce, usd } from "./format";

/** The total under the chosen text, and the three charges it is the sum of. */
export function CapitalHeadline({
	capital: c,
	data,
	check,
}: {
	capital: FrtbCapital;
	data: FrtbResponse;
	check?: FrtbTextCheck;
}) {
	return (
		<Card className="flex min-w-0 flex-col p-0">
			<PanelHeader label={`Capital · ${data.currency}`}>
				{formatDate(data.as_of)} · {formatDuration(data.compute_ms)}
			</PanelHeader>
			<div className="flex flex-col gap-4 p-4">
				<p className="font-mono text-xl font-semibold text-accent">
					{usd(c.total)}
				</p>
				<dl className="grid grid-cols-[minmax(0,1fr)_auto] gap-x-4 gap-y-2 text-sm">
					<Charge
						name="Sensitivities-based method"
						hint="What large moves of the markets would cost."
						note={
							c.multiplier === 1
								? undefined
								: `after a multiplier of ${formatFixed(c.multiplier, 1)}`
						}
						value={c.sensitivities}
					/>
					<Charge
						name="Default risk charge"
						hint="What is lost if the issuers default at once."
						value={c.default_risk}
					/>
					<Charge
						name="Residual risk add-on"
						hint="A supplement for exotic products: none here."
						value={c.residual_risk}
					/>
				</dl>
				<p className="text-xs leading-relaxed text-ink-muted">
					{check ? <SourceLink url={check.url}>{c.text}</SourceLink> : c.text}.
					{inForce(c)}
				</p>
				{check && (
					<div className="flex flex-col items-start gap-1.5 border-t border-hairline pt-4">
						<Badge>
							{check.compared
								? "Compared with banks"
								: "Not compared with banks"}
						</Badge>
						<p className="text-xs leading-relaxed text-ink-secondary">
							{check.statement}{" "}
							<a
								href={`#${EVIDENCE_ID}`}
								className="text-accent underline-offset-2 hover:underline"
							>
								How far to trust it
							</a>
						</p>
					</div>
				)}
			</div>
		</Card>
	);
}

function Charge({
	name,
	hint,
	note,
	value,
}: {
	name: string;
	hint: string;
	note?: string;
	value: number;
}) {
	return (
		<>
			<dt className="text-ink-secondary">
				{name}
				{note && <span className="text-xs text-ink-muted"> {note}</span>}
				<span className="block text-xs text-ink-muted">{hint}</span>
			</dt>
			<dd className="text-right font-mono text-ink">{usd(value)}</dd>
		</>
	);
}
