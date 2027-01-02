import { useNavigate, useSearch } from "@tanstack/react-router";
import { type DeskReport, useDeskReport } from "@/shared/api";
import { formatDateTime } from "@/shared/format";
import {
	Button,
	Disclaimer,
	Methodology,
	Segmented,
	WarningList,
} from "@/shared/ui";
import { ChartSkeleton, EmptyState, ErrorState } from "@/shared/ui/states";
import { CausesPanel } from "./CausesPanel";
import { DayHeadline } from "./DayHeadline";
import { History } from "./History";
import { NotesPanels } from "./NotesPanels";
import { SessionsTable } from "./SessionsTable";
import { TestPanel } from "./TestPanel";
import { HEDGES, REASONS, sessionDay } from "./causes";

/**
 * The exotic desk's evening report (WP 40): a simulated ladder of
 * autocallables, hedged on real closes, its P&L by cause and what nobody can
 * explain. The day and the hedge live in the URL; without a day, the last one.
 */
export default function DeskPage() {
	const report = useDeskReport();
	return (
		<div className="mx-auto flex w-full max-w-page flex-col gap-4">
			<div className="flex flex-col gap-1">
				<h1 className="text-xl font-semibold text-ink">Exotic desk</h1>
				<p className="text-sm text-ink-secondary">
					A simulated desk sells one autocallable a month on the S&amp;P 500 and
					hedges them on real closes. What it made, why, and what stays
					unexplained.
				</p>
			</div>
			{report.error && !report.data ? (
				<ErrorState
					error={report.error}
					onRetry={() => void report.refetch()}
				/>
			) : report.data ? (
				<Report data={report.data} />
			) : (
				<ChartSkeleton />
			)}
		</div>
	);
}

function Report({ data }: { data: DeskReport }) {
	const search = useSearch({ from: "/desk" });
	const navigate = useNavigate({ from: "/desk" });
	const hedge = search.hedge ?? "vega";
	const book = data.books.find((b) => b.key === hedge) ?? data.books[0]!;
	const date = search.day ?? data.last;
	const day = book.days.find((d) => d.date === date);
	const hole = book.holes.find((h) => h.date === date);
	const show = (d: string) =>
		void navigate({
			search: (s) => ({ ...s, day: d === data.last ? undefined : d }),
		});
	return (
		<>
			<div className="flex flex-wrap items-center justify-between gap-3">
				<p className="font-mono text-xs text-ink-secondary">
					Close of {sessionDay(date)} · report written{" "}
					{formatDateTime(data.written_at)}
				</p>
				<div className="flex flex-wrap items-center gap-2">
					{date !== data.last && (
						<Button
							size="sm"
							variant="secondary"
							onClick={() => show(data.last)}
						>
							Back to the last close
						</Button>
					)}
					<Segmented
						label="Hedge"
						options={(["vega", "spot"] as const).map((k) => ({
							value: k,
							...HEDGES[k],
						}))}
						value={hedge}
						onChange={(h) =>
							void navigate({
								search: (s) => ({ ...s, hedge: h === "vega" ? undefined : h }),
							})
						}
					/>
				</div>
			</div>
			<WarningList
				warnings={
					data.late
						? [`${data.late} The last close here is ${sessionDay(data.last)}.`]
						: []
				}
			/>
			{day ? (
				<>
					<DayHeadline day={day} />
					<div className="grid grid-cols-1 items-start gap-4 lg:grid-cols-2">
						<CausesPanel day={day} />
						<TestPanel book={book} />
					</div>
				</>
			) : (
				<>
					<EmptyState
						kind="no-results"
						title={`No P&L on ${sessionDay(date)}`}
						description={
							hole
								? `That day, ${REASONS[hole.reason]}. Nothing is put in its place.`
								: "This day is not among the sessions shown."
						}
					/>
					<TestPanel book={book} />
				</>
			)}
			<History book={book} />
			<SessionsTable book={book} selected={date} onSelect={show} />
			<NotesPanels data={data} />
			<Methodology id="desk-methodology" sections={data.methodology} />
			<Disclaimer />
		</>
	);
}
