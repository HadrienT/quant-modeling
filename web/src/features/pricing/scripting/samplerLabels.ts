import type { Sampler } from "./VarianceReductionFields";

/** The samplers' names, on their segments and in the engine summary. */
export const SAMPLER_LABELS: Record<Sampler, string> = {
	pseudo: "Pseudo-random",
	sobol: "Sobol + bridge",
	stratified: "Stratified W(T)",
};
