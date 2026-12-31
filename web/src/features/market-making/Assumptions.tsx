import type { MakerStatus } from "@/shared/api";
import { formatFixed } from "@/shared/format";
import { Card, PanelHeader } from "@/shared/ui";

/** What the result assumes, in plain sight: it is worth no more than this. */
export function Assumptions({
	settings,
}: {
	settings: NonNullable<MakerStatus["settings"]>;
}) {
	const rows: [string, string][] = [
		[
			"The fills are simulated",
			"No order is sent. An order is filled when a recorded trade would have reached it, after what was ahead of it in the queue.",
		],
		[
			"Nobody reacts to it",
			"The recorded market goes on as if its orders did not exist. A real quote would change what the others do, most often against it.",
		],
		[
			"Latency",
			`An order reaches the market ${settings.latency_ms} ms after the decision, always. A real delay varies, and grows when the market moves.`,
		],
		[
			"The limit is not a hard one",
			`It sends no order that would take it beyond ±${settings.inventory_limit} BTC, but orders already on their way can still be filled: in a sharp move it goes over, up to twice the limit on the days studied.`,
		],
		[
			"Fees",
			`${formatFixed(100 * settings.maker_fee, 2)} % of each trade, the rate of an account with little volume. The quotes ignore it: with it, no quote near the market could pay.`,
		],
		[
			"One market",
			"One pair on one exchange, with no hedge elsewhere. A real market maker would cover its position on a deeper market.",
		],
		[
			"One day starts flat",
			"The position goes back to zero at midnight UTC, at the mid and at no cost.",
		],
	];
	return (
		<Card className="p-0">
			<PanelHeader label="What this assumes" />
			<dl className="grid grid-cols-1 gap-x-8 gap-y-4 p-4 md:grid-cols-2 xl:grid-cols-3">
				{rows.map(([name, text]) => (
					<div key={name} className="flex flex-col gap-1">
						<dt className="text-sm font-medium text-ink">{name}</dt>
						<dd className="text-sm leading-relaxed text-ink-secondary">
							{text}
						</dd>
					</div>
				))}
			</dl>
		</Card>
	);
}
