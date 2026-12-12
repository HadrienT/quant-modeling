import { useCallback, useMemo } from "react";
import { useNavigate, useSearch } from "@tanstack/react-router";
import { decodeParams, encodeParams } from "@/shared/products/workbenchLink";
import type { ComputeDevice } from "@/shared/api";
import {
	CATALOG_BY_KEY,
	DEFAULT_PRODUCT_KEY,
	resolveProductKey,
	type EngineKey,
} from "@/shared/products";
import { type ModelOverrides, withOverrides } from "./scripting/scenario";

/**
 * All view state lives in the URL (WP 07 §6): a pricing session is a link.
 * `p` is a base64url-encoded JSON of the form values, `ov` the model
 * scenario's edited parameters (issue 402).
 */

export type WorkbenchState = {
	productKey: string;
	engine: EngineKey;
	values: Record<string, unknown>;
	compare: Record<string, unknown> | null;
};

const encode = encodeParams;
const decode = decodeParams;

export function useWorkbench() {
	const search = useSearch({ from: "/price" });
	const navigate = useNavigate({ from: "/price" });

	// A former key (a product a script now prices) opens that script.
	const asked = resolveProductKey(search.product);
	const productKey =
		asked && CATALOG_BY_KEY.has(asked) ? asked : DEFAULT_PRODUCT_KEY;
	const descriptor = CATALOG_BY_KEY.get(productKey)!;

	// An engine the product does not offer (an old link to a tree, gone from
	// the site in issue 313) opens its default: the PDE when it covers the
	// product, else Monte Carlo (WP 36 D4); a greyed one stays chosen, the
	// API then says why, and no other engine prices in its place.
	const engine = (
		descriptor.engines.some((e) => e.key === search.engine)
			? search.engine
			: (descriptor.defaultEngine ?? descriptor.engines[0]!.key)
	) as EngineKey;
	const values = useMemo(
		() => ({ ...descriptor.defaults, ...decode(search.p, {}) }),
		[descriptor, search.p],
	);
	const compare = decode<Record<string, unknown> | null>(search.compare, null);
	// A model scenario edits the calibration of these inputs: any change of
	// the inputs drops it (setValues, setProduct).
	const overrides = decode<ModelOverrides | null>(search.ov, null);
	// The second order (issue 430) rides in the priced values like a model
	// scenario: requestBody turns it into `second_order`, and the form's own
	// values, the link's `p`, stay the term sheet.
	const secondOrder = search.so === true;
	const pricedValues = useMemo(
		() => ({
			...withOverrides(values, overrides),
			...(secondOrder ? { second_order: true } : {}),
		}),
		[values, search.ov, secondOrder], // eslint-disable-line react-hooks/exhaustive-deps
	);
	// Auto by default: the GPU when the server has one and the run suits it,
	// the CPU otherwise -- the response says where it ran.
	const device: ComputeDevice = search.device ?? "auto";
	const diagnostics = search.diag === true;

	const setProduct = useCallback(
		(key: string) => {
			navigate({
				search: (prev) => ({
					product: key,
					engine: undefined,
					p: undefined,
					diag: prev.diag,
				}),
			});
		},
		[navigate],
	);

	const setEngine = useCallback(
		(e: EngineKey) => {
			// a closed form has no calibrated model to edit
			navigate({ search: (prev) => ({ ...prev, engine: e, ov: undefined }) });
		},
		[navigate],
	);

	const setValues = useCallback(
		(next: Record<string, unknown>) => {
			navigate({
				search: (prev) => ({ ...prev, p: encode(next), ov: undefined }),
			});
		},
		[navigate],
	);

	// Only Monte-Carlo runs on the GPU: asking for it outright switches the
	// engine; Auto leaves a closed form alone.
	const setDevice = useCallback(
		(d: ComputeDevice) => {
			navigate({
				search: (prev) => ({
					...prev,
					device: d === "auto" ? undefined : d,
					engine: d === "gpu" ? "mc" : prev.engine,
				}),
			});
		},
		[navigate],
	);

	const setCompare = useCallback(
		(next: Record<string, unknown> | null) => {
			navigate({
				search: (prev) => ({
					...prev,
					compare: next ? encode(next) : undefined,
				}),
			});
		},
		[navigate],
	);

	const setOverrides = useCallback(
		(next: ModelOverrides | null) => {
			navigate({
				search: (prev) => ({ ...prev, ov: next ? encode(next) : undefined }),
			});
		},
		[navigate],
	);

	const setSecondOrder = useCallback(
		(on: boolean) => {
			navigate({ search: (prev) => ({ ...prev, so: on || undefined }) });
		},
		[navigate],
	);

	const setDiagnostics = useCallback(
		(open: boolean) => {
			navigate({
				search: (prev) => ({ ...prev, diag: open || undefined }),
				replace: true,
			});
		},
		[navigate],
	);

	return {
		descriptor,
		productKey,
		engine,
		values,
		pricedValues,
		overrides,
		setOverrides,
		compare,
		device,
		setDevice,
		setProduct,
		setEngine,
		setValues,
		setCompare,
		diagnostics,
		setDiagnostics,
		secondOrder,
		setSecondOrder,
	};
}
