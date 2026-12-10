import { Button, SectionLabel } from "@/shared/ui";
import { ComputeDevicePicker } from "../ComputeDevicePicker";
import { ScriptingMarketFields } from "../ScriptingMarketFields";
import type { ScriptingForm } from "../useScriptingForm";
import { FuzzyFields } from "./FuzzyFields";
import { HullWhiteFields } from "./HullWhiteFields";
import { ModelChoice } from "./ModelChoice";
import { UnderlyingsFields } from "./UnderlyingsFields";

/**
 * The Run tab of the scripting page: the model and market (01), the engine
 * (02), then Validate and Price, pinned to the bottom of the panel (the
 * side panel scrolls on a large screen, the page on a phone) so they stay
 * in reach while the settings scroll.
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
					<SectionLabel>01 Model and market</SectionLabel>
				</legend>
				<ModelChoice
					model={s.model}
					onModel={s.setModel}
					ticker={s.ticker}
					onTicker={s.setTicker}
					recommendation={s.validate.data?.recommendation}
					multi={s.n > 1}
				/>
				{s.model === "hull_white" && (
					<HullWhiteFields value={s.hw} onChange={s.setHw} />
				)}
				{s.n > 1 && (
					<UnderlyingsFields n={s.n} market={s.market} u={s.underlyings} />
				)}
			</fieldset>

			<fieldset className="flex flex-col gap-4">
				<legend className="mb-3">
					<SectionLabel>02 Engine · Monte Carlo</SectionLabel>
				</legend>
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
					vr={s.vr}
					onVr={s.setVr}
					nPaths={s.nPaths}
					onNPaths={s.setNPaths}
					seed={s.seed}
					onSeed={s.setSeed}
				/>
				<ComputeDevicePicker device={s.device} onChange={s.setDevice} />
				<FuzzyFields
					greeks={s.greeks}
					onGreeks={s.setGreeks}
					fuzzy={s.fuzzy}
					onFuzzy={s.setFuzzy}
					eps={s.defaultEps}
					onEps={s.setDefaultEps}
				/>
			</fieldset>

			<div className="sticky bottom-0 -mx-4 -mb-4 flex gap-2 border-t border-hairline bg-surface px-4 py-3">
				<Button
					type="button"
					variant="secondary"
					disabled={s.validate.isPending}
					onClick={s.validateScript}
				>
					{s.validate.isPending ? "Validating…" : "Validate"}
				</Button>
				<Button type="submit" className="flex-1 lg:flex-none">
					{s.price.isFetching ? "Pricing…" : "Price"}
				</Button>
			</div>
		</form>
	);
}
