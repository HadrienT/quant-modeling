import type { ReactNode } from "react";
import { cn } from "./cn";
import { Tooltip, TooltipContent, TooltipTrigger } from "./tooltip";

/**
 * A row of mutually exclusive buttons (aria-pressed), for the small choices
 * a page offers: a currency, a period, an engine setting (Compute, Accuracy).
 * Joined segments in one box (web-design skill §6); the selected one in the
 * accent-soft fill. On a phone the row scrolls sideways rather than wrapping
 * onto a second ragged line, and each segment is a 40 px touch target.
 * `fill`: the row takes its container's width, segments of equal width (the
 * engine panel's Compute, Accuracy, Sampler). An option may be `disabled`,
 * with the reason in its title. An option's `tooltip` is a richer
 * explanation than a title (the xVA page's wrong-way-risk scenarios), shown
 * on hover and keyboard focus.
 */
export function Segmented<T extends string | number>({
	options,
	value,
	onChange,
	label,
	fill = false,
}: {
	options: {
		value: T;
		label: string;
		title?: string;
		disabled?: boolean;
		tooltip?: ReactNode;
	}[];
	value: T | undefined;
	onChange: (v: T) => void;
	label: string;
	fill?: boolean;
}) {
	return (
		<div
			role="group"
			aria-label={label}
			className={cn(
				"max-w-full overflow-x-auto rounded-sm border border-control-border",
				fill ? "flex w-full" : "inline-flex",
			)}
		>
			{options.map((o) => {
				const button = (
					<button
						key={String(o.value)}
						type="button"
						aria-pressed={o.value === value}
						title={o.title}
						disabled={o.disabled}
						onClick={() => onChange(o.value)}
						className={cn(
							"h-control-sm shrink-0 px-3 text-xs whitespace-nowrap transition-colors not-first:border-l not-first:border-control-border disabled:cursor-not-allowed disabled:opacity-50 max-sm:h-control-lg",
							fill && "flex-1",
							o.value === value
								? "bg-accent-soft font-semibold text-accent"
								: "text-ink-secondary hover:bg-surface-raised hover:text-ink",
						)}
					>
						{o.label}
					</button>
				);
				return o.tooltip == null ? (
					button
				) : (
					<Tooltip key={String(o.value)}>
						<TooltipTrigger asChild>{button}</TooltipTrigger>
						<TooltipContent side="bottom" className="max-w-sm leading-relaxed">
							{o.tooltip}
						</TooltipContent>
					</Tooltip>
				);
			})}
		</div>
	);
}
