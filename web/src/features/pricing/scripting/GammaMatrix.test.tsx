import { render, screen, within } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import { ScriptGreeks } from "./ScriptGreeks";

// Issue 696: a product on several underlyings shows its gamma matrix and
// each asset's vanna and volga, named by ticker, in place of the one-asset
// rows (which would be empty).
const block = {
	labels: ["spot[0]", "spot[1]"],
	gamma: [
		[0.0122, -0.0129],
		[-0.0129, 0.0136],
	],
	gamma_std_error: [
		[0.00005, 0.00005],
		[0.00005, 0.00005],
	],
	spot_bumps: [1, 0.95],
	vanna: [-0.02, 0.3],
	vanna_std_error: [0.012, 0.008],
	volga: [101.7, 72.8],
	volga_std_error: [1.9, 1.5],
	vol_bump: 0.0025,
};

describe("GammaMatrix", () => {
	it("tabulates the matrix and the per-asset vanna and volga", () => {
		render(
			<ScriptGreeks
				risks={[
					{ label: "spot[0]", value: 0.5, std_error: 0.001 },
					{ label: "spot[1]", value: -0.45, std_error: 0.001 },
				]}
				names={["AAPL", "MSFT"]}
				secondOrder={{
					greeks: {},
					method: "bump on the adjoint",
					block,
				}}
			/>,
		);
		const matrix = screen.getByLabelText("Gamma matrix");
		const rows = within(matrix).getAllByRole("row");
		// header, two matrix rows, header, two vanna/volga rows
		expect(rows).toHaveLength(6);
		expect(rows[1]).toHaveTextContent("AAPL0.0122");
		expect(rows[1]).toHaveTextContent("-0.0129");
		expect(rows[4]).toHaveTextContent("AAPL");
		expect(rows[4]).toHaveTextContent("n.s.");
		expect(rows[5]).toHaveTextContent("MSFT");
		expect(screen.queryByLabelText("Second-order greeks")).toBeNull();
		expect(screen.queryByText(/no single vol/)).toBeNull();
	});
});
