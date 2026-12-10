import { SectionLabel, Select } from "@/shared/ui";
import { CATEGORY_ORDER, SCRIPT_LIBRARY, type LibraryProduct } from "./library";

/** The product library, grouped by family, and what the chosen product is:
 * a plain-words summary, how many underlyings it reads, and its sources. */
export function LibraryPicker(props: {
	product: LibraryProduct;
	onPick: (p: LibraryProduct) => void;
}) {
	const p = props.product;
	return (
		<div className="rounded-sm border border-hairline bg-surface">
			<label className="flex flex-col gap-2 border-b border-hairline px-4 py-3 sm:flex-row sm:items-center sm:gap-3">
				<SectionLabel className="shrink-0">
					Library · {SCRIPT_LIBRARY.length} scripts
				</SectionLabel>
				<Select
					className="w-full"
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
			<div className="px-4 py-3 text-2xs">
				<p className="text-sm text-ink">{p.summary}</p>
				<p className="mt-1 text-ink-muted">
					{p.category} ·{" "}
					{p.underlyings === 1
						? "one underlying"
						: `${p.underlyings} underlyings: spot(0) to spot(${p.underlyings - 1})`}
					. Dates are moved to start just after the valuation date.
				</p>
				<ul className="mt-1 list-disc pl-4 text-ink-secondary">
					{p.sources.map((s) => (
						<li key={s}>{s}</li>
					))}
				</ul>
			</div>
		</div>
	);
}
