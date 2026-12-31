import type { MakerAccount } from "@/shared/api";
import { formatNumber } from "@/shared/format";
import { Metric, MetricRow } from "@/shared/ui";
import { coins, wholeDollars } from "./format";

/** The account of a day: the net result first, then what it is made of. */
export function ResultPanel({
	account,
	when,
}: {
	account: MakerAccount;
	when: string;
}) {
	return (
		<MetricRow className="grid-cols-2 lg:grid-cols-6 xl:grid-cols-6">
			<Metric
				className="col-span-2 sm:col-span-1"
				label="Net result"
				value={<span className="text-accent">{wholeDollars(account.net)}</span>}
				footnote={when}
			/>
			<Metric
				label="Before fees"
				value={wholeDollars(account.gross)}
				footnote="spread + inventory"
			/>
			<Metric
				label="Spread captured"
				value={wholeDollars(account.spread)}
				footnote={`${formatNumber(account.fills, "integer")} fills`}
			/>
			<Metric
				label="Inventory"
				value={wholeDollars(account.inventory)}
				footnote="price moves on what it held"
			/>
			<Metric
				label="Fees"
				value={wholeDollars(-account.fees)}
				footnote="a small account's rate"
			/>
			<Metric
				label="Position"
				value={coins(account.position)}
				unit="BTC"
				footnote="valued at the mid"
			/>
		</MetricRow>
	);
}
