import { Copy, GitCompareArrows } from "lucide-react";
import { Button, copyText, toast } from "@/shared/ui";

/**
 * The bar that closes the workbench's form (skill §6.4), sticky at the
 * bottom of the column and of a phone's screen. The workbench prices as the
 * inputs change, so there is no Price button: the bar shares the setup and
 * freezes a scenario B to compare against.
 */
export function WorkbenchActions({
	comparing,
	onCompare,
	onSnapshot,
}: {
	comparing: boolean;
	onCompare: (next: boolean) => void;
	onSnapshot: () => void;
}) {
	return (
		<>
			<div className="sticky bottom-0 z-10 mt-auto flex flex-wrap gap-2 border-t border-hairline bg-canvas py-3 max-lg:-mx-4 max-lg:px-4 lg:-mx-5 lg:px-5">
				<Button
					size="sm"
					variant="secondary"
					title="Copy a link that reopens this workbench with the same product, engine and inputs"
					onClick={() => {
						void copyText(window.location.href).then((ok) =>
							ok
								? toast.success("Link copied — it reopens this exact setup")
								: toast.error(
										"Couldn't reach the clipboard (needs HTTPS or localhost) — copy the URL from the address bar",
									),
						);
					}}
				>
					<Copy className="size-3.5" /> Copy link
				</Button>
				<Button
					size="sm"
					variant="ghost"
					aria-pressed={comparing}
					title="Freeze the current inputs as scenario B, then keep editing to see how scenario A moves against it"
					onClick={() => onCompare(!comparing)}
				>
					<GitCompareArrows className="size-3.5" /> A/B compare
				</Button>
				{comparing && (
					<Button
						size="sm"
						variant="ghost"
						title="Re-freeze scenario B to the inputs shown now"
						onClick={onSnapshot}
					>
						Snapshot B
					</Button>
				)}
			</div>
			{comparing && (
				<p className="text-2xs text-ink-muted">
					Scenario <span className="text-ink-secondary">B</span> is frozen at
					the inputs from when you enabled compare. Edit the form to move{" "}
					<span className="text-ink-secondary">A</span>; both are priced with
					the same engine so you read off the effect of the change.
				</p>
			)}
		</>
	);
}
