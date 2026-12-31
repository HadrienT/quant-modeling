import { describe, expect, it } from "vitest";
import { securityTxt } from "../scripts/security-txt";

describe("security.txt (RFC 9116)", () => {
	const now = new Date("2027-01-01T00:00:00Z");
	const fields = new Map(
		securityTxt(now)
			.trim()
			.split("\n")
			.map((line) => {
				const colon = line.indexOf(": ");
				return [line.slice(0, colon), line.slice(colon + 2)] as const;
			}),
	);

	it("has the two required fields", () => {
		expect(fields.get("Contact")).toBe("mailto:contact@tramonihadrien.com");
		expect(fields.get("Expires")).toBe("2027-11-27T00:00:00Z");
	});

	it("points at the page that states the rules", () => {
		expect(fields.get("Policy")).toBe(
			"https://quant.tramonihadrien.com/security",
		);
	});
});
