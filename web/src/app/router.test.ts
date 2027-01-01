import { describe, expect, it } from "vitest";
import { router } from "./router";

/**
 * A tab opened before a deployment asks for page modules that are gone. Only
 * `lazyRouteComponent` recovers (it reloads the page once); React's `lazy`
 * crashed the whole site. The first is recognised by its `preload`.
 */
describe("routes", () => {
	it("load their page with lazyRouteComponent", () => {
		const pages = Object.values(router.routesById).filter(
			(r) => r.id !== "__root__" && r.options.component,
		);
		expect(pages.length).toBeGreaterThan(15);
		const wrong = pages.filter(
			(r) =>
				typeof (r.options.component as { preload?: unknown }).preload !==
				"function",
		);
		expect(wrong.map((r) => r.id)).toEqual([]);
	});
});
