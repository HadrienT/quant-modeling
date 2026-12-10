import type { ReactNode } from "react";
import { cn } from "./cn";

/**
 * A form's engine section (web-design skill §6.3): framed in the accent
 * line, its header naming the section and summing up what will run
 * ("50,000 paths · auto"), so a collapsed or scrolled-past panel still says
 * it. A fieldset, its legend for assistive technology.
 */
export function EnginePanel({
	title,
	summary,
	children,
	className,
}: {
	/** "03 Engine · Monte Carlo" */
	title: string;
	summary?: ReactNode;
	children: ReactNode;
	className?: string;
}) {
	return (
		<fieldset
			className={cn(
				"flex min-w-0 flex-col rounded-md border border-accent-line bg-accent-soft/30",
				className,
			)}
		>
			<legend className="sr-only">{title}</legend>
			<div className="flex flex-wrap items-baseline justify-between gap-x-3 gap-y-1 border-b border-accent-line px-4 py-2.5 font-mono text-2xs tracking-wide uppercase">
				<span className="text-accent">{title}</span>
				{summary && (
					<span className="text-ink-secondary normal-case">{summary}</span>
				)}
			</div>
			<div className="flex flex-col gap-4 p-4">{children}</div>
		</fieldset>
	);
}

/**
 * One of a group of independent switches (variance reduction): a pill, the
 * only rounded-full control of the site (skill §1), the accent-soft fill
 * and a check when on.
 */
export function ToggleChip({
	pressed,
	onChange,
	children,
	title,
}: {
	pressed: boolean;
	onChange: (pressed: boolean) => void;
	children: ReactNode;
	title?: string;
}) {
	return (
		<button
			type="button"
			aria-pressed={pressed}
			title={title}
			onClick={() => onChange(!pressed)}
			className={cn(
				"inline-flex h-control-sm items-center gap-1 rounded-full border px-3 text-xs whitespace-nowrap transition-colors max-sm:h-control-lg",
				pressed
					? "border-accent-line bg-accent-soft text-accent"
					: "border-control-border text-ink-secondary hover:text-ink",
			)}
		>
			{pressed && <span aria-hidden="true">✓</span>}
			{children}
		</button>
	);
}
