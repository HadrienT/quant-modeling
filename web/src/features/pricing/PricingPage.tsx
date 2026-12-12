import { useState } from "react";
import { Link } from "@tanstack/react-router";
import { BookText } from "lucide-react";
import { CATALOG_BY_KEY, ParamForm, ProductPicker } from "@/shared/products";
import { Disclaimer, SectionLabel, cn } from "@/shared/ui";
import { useNavPages } from "@/shared/session";
import { AddToPortfolio } from "./AddToPortfolio";
import { ComputeDevicePicker } from "./ComputeDevicePicker";
import { EngineAdvanced } from "./EngineAdvanced";
import { EngineChoice } from "./EngineChoice";
import { ResultsPanel } from "./ResultsPanel";
import { ScriptedPanel } from "./ScriptedPanel";
import { useWorkbench } from "./useWorkbench";
import { WorkbenchActions } from "./WorkbenchActions";
import { WorkbenchDiagnostics } from "./WorkbenchDiagnostics";

/** The pricing workbench (WP 07). Files in this feature stay under ~200 lines. */
export default function PricingPage() {
	const wb = useWorkbench();
	const { isShown } = useNavPages();
	const [showCompare, setShowCompare] = useState(!!wb.compare);

	return (
		// A workbench: full width, its three columns ruled from the header to the
		// footer (the direction A mockup), so the page's own padding is undone.
		<div className="grid grid-cols-1 gap-5 lg:-mx-4 lg:-my-5 lg:min-h-screen lg:grid-cols-[240px_minmax(360px,420px)_minmax(0,1fr)] lg:gap-0">
			<aside className="lg:border-r lg:border-hairline lg:p-4">
				<div className="lg:sticky lg:top-16">
					<ProductPicker selected={wb.productKey} onSelect={wb.setProduct} />
				</div>
			</aside>

			<section className="flex min-w-0 flex-col gap-4 lg:border-r lg:border-hairline lg:px-5 lg:pt-5">
				<header className="flex items-center gap-2">
					<h1 className="text-xl font-semibold text-ink">
						{wb.descriptor.label}
					</h1>
					<span className="ml-auto flex items-center gap-3">
						{/* a portfolio marks a real underlying, on the market's model */}
						{(wb.values as Record<string, unknown>).source !== "typed" &&
							!wb.overrides && (
								<AddToPortfolio productKey={wb.productKey} values={wb.values} />
							)}
						{isShown("/products") && (
							<Link
								to="/products"
								search={{ product: wb.productKey }}
								title="Full reference: payoff, assumptions, sources"
								className="inline-flex items-center gap-1 text-2xs text-ink-muted transition-colors hover:text-accent"
							>
								<BookText className="size-3.5" />
								Reference
							</Link>
						)}
					</span>
				</header>

				{wb.descriptor.engines.length > 1 && (
					<EngineChoice
						engines={wb.descriptor.engines}
						value={wb.engine}
						values={wb.values as Record<string, unknown>}
						onChange={wb.setEngine}
					/>
				)}

				<ParamForm
					key={`${wb.productKey}-${wb.engine}`}
					descriptor={wb.descriptor}
					values={wb.values}
					onChange={wb.setValues}
					hide={hiddenEngineFields(wb.engine)}
					optionsOnly
					engine={
						wb.engine === "mc"
							? {
									name: "Monte Carlo",
									summary: mcSummary(wb.values, wb.device),
									// a closed form runs on no device: only Monte Carlo
									// chooses one
									slot: (
										<>
											{wb.descriptor.gpu && (
												<ComputeDevicePicker
													device={wb.device}
													onChange={wb.setDevice}
												/>
											)}
											{wb.descriptor.scripted &&
												wb.descriptor.scripted.market !== "rates" && (
													<EngineAdvanced
														secondOrder={wb.secondOrder}
														onSecondOrder={wb.setSecondOrder}
														device={wb.device}
													/>
												)}
										</>
									),
								}
							: undefined
					}
				/>

				<WorkbenchActions
					comparing={showCompare}
					onCompare={(next) => {
						setShowCompare(next);
						wb.setCompare(next ? wb.values : null);
					}}
					onSnapshot={() => wb.setCompare(wb.values)}
				/>
			</section>

			<section className="flex min-w-0 flex-col gap-4 lg:p-5">
				<div className={cn(showCompare && "grid gap-4 xl:grid-cols-2")}>
					<div>
						{/* the engine tab says what priced it; a comparison names its sides */}
						<h2 className={showCompare ? "mb-2" : "sr-only"}>
							<SectionLabel>
								{showCompare ? "A · live · " : ""}
								{engineLabel(wb.descriptor, wb.engine)}
							</SectionLabel>
						</h2>
						<ResultsPanel
							descriptor={wb.descriptor}
							values={wb.pricedValues}
							engine={wb.engine}
							device={wb.device}
							onSecondOrder={wb.setSecondOrder}
						/>
						{wb.descriptor.scripted && (
							<div className="mt-4">
								<ScriptedPanel
									descriptor={wb.descriptor}
									values={wb.pricedValues}
									engine={wb.engine}
									device={wb.device}
									onOverrides={wb.setOverrides}
								/>
							</div>
						)}
						<div className="mt-4">
							<WorkbenchDiagnostics
								descriptor={wb.descriptor}
								values={wb.pricedValues}
								engine={wb.engine}
								device={wb.device}
								open={wb.diagnostics}
								onOpenChange={wb.setDiagnostics}
							/>
						</div>
					</div>
					{showCompare && wb.compare && (
						<div>
							<h2 className="mb-2">
								<SectionLabel>B · frozen</SectionLabel>
							</h2>
							<ResultsPanel
								descriptor={CATALOG_BY_KEY.get(wb.productKey) ?? wb.descriptor}
								values={wb.compare}
								engine={wb.engine}
								device={wb.device}
							/>
						</div>
					)}
				</div>
				<Disclaimer />
			</section>
		</div>
	);
}

/** Fields that only some engines read: the tabs above pick the engine, so a
 * second engine selector, or paths for a closed form, would only mislead. */
const ENGINE_ONLY: Record<string, readonly string[]> = {
	n_paths: ["mc"],
	seed: ["mc"],
	accuracy: ["mc"],
	precision_mode: ["mc"],
	precision_k: ["mc"],
	precision_pct: ["mc"],
	precision_abs: ["mc"],
	time_budget: ["mc"],
	// a closed form has no dynamics to choose
	model: ["mc"],
};

function hiddenEngineFields(engine: string): string[] {
	return [
		"engine",
		...Object.entries(ENGINE_ONLY)
			.filter(([, engines]) => !engines.includes(engine))
			.map(([name]) => name),
	];
}

const INT = new Intl.NumberFormat("en");

/** The engine panel's header: what will run ("50,000 paths · auto"). */
function mcSummary(values: Record<string, unknown>, device: string): string {
	const what =
		values.accuracy === "precision"
			? "precision target"
			: `${INT.format(Number(values.n_paths) || 0)} paths`;
	return `${what} · ${device}`;
}

function engineLabel(
	d: { engines: readonly { key: string; label: string }[] },
	engine: string,
): string {
	return d.engines.find((e) => e.key === engine)?.label ?? engine;
}
