import { beforeEach, describe, expect, it, vi } from "vitest";
import { parseAuthFragment, signInFlow } from "./fragment";

describe("parseAuthFragment", () => {
	beforeEach(() => localStorage.clear());

	it("takes the token of a sign-in this browser started, in any tab", () => {
		const flow = signInFlow();
		expect(flow).toMatch(/^[0-9a-f]{32}$/);
		expect(signInFlow()).toBe(flow); // the same in every tab
		const hash = `#qm_auth=abc.def.ghi&qm_flow=${flow}`;
		expect(parseAuthFragment(hash)).toEqual({ token: "abc.def.ghi" });
		expect(parseAuthFragment(hash)).toEqual({ token: "abc.def.ghi" });
	});

	it("refuses the token of any other", () => {
		const started = [false, true];
		for (const s of started) {
			if (s) signInFlow();
			for (const flow of ["", "&qm_flow=", "&qm_flow=null", "&qm_flow=x"]) {
				const got = parseAuthFragment(`#qm_auth=abc.def.ghi${flow}`);
				expect(got?.token).toBeUndefined();
				expect(got?.error).toMatch(/not started in this browser/);
			}
		}
	});

	it("lets the value expire", () => {
		vi.useFakeTimers();
		const flow = signInFlow();
		const hash = `#qm_auth=abc.def.ghi&qm_flow=${flow}`;
		vi.advanceTimersByTime(13 * 3600_000);
		expect(parseAuthFragment(hash)?.token).toBe("abc.def.ghi");
		vi.advanceTimersByTime(12 * 3600_000);
		expect(parseAuthFragment(hash)?.token).toBeUndefined();
		expect(signInFlow()).not.toBe(flow);
		vi.useRealTimers();
	});

	it("says so when the browser stores nothing", () => {
		const blocked = vi
			.spyOn(Storage.prototype, "getItem")
			.mockImplementation(() => {
				throw new Error("blocked");
			});
		expect(signInFlow()).toBeNull();
		expect(parseAuthFragment("#qm_auth=abc.def.ghi")?.error).toMatch(/store/);
		blocked.mockRestore();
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
