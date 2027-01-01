import { readFileSync, writeFileSync } from "node:fs";
import { resolve } from "node:path";
import { describe, expect, it } from "vitest";
import type { z } from "zod";
import { CATALOG, DEFAULT_PRODUCT_KEY } from "@/shared/products";
import { pricingBody } from "./requestBody";

/**
 * The requests the Pricing page sends for every product at its default
 * inputs, under each model it offers (issue 403), as the API's kernel
 * warm-up reads them (api/app/page_requests.json): built here by the page's
 * own pricingBody, so the warm-up cannot drift from what a visitor's first
 * pricing asks for. A change of a product, a model or a default fails this
 * test; regenerate the file with
 *
 *     UPDATE_PAGE_REQUESTS=1 npx vitest run src/features/pricing/pageRequests.test.ts
 *
 * Monte-Carlo only (a closed form compiles nothing), on the device the page
 * defaults to ("auto"). Rates products have no model to choose and price on
 * the CPU: left out, as are the models with jumps, which have no kernel.
 */

const FILE = resolve(__dirname, "../../../../api/app/page_requests.json");

const CPU_ONLY = ["bates", "merton", "kou"];

type Entry = {
	product: string;
	model: string;
	/** the model the page opens with ("auto"): warmed first */
	default: boolean;
	body: unknown;
};

function pageRequests(): { default_product: string; requests: Entry[] } {
	const requests: Entry[] = [];
	for (const d of CATALOG) {
		if (!d.enabled || !d.scripted || d.scripted.market === "rates") continue;
		if (!d.engines.some((e) => e.key === "mc")) continue;
		const shape = (d.schema as z.AnyZodObject).shape;
		const offered: readonly string[] = shape.model?.options ?? [];
		const models = offered.filter((m) => !CPU_ONLY.includes(m));
		for (const model of models)
			requests.push({
				product: d.scripted.slug,
				model,
				default: model === d.defaults.model,
				body: pricingBody(d, { ...d.defaults, model }, "mc", "auto"),
			});
	}
	return {
		default_product: DEFAULT_PRODUCT_KEY.replace(/^script-/, ""),
		requests,
	};
}

describe("the Pricing page's default requests", () => {
	it("are the ones the kernel warm-up prices (api/app/page_requests.json)", () => {
		const built = `${JSON.stringify(pageRequests(), null, 1)}\n`;
		if (process.env.UPDATE_PAGE_REQUESTS) writeFileSync(FILE, built);
		expect(readFileSync(FILE, "utf8")).toBe(built);
	});

	it("cover every single-ticker model with a kernel and the default product", () => {
		const { requests, default_product } = pageRequests();
		const call = requests.filter((r) => r.product === default_product);
		expect(call.map((r) => r.model)).toEqual([
			"auto",
			"black_scholes",
			"local_vol",
			"heston",
			"slv",
		]);
		expect(call[0]!.body).toMatchObject({
			ticker: "SPY",
			greeks_method: "aad",
			device: "auto",
			rng: "philox",
		});
	});
});
