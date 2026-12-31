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

/** This browser's value for its Google sign-ins. The same in every tab, and
 *  kept: two may sign in at once. Null where nothing can be stored. */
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

export function parseAuthFragment(hash: string): AuthFragment | null {
	const params = new URLSearchParams(hash.replace(/^#/, ""));
	const token = params.get("qm_auth");
	const error = params.get("qm_auth_error");
	if (token) {
		const flow = signInFlow();
		if (flow === null)
			return { error: "this browser does not let the site store its data." };
		return params.get("qm_flow") === flow
			? { token }
			: { error: "it was not started in this browser. Try again." };
	}
	if (error) return { error };
	return null;
}
