import { MetricRowSkeleton } from "@/shared/ui/states";
import { LibraryPicker } from "./scripting/LibraryPicker";
import { ModelDecision } from "./scripting/ModelDecision";
import { ModelWarnings, TIME_LIMIT } from "./scripting/ModelWarnings";
import { RunPanel } from "./scripting/RunPanel";
import { ScriptEditor } from "./scripting/ScriptEditor";
import { ScriptRejected } from "./scripting/ScriptRejected";
import { ScriptResult } from "./scripting/ScriptResult";
import { ValidationSummary } from "./scripting/ValidationSummary";
import { AssistantSidebar } from "./scripting/assistant/AssistantSidebar";
import { useScriptingForm } from "./useScriptingForm";

/**
 * Preview surface for the payoff scripting language (blueprint/wp/16-scripting.md).
 * Deliberately standalone — WP 16 §8.4 — it does NOT go through the WP 07
 * product catalog. Its product library (scripting/library/*.qms) writes the
 * structured products of Bouzoubaa & Osseiran as scripts.
 *
 * The layout of WP 35 lot 5: the library, the editor, the parser's status
 * and the results in the main column; the run settings, the assistant and
 * the language reference as tabs beside it.
 */
export default function ScriptingPreview() {
	const s = useScriptingForm();
	return (
		<div className="mx-auto flex max-w-page flex-col gap-5">
			<header className="flex flex-col gap-1">
				<h1 className="text-xl font-semibold text-ink">Payoff scripting</h1>
				<p className="max-w-3xl text-sm text-ink-secondary">
					Describe a product in text, or start from the library; it prices
					through the same generic Monte-Carlo engine as every other product —
					no dedicated payoff code.
				</p>
			</header>

			<div className="grid grid-cols-1 gap-5 lg:grid-cols-[minmax(0,1fr)_400px]">
				<div className="flex min-w-0 flex-col gap-4">
					<LibraryPicker product={s.product} onPick={s.pickProduct} />
					<ScriptEditor
						value={s.script}
						onChange={s.setScript}
						diagnostic={s.diagnostic}
					/>
					{s.validate.data && (
						<ValidationSummary result={s.validate.data} script={s.script} />
					)}
					{s.price.isLoading && <MetricRowSkeleton />}
					{s.error && <ScriptRejected error={s.error} />}
					{s.r && <ScriptResult result={s.r} />}
					{s.r?.model_choice && <ModelDecision choice={s.r.model_choice} />}
					{s.r && (
						<ModelWarnings warnings={s.r.warnings ?? []} skip={TIME_LIMIT} />
					)}
				</div>

				<aside className="rounded-sm border border-hairline bg-surface p-4 lg:sticky lg:top-16 lg:max-h-[calc(100vh-5rem)] lg:self-start lg:overflow-y-auto">
					<AssistantSidebar
						script={s.script}
						error={s.error?.message ?? null}
						valuationDate={s.valuationDate}
						dayCount={s.dayCount}
						onScript={s.setScript}
						run={<RunPanel s={s} />}
					/>
				</aside>
			</div>
		</div>
	);
}
