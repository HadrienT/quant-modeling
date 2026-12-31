import { useId, useState } from "react";
import type { ResearchFamily } from "@/shared/api";
import { formatDate } from "@/shared/format";
import { Button, LabelText, PanelHeader, Select, Skeleton } from "@/shared/ui";
import { ErrorState } from "@/shared/ui/states";
import { CloseFamilyForm, NewFamilyForm } from "./FamilyForms";
import { FamilyTrials } from "./FamilyTrials";
import type { FamilyChoice } from "./useResearchFamily";

type Mode = "new" | "close" | null;

/** Closed families: read-only, their trials still counted and viewable. */
function ClosedFamilies({
	families,
	viewing,
	onView,
}: {
	families: ResearchFamily[];
	viewing: string | null;
	onView: (id: string | null) => void;
}) {
	if (families.length === 0) return null;
	return (
		<details className="text-xs">
			<summary className="cursor-pointer text-ink-secondary hover:text-ink">
				Closed families ({families.length})
			</summary>
			<ul className="mt-2 flex flex-col gap-1">
				{families.map((f) => (
					<li
						key={f.id}
						className="flex flex-wrap items-baseline justify-between gap-x-3 gap-y-1"
					>
						<span className="min-w-0 text-ink-secondary">
							<span className="text-ink">{f.name}</span> · closed{" "}
							{formatDate(f.closed_at)}
							{f.close_reason ? ` · ${f.close_reason}` : ""} ·{" "}
							<span className="font-mono">{f.trials}</span> trials
						</span>
						<Button
							size="sm"
							variant="ghost"
							onClick={() => onView(viewing === f.id ? null : f.id)}
						>
							{viewing === f.id ? "Hide trials" : "View trials"}
						</Button>
					</li>
				))}
			</ul>
		</details>
	);
}

/**
 * The research family the page's runs are recorded in (issue 736, trial
 * ledger of issue 623). A signed-in account always runs in one: its default
 * family, opened by the API, or another the user opened and picked. Every
 * run asked for, failed ones included, is a row of the family; the Full
 * report and the Overfitting tab then correct for them.
 */
export function FamilyPanel({ choice }: { choice: FamilyChoice }) {
	const selectId = useId();
	const [mode, setMode] = useState<Mode>(null);
	const [viewing, setViewing] = useState<string | null>(null);
	const { current, families } = choice;
	if (!choice.signedIn) return null;

	const open = families.filter((f) => !f.closed);
	if (current && !open.some((f) => f.id === current.id)) open.push(current);
	const closed = families.filter((f) => f.closed);
	const shown = families.find((f) => f.id === viewing) ?? null;

	return (
		<section
			aria-label="Research family"
			className="flex flex-col rounded-md border border-hairline bg-surface"
		>
			<PanelHeader label="Research family">
				{current && (
					<span>
						{current.trials} trials · {current.failed} failed
					</span>
				)}
			</PanelHeader>
			<div className="flex flex-col gap-3 p-4">
				{choice.error ? (
					<ErrorState error={choice.error} onRetry={choice.retry} />
				) : !current ? (
					<Skeleton className="h-control w-full" />
				) : (
					<>
						<div className="flex flex-col gap-3 md:flex-row md:items-end">
							<div className="flex min-w-0 flex-col gap-1 md:w-80">
								<label htmlFor={selectId}>
									<LabelText>Runs are recorded in</LabelText>
								</label>
								<Select
									id={selectId}
									className="w-full"
									value={current.id}
									onChange={(e) => {
										choice.pick(e.target.value);
										setMode(null);
									}}
								>
									{open.map((f) => (
										<option key={f.id} value={f.id}>
											{f.default ? `${f.name} (default)` : f.name}
										</option>
									))}
								</Select>
							</div>
							<div className="flex flex-wrap gap-2">
								<Button
									variant="secondary"
									onClick={() => setMode(mode === "new" ? null : "new")}
								>
									New family
								</Button>
								<Button
									variant="secondary"
									onClick={() => setMode(mode === "close" ? null : "close")}
								>
									Close
								</Button>
								<Button
									variant="ghost"
									aria-expanded={viewing === current.id}
									onClick={() =>
										setViewing(viewing === current.id ? null : current.id)
									}
								>
									{viewing === current.id ? "Hide trials" : "Trials"}
								</Button>
							</div>
						</div>
						<p className="text-xs text-ink-secondary">
							{current.question && (
								<span className="text-ink">{current.question} </span>
							)}
							Run backtest, the Overfitting tab's grid, a script and an option
							strategy you run each add their trials to this family's ledger,
							failed runs included, and none is ever removed. Opening a link, a
							tab or another family adds none. The Full report and the
							Overfitting tab correct for the family's trials.
						</p>
						{mode === "new" && (
							<NewFamilyForm
								onCancel={() => setMode(null)}
								onOpened={(f) => {
									choice.pick(f.id);
									setMode(null);
								}}
							/>
						)}
						{mode === "close" && (
							<CloseFamilyForm
								family={current}
								onCancel={() => setMode(null)}
								onClosed={() => setMode(null)}
							/>
						)}
						{shown && <FamilyTrials family={shown} />}
						<ClosedFamilies
							families={closed}
							viewing={viewing}
							onView={setViewing}
						/>
					</>
				)}
			</div>
		</section>
	);
}
