import { EnginePanel, Field } from "@/shared/ui";
import { ComputeDevicePicker } from "../ComputeDevicePicker";
import type { ScriptingForm } from "../useScriptingForm";
import { FuzzyFields } from "./FuzzyFields";
import { SAMPLER_LABELS } from "./samplerLabels";
import { VarianceReductionFields } from "./VarianceReductionFields";

const INT = new Intl.NumberFormat("en");

/**
 * Section 02 of the scripting page as the engine panel (skill §6.3): where
 * the paths run, how many, the sampler and the variance reductions, then
 * the greeks and fuzzy logic under Advanced, closed, its values in one line.
 */
export function EngineFields({ s }: { s: ScriptingForm }) {
	const paths = Number(s.nPaths.replace(/[\s,_]/g, ""));
	const advanced = [
		!s.adjoint
			? "prices only, no adjoint"
			: s.greeks === "none"
				? "no greeks"
				: `adjoint · ${s.greeks === "second" ? "2nd" : "1st"} order`,
		`fuzzy ${s.fuzzy ? "on" : "off"}`,
	].join(" · ");
	return (
		<EnginePanel
			title="02 Engine · Monte Carlo"
			summary={`${Number.isFinite(paths) ? INT.format(paths) : s.nPaths} paths · ${SAMPLER_LABELS[s.vr.sampler]}`}
		>
			<ComputeDevicePicker device={s.device} onChange={s.setDevice} />
			<div className="grid grid-cols-2 gap-3">
				<Field
					label="Paths"
					inputMode="numeric"
					value={s.nPaths}
					onChange={(e) => s.setNPaths(e.target.value)}
				/>
				<Field
					label="Seed"
					inputMode="numeric"
					value={s.seed}
					onChange={(e) => s.setSeed(e.target.value)}
				/>
			</div>
			<VarianceReductionFields value={s.vr} onChange={s.setVr} />
			<details className="group rounded-sm border border-control-border bg-surface">
				<summary className="flex h-control cursor-pointer list-none items-center gap-2 px-3 text-sm text-ink max-sm:h-control-lg">
					<span
						className="text-ink-muted transition-transform group-open:rotate-90"
						aria-hidden="true"
					>
						▸
					</span>
					<span className="font-semibold">Advanced</span>
					<span className="truncate font-mono text-2xs text-ink-muted">
						{advanced}
					</span>
				</summary>
				<div className="border-t border-control-border p-3">
					<FuzzyFields
						adjoint={s.adjoint}
						greeks={s.greeks}
						onGreeks={s.setGreeks}
						fuzzy={s.fuzzy}
						onFuzzy={s.setFuzzy}
						eps={s.defaultEps}
						onEps={s.setDefaultEps}
					/>
				</div>
			</details>
		</EnginePanel>
	);
}
