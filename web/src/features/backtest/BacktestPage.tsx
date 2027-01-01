import { useNavigate, useSearch } from "@tanstack/react-router";
import {
	useBacktestStrategy,
	useBacktestUniverse,
	useRunBacktestStrategy,
} from "@/shared/api";
import {
	Disclaimer,
	Segmented,
	Tabs,
	TabsContent,
	TabsList,
	TabsTrigger,
} from "@/shared/ui";
import { ChartSkeleton, ErrorState } from "@/shared/ui/states";
import { ScriptSection } from "./assistant/ScriptSection";
import { BacktestControls } from "./BacktestControls";
import { CostPanel } from "./CostPanel";
import { DataPanel } from "./DataPanel";
import { FamilyPanel } from "./family/FamilyPanel";
import { TrialStatus } from "./family/TrialStatus";
import { useResearchFamily } from "./family/useResearchFamily";
import { HedgingSection } from "./HedgingSection";
import { OptionsSection } from "./options/OptionsSection";
import { useOptionsRun } from "./options/useOptionsRun";
import { RiskModelSection } from "./RiskModelSection";
import { InferencePanel } from "./InferencePanel";
import { PerformancePanel } from "./PerformancePanel";
import { ReportView } from "./report/ReportView";
import { ValidationPanel } from "./ValidationPanel";
import {
	type BacktestView,
	decodeView,
	encodeView,
	strategyRequest,
	validationRequest,
	withPeriod,
} from "./state";

const TABS = [
	"performance",
	"costs",
	"inference",
	"validation",
	"report",
	"data",
] as const;
type Tab = (typeof TABS)[number];

/** The page's sections (WP 24): a strategy on history, the same from a
 * sentence (the strategy assistant, issue 622), a hedge in a simulated world,
 * listed SPX options on their history (quant-backtest B18). */
const VIEWS = [
	["strategy", "Strategy"],
	["script", "Script"],
	["hedging", "Hedging"],
	["options", "Options"],
	["risk", "Risk model"],
] as const;
type View = (typeof VIEWS)[number][0];

/**
 * Backtest — what an allocation strategy would have earned, and how much of
 * that the data can vouch for. The engine is the quant-backtest library: a
 * book in shares and cash on prices as quoted, dividends and splits applied
 * on their date, costs paid in cash. This page asks and shows; it computes
 * nothing. Every figure comes with its interval and its convention, net of
 * costs next to gross, always against the same comparison points. The
 * configuration lives in the URL, so a backtest is a link.
 */
export default function BacktestPage() {
	const search = useSearch({ from: "/backtest" });
	const navigate = useNavigate({ from: "/backtest" });
	const view = decodeView(search.c);
	const universe = useBacktestUniverse();
	// The report needs quant-backtest B14: an older engine has no tab for it.
	const reportable = universe.data?.report_available === true;
	const tab: Tab =
		TABS.find((t) => t === search.tab && (t !== "report" || reportable)) ??
		"performance";
	const section: View =
		VIEWS.find(([v]) => v === search.view)?.[0] ?? "strategy";
	const last = universe.data?.last ?? "";
	// Signed in, every explicit run is recorded in a research family (issue
	// 736); what the page shows by itself is not (issue 764).
	const family = useResearchFamily();
	const result = useBacktestStrategy(
		universe.data && section === "strategy" && family.ready
			? strategyRequest(view, last)
			: null,
		family.id,
	);
	const record = useRunBacktestStrategy(family.id);
	const optionsRun = useOptionsRun();
	const data = result.data;

	return (
		<div className="mx-auto flex max-w-6xl flex-col gap-4">
			<div className="flex flex-col gap-1">
				<h1 className="text-lg font-semibold text-ink">Backtest</h1>
				<p className="text-sm text-ink-secondary">
					What an allocation strategy would have earned on real prices, after
					costs, against the portfolios that need no estimate — and how much of
					the difference the data can actually tell apart; and what a delta
					hedge leaves of an option's P&L.
				</p>
				<Disclaimer className="mt-1" />
			</div>
			<div className="max-w-full self-start">
				<Segmented
					label="Section"
					options={VIEWS.map(([key, label]) => ({ value: key, label }))}
					value={section}
					onChange={(key) =>
						navigate({ search: (prev) => ({ ...prev, view: key }) })
					}
				/>
			</div>
			{section === "hedging" ? (
				<HedgingSection />
			) : section === "options" ? (
				<>
					<FamilyPanel choice={family} />
					<OptionsSection family={family} run={optionsRun} />
				</>
			) : section === "risk" ? (
				<RiskModelSection />
			) : section === "script" ? (
				universe.data ? (
					<>
						<FamilyPanel choice={family} />
						<ScriptSection
							view={view}
							first={universe.data.first}
							last={last}
							family={family}
							onPeriod={(period) => {
								const c = encodeView(withPeriod(view, period, last));
								void navigate({
									replace: true,
									search: (prev) => ({ ...prev, c }),
								});
							}}
						/>
					</>
				) : (
					<ChartSkeleton />
				)
			) : (
				<>
					{universe.error ? (
						<ErrorState
							error={universe.error}
							onRetry={() => universe.refetch()}
						/>
					) : !universe.data ? (
						<ChartSkeleton />
					) : (
						<BacktestControls
							key={search.c ?? "default"}
							universe={universe.data}
							view={view}
							running={result.isFetching || (!family.ready && !family.error)}
							onRun={(next: BacktestView) => {
								if (family.id) record(strategyRequest(next, last));
								void navigate({
									search: (prev) => ({ ...prev, c: encodeView(next) }),
								});
							}}
						/>
					)}
					<FamilyPanel choice={family} />
					{!result.error && !result.isPlaceholderData && (
						<TrialStatus run={data?.family} />
					)}
					{result.error ? (
						<ErrorState error={result.error} onRetry={() => result.refetch()} />
					) : !data ? (
						universe.data && <ChartSkeleton />
					) : (
						<Tabs
							value={tab}
							onValueChange={(v) =>
								navigate({ search: (prev) => ({ ...prev, tab: v as Tab }) })
							}
						>
							<TabsList>
								<TabsTrigger value="performance">Performance</TabsTrigger>
								<TabsTrigger value="costs">Costs</TabsTrigger>
								<TabsTrigger value="inference">Significance</TabsTrigger>
								<TabsTrigger value="validation">Overfitting</TabsTrigger>
								{reportable && (
									<TabsTrigger value="report">Full report</TabsTrigger>
								)}
								<TabsTrigger value="data">Data and conventions</TabsTrigger>
							</TabsList>
							<TabsContent value="performance">
								<PerformancePanel data={data} />
							</TabsContent>
							<TabsContent value="costs">
								<CostPanel data={data} />
							</TabsContent>
							<TabsContent value="inference">
								<InferencePanel data={data} />
							</TabsContent>
							<TabsContent value="validation">
								<ValidationPanel
									request={validationRequest(view, last)}
									family={family}
								/>
							</TabsContent>
							{reportable && (
								<TabsContent value="report">
									<ReportView
										request={strategyRequest(view, last)}
										family={family}
									/>
								</TabsContent>
							)}
							<TabsContent value="data">
								<DataPanel data={data} />
							</TabsContent>
						</Tabs>
					)}
				</>
			)}
		</div>
	);
}
