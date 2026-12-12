import { PanelHeader, Skeleton } from "@/shared/ui";
import { TEXTBOOK, TEXTBOOK_PATHS, useTextbookCall } from "./textbookCall";

const INT = new Intl.NumberFormat("en");
const f = (x: number | null | undefined, digits: number) =>
	x == null ? "—" : x.toFixed(digits);

/**
 * The headline price of the hero: a live Monte-Carlo run, its standard
 * error, its adjoint greeks (the Monte Carlo has no theta; gamma comes from
 * the GPU's second-order bump, "—" on a server without one), and its
 * distance to the closed form in standard errors. Shows "—" when the API
 * does not answer, never a typed number.
 */
export function HeroPrice() {
	const q = useTextbookCall();
	const mc = q.data?.mc;
	const cf = q.data?.closedForm.npv;
	const se = mc?.mc_std_error ?? null;
	const z = mc && cf != null && se ? Math.abs(mc.npv - cf) / se : null;
	const g = mc?.greeks;
	const greeks: [string, number | null | undefined][] = [
		["Δ", g?.delta],
		["Γ", g?.gamma],
		["Vega", g?.vega],
		["ρ", g?.rho],
	];
	return (
		<div className="rounded-sm border border-hairline bg-surface">
			<PanelHeader
				label={
					<>
						European call{" "}
						<span className="normal-case">
							· S {TEXTBOOK.spot} · K {TEXTBOOK.strike} · 1Y · σ{" "}
							{TEXTBOOK.vol * 100}% · r {TEXTBOOK.rate * 100}%
						</span>
					</>
				}
			>
				{mc ? `${mc.device.toUpperCase()} · ${f(mc.compute_ms, 1)} ms` : null}
			</PanelHeader>
			<div className="grid grid-cols-2 font-mono sm:grid-cols-5">
				<div className="col-span-2 flex flex-col gap-1 border-b border-hairline px-4 py-3 sm:col-span-1 sm:border-r sm:border-b-0">
					<span className="text-2xs text-ink-muted">PV</span>
					{q.isLoading ? (
						<Skeleton className="h-6 w-20" />
					) : (
						<span className="text-lg font-medium text-accent tabular-nums">
							{f(mc?.npv, 4)}
						</span>
					)}
				</div>
				{greeks.map(([label, v]) => (
					<div key={label} className="flex flex-col gap-1 px-4 py-3">
						<span className="text-2xs text-ink-muted">{label}</span>
						<span className="text-sm text-ink tabular-nums">
							{q.isLoading ? "…" : f(v, 4)}
						</span>
					</div>
				))}
			</div>
			<p className="border-t border-hairline px-4 py-2 font-mono text-2xs leading-relaxed text-ink-muted">
				{mc ? (
					<>
						Monte Carlo, {INT.format(TEXTBOOK_PATHS)} Sobol paths: ± {f(se, 5)}{" "}
						(one standard error) · closed form {f(cf, 5)}
						{z != null && `, ${z.toFixed(1)} σ away`}
					</>
				) : q.isError ? (
					"— the pricing API did not answer"
				) : (
					"pricing on the server…"
				)}
			</p>
		</div>
	);
}
