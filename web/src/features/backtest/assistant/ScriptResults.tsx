import type { BacktestScript } from "@/shared/api";
import { Tabs, TabsContent, TabsList, TabsTrigger } from "@/shared/ui";
import { CostPanel } from "../CostPanel";
import { DataPanel } from "../DataPanel";
import { InferencePanel } from "../InferencePanel";
import { PerformancePanel } from "../PerformancePanel";
import { TrialStatus } from "../family/TrialStatus";
import type { Period } from "../state";

/** The run of a script over assets, with the strategy section's panels. */
export function ScriptResults({
	data,
	period,
}: {
	data: BacktestScript;
	period: Period;
}) {
	return (
		<div className="flex flex-col gap-2">
			<p className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
				Run of the script{" "}
				<span className="normal-case">
					· {period.start} → {period.end} · fingerprint{" "}
					{data.fingerprint.slice(0, 12)} · warm-up {data.warm_up}
				</span>
			</p>
			<TrialStatus run={data.family} />
			<Tabs defaultValue="performance">
				<TabsList>
					<TabsTrigger value="performance">Performance</TabsTrigger>
					<TabsTrigger value="costs">Costs</TabsTrigger>
					<TabsTrigger value="inference">Significance</TabsTrigger>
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
				<TabsContent value="data">
					<DataPanel data={data} />
				</TabsContent>
			</Tabs>
		</div>
	);
}
