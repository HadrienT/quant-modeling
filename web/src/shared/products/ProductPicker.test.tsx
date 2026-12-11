import { fireEvent, render, screen, within } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import { TooltipProvider } from "@/shared/ui";
import { ProductPicker } from "./ProductPicker";

function mount(selected = "script-european-call") {
	render(
		<TooltipProvider>
			<ProductPicker selected={selected} onSelect={() => {}} />
		</TooltipProvider>,
	);
	return screen.getByRole("navigation", { name: "Products" });
}

describe("product picker", () => {
	it("folds the current product's family too, not only the others", () => {
		const nav = mount();
		const family = within(nav).getByRole("button", { expanded: true });
		expect(within(nav).getByRole("button", { current: true })).toBeVisible();
		fireEvent.click(family);
		expect(family).toHaveAttribute("aria-expanded", "false");
		expect(within(nav).queryByRole("button", { current: true })).toBeNull();
		fireEvent.click(family);
		expect(within(nav).getByRole("button", { current: true })).toBeVisible();
	});

	it("opens what a filter matches, and each of those folds by hand", () => {
		const nav = mount();
		fireEvent.change(within(nav).getByLabelText("Filter products"), {
			target: { value: "call" },
		});
		const open = within(nav).getAllByRole("button", { expanded: true });
		expect(open.length).toBeGreaterThan(0);
		fireEvent.click(open[0]!);
		expect(open[0]).toHaveAttribute("aria-expanded", "false");
	});
});
