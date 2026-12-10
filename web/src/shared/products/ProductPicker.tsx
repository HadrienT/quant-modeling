import { useState } from "react";
import { Search } from "lucide-react";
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
 * On a large screen, the list with a filter box; below `lg`, a searchable
 * picker showing the current product, so the form is not pushed under the
 * whole catalogue on a phone (issue 508).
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
						onChange={(e) => setQuery(e.target.value)}
						placeholder={`Filter ${listed.length} products`}
						aria-label="Filter products"
						className="min-w-0 flex-1 bg-transparent text-ink outline-none placeholder:text-ink-muted"
					/>
				</label>
				{cats.length === 0 && (
					<p className="px-1 text-xs text-ink-muted">No product matches.</p>
				)}
				{cats.map((cat) => (
					<div key={cat} className="flex flex-col gap-0.5">
						<SectionLabel className="px-2">{CATEGORY_LABELS[cat]}</SectionLabel>
						{matching
							.filter((p) => p.category === cat)
							.map((p) => {
								const active = selected === p.key;
								return (
									<button
										key={p.key}
										type="button"
										onClick={() => onSelect(p.key)}
										aria-current={active ? "true" : undefined}
										className={cn(
											"border-l-2 border-transparent px-2 py-1 text-left text-sm hover:text-ink",
											p.enabled ? "text-ink-secondary" : "text-ink-muted",
											active && "border-accent bg-surface-raised !text-ink",
										)}
									>
										{p.label}
										{!p.enabled && (
											<span className="ml-1 text-2xs text-ink-muted">
												· no pricing yet
											</span>
										)}
									</button>
								);
							})}
					</div>
				))}
			</nav>
		</>
	);
}
