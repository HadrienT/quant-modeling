import { render, screen } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import { CompileSummary } from "./CompileSummary";

describe("CompileSummary", () => {
	it("lists each kernel with what was done and its time", () => {
		render(
			<CompileSummary
				result={{
					gpu: true,
					compile_ms: 4210,
					kernels: [
						{ kind: "price", outcome: "compiled", ms: 3100 },
						{ kind: "adjoint", outcome: "read_from_cache", ms: 2.4 },
					],
				}}
			/>,
		);
		expect(screen.getByText("1 of 2 compiled · 4.21 s")).toBeInTheDocument();
		const rows = screen.getAllByRole("listitem");
		expect(rows[0]).toHaveTextContent("Pricecompiled3.10 s");
		expect(rows[1]).toHaveTextContent(
			"Adjoint, risksread from the cache2.40 ms",
		);
	});

	it("counts kernels found compiled as ready, without a time", () => {
		render(
			<CompileSummary
				result={{
					gpu: true,
					compile_ms: 0,
					kernels: [{ kind: "tangent", outcome: "in_memory", ms: 0 }],
					note: "Every kernel was already compiled: Price will not wait for a compilation.",
				}}
			/>,
		);
		expect(screen.getByText("1 kernel ready")).toBeInTheDocument();
		expect(screen.getByRole("listitem")).toHaveTextContent("already loaded—");
	});

	it("says why there is nothing to compile", () => {
		render(
			<CompileSummary
				result={{
					gpu: false,
					compile_ms: 0,
					kernels: [],
					note: "This server has no GPU: Price runs on the CPU, with nothing to compile.",
				}}
			/>,
		);
		expect(screen.queryByRole("listitem")).not.toBeInTheDocument();
		expect(screen.getByText(/no GPU/)).toBeInTheDocument();
	});
});
