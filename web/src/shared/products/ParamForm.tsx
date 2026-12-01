import { useEffect } from "react";
import { useForm } from "react-hook-form";
import { zodResolver } from "@hookform/resolvers/zod";
import { TickerList, TickerSelect } from "@/shared/market";
import { Input, Label } from "@/shared/ui";
import { TypedAssets } from "./TypedAssets";
import type { ProductDescriptor } from "./types";
import { fieldsFromSchema } from "./zodFields";

/**
 * Form derived entirely from the product's zod schema (WP 07 §2). Only the
 * selected product's fields exist; changing product remounts this component via
 * a `key`, so there is never residual state.
 */
export function ParamForm({
	descriptor,
	values,
	onChange,
	hide = [],
	optionsOnly = false,
}: {
	descriptor: ProductDescriptor;
	values: Record<string, unknown>;
	onChange: (v: Record<string, unknown>) => void;
	/** fields set elsewhere: not shown, still validated with their values */
	hide?: readonly string[];
	/** ticker fields offer only the tickers with an option chain (Pricing) */
	optionsOnly?: boolean;
}) {
	const fields = fieldsFromSchema(descriptor.schema, descriptor.fields).filter(
		(f) => !hide.includes(f.name),
	);
	const {
		register,
		watch,
		setValue,
		formState: { errors },
	} = useForm({
		resolver: zodResolver(descriptor.schema as never),
		defaultValues: values as never,
		mode: "onChange",
	});

	// push valid form state up (debounced by the browser's input cadence)
	useEffect(() => {
		const sub = watch((v) => onChange(v as Record<string, unknown>));
		return () => sub.unsubscribe();
	}, [watch, onChange]);

	const groups = ["contract", "market", "engine"] as const;
	// a field shown only in one mode (the market inputs typed or read)
	const current = watch() as Record<string, unknown>;
	const shown = fields.filter((f) => !f.when || f.when(current));

	return (
		<form className="flex flex-col gap-4">
			{groups.map((g) => {
				const fs = shown.filter((f) => f.group === g);
				if (!fs.length) return null;
				return (
					<fieldset key={g} className="flex flex-col gap-2">
						<legend className="text-2xs font-semibold tracking-wide text-ink-muted uppercase">
							{g}
						</legend>
						<div className="grid grid-cols-2 gap-2">
							{fs.map((f) => {
								const err = (errors as Record<string, { message?: string }>)[
									f.name
								]?.message;
								return (
									<div
										key={f.name}
										className={
											f.widget
												? "col-span-2 flex flex-col gap-1"
												: "flex flex-col gap-1"
										}
									>
										<Label htmlFor={`f-${f.name}`}>
											{f.name === "is_call" ? "Option type" : f.label}
											{f.unit ? ` (${f.unit})` : ""}
										</Label>
										{f.widget === "ticker" ? (
											<TickerSelect
												optionsOnly={optionsOnly}
												value={String(watch(f.name as never) ?? "")}
												onChange={(t) =>
													setValue(f.name as never, t as never, {
														shouldValidate: true,
														shouldDirty: true,
													})
												}
											/>
										) : f.widget === "assets" ? (
											<TypedAssets
												value={String(watch(f.name as never) ?? "")}
												count={f.count ?? 1}
												onChange={(t) =>
													setValue(f.name as never, t as never, {
														shouldValidate: true,
														shouldDirty: true,
													})
												}
											/>
										) : f.widget === "tickers" ? (
											<TickerList
												optionsOnly={optionsOnly}
												value={String(watch(f.name as never) ?? "")}
												count={f.count ?? 1}
												onChange={(t) =>
													setValue(f.name as never, t as never, {
														shouldValidate: true,
														shouldDirty: true,
													})
												}
											/>
										) : f.name === "is_call" ? (
											<button
												type="button"
												id={`f-${f.name}`}
												title="Click to switch between a call and a put"
												onClick={() =>
													setValue(
														"is_call" as never,
														!watch("is_call" as never) as never,
														{ shouldValidate: true, shouldDirty: true },
													)
												}
												className="h-9 rounded-sm border border-accent bg-accent/10 px-3 text-left text-sm font-medium text-ink"
											>
												{watch("is_call" as never) ? "Call" : "Put"}
											</button>
										) : f.kind === "boolean" ? (
											<label className="flex h-9 items-center gap-2 text-sm text-ink">
												<input
													id={`f-${f.name}`}
													type="checkbox"
													{...register(f.name as never)}
												/>
												{f.label}
											</label>
										) : f.kind === "enum" ? (
											<select
												id={`f-${f.name}`}
												className="h-9 rounded-sm border border-hairline bg-surface px-2 text-sm text-ink"
												{...register(f.name as never)}
											>
												{f.options!.map((o) => (
													<option key={o} value={o}>
														{f.optionLabels?.[o] ?? o}
													</option>
												))}
											</select>
										) : (
											<Input
												id={`f-${f.name}`}
												type={f.kind === "number" ? "number" : "text"}
												step={f.step}
												{...register(f.name as never)}
											/>
										)}
										{f.hint && !err && (
											<span className="text-2xs text-ink-muted">{f.hint}</span>
										)}
										{err && (
											<span className="text-2xs text-critical">{err}</span>
										)}
									</div>
								);
							})}
						</div>
					</fieldset>
				);
			})}
		</form>
	);
}
