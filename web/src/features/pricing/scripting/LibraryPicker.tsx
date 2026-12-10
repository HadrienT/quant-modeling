import type { ReactNode } from "react";
import { Select } from "@/shared/ui";
import { CATEGORY_ORDER, SCRIPT_LIBRARY, type LibraryProduct } from "./library";

/** "Black & Scholes, The Pricing of Options…, 1973" → "Black & Scholes 1973". */
function shortSource(s: string): string {
	const year = s.match(/\b(1[89]|20)\d{2}\b/g)?.pop();
	return [s.split(",")[0], year].filter(Boolean).join(" ");
}

/**
 * The scripting page's toolbar (the direction A mockup): the library by
 * family, what the chosen product is in one line with its sources, and the
 * page's actions (Validate, Price) at the right on a large screen.
 */
export function LibraryPicker(props: {
	product: LibraryProduct;
	onPick: (p: LibraryProduct) => void;
	actions?: ReactNode;
}) {
	const p = props.product;
	const reads =
		p.underlyings === 1
			? "one underlying"
			: `${p.underlyings} underlyings: spot(0) to spot(${p.underlyings - 1})`;
	return (
		<div className="flex flex-wrap items-center gap-x-4 gap-y-2 border-b border-hairline py-2.5 lg:px-4">
			<label className="flex h-control min-w-0 flex-1 basis-72 items-center gap-2 rounded-sm border border-control-border bg-surface pl-3 max-sm:h-control-lg sm:max-w-sm">
				<span className="shrink-0 font-mono text-2xs tracking-wide text-ink-muted uppercase">
					Library · {SCRIPT_LIBRARY.length}
				</span>
				<Select
					className="h-full min-w-0 flex-1 border-0 bg-transparent font-semibold"
					value={p.slug}
					onChange={(e) => {
						const next = SCRIPT_LIBRARY.find((x) => x.slug === e.target.value);
						if (next) props.onPick(next);
					}}
				>
					{CATEGORY_ORDER.map((category) => (
						<optgroup key={category} label={category}>
							{SCRIPT_LIBRARY.filter((x) => x.category === category).map(
								(x) => (
									<option key={x.slug} value={x.slug}>
										{x.title}
										{x.underlyings > 1 ? ` (${x.underlyings} underlyings)` : ""}
									</option>
								),
							)}
						</optgroup>
					))}
				</Select>
			</label>
			<p
				className="min-w-0 flex-1 basis-80 text-xs text-ink-secondary xl:truncate"
				title={`${p.summary} ${p.category} · ${reads}. Dates are moved to start just after the valuation date.\n${p.sources.join("\n")}`}
			>
				{p.summary}{" "}
				<span className="text-ink-muted">
					{p.category} · {reads}. Dates start just after the valuation date.
				</span>{" "}
				<span className="text-accent">
					{p.sources.map(shortSource).join(" · ")}
				</span>
			</p>
			{props.actions && (
				<div className="hidden shrink-0 gap-2 lg:flex">{props.actions}</div>
			)}
		</div>
	);
}
