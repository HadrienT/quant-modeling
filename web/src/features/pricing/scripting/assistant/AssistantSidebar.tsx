import type { ReactNode } from "react";
import { Tabs, TabsContent, TabsList, TabsTrigger } from "@/shared/ui";
import { LanguageReference } from "../LanguageReference";
import { AssistantPanel } from "./AssistantPanel";
import { AssistantStatus } from "./AssistantStatus";
import type { EditorContext } from "./useAssistantChat";

/** Right-hand column of the scripting page: the run settings (when given),
 * the assistant, or the static language reference. All stay mounted so the
 * settings and a chat survive a tab switch. */
export function AssistantSidebar(props: {
	script: string;
	error: string | null;
	valuationDate: string;
	dayCount: EditorContext["day_count"];
	onScript: (script: string) => void;
	run?: ReactNode;
}) {
	const { run, ...chat } = props;
	return (
		<Tabs defaultValue={run ? "run" : "assistant"} className="min-w-0">
			<TabsList>
				{run && <TabsTrigger value="run">Run</TabsTrigger>}
				<TabsTrigger
					value="assistant"
					className="inline-flex items-center gap-1.5"
				>
					Assistant
					{/* Visible from the Reference tab too. */}
					<AssistantStatus compact />
				</TabsTrigger>
				<TabsTrigger value="reference">Reference</TabsTrigger>
			</TabsList>
			{run && (
				<TabsContent
					value="run"
					forceMount
					className="data-[state=inactive]:hidden"
				>
					{run}
				</TabsContent>
			)}
			<TabsContent
				value="assistant"
				forceMount
				className="data-[state=inactive]:hidden"
			>
				<AssistantPanel {...chat} />
			</TabsContent>
			<TabsContent
				value="reference"
				forceMount
				className="data-[state=inactive]:hidden"
			>
				<LanguageReference />
			</TabsContent>
		</Tabs>
	);
}
