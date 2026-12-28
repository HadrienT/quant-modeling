import { render, screen } from "@testing-library/react";
import { describe, expect, it, vi } from "vitest";

import { FuzzyFields } from "./FuzzyFields";

const props = {
	greeks: "first" as const,
	onGreeks: vi.fn(),
	fuzzy: false,
	onFuzzy: vi.fn(),
	eps: "1",
	onEps: vi.fn(),
};

describe("FuzzyFields", () => {
	it("leaves out the second order for a model without one", () => {
		const { rerender } = render(<FuzzyFields {...props} />);
		expect(screen.getByLabelText(/second order/)).toBeInTheDocument();
		rerender(<FuzzyFields {...props} secondOrder={false} />);
		expect(screen.queryByLabelText(/second order/)).toBeNull();
		expect(screen.getByLabelText(/Greeks \(adjoint\)/)).toBeChecked();
	});
});
