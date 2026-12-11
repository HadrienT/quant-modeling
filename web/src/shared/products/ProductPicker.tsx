import { useState } from "react";
import { ChevronRight, Search } from "lucide-react";
import { Combobox, SectionLabel, cn } from "@/shared/ui";
import { CATALOG, CATEGORY_LABELS } from "./catalog";
import type { ProductCategory } from "./types";

/**
 * Product list by family (WP 07 §1), hand-written pricers and scripts mixed.
 * Two consumers:
 *   - the pricing workbench, which lists only what it can price;
 *   - the Products reference page (`allowDisabled`), which also lists the
 *     products it documents without a pricing yet, marked as such.
 * A product's documentation is its sheet on the Products page, not a popover.
 *
 * On a large screen, the families with a filter box, each folded to its name
 * and count except the current product's (the direction A mockup); a filter
 * opens every family it matches. Those are defaults: every family folds and
 * unfolds by hand, the current product's and a filtered one included. Below `lg`, a searchable picker showing the
 * current product, so the form is not pushed under the whole catalogue on a
 * phone (issue 508).
 */
export function ProductPicker({
	selected,
	onSelect,
	allowDisabled = false,
}: {
	selected: string;
	onSelect: (key: string) => void;
	allowDisabled?: boolean;
}) {
	const [query, setQuery] = useState("");
	// Families folded or unfolded by hand, over the default (open when it
	// holds the current product or matches the filter). A new filter, or a
	// product picked in another family, gives the default back.
	const [choices, setChoices] = useState<ReadonlyMap<string, boolean>>(
		new Map(),
	);
	const [shown, setShown] = useState(selected);
	if (shown !== selected) {
		setShown(selected);
		const cat = CATALOG.find((p) => p.key === selected)?.category;
		if (cat && choices.has(cat))
			setChoices((c) => {
				const next = new Map(c);
				next.delete(cat);
				return next;
			});
	}
	const listed = CATALOG.filter((p) => p.enabled || allowDisabled);
	const q = query.trim().toLowerCase();
	const matching = q
		? listed.filter(
				(p) =>
					p.label.toLowerCase().includes(q) ||
					CATEGORY_LABELS[p.category].toLowerCase().includes(q),
			)
		: listed;
	const cats = [
		...new Set(matching.map((p) => p.category)),
	] as ProductCategory[];

	return (
		<>
			<div className="flex flex-col gap-1 lg:hidden">
				<SectionLabel>Product · {listed.length}</SectionLabel>
				<Combobox
					value={selected}
					onChange={onSelect}
					options={listed.map((p) => ({
						value: p.key,
						label: p.enabled ? p.label : `${p.label} · no pricing yet`,
					}))}
					placeholder="Choose a product"
				/>
			</div>
			<nav aria-label="Products" className="hidden flex-col gap-3 lg:flex">
				<label className="flex h-control-sm items-center gap-2 rounded-sm border border-control-border bg-surface-raised px-2 text-xs text-ink-muted focus-within:border-accent">
					<Search className="size-3.5 shrink-0" aria-hidden="true" />
					<input
						type="search"
						value={query}
						onChange={(e) => {
							setQuery(e.target.value);
							setChoices(new Map());
						}}
						placeholder={`Filter ${listed.length} products`}
						aria-label="Filter products"
						className="min-w-0 flex-1 bg-transparent text-ink outline-none placeholder:text-ink-muted"
					/>
				</label>
				{cats.length === 0 && (
					<p className="px-1 text-xs text-ink-muted">No product matches.</p>
				)}
				<div className="flex flex-col">
					{cats.map((cat) => {
						const items = matching.filter((p) => p.category === cat);
						const holds = items.some((p) => p.key === selected);
						const open = choices.get(cat) ?? (!!q || holds);
						return (
							<div key={cat} className="flex flex-col">
								<button
									type="button"
									aria-expanded={open}
									onClick={() => setChoices((c) => new Map(c).set(cat, !open))}
									className="flex items-center gap-1 rounded-sm px-1 py-1.5 font-mono text-2xs tracking-wide text-ink-muted uppercase transition-colors hover:text-ink"
								>
									<ChevronRight
										className={cn(
											"size-3 shrink-0 transition-transform",
											open && "rotate-90",
										)}
										aria-hidden="true"
									/>
									<span className="text-left">{CATEGORY_LABELS[cat]}</span>
									<span className="ml-auto pl-2">{items.length}</span>
								</button>
								{open && (
									<div className="flex flex-col gap-px pb-2">
										{items.map((p) => {
											const active = selected === p.key;
											return (
												<button
													key={p.key}
													type="button"
													onClick={() => onSelect(p.key)}
													aria-current={active ? "true" : undefined}
													className={cn(
														"rounded-sm px-2 py-1 pl-5 text-left text-sm transition-colors",
														active
															? "bg-accent font-medium text-accent-ink"
															: p.enabled
																? "text-ink-secondary hover:bg-surface-raised hover:text-ink"
																: "text-ink-muted hover:bg-surface-raised",
													)}
												>
													{p.label}
													{!p.enabled && (
														<span
															className={cn(
																"ml-1 text-2xs",
																active ? "text-accent-ink" : "text-ink-muted",
															)}
														>
															· no pricing yet
														</span>
													)}
												</button>
											);
										})}
									</div>
								)}
							</div>
						);
					})}
				</div>
			</nav>
		</>
	);
}
