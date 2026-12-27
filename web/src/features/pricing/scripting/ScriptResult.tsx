import { useEffect, useRef } from "react";
import { SectionLabel } from "@/shared/ui";
import { deviceLabel, type PricingResult } from "@/shared/api";
import { replicatesNote } from "@/shared/format";
import { ComputeTime, Uncertainty } from "@/shared/ui/density";
import { ComputeBreakdown } from "@/shared/ui/compute-breakdown";
import { McAccuracy } from "../McAccuracy";
import { ScriptGreeks } from "./ScriptGreeks";
import { SecondOrderRefused } from "./SecondOrderGreeks";
import { secondOrderRefusal } from "./secondOrderRefusal";

/** A scripted product's price, its Monte-Carlo error, its time-step bias and
 * how long it took,
 * then its greeks when they were asked for. Each new price is scrolled into
 * view: the form above it can be long. */
export function ScriptResult({ result: r }: { result: PricingResult }) {
	const ref = useRef<HTMLDivElement>(null);
	const refused = secondOrderRefusal(r.diagnostics ?? "");
	useEffect(() => {
		ref.current?.scrollIntoView?.({ behavior: "smooth", block: "nearest" });
	}, [r]);
	return (
		<div ref={ref} className="flex scroll-mt-20 flex-col gap-4">
			<div className="rounded-sm border border-hairline bg-surface">
				<div className="flex flex-wrap items-center justify-between gap-2 border-b border-hairline px-4 py-2">
					<SectionLabel>Present value · on {deviceLabel(r)}</SectionLabel>
					<ComputeTime computeMs={r.compute_ms} roundTripMs={r.round_trip_ms} />
				</div>
				<div className="flex flex-col gap-3 px-4 py-4">
					<Uncertainty
						value={r.npv}
						stdError={r.mc_std_error}
						magnitude="price"
						emphasis
					/>
					<ComputeBreakdown
						timings={r.timings}
						engine="mc"
						kernels={r.kernels}
					/>
					<McAccuracy r={r} />
					{r.diagnostics && (
						<details className="text-2xs text-ink-muted">
							<summary className="cursor-pointer select-none">
								Engine details
							</summary>
							<p className="mt-1 font-mono break-words">{r.diagnostics}</p>
						</details>
					)}
				</div>
			</div>
			{r.risks && r.risks.length > 0 && (
				<ScriptGreeks
					risks={r.risks}
					intervalNote={replicatesNote(r.diagnostics)}
					secondOrder={
						r.second_order_method
							? {
									greeks: r.greeks,
									method: r.second_order_method,
									block: r.second_order,
								}
							: undefined
					}
				/>
			)}
			{refused && <SecondOrderRefused reason={refused} />}
		</div>
	);
}
