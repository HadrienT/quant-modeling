import {
	type ComponentPropsWithoutRef,
	type ComponentRef,
	type HTMLAttributes,
	type InputHTMLAttributes,
	type LabelHTMLAttributes,
	type ReactNode,
	type SelectHTMLAttributes,
	forwardRef,
} from "react";
import * as SeparatorPrimitive from "@radix-ui/react-separator";
import { cn } from "./cn";

/* ── Form controls (WP 35, web-design skill §1 and §5) ─────────────────── */
/** The box every input, select and combobox shares: one height, one border,
 * one fill, so a select and the input beside it line up. On a phone it grows
 * to a 40 px touch target with 16 px text (iOS zooms into smaller fields). */
export const controlBox =
	"h-control w-full min-w-0 rounded-sm border border-control-border bg-surface-raised px-3 text-sm text-ink transition-colors placeholder:text-ink-muted focus-visible:border-accent disabled:cursor-not-allowed disabled:opacity-50 max-sm:h-control-lg max-sm:text-field";

/* ── Input ─────────────────────────────────────────────────────────────── */
export const Input = forwardRef<
	HTMLInputElement,
	InputHTMLAttributes<HTMLInputElement>
>(({ className, type = "text", ...props }, ref) => (
	<input
		ref={ref}
		type={type}
		className={cn(controlBox, type === "number" && "tabular-nums", className)}
		{...props}
	/>
));
Input.displayName = "Input";

/* ── Select ────────────────────────────────────────────────────────────── */
/** A native select in the control box. Auto width: it stretches in a form
 * column (flex-col or grid cell) and keeps its own width in a row. For two to
 * four exclusive options prefer `Segmented`; for a long searchable list,
 * `Combobox`. */
export const Select = forwardRef<
	HTMLSelectElement,
	SelectHTMLAttributes<HTMLSelectElement>
>(({ className, ...props }, ref) => (
	<select
		ref={ref}
		className={cn(controlBox, "w-auto px-2", className)}
		{...props}
	/>
));
Select.displayName = "Select";

/* ── Label ─────────────────────────────────────────────────────────────── */
export const Label = forwardRef<
	HTMLLabelElement,
	LabelHTMLAttributes<HTMLLabelElement>
>(({ className, ...props }, ref) => (
	<label
		ref={ref}
		className={cn(
			"text-xs font-medium text-ink-secondary select-none",
			className,
		)}
		{...props}
	/>
));
Label.displayName = "Label";

/** The field-label text inside a wrapping `<label>` (sentence case, the unit
 * after a comma: "Strike, % of spot"). */
export function LabelText({
	className,
	...props
}: HTMLAttributes<HTMLSpanElement>) {
	return (
		<span
			className={cn("text-xs font-medium text-ink-secondary", className)}
			{...props}
		/>
	);
}

/** A section or block label: mono, small, upper case, muted
 * ("CONTRACT", "PRESENT VALUE · USD PER SHARE"). Not for field labels. */
export function SectionLabel({
	className,
	...props
}: HTMLAttributes<HTMLSpanElement>) {
	return (
		<span
			className={cn(
				"font-mono text-2xs tracking-wide text-ink-muted uppercase",
				className,
			)}
			{...props}
		/>
	);
}

/* ── Skeleton ──────────────────────────────────────────────────────────── */
export function Skeleton({
	className,
	...props
}: HTMLAttributes<HTMLDivElement>) {
	return (
		<div
			className={cn("animate-pulse rounded-sm bg-surface-raised", className)}
			{...props}
		/>
	);
}

/* ── Separator ─────────────────────────────────────────────────────────── */
export const Separator = forwardRef<
	ComponentRef<typeof SeparatorPrimitive.Root>,
	ComponentPropsWithoutRef<typeof SeparatorPrimitive.Root>
>(
	(
		{ className, orientation = "horizontal", decorative = true, ...props },
		ref,
	) => (
		<SeparatorPrimitive.Root
			ref={ref}
			decorative={decorative}
			orientation={orientation}
			className={cn(
				"shrink-0 bg-hairline",
				orientation === "horizontal" ? "h-px w-full" : "h-full w-px",
				className,
			)}
			{...props}
		/>
	),
);
Separator.displayName = "Separator";

/* ── Card and panel header ─────────────────────────────────────────────── */
export function Card({ className, ...props }: HTMLAttributes<HTMLDivElement>) {
	return (
		<div
			className={cn(
				"rounded-md border border-hairline bg-surface p-4",
				className,
			)}
			{...props}
		/>
	);
}

/** A panel's header row: the section label left, a mono summary or actions
 * right, a hairline under it. Put it first inside a `Card` with `p-0`. */
export function PanelHeader({
	label,
	children,
	className,
}: {
	/** Upper-cased: wrap symbols whose case carries meaning (σ, r, K) in a
	 * `normal-case` span. */
	label: ReactNode;
	children?: ReactNode;
	className?: string;
}) {
	return (
		<div
			className={cn(
				"flex min-h-control items-center justify-between gap-3 border-b border-hairline px-4 py-2",
				className,
			)}
		>
			<SectionLabel>{label}</SectionLabel>
			{children && (
				<div className="flex shrink-0 items-center gap-2 font-mono text-2xs whitespace-nowrap text-ink-secondary">
					{children}
				</div>
			)}
		</div>
	);
}
