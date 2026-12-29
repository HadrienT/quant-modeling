import { useState } from "react";
import {
	type XvaSensitivitiesRequest,
	useXvaSensitivities,
} from "@/shared/api";
import { SensitivitiesPanel } from "@/shared/xva";

/** The sensitivities of one of the page's portfolios, asked for on demand. */
export function XvaSensitivities({
	request,
	oneCurve = false,
}: {
	request: XvaSensitivitiesRequest;
	/** Say that they are under one euro curve, unlike the figures of the page. */
	oneCurve?: boolean;
}) {
	const [asked, setAsked] = useState(false);
	const query = useXvaSensitivities(request, asked);
	return (
		<div className="flex flex-col gap-3">
			{oneCurve && (
				<p className="text-xs text-warning">
					These are computed under one euro curve, Euribor&apos;s: they are the
					sensitivities of the adjustments without &ldquo;Two euro
					curves&rdquo;, not of the figures shown above.
				</p>
			)}
			<SensitivitiesPanel
				query={query}
				asked={asked}
				onAsk={() => setAsked(true)}
			/>
		</div>
	);
}
