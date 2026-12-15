import type { components } from "@/shared/api/schema.gen";
import { formatDuration } from "@/shared/format";
import { SectionLabel } from "@/shared/ui";

type CompileResult = components["schemas"]["ScriptCompileResponse"];
type Kernel = components["schemas"]["KernelEntry"];

const KIND: Record<Kernel["kind"], string> = {
	price: "Price",
	tangent: "Tangent, forward-mode risks",
	adjoint: "Adjoint, risks",
	vibrato: "Vibrato, second order",
};

const OUTCOME: Record<Kernel["outcome"], string> = {
	compiled: "compiled",
	read_from_cache: "read from the cache",
	in_memory: "already loaded",
};

/**
 * What Compile did: each GPU kernel Price will run, compiled now or found
 * compiled, and the time it took; or why Price runs without one.
 */
export function CompileSummary({ result }: { result: CompileResult }) {
	const kernels = result.kernels ?? [];
	const compiled = kernels.filter((k) => k.outcome === "compiled");
	return (
		<section
			aria-label="Compilation"
			className="flex flex-col gap-2 border-b border-hairline bg-surface px-4 py-3 max-lg:border-x"
		>
			<div className="flex items-baseline justify-between gap-3">
				<SectionLabel>Compilation</SectionLabel>
				{kernels.length > 0 && (
					<span className="font-mono text-2xs text-ink-muted tabular-nums">
						{compiled.length > 0
							? `${compiled.length} of ${kernels.length} compiled · ${formatDuration(result.compile_ms)}`
							: `${kernels.length} ${kernels.length === 1 ? "kernel" : "kernels"} ready`}
					</span>
				)}
			</div>
			{kernels.length > 0 ? (
				<ul className="flex flex-col gap-1 text-xs">
					{kernels.map((k, i) => (
						<li
							// a run may compile the same kind twice (a coarse level)
							key={`${k.kind}-${i}`}
							className="grid grid-cols-[minmax(0,1fr)_auto_auto] items-baseline gap-3"
						>
							<span className="text-ink-secondary">{KIND[k.kind]}</span>
							<span className="text-ink-muted">{OUTCOME[k.outcome]}</span>
							<span className="font-mono text-ink tabular-nums">
								{k.outcome === "in_memory" ? "—" : formatDuration(k.ms)}
							</span>
						</li>
					))}
				</ul>
			) : null}
			{result.note && (
				<p className="text-xs text-ink-secondary">{result.note}</p>
			)}
		</section>
	);
}
