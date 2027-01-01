import { describe, expect, it } from "vitest";
import { SCRIPTED_PRODUCTS } from "./scripted";
import {
	CITE,
	citedRefs,
	implementationOf,
	measuredOf,
} from "./implementation";
import { METHOD_REFS } from "./methodRefs";

describe("How it is implemented", () => {
	it("measures every product of the library", () => {
		for (const p of SCRIPTED_PRODUCTS)
			expect(measuredOf(p.slug), p.slug).toBeDefined();
	});

	it("cites only references that exist, each numbered once", () => {
		for (const p of SCRIPTED_PRODUCTS) {
			const impl = implementationOf(p);
			if (!impl || "notice" in impl) continue;
			const keys = impl.refs.map((r) => r.key);
			expect(new Set(keys).size, p.slug).toBe(keys.length);
			for (const { key, ref } of impl.refs)
				expect(ref, `${p.slug}: ${key}`).toBeDefined();
			for (const s of impl.sections)
				for (const l of s.lines) {
					expect(l.text.trim(), `${p.slug} ${l.label}`).not.toBe("");
					// a citation outside the [@key] syntax would not be numbered
					expect(l.text.replace(CITE, ""), p.slug).not.toMatch(/\[@|@\w+\]/);
				}
		}
	});

	it("gives every reference a label, a citation and a DOI link if any", () => {
		for (const [key, r] of Object.entries(METHOD_REFS)) {
			expect(r.label, key).toMatch(/\(\d{4}[a-d]?\)$/);
			expect(r.cite.length, key).toBeGreaterThan(20);
			if ("url" in r) expect(r.url, key).toMatch(/^https:\/\/doi\.org\/10\./);
		}
	});

	it("numbers references by first citation", () => {
		const refs = citedRefs([
			{
				title: "t",
				lines: [
					{ label: "a", text: "x [@sobol; @joeKuo] y [@sobol]" },
					{ label: "b", text: "z [@lsm]" },
				],
			},
		]);
		expect(refs.map((r) => r.key)).toEqual(["sobol", "joeKuo", "lsm"]);
	});

	it("describes the digitals' last-step greeks, smoothed only under the fallback models (#641)", () => {
		for (const slug of ["digital-call", "digital-put"]) {
			expect(measuredOf(slug)?.greeks_smoothing, slug).toBe("last-step");
			const p = SCRIPTED_PRODUCTS.find((x) => x.slug === slug)!;
			const impl = implementationOf(p);
			if (!impl || "notice" in impl) throw new Error(`${slug}: no panel`);
			const greeks = impl.sections
				.flatMap((s) => s.lines)
				.find((l) => l.label === "Greeks")!.text;
			expect(greeks, slug).toMatch(/\[@gilesSzpruch\]/);
			expect(greeks, slug).toMatch(
				/Black-Scholes and local volatility the greeks are that probability's own pathwise derivatives/,
			);
			// the smoothed second run, only under api/app's LAST_STEP_FALLBACK_MODELS
			expect(greeks, slug).toMatch(
				/Under Heston, stochastic-local volatility, rough Bergomi, the Hull-White models and those with jumps .* second run on the threshold smoothed over a half-width of 3 % of the initial level/,
			);
			expect(greeks, slug).not.toMatch(/comparisons are smoothed|Vibrato/);
			expect(
				impl.refs.map((r) => r.key),
				slug,
			).toContain("gilesSzpruch");
		}
	});

	it("says which models integrate the thresholds instead of smoothing them (#747)", () => {
		const greeksOf = (slug: string) => {
			const impl = implementationOf(
				SCRIPTED_PRODUCTS.find((x) => x.slug === slug)!,
			);
			if (!impl || "notice" in impl) throw new Error(`${slug}: no panel`);
			return impl.sections
				.flatMap((s) => s.lines)
				.find((l) => l.label === "Greeks")!.text;
		};
		const both =
			/Under Heston and stochastic-local volatility, though, that second run smooths nothing.*\[@bayerSmoothing\]/;
		expect(greeksOf("up-and-out-call")).toMatch(both);
		expect(greeksOf("shark-fin")).toMatch(both);
		expect(greeksOf("athena-autocall")).toMatch(
			/Under Heston, though, that second run smooths nothing/,
		);
		expect(greeksOf("one-touch")).not.toMatch(/smooths nothing/);
	});

	it("describes the multi-asset products' smoothed greeks on each performance (#721)", () => {
		const greeksOf = (slug: string) => {
			const p = SCRIPTED_PRODUCTS.find((x) => x.slug === slug)!;
			const impl = implementationOf(p);
			if (!impl || "notice" in impl) throw new Error(`${slug}: no panel`);
			return impl.sections
				.flatMap((s) => s.lines)
				.find((l) => l.label === "Greeks")!.text;
		};
		expect(greeksOf("worst-of-autocall")).toMatch(
			/half-width of 5 % of each underlying's initial level, on its performance/,
		);
		expect(greeksOf("worst-of-autocall")).toMatch(/the gamma matrix/);
		expect(greeksOf("worst-of-autocall")).not.toMatch(/Vibrato/);
		expect(greeksOf("one-touch")).toMatch(/1 % of the initial level/);
		expect(greeksOf("himalaya")).toMatch(/greeks are unsmoothed/);
		expect(greeksOf("himalaya")).not.toMatch(/comparisons are smoothed/);
	});

	it("is written in English", () => {
		for (const p of SCRIPTED_PRODUCTS) {
			const impl = implementationOf(p);
			if (!impl || "notice" in impl) continue;
			for (const s of impl.sections)
				for (const l of s.lines) expect(l.text, p.slug).not.toMatch(/[éèêàùç]/);
		}
	});
});
