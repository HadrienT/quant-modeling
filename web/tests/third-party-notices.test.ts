import { describe, expect, it } from "vitest";
import {
	packageDir,
	renderNotices as noticesOf,
	type Package,
} from "../scripts/third-party-notices";

const pkg = (over: Partial<Package>): Package => ({
	name: "a",
	version: "1.0.0",
	licence: "MIT",
	author: "Ann",
	texts: ["Copyright Ann"],
	...over,
});

describe("third-party notices", () => {
	it("finds the package a module belongs to", () => {
		expect(packageDir("/w/node_modules/react/index.js")).toBe(
			"/w/node_modules/react",
		);
		expect(packageDir("\0/w/node_modules/@visx/axis/esm/a.js?commonjs")).toBe(
			"/w/node_modules/@visx/axis",
		);
		expect(packageDir("/w/node_modules/a/node_modules/b/i.js")).toBe(
			"/w/node_modules/a/node_modules/b",
		);
		expect(packageDir("/w/src/app/main.tsx")).toBeNull();
	});

	it("gives each package its licence text, in order", () => {
		const text = noticesOf([
			pkg({ name: "b", texts: ["Copyright Bob"] }),
			pkg({}),
		]);
		expect(text.indexOf("Copyright Ann")).toBeGreaterThan(0);
		expect(text.indexOf("Copyright Bob")).toBeGreaterThan(
			text.indexOf("Copyright Ann"),
		);
	});

	it("writes the MIT text for a package that forgot it", () => {
		expect(noticesOf([pkg({ texts: [] })])).toContain(
			"Permission is hereby granted",
		);
	});

	it("stops the build on a licence whose text is missing", () => {
		expect(() =>
			noticesOf([pkg({ licence: "BSD-3-Clause", texts: [] })]),
		).toThrow("ships no licence text");
	});
});
