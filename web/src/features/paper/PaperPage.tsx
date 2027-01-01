import { type ReactNode, useMemo } from "react";
import { type PaperPortfolios, usePaperPortfolios } from "@/shared/api";
import { formatDateTime, formatRelative } from "@/shared/format";
import { useMe, useSessionActions } from "@/shared/session";
import { Button } from "@/shared/ui";
import { EmptyState, ErrorState, TableSkeleton } from "@/shared/ui/states";
import { GrowthChart } from "@/shared/viz";
import { PortfolioPanel } from "./PortfolioPanel";

/**
 * The strategies on the paper account, each with its own portfolio, as
 * quant-trading last wrote them (issue 1075). Reached from the avatar menu,
 * administrators only: the API refuses anyone else.
 */
export default function PaperPage() {
	const me = useMe();
	const { setDialogOpen } = useSessionActions();
	const isAdmin = me.data?.is_admin === true;
	const paper = usePaperPortfolios(isAdmin);

	if (me.isPending) return null;
	if (!isAdmin) {
		const signedIn = Boolean(me.data?.username);
		return (
			<div className="mx-auto max-w-lg py-12">
				<EmptyState
					kind={signedIn ? "no-results" : "sign-in"}
					title={signedIn ? "Administrators only" : "Sign in"}
					description="The paper portfolios are for administrators."
					action={
						signedIn ? undefined : (
							<Button size="sm" onClick={() => setDialogOpen(true)}>
								Sign in
							</Button>
						)
					}
				/>
			</div>
		);
	}

	return (
		<div className="mx-auto flex w-full max-w-page flex-col gap-6">
			<div>
				<h1 className="text-xl font-semibold text-ink">Paper trading</h1>
				<p className="text-sm text-ink-secondary">
					One portfolio per strategy on the paper account. Simulated executions:
					their costs are not those of a real market.
				</p>
			</div>
			{paper.isPending && <TableSkeleton />}
			{paper.error && (
				<ErrorState error={paper.error} onRetry={() => void paper.refetch()} />
			)}
			{paper.data && <Portfolios data={paper.data} />}
		</div>
	);
}

function Portfolios({ data }: { data: PaperPortfolios }) {
	const byHand = Object.entries(data.by_hand);
	return (
		<>
			<p className="font-mono text-xs text-ink-secondary">
				{data.marked_at
					? `Prices of ${formatDateTime(data.marked_at)}, ${formatRelative(data.marked_at)}`
					: "No price recorded yet"}
			</p>
			{data.trading_stopped && (
				<Notice>
					The kill switch is triggered: no strategy trades until it is re-armed
					by hand.
				</Notice>
			)}
			{data.gaps.length > 0 && (
				<Notice>
					The portfolios do not add up to the account, so nothing trades:{" "}
					{data.gaps.join("; ")}
				</Notice>
			)}
			<div className="grid grid-cols-1 gap-4 lg:grid-cols-2">
				{data.portfolios.map((p) => (
					<PortfolioPanel key={p.name} portfolio={p} currency={data.currency} />
				))}
			</div>
			<History data={data} />
			{byHand.length > 0 && (
				<p className="text-xs text-ink-secondary">
					Held by orders sent by hand, in no portfolio:{" "}
					<span className="font-mono">
						{byHand.map(([k, q]) => `${q} ${k}`).join(", ")}
					</span>
				</p>
			)}
		</>
	);
}

/** Profit since the start at each close, every strategy on one scale. */
function History({ data }: { data: PaperPortfolios }) {
	const { dates, series } = useMemo(() => {
		const all = new Set(
			data.portfolios.flatMap((p) => p.closes.map((c) => c.date)),
		);
		const days = [...all].sort();
		return {
			dates: days,
			series: data.portfolios.map((p) => {
				const at = new Map(p.closes.map((c) => [c.date, c.value]));
				return {
					label: p.name,
					values: days.map((d) => {
						const v = at.get(d);
						return v === undefined ? null : v - p.capital;
					}),
				};
			}),
		};
	}, [data]);
	if (dates.length < 2)
		return (
			<p className="text-xs text-ink-secondary">
				The curve of each strategy starts after two closes.
			</p>
		);
	return (
		<GrowthChart
			title="Profit since the start"
			subtitle={`at each close, ${data.currency}`}
			dates={dates}
			series={series}
			yLabel={data.currency}
			height={300}
		/>
	);
}

function Notice({ children }: { children: ReactNode }) {
	return (
		<p
			role="alert"
			className="rounded-md border border-critical bg-surface px-4 py-3 text-sm wrap-anywhere text-ink"
		>
			{children}
		</p>
	);
}
