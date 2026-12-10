import { type ReactNode, useEffect } from "react";
import { useForm } from "react-hook-form";
import { zodResolver } from "@hookform/resolvers/zod";
import { TickerList, TickerSelect } from "@/shared/market";
import { Input, Label, SectionLabel, Segmented, Select, cn } from "@/shared/ui";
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
	engine,
}: {
	descriptor: ProductDescriptor;
	values: Record<string, unknown>;
	onChange: (v: Record<string, unknown>) => void;
	/** fields set elsewhere: not shown, still validated with their values */
	hide?: readonly string[];
	/** ticker fields offer only the tickers with an option chain (Pricing) */
	optionsOnly?: boolean;
	/**
	 * Section 03 as the engine panel (skill §6): framed in the accent line,
	 * its header naming the engine and summing up what will run, `slot`
	 * (the Compute choice) first. Without it, a plain numbered section.
	 */
	engine?: { name: string; summary?: ReactNode; slot?: ReactNode };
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
				const panel = g === "engine" && engine;
				if (!fs.length && !(panel && engine.slot)) return null;
				const number = String(groups.indexOf(g) + 1).padStart(2, "0");
				return (
					<fieldset
						key={g}
						className={cn(
							"flex min-w-0 flex-col gap-2",
							panel &&
								"gap-0 rounded-md border border-accent-line bg-accent-soft/30",
						)}
					>
						{panel ? (
							<>
								<legend className="sr-only">
									{number} Engine · {engine.name}
								</legend>
								<div className="flex flex-wrap items-baseline justify-between gap-x-3 gap-y-1 border-b border-accent-line px-4 py-2.5 font-mono text-2xs tracking-wide uppercase">
									<span className="text-accent">
										{number} Engine · {engine.name}
									</span>
									{engine.summary && (
										<span className="text-ink-secondary normal-case">
											{engine.summary}
										</span>
									)}
								</div>
							</>
						) : (
							<legend className="mb-2">
								<SectionLabel>
									{number} {g}
								</SectionLabel>
							</legend>
						)}
						{panel && engine.slot && (
							<div className="px-4 pt-3">{engine.slot}</div>
						)}
						<div
							className={cn("grid grid-cols-2 gap-x-3 gap-y-3", panel && "p-4")}
						>
							{fs.map((f) => {
								const err = (errors as Record<string, { message?: string }>)[
									f.name
								]?.message;
								return (
									<div
										key={f.name}
										className={
											f.widget || wide(f) || (f.kind === "enum" && segmented(f))
												? "col-span-2 flex flex-col gap-1"
												: "flex min-w-0 flex-col gap-1"
										}
									>
										<Label htmlFor={`f-${f.name}`}>
											{f.name === "is_call" ? "Option type" : f.label}
											{f.unit ? `, ${f.unit}` : ""}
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
											<Segmented
												label="Option type"
												value={watch("is_call" as never) ? "call" : "put"}
												options={[
													{ value: "call", label: "Call" },
													{ value: "put", label: "Put" },
												]}
												onChange={(v) =>
													setValue(
														"is_call" as never,
														(v === "call") as never,
														{
															shouldValidate: true,
															shouldDirty: true,
														},
													)
												}
											/>
										) : f.kind === "boolean" ? (
											<label className="flex h-control items-center gap-2 text-sm text-ink max-sm:h-control-lg">
												<input
													id={`f-${f.name}`}
													type="checkbox"
													{...register(f.name as never)}
												/>
												{f.label}
											</label>
										) : f.kind === "enum" && segmented(f) ? (
											<Segmented
												label={f.label}
												fill
												value={String(watch(f.name as never) ?? "")}
												options={f.options!.map((o) => ({
													value: o,
													label: f.optionLabels?.[o] ?? o,
												}))}
												onChange={(v) =>
													setValue(f.name as never, v as never, {
														shouldValidate: true,
														shouldDirty: true,
													})
												}
											/>
										) : f.kind === "enum" ? (
											<Select
												id={`f-${f.name}`}
												className="w-full"
												{...register(f.name as never)}
											>
												{f.options!.map((o) => (
													<option key={o} value={o}>
														{f.optionLabels?.[o] ?? o}
													</option>
												))}
											</Select>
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

/** Two or three short exclusive options: joined segments, not a select
 * (skill §6 and §9). */
function segmented(f: {
	options?: readonly string[];
	optionLabels?: Record<string, string>;
}) {
	const o = f.options ?? [];
	return (
		o.length >= 2 &&
		o.length <= 3 &&
		o.every((x) => (f.optionLabels?.[x] ?? x).length <= 20)
	);
}

/** An option list whose longest label would be cut in half a row (issue 510)
 * takes the whole row. */
function wide(f: {
	kind?: string;
	options?: readonly string[];
	optionLabels?: Record<string, string>;
}) {
	if (f.kind !== "enum" || !f.options) return false;
	return f.options.some((o) => (f.optionLabels?.[o] ?? o).length > 22);
}
