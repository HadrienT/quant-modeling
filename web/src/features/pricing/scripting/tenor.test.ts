import { describe, expect, it } from "vitest";
import { tenorLabels } from "./tenor";

const SECOND = 1 / (365 * 86400);

describe("tenorLabels", () => {
	it("keeps the short labels of pillars far apart", () => {
		expect(tenorLabels([4 / 365, 30 / 365, 0.26, 1.5])).toEqual([
			"4 d",
			"30 d",
			"0.26 y",
			"1.50 y",
		]);
	});

	it("tells apart pillars that round alike, a dividend's a second apart", () => {
		const times = [
			4 / 365,
			4.3 / 365,
			4.3 / 365 + SECOND,
			0.2603,
			0.2611,
			0.2611 + SECOND,
		];
		const labels = tenorLabels(times);
		expect(new Set(labels).size).toBe(times.length);
		expect(labels[0]).toBe("4.0 d");
		expect(labels[1]).toMatch(/^4\.30+ d$/);
		expect(labels[3]).toBe("0.260 y");
		for (const l of labels) expect(l).toMatch(/^\d+(\.\d+)? [dy]$/);
	});
});
