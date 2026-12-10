import { Segmented } from "@/shared/ui";

/** "Monte-Carlo (payoff script)" → "Monte-Carlo". */
const short = (label: string) => label.split(" (")[0]!;

/**
 * The engine of the product: joined segments with the engines' short names,
 * which fit one row at every width, and the chosen engine's full name under
 * them (its method: local vol, Black-Scholes, payoff script).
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
	const current = engines.find((e) => e.key === value);
	return (
		<div className="flex flex-col gap-1">
			<Segmented
				label="Engine"
				value={value}
				onChange={onChange}
				options={engines.map((e) => ({
					value: e.key,
					label: short(e.label),
					title: e.label,
				}))}
			/>
			{current && short(current.label) !== current.label && (
				<span className="text-2xs text-ink-muted">{current.label}</span>
			)}
		</div>
	);
}
