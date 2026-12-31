/**
 * The API's Google callback redirects to the page the visitor signed in
 * from, with `#qm_auth=<jwt>&qm_flow=<flow>` (or `#qm_auth_error=<reason>`). A
 * fragment is never sent to a server, so the token does not land in access
 * logs; the app reads it once and strips it from the URL so it does not stay in
 * the history or get copied from the address bar.
 *
 * `flow` is a value this browser made up when it offered the sign-in: a token
 * that comes without it belongs to a sign-in started elsewhere, and is refused.
 */
export type AuthFragment = { token?: string; error?: string };

const FLOW_KEY = "qm_auth_flow";

/** This browser's value for its next Google sign-in. One for every tab: the
 *  link may be opened in another one. Null where nothing can be stored. */
export function signInFlow(): string | null {
	try {
		const known = localStorage.getItem(FLOW_KEY);
		if (known) return known;
		const bytes = crypto.getRandomValues(new Uint8Array(16));
		const flow = Array.from(bytes, (b) => b.toString(16).padStart(2, "0")).join(
			"",
		);
		localStorage.setItem(FLOW_KEY, flow);
		return flow;
	} catch {
		return null;
	}
}

/** Whether `flow` is the value above, which then serves no more. */
export function takeSignInFlow(flow: string | null): boolean {
	try {
		const known = localStorage.getItem(FLOW_KEY);
		if (!known || known !== flow) return false;
		localStorage.removeItem(FLOW_KEY);
		return true;
	} catch {
		return false;
	}
}

export function parseAuthFragment(
	hash: string,
	expected: (flow: string | null) => boolean = takeSignInFlow,
): AuthFragment | null {
	const params = new URLSearchParams(hash.replace(/^#/, ""));
	const token = params.get("qm_auth");
	const error = params.get("qm_auth_error");
	if (token)
		return expected(params.get("qm_flow"))
			? { token }
			: { error: "This sign-in was not started here. Try again." };
	if (error) return { error };
	return null;
}
