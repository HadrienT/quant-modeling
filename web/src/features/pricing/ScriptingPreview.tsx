import { useEffect, useRef } from "react";
import { Button } from "@/shared/ui";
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
import { CompileSummary } from "./scripting/CompileSummary";
import { useScriptingForm } from "./useScriptingForm";

/**
 * Preview surface for the payoff scripting language (blueprint/wp/16-scripting.md).
 * Deliberately standalone — WP 16 §8.4 — it does NOT go through the WP 07
 * product catalog. Its product library (scripting/library/*.qms) writes the
 * structured products of Bouzoubaa & Osseiran as scripts.
 *
 * The layout of the direction A mockup (WP 35 lot 7): a toolbar (library,
 * the product in one line, Validate, Compile and Price), then the editor, the
 * parser's strip and the results in the main column; the run settings, the
 * assistant and the language reference as tabs beside it.
 */
export default function ScriptingPreview() {
	const s = useScriptingForm();
	// ⌘S validates, ⌘↵ prices, from anywhere on the page (the toolbar's hints)
	const keys = useRef(s);
	keys.current = s;
	useEffect(() => {
		const onKey = (e: KeyboardEvent) => {
			if (!(e.metaKey || e.ctrlKey)) return;
			const action =
				e.key.toLowerCase() === "s"
					? keys.current.validateScript
					: e.key === "Enter"
						? keys.current.submit
						: null;
			if (!action) return;
			// captured before the editor, which would add a blank line on ⌘↵
			e.preventDefault();
			e.stopPropagation();
			action();
		};
		window.addEventListener("keydown", onKey, true);
		return () => window.removeEventListener("keydown", onKey, true);
	}, []);
	const file = `${s.product.slug.replace(/-/g, "_")}.qms`;
	return (
		// A workbench: full width, ruled like Pricing (the direction A mockup).
		<div className="flex flex-col lg:-mx-4 lg:-my-5 lg:min-h-screen">
			<h1 className="sr-only">Payoff scripting</h1>
			<LibraryPicker
				product={s.product}
				onPick={s.pickProduct}
				actions={
					<>
						<Button
							variant="secondary"
							disabled={s.validate.isPending}
							onClick={s.validateScript}
						>
							{s.validate.isPending ? "Validating…" : "Validate"}
							<kbd className="font-mono text-2xs text-ink-muted">⌘S</kbd>
						</Button>
						<Button
							variant="secondary"
							disabled={s.compile.isPending}
							onClick={s.compileScript}
							title="Compile the GPU kernels Price would run, without pricing"
						>
							{s.compile.isPending ? "Compiling…" : "Compile"}
						</Button>
						<Button size="lg" onClick={s.submit}>
							{s.price.isFetching ? "Pricing…" : "Price"}
							<kbd className="font-mono text-2xs opacity-70">⌘↵</kbd>
						</Button>
					</>
				}
			/>

			<div className="grid flex-1 grid-cols-1 gap-5 lg:grid-cols-[minmax(0,1fr)_420px] lg:gap-0">
				<div className="flex min-w-0 flex-col">
					<div className="flex h-9 items-stretch border-b border-hairline bg-surface font-mono text-xs max-lg:mt-4 max-lg:border-x max-lg:border-t">
						<span className="flex items-center gap-2 border-t-2 border-r border-t-accent border-r-hairline bg-canvas px-4">
							{file}
							{s.validate.data && !s.error && (
								<span className="text-good" title="Parsed">
									●
								</span>
							)}
						</span>
					</div>
					<ScriptEditor
						value={s.script}
						onChange={s.setScript}
						diagnostic={s.diagnostic}
						className="max-lg:border-x max-lg:border-b max-lg:border-hairline"
					/>
					{s.validate.data && (
						<ValidationSummary result={s.validate.data} script={s.script} />
					)}
					{s.compiled && <CompileSummary result={s.compiled} />}
					<div className="flex flex-col gap-4 py-4 lg:px-4">
						{s.price.isLoading && <MetricRowSkeleton />}
						{s.error && <ScriptRejected error={s.error} />}
						{s.r && <ScriptResult result={s.r} />}
						{s.r?.model_choice && (
							<ModelDecision
								choice={s.r.model_choice}
								notes={(s.r.warnings ?? []).filter(
									(w) => w.severity === "info",
								)}
							/>
						)}
						{s.r && (
							<ModelWarnings
								warnings={s.r.warnings ?? []}
								skip={TIME_LIMIT}
								alertsOnly={!!s.r.model_choice}
							/>
						)}
					</div>
				</div>

				<aside className="border-hairline bg-surface p-4 max-lg:rounded-md max-lg:border lg:sticky lg:top-12 lg:max-h-[calc(100vh-3rem)] lg:self-start lg:overflow-y-auto lg:border-l">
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
