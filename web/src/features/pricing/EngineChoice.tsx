import { cn } from "@/shared/ui";

/** "Monte-Carlo (payoff script)" → ["Monte-Carlo", "payoff script"]. */
function split(label: string): [string, string | undefined] {
	const m = label.match(/^(.*?) \((.*)\)$/);
	return m ? [m[1]!, m[2]] : [label, undefined];
}

/**
 * The engine of the product, as the direction A mockup draws it: one tab
 * per engine, its name over its method (local vol, Black-Scholes, payoff
 * script), the chosen one filled amber. Equal columns; on a phone too narrow
 * for them the row scrolls sideways (skill §5).
 */
export function EngineChoice<T extends string>({
	engines,
	value,
	onChange,
}: {
	engines: readonly { key: T; label: string }[];
	value: T;
	onChange: (engine: T) => void;
}) {
	return (
		<div
			role="group"
			aria-label="Engine"
			className="grid auto-cols-fr grid-flow-col overflow-x-auto rounded-sm border border-control-border"
		>
			{engines.map((e) => {
				const [name, method] = split(e.label);
				const on = e.key === value;
				return (
					<button
						key={e.key}
						type="button"
						aria-pressed={on}
						title={e.label}
						onClick={() => onChange(e.key)}
						className={cn(
							"flex min-w-24 flex-col items-center justify-center gap-0.5 px-3 py-2 transition-colors not-first:border-l not-first:border-control-border",
							on
								? "bg-accent text-accent-ink"
								: "text-ink hover:bg-surface-raised",
						)}
					>
						<span className="text-sm font-semibold whitespace-nowrap">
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
	);
}
