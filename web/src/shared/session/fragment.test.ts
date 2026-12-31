import { beforeEach, describe, expect, it } from "vitest";
import { parseAuthFragment, signInFlow } from "./fragment";

describe("parseAuthFragment", () => {
	beforeEach(() => localStorage.clear());

	it("takes the token of a sign-in this browser started, once", () => {
		const flow = signInFlow();
		expect(flow).toMatch(/^[0-9a-f]{32}$/);
		expect(signInFlow()).toBe(flow); // the same in every tab
		const hash = `#qm_auth=abc.def.ghi&qm_flow=${flow}`;
		expect(parseAuthFragment(hash)).toEqual({ token: "abc.def.ghi" });
		expect(parseAuthFragment(hash)?.token).toBeUndefined();
	});

	it("refuses the token of any other", () => {
		const started = [false, true];
		for (const s of started) {
			if (s) signInFlow();
			for (const flow of ["", "&qm_flow=", "&qm_flow=null", "&qm_flow=x"]) {
				const got = parseAuthFragment(`#qm_auth=abc.def.ghi${flow}`);
				expect(got?.token).toBeUndefined();
				expect(got?.error).toMatch(/not started here/);
			}
		}
	});

	it("extracts a decoded error reason", () => {
		expect(parseAuthFragment("#qm_auth_error=Invalid%20OAuth%20state")).toEqual(
			{
				error: "Invalid OAuth state",
			},
		);
	});

	it("ignores unrelated fragments, so anchors keep working", () => {
		expect(parseAuthFragment("")).toBeNull();
		expect(parseAuthFragment("#section-2")).toBeNull();
	});
});
