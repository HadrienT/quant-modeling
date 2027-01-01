import { useId, useState } from "react";
import type { NettingSet } from "@/shared/api";
import { DEFAULT_CSA } from "@/shared/portfolio";
import { Input, Label, Select } from "@/shared/ui";
import { AGREEMENTS, OTHER_HELP, agreementOf } from "./agreements";

const OTHER = "other";

/**
 * The agreement of a netting set: one of the usual ones, which sets its
 * collateral terms, or another, named and collateralised by hand.
 */
export function AgreementFields({
	nettingSet: n,
	onChange,
}: {
	nettingSet: NettingSet;
	onChange: (change: Partial<NettingSet>) => void;
}) {
	const helpId = useId();
	const [other, setOther] = useState(!agreementOf(n));
	const usual = other ? undefined : agreementOf(n);

	function choose(name: string) {
		const a = AGREEMENTS.find((x) => x.name === name);
		setOther(!a);
		onChange(a ? { name: a.name, csa: a.csa } : { name: "" });
	}

	return (
		<>
			<label className="flex min-w-60 flex-1 flex-col gap-1">
				<Label>Agreement</Label>
				<Select
					value={usual?.name ?? OTHER}
					aria-describedby={helpId}
					onChange={(e) => choose(e.target.value)}
				>
					{AGREEMENTS.map((a) => (
						<option key={a.name} value={a.name}>
							{a.label}
						</option>
					))}
					<option value={OTHER}>Other…</option>
				</Select>
			</label>
			{!usual && (
				<>
					<label className="flex min-w-60 flex-1 flex-col gap-1">
						<Label>Agreement name</Label>
						<Input
							value={n.name}
							maxLength={80}
							onChange={(e) => onChange({ name: e.target.value })}
						/>
					</label>
					<label className="flex h-9 items-center gap-2 text-sm text-ink">
						<input
							type="checkbox"
							checked={!!n.csa}
							onChange={(e) =>
								onChange({ csa: e.target.checked ? DEFAULT_CSA : null })
							}
						/>
						Collateralised (CSA)
					</label>
				</>
			)}
			<p
				id={helpId}
				className="order-last w-full max-w-3xl text-xs leading-relaxed text-ink-secondary"
			>
				{usual?.help ?? OTHER_HELP}
			</p>
		</>
	);
}
