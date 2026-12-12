import { cn } from "@/shared/ui";

/** "Monte-Carlo (payoff script)" → ["Monte-Carlo", "payoff script"]. */
function split(label: string): [string, string | undefined] {
	const m = label.match(/^(.*?) \((.*)\)$/);
	return m ? [m[1]!, m[2]] : [label, undefined];
}

type Engine<T> = {
	key: T;
	label: string;
	unavailable?: (values: Record<string, unknown>) => string | null;
};

/**
 * The engine of the product, as the direction A mockup draws it: one tab
 * per engine, its name over its method (local vol, Black-Scholes, payoff
 * script), the chosen one filled amber. Equal columns; on a phone too narrow
 * for them the row scrolls sideways (skill §5).
 *
 * An engine that cannot price the form's values is greyed, its reason under
 * the row (readable without a hover); it is never swapped for another
 * (WP 36 D4). Chosen anyway (an old link), it stays chosen and the API says
 * why.
 */
export function EngineChoice<T extends string>({
	engines,
	value,
	values,
	onChange,
}: {
	engines: readonly Engine<T>[];
	value: T;
	values: Record<string, unknown>;
	onChange: (engine: T) => void;
}) {
	const reasons = engines.map((e) => e.unavailable?.(values) ?? null);
	return (
		<div className="flex flex-col gap-1.5">
			<div
				role="group"
				aria-label="Engine"
				className="grid auto-cols-fr grid-flow-col overflow-x-auto rounded-sm border border-control-border"
			>
				{engines.map((e, i) => {
					const [name, method] = split(e.label);
					const on = e.key === value;
					const off = reasons[i] !== null;
					return (
						<button
							key={e.key}
							type="button"
							aria-pressed={on}
							aria-disabled={off || undefined}
							title={reasons[i] ?? e.label}
							onClick={() => !off && onChange(e.key)}
							className={cn(
								"flex min-h-control-lg min-w-24 flex-col items-center justify-center gap-0.5 px-3 py-2 transition-colors not-first:border-l not-first:border-control-border",
								on
									? "bg-accent text-accent-ink"
									: off
										? "cursor-not-allowed text-ink-muted"
										: "text-ink hover:bg-surface-raised",
								on && off && "opacity-60",
							)}
						>
							<span
								className={cn(
									"text-sm font-semibold whitespace-nowrap",
									off && !on && "line-through decoration-ink-muted",
								)}
							>
								{name}
							</span>
							{method && (
								<span
									className={cn(
										"font-mono text-2xs whitespace-nowrap",
										on ? "text-accent-ink" : "text-ink-muted",
									)}
								>
									{method}
								</span>
							)}
						</button>
					);
				})}
			</div>
			{reasons.some((r) => r !== null) && (
				<ul className="flex flex-col gap-0.5 text-2xs text-ink-muted">
					{reasons.map(
						(r, i) =>
							r && (
								<li
									key={engines[i]!.key}
									className={cn(engines[i]!.key === value && "text-critical")}
								>
									{r}
								</li>
							),
					)}
				</ul>
			)}
		</div>
	);
}
