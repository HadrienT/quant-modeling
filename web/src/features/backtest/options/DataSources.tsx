import type { BacktestOptions } from "@/shared/api";
import { formatDate, formatSigned } from "@/shared/format";
import { SOURCES } from "./form";

/**
 * Whose quotes a run read, and, when it went from one source to the next, what
 * that did to the contract it held: the same day read on both, so the market's
 * move is not in the figure.
 */
export function DataSources({ data }: { data: BacktestOptions["data"] }) {
	return (
		<div className="flex flex-col gap-1">
			<ul>
				{data.sources.map(({ source, first, last }) => (
					<li key={first}>
						<span className="font-mono">
							{formatDate(first)} to {formatDate(last)}
						</span>
						: {SOURCES[source].label}, quotes {SOURCES[source].quotes}
					</li>
				))}
			</ul>
			{data.sources.slice(1).map(({ first, mark_change: change }) => (
				<p key={first} className="text-ink-secondary">
					{change == null
						? `The source of the quotes changes on ${formatDate(first)}. Its effect on the equity is not measured: no option was held through it, or one of the two has no quote of it.`
						: `The source of the quotes changes on ${formatDate(first)}: this changed the value of the option held by ${formatSigned(change, "integer")} USD, apart from the market's own move. What it is settled at does not depend on the source.`}
				</p>
			))}
			<span className="font-mono text-2xs break-all text-ink-muted">
				{data.root} · {data.fingerprints.options?.slice(0, 12)}
			</span>
		</div>
	);
}
