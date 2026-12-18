import { useEffect, useState } from "react";
import {
	type ApiError,
	type ResearchFamily,
	useDefaultFamily,
	useResearchFamilies,
} from "@/shared/api";
import { useMe } from "@/shared/session";

/** What a run needs of the family: where to record it, and whether the
 * page knows yet. */
export type RunFamily = { id: string | null; ready: boolean };

/** A run in no family: a visitor's. */
export const OUTSIDE_FAMILY: RunFamily = { id: null, ready: true };

/** Where the page's runs are recorded (issue 736). */
export type FamilyChoice = RunFamily & {
	/** Signed in: the runs go to the trial ledger. */
	signedIn: boolean;
	current: ResearchFamily | null;
	families: ResearchFamily[];
	/** The default family could not be had: nothing runs until it can. */
	error: ApiError | null;
	retry: () => void;
	pick: (id: string) => void;
};

/**
 * The research family of the page: the account's default family, which the
 * API opens on the first call (so that every signed-in run is counted), or
 * another open family the user picked. A picked family that gets closed
 * falls back to the default, and a closed default is replaced by the API.
 * A visitor has no account to own a family: the runs are made outside any.
 */
export function useResearchFamily(): FamilyChoice {
	// `id`: the family the runs are recorded in, null outside any (a
	// visitor). `ready`: false while the account or its default family is not
	// known yet; the page waits rather than make a signed-in run outside the
	// ledger.
	const me = useMe();
	const user = me.data?.username ?? null;
	const signedIn = user != null;
	const fallback = useDefaultFamily(user);
	const listed = useResearchFamilies(signedIn && fallback.isSuccess);
	const [picked, setPicked] = useState<string | null>(null);

	const families = listed.data ?? [];
	// A default the API just opened (the first, or one replacing a closed
	// default) is not in a listing read before it: read it again.
	const fresh = fallback.data?.id;
	const missing =
		fresh != null && listed.isSuccess && !families.some((f) => f.id === fresh);
	const { refetch } = listed;
	useEffect(() => {
		if (missing) void refetch();
	}, [missing, fresh, refetch]);
	const open = (f: ResearchFamily | undefined) =>
		f && !f.closed ? f : undefined;
	const current = signedIn
		? (open(families.find((f) => f.id === picked)) ??
			open(families.find((f) => f.default)) ??
			open(fallback.data) ??
			null)
		: null;
	const error = signedIn ? (fallback.error ?? null) : null;

	return {
		signedIn,
		id: current?.id ?? null,
		ready: !me.isLoading && (!signedIn || current != null),
		current,
		families,
		error,
		retry: () => void fallback.refetch(),
		pick: setPicked,
	};
}
