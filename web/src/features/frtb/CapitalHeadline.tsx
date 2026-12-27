import type { FrtbCapital, FrtbResponse } from "@/shared/api";
import { formatDate, formatDuration, formatFixed } from "@/shared/format";
import { Card, PanelHeader } from "@/shared/ui";
import { inForce, usd } from "./format";

/** The total under the chosen text, and the three charges it is the sum of. */
export function CapitalHeadline({
	capital: c,
	data,
}: {
	capital: FrtbCapital;
	data: FrtbResponse;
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
						note={
							c.multiplier === 1
								? undefined
								: `after a multiplier of ${formatFixed(c.multiplier, 1)}`
						}
						value={c.sensitivities}
					/>
					<Charge name="Default risk charge" value={c.default_risk} />
					<Charge name="Residual risk add-on" value={c.residual_risk} />
				</dl>
				<p className="text-xs leading-relaxed text-ink-muted">
					{c.text}. {inForce(c)}.
				</p>
			</div>
		</Card>
	);
}

function Charge({
	name,
	note,
	value,
}: {
	name: string;
	note?: string;
	value: number;
}) {
	return (
		<>
			<dt className="text-ink-secondary">
				{name}
				{note && <span className="text-xs text-ink-muted"> {note}</span>}
			</dt>
			<dd className="text-right font-mono text-ink">{usd(value)}</dd>
		</>
	);
}
