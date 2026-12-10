import type { ComputeDevice } from "@/shared/api";
import type { EngineKey, ProductDescriptor } from "@/shared/products";
import { splitOverrides } from "./scripting/scenario";

/**
 * The request a workbench panel prices -- one function, so that every panel
 * reading the same pricing builds the same body and shares one query.
 * GPU-capable Monte-Carlo gets `device`; off the CPU it also gets Philox,
 * the GPU's generator (blueprint WP 19 §2.3), while a plain CPU run keeps
 * the historical PCG32 stream and its numbers. A product of the script
 * library asks for its greeks by adjoint (AAD), as the scripting page does:
 * the API computes none unless asked (`greeks_method`, "none" by default).
 * A model scenario's edits ride in the values (scripting/scenario.ts) and
 * become `model_overrides`. The second order (gamma, vanna, volga, issue
 * 430) is asked of a Monte-Carlo script only, never of a rates product,
 * whose greeks are the curve's.
 */
export function pricingBody(
	descriptor: ProductDescriptor,
	values: Record<string, unknown>,
	engine: string,
	device: ComputeDevice,
): unknown {
	const { form: all, overrides } = splitOverrides(values);
	const { second_order: secondOrder, ...form } = all;
	const request = descriptor.toRequest(form, engine as EngineKey);
	const scripted = descriptor.scripted
		? {
				...(request as object),
				greeks_method: "aad",
				...(secondOrder === true &&
				engine === "mc" &&
				descriptor.scripted.market !== "rates"
					? { second_order: true }
					: {}),
			}
		: request;
	const base = overrides
		? { ...(scripted as object), model_overrides: overrides }
		: scripted;
	if (!descriptor.gpu || engine !== "mc") return base;
	return {
		...(base as object),
		device,
		...(device === "cpu" ? {} : { rng: "philox" }),
	};
}
