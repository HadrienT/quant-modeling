import { Button, SectionLabel } from "@/shared/ui";
import { ScriptingMarketFields } from "../ScriptingMarketFields";
import type { ScriptingForm } from "../useScriptingForm";
import { EngineFields } from "./EngineFields";
import { HullWhiteFields } from "./HullWhiteFields";
import { ModelChoice } from "./ModelChoice";
import { UnderlyingsFields } from "./UnderlyingsFields";

/**
 * The Run tab of the scripting page: the model and market (01), the engine
 * panel (02). Validate, Compile and Price sit in the toolbar above the editor on a
 * large screen, and are pinned to the bottom of the screen on a phone.
 */
export function RunPanel({ s }: { s: ScriptingForm }) {
	return (
		<form
			className="flex flex-col gap-5"
			onSubmit={(e) => {
				e.preventDefault();
				s.submit();
			}}
		>
			<fieldset className="flex flex-col gap-4">
				<legend className="mb-3">
					<SectionLabel>01 Market</SectionLabel>
				</legend>
				<ModelChoice
					model={s.model}
					onModel={s.setModel}
					ticker={s.ticker}
					onTicker={s.setTicker}
					recommendation={s.validate.data?.recommendation}
					multi={s.n > 1}
				/>
				{(s.model === "hull_white" || s.model === "heston_hull_white") && (
					<HullWhiteFields
						value={s.hw}
						onChange={s.setHw}
						variance={s.model === "heston_hull_white"}
					/>
				)}
				{s.n > 1 && (
					<UnderlyingsFields n={s.n} market={s.market} u={s.underlyings} />
				)}
				<ScriptingMarketFields
					marketDriven={s.market || s.n > 1}
					rateFromMarket={s.market && s.n <= 1}
					valuationDate={s.valuationDate}
					onValuationDate={s.setValuationDate}
					spot={s.spot}
					onSpot={s.setSpot}
					ratePct={s.ratePct}
					onRatePct={s.setRatePct}
					divPct={s.divPct}
					onDivPct={s.setDivPct}
					volPct={s.volPct}
					onVolPct={s.setVolPct}
					dayCount={s.dayCount}
					onDayCount={s.setDayCount}
				/>
			</fieldset>

			<EngineFields s={s} />

			{/* on a large screen the toolbar above the editor carries them */}
			<div className="sticky bottom-0 -mx-4 -mb-4 flex gap-2 border-t border-hairline bg-surface px-4 py-3 lg:hidden">
				<Button
					type="button"
					variant="secondary"
					disabled={s.validate.isPending}
					onClick={s.validateScript}
				>
					{s.validate.isPending ? "Validating…" : "Validate"}
				</Button>
				<Button
					type="button"
					variant="secondary"
					disabled={s.compile.isPending}
					onClick={s.compileScript}
				>
					{s.compile.isPending ? "Compiling…" : "Compile"}
				</Button>
				<Button type="submit" className="flex-1 lg:flex-none">
					{s.price.isFetching ? "Pricing…" : "Price"}
				</Button>
			</div>
		</form>
	);
}
