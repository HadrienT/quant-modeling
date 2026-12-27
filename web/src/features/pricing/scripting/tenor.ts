import { formatFixed } from "@/shared/format";

/** The most decimals a pillar label takes: two pillars of a dividend, a
 * second apart, are 1.2e-5 d or 3.2e-8 y apart. */
const MAX_DECIMALS = 10;

function tenorAt(t: number, decimals: number): string {
	return Math.round(t * 365) < 60
		? `${formatFixed(t * 365, decimals)} d`
		: `${formatFixed(t, decimals + 2)} y`;
}

/** The expiry labels of sorted pillar times: days under 60 days, years
 * above, each with as many decimals as it needs to differ from its
 * neighbours (pillars a day or a second apart otherwise read alike). */
export function tenorLabels(times: number[]): string[] {
	return times.map((t, i) => {
		let d = 0;
		while (
			d < MAX_DECIMALS &&
			[times[i - 1], times[i + 1]].some(
				(n) => n !== undefined && tenorAt(n, d) === tenorAt(t, d),
			)
		)
			d++;
		return tenorAt(t, d);
	});
}
