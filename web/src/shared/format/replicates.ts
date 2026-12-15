/**
 * A randomised-QMC standard error and the interval it gives (issue 494).
 *
 * Under Sobol (and stratified sampling) the engines estimate the error from
 * the spread of B independent replicates, so error / std error follows a
 * Student t with B − 1 degrees of freedom, not a Gaussian (Hok and
 * Kucherenko 2022, "The importance of being scrambled", §2; Owen 2026,
 * "Randomized quasi-Monte Carlo integration", §5.6, on L'Ecuyer et al. 2023's
 * coverage study; measured over 300 seeds in
 * benchmarks/results/2026-12-15-rqmc-se-study.csv: |z| > 3 in 0.89 % of the
 * runs, 0.90 % for t(15)). A 95 % interval is therefore ±2.13 standard errors
 * at 16 replicates (±2.04 at 32), not ±1.96.
 */

/** "Sobol RQMC (16 batches …", "stratified sampling (16 batches)",
 * "stratified W(T) (16 replicates of …" (script_engine.cpp,
 * simulation_engine.hpp, black_scholes.cpp, simulation_engine_aad.hpp). */
const RQMC =
	/(?:Sobol RQMC|stratified sampling|stratified W\(T\)) \((\d+) (?:batches|replicates)\b/;
/** "multilevel QMC (time step, Sobol digital shift, 16 replicates)" (mlqmc.hpp). */
const MLQMC = /multilevel QMC \([^)]*?, (\d+) replicates\)/;

/** The independent replicates a run's standard error comes from, read from
 * its diagnostics; null for i.i.d. paths (pseudo-random, Philox). */
export function replicatesOf(
	diagnostics: string | null | undefined,
): number | null {
	const m = RQMC.exec(diagnostics ?? "") ?? MLQMC.exec(diagnostics ?? "");
	const b = m ? Number(m[1]) : NaN;
	return Number.isFinite(b) && b >= 2 ? b : null;
}

/** The 97.5 % quantile of a Student t with `dof` degrees of freedom, by the
 * Cornish-Fisher expansion of Abramowitz and Stegun 26.7.5 (within 1e-3 of
 * the exact quantile from dof = 4: 2.1314 at 15, 1.9600 in the limit). */
export function studentT975(dof: number): number {
	const z = 1.959963984540054;
	const z3 = z ** 3;
	const z5 = z ** 5;
	const z7 = z ** 7;
	return (
		z +
		(z3 + z) / (4 * dof) +
		(5 * z5 + 16 * z3 + 3 * z) / (96 * dof ** 2) +
		(3 * z7 + 19 * z5 + 17 * z3 - 15 * z) / (384 * dof ** 3) +
		(79 * z ** 9 + 776 * z7 + 1482 * z5 - 1920 * z3 - 945 * z) /
			(92160 * dof ** 4)
	);
}

/** What a standard error estimated from replicates means, for the page
 * (issue 494); null for i.i.d. paths, whose ±1.96 holds. */
export function replicatesNote(
	diagnostics: string | null | undefined,
): string | null {
	const b = replicatesOf(diagnostics);
	if (b == null) return null;
	const kind = /stratified/.test(diagnostics ?? "")
		? "stratified replicates"
		: "randomised-QMC batches";
	return `The ± is estimated from ${b} ${kind}, so a 95 % interval is ±${studentT975(b - 1).toFixed(2)} times it, not ±1.96.`;
}
