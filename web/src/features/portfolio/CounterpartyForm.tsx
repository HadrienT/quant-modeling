import { useState } from "react";
import { Plus, Trash2 } from "lucide-react";
import type { Counterparty, NettingSet } from "@/shared/api";
import {
	RATINGS,
	SECTORS,
	newNettingSet,
} from "@/shared/portfolio";
import { Button, Input, Label, Select } from "@/shared/ui";
import { AgreementFields } from "./AgreementFields";
import { agreementOf } from "./agreements";
import { CsaFields } from "./CsaFields";
import { CSA_FIELDS } from "./csaTerms";

/**
 * Create or edit a counterparty: its name, the rating its credit curve is
 * read from, its sector, the recovery assumed, and its netting sets with
 * their collateral terms. A netting set still traded under cannot be removed.
 */
export function CounterpartyForm({
	initial,
	inUse,
	onSave,
	onCancel,
}: {
	initial: Counterparty;
	/** ids of the netting sets a trade is under */
	inUse: Set<string>;
	onSave: (c: Counterparty) => void;
	onCancel: () => void;
}) {
	const [c, setC] = useState(initial);
	const sets = c.netting_sets ?? [];
	const setNettingSet = (id: string, change: Partial<NettingSet>) =>
		setC({
			...c,
			netting_sets: sets.map((n) => (n.id === id ? { ...n, ...change } : n)),
		});
	const recovery = c.recovery ?? 0.4;
	const valid =
		c.name.trim() !== "" &&
		recovery >= 0 &&
		recovery <= 0.9 &&
		sets.length > 0 &&
		sets.every(
			(n) =>
				n.name.trim() !== "" &&
				(!n.csa ||
					(CSA_FIELDS.every(([k]) => Number(n.csa![k]) >= 0) &&
						n.csa.margin_period_of_risk_days >= 1 &&
						n.csa.margin_period_of_risk_days <= 60)),
		);

	return (
		<div className="flex flex-col gap-4 rounded-md border border-hairline bg-surface p-4">
			<div className="grid grid-cols-1 gap-3 sm:grid-cols-4">
				<label className="flex flex-col gap-1">
					<Label>Name</Label>
					<Input
						value={c.name}
						maxLength={80}
						onChange={(e) => setC({ ...c, name: e.target.value })}
					/>
				</label>
				<label className="flex flex-col gap-1">
					<Label>Rating</Label>
					<Select
						value={c.rating}
						onChange={(e) =>
							setC({ ...c, rating: e.target.value as Counterparty["rating"] })
						}
					>
						{RATINGS.map((r) => (
							<option key={r}>{r}</option>
						))}
					</Select>
				</label>
				<label className="flex flex-col gap-1">
					<Label>Sector</Label>
					<Select
						value={c.sector}
						onChange={(e) =>
							setC({ ...c, sector: e.target.value as Counterparty["sector"] })
						}
					>
						{SECTORS.map((s) => (
							<option key={s.value} value={s.value}>
								{s.label}
							</option>
						))}
					</Select>
				</label>
				<label className="flex flex-col gap-1">
					<Label>Recovery (%)</Label>
					<Input
						type="number"
						min={0}
						max={90}
						step="any"
						value={Math.round(recovery * 1e4) / 100}
						onChange={(e) =>
							setC({ ...c, recovery: Number(e.target.value) / 100 })
						}
					/>
				</label>
			</div>

			<p className="max-w-3xl text-xs leading-relaxed text-ink-secondary">
				A master agreement (ISDA) lets all the trades under it close out as one
				net amount if a side defaults. Its collateral annex (CSA) says what each
				side posts in the meantime.
			</p>
			{sets.map((n, i) => (
				<fieldset
					key={n.id}
					className="flex min-w-0 flex-col gap-3 rounded-sm border border-hairline p-3"
				>
					<legend className="px-1 text-xs text-ink-secondary">
						Netting set {i + 1}
					</legend>
					<div className="flex flex-wrap items-end gap-3">
						<AgreementFields
							nettingSet={n}
							onChange={(change) => setNettingSet(n.id, change)}
						/>
						<Button
							type="button"
							size="sm"
							variant="ghost"
							disabled={inUse.has(n.id) || sets.length === 1}
							title={
								inUse.has(n.id)
									? "A trade is under this netting set: move it first"
									: "Remove this netting set"
							}
							onClick={() =>
								setC({ ...c, netting_sets: sets.filter((x) => x.id !== n.id) })
							}
						>
							<Trash2 className="size-3.5" /> Remove
						</Button>
					</div>
					{n.csa && (
						<CsaFields
							csa={n.csa}
							fixedMargin={!!agreementOf(n)}
							onChange={(csa) => setNettingSet(n.id, { csa })}
						/>
					)}
				</fieldset>
			))}

			<div className="flex flex-wrap gap-2">
				<Button
					type="button"
					size="sm"
					variant="secondary"
					disabled={sets.length >= 10}
					onClick={() =>
						setC({ ...c, netting_sets: [...sets, newNettingSet()] })
					}
				>
					<Plus className="size-3.5" /> Add netting set
				</Button>
				<Button
					type="button"
					size="sm"
					disabled={!valid}
					onClick={() => onSave({ ...c, name: c.name.trim() })}
				>
					Save counterparty
				</Button>
				<Button type="button" size="sm" variant="ghost" onClick={onCancel}>
					Cancel
				</Button>
			</div>
		</div>
	);
}
