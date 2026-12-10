import { useMemo, useState } from "react";
import {
	type ComputeDevice,
	useComputeDevices,
	usePricing,
} from "@/shared/api";
import type { ProductDescriptor } from "@/shared/products";
import { cn } from "@/shared/ui";
import { ConvergencePanel } from "./ConvergencePanel";
import { DeviceRace } from "./DeviceRace";
import { MarketVegaPanel } from "./MarketVegaPanel";
import { ModelComparison } from "./ModelComparison";
import { RatesScriptDiagnostics } from "./rates/RatesScriptDiagnostics";
import { pricingBody } from "./requestBody";

/**
 * What a quant opens to check a price, not what a visitor reads first
 * (WP 28, lot U3): Monte Carlo convergence, the CPU / GPU race, the model
 * comparison and the vega to market quotes, as tabs under the result (skill
 * §7.5). Closed by default, its state in the URL (`?diag=true`) so a shared
 * link reopens it. Nothing is priced while it is closed: a panel mounts, and
 * asks the API, only once its tab is opened.
 */
export function WorkbenchDiagnostics({
	descriptor,
	values,
	engine,
	device,
	open,
	onOpenChange,
}: {
	descriptor: ProductDescriptor;
	values: Record<string, unknown>;
	engine: string;
	device: ComputeDevice;
	open: boolean;
	onOpenChange: (open: boolean) => void;
}) {
	const devices = useComputeDevices();
	const [tab, setTab] = useState<Tab>();
	const isMc = engine === "mc";
	// Model comparison and market vega reprice the script by Monte-Carlo: not
	// offered next to its closed form.
	// Typed inputs have no market to compare models on or take a vega to.
	const typed = values.source === "typed";
	const script = isMc && !typed ? descriptor.scripted : undefined;
	// The race needs a GPU on the server, not only a product that runs on one.
	const race =
		descriptor.gpu &&
		descriptor.endpoint &&
		(devices.data?.gpus ?? []).length > 0;
	// A swap or swaption script: the rates engines on the same trade, under
	// either engine.
	const sofr = descriptor.scripted?.curve === "sofr" && !typed;
	const single = script && script.underlyings === 1 && !script.market;
	const tabs = (
		[
			sofr && { key: "rates", label: "Rates engines" },
			isMc && { key: "convergence", label: "Convergence" },
			race && { key: "race", label: "CPU / GPU race" },
			single && { key: "compare", label: "Model comparison" },
			single && { key: "vega", label: "Market vega" },
			script && !single && { key: "compare", label: "Model comparison" },
		] as (false | undefined | { key: Tab; label: string })[]
	).filter((t): t is { key: Tab; label: string } => !!t);
	if (tabs.length === 0) return null;
	const current = tabs.find((x) => x.key === tab) ?? tabs[0]!;
	return (
		<section className="flex flex-col">
			<div
				role="tablist"
				aria-label="Diagnostics"
				className="flex items-stretch gap-1 overflow-x-auto border-b border-hairline"
			>
				{tabs.map((x) => {
					const on = open && x.key === current.key;
					return (
						<button
							key={x.key}
							type="button"
							role="tab"
							aria-selected={on}
							onClick={() => {
								if (on) return onOpenChange(false);
								setTab(x.key);
								onOpenChange(true);
							}}
							className={cn(
								"-mb-px border-b-2 px-3 py-2.5 text-sm whitespace-nowrap transition-colors max-sm:py-3",
								on
									? "border-accent text-ink"
									: "border-transparent text-ink-muted hover:text-ink",
							)}
						>
							{x.label}
						</button>
					);
				})}
			</div>
			{open ? (
				<div role="tabpanel" className="flex flex-col gap-4 pt-4">
					<Panels
						tab={current.key}
						descriptor={descriptor}
						values={values}
						engine={engine}
						device={device}
					/>
				</div>
			) : (
				<p className="pt-2 text-2xs text-ink-muted">
					Each check prices again on the server, so it runs only once its tab is
					opened.
				</p>
			)}
		</section>
	);
}

type Tab = "rates" | "convergence" | "race" | "compare" | "vega";

function Panels({
	tab,
	descriptor,
	values,
	engine,
	device,
}: {
	tab: Tab;
	descriptor: ProductDescriptor;
	values: Record<string, unknown>;
	engine: string;
	device: ComputeDevice;
}) {
	const body = useMemo(
		() => pricingBody(descriptor, values, engine, device),
		[descriptor, values, engine, device],
	);
	// The same query as the results above: read from the cache, not priced again.
	const q = usePricing({ endpoint: descriptor.endpoint ?? null, body });
	const script = values.source === "typed" ? undefined : descriptor.scripted;
	if (tab === "rates" && script?.curve === "sofr")
		return <RatesScriptDiagnostics product={script} values={values} />;
	if (tab === "convergence")
		return q.data ? (
			<ConvergencePanel
				endpoint={descriptor.endpoint ?? null}
				body={body}
				priced={q.data}
			/>
		) : null;
	if (tab === "race" && descriptor.endpoint)
		return (
			<DeviceRace
				endpoint={descriptor.endpoint}
				body={descriptor.toRequest(values, "mc") as Record<string, unknown>}
				paths={Number(values.n_paths) || 0}
			/>
		);
	if (!script || script.market) return null;
	if (script.underlyings !== 1)
		return (
			<p className="text-2xs text-ink-muted">
				Several underlyings: correlated Black-Scholes is the only multi-asset
				model for scripts, so there is nothing to compare yet.
			</p>
		);
	if (tab === "compare")
		return <ModelComparison product={script} values={values} />;
	return <MarketVegaPanel body={body} />;
}
