import { cn } from "./cn";

/**
 * A row of mutually exclusive buttons (aria-pressed), for the small choices
 * a page offers: a currency, a period, an engine setting (Compute, Accuracy).
 * Joined segments in one box (web-design skill §6); the selected one in the
 * accent-soft fill. On a phone the row scrolls sideways rather than wrapping
 * onto a second ragged line, and each segment is a 40 px touch target.
 */
export function Segmented<T extends string | number>({
	options,
	value,
	onChange,
	label,
}: {
	options: { value: T; label: string; title?: string }[];
	value: T;
	onChange: (v: T) => void;
	label: string;
}) {
	return (
		<div
			role="group"
			aria-label={label}
			className="inline-flex max-w-full overflow-x-auto rounded-sm border border-control-border"
		>
			{options.map((o) => (
				<button
					key={String(o.value)}
					type="button"
					aria-pressed={o.value === value}
					title={o.title}
					onClick={() => onChange(o.value)}
					className={cn(
						"h-control-sm shrink-0 px-3 text-xs whitespace-nowrap transition-colors not-first:border-l not-first:border-control-border max-sm:h-control-lg",
						o.value === value
							? "bg-accent-soft font-semibold text-accent"
							: "text-ink-secondary hover:bg-surface-raised hover:text-ink",
					)}
				>
					{o.label}
				</button>
			))}
		</div>
	);
}
