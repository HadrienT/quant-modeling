import type { ProductDescriptor } from "@/shared/products";
import { Button } from "@/shared/ui";
import { SecondOrderRefused } from "./scripting/SecondOrderGreeks";

/**
 * What a Monte-Carlo script's greeks table leaves out, and how to get it
 * (skill §7.3: rows the run did not compute say how to get them). The second
 * order is one click away (issue 430); theta is no input of the adjoint, so
 * the engine that gives it is named.
 */
export function MissingGreeks({
	descriptor,
	asked,
	priced,
	refused,
	onSecondOrder,
}: {
	descriptor: ProductDescriptor;
	/** the request asked for the second order */
	asked: boolean;
	/** the response carries it */
	priced: boolean;
	/** the server's reason when it priced the first order only */
	refused: string | null;
	onSecondOrder?: (on: boolean) => void;
}) {
	const grid = descriptor.engines.find(
		(e) => e.key === "pde" || e.key === "analytic",
	);
	return (
		<div className="flex flex-col gap-2 text-2xs text-ink-muted">
			{asked && refused && <SecondOrderRefused reason={refused} />}
			{!asked && onSecondOrder && (
				<p className="flex flex-wrap items-center gap-x-3 gap-y-1">
					<span>Gamma, vanna, volga: second order, off.</span>
					<Button
						size="sm"
						variant="secondary"
						onClick={() => onSecondOrder(true)}
					>
						Compute them
					</Button>
					<span>a few bumped adjoint runs: a longer pricing</span>
				</p>
			)}
			{asked && priced && onSecondOrder && (
				<button
					type="button"
					onClick={() => onSecondOrder(false)}
					className="w-fit text-ink-muted underline-offset-2 hover:text-ink hover:underline"
				>
					Back to the first order only
				</button>
			)}
			<p>
				Theta: not computed by the adjoint, since time is not one of the
				model&apos;s inputs
				{grid
					? `; the ${grid.label.split(" (")[0]} tab gives it, with gamma and vega.`
					: "."}
			</p>
		</div>
	);
}
