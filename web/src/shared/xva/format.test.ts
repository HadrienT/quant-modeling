import { describe, expect, it } from "vitest";
import { amount } from "./format";

describe("amount", () => {
	it("never shows a negative zero", () => {
		// A value of a few cents below zero, and an exact one.
		expect(amount(-0.3)).toBe("0");
		expect(amount(-0)).toBe("0");
	});

	it("keeps the sign and the rounding of the others", () => {
		expect(amount(-1234.6)).toBe("-1,235");
		expect(amount(0.6)).toBe("1");
		expect(amount(null)).toBe("—");
	});
});
