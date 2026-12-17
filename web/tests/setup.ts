import "@testing-library/jest-dom/vitest";
import { configure } from "@testing-library/react";
import { toHaveNoViolations } from "jest-axe";
import { afterAll, afterEach, beforeAll, expect } from "vitest";
import { __resetMarketContext } from "@/shared/session/marketContext";
import {
	installConsoleGuard,
	takeUnexpectedConsole,
} from "@/shared/test/console";
import { server } from "@/shared/test/msw-server";

expect.extend(toHaveNoViolations);

// findBy* and waitFor give up after 1 s by default. Under machine load (parallel
// C++ builds, load average ~45) the mocked queries of the integration tests
// resolve later than that and a page is still on its loading state (#627).
// A failing assertion still fails, only later.
configure({ asyncUtilTimeout: 5000 });

// A request without a handler is an error (#727). MSW's "error" strategy
// only logs it and rejects the fetch, which a query swallows into its error
// state, so the test still passed: record it and fail the test instead.
const unhandled: string[] = [];
beforeAll(() =>
	server.listen({
		onUnhandledRequest: (request, print) => {
			unhandled.push(`${request.method} ${new URL(request.url).pathname}`);
			print.error();
		},
	}),
);
// Unexpected console.error / console.warn fails the test too (#735); a test
// that provokes one on purpose declares it with expectConsole().
installConsoleGuard();
afterEach(() => {
	server.resetHandlers();
	const logged = takeUnexpectedConsole();
	if (unhandled.length > 0) {
		const seen = unhandled.splice(0).join(", ");
		throw new Error(`request(s) without an MSW handler: ${seen}`);
	}
	if (logged.length > 0) {
		throw new Error(`unexpected console output:\n${logged.join("\n")}`);
	}
	// The underlying shared by the pages (WP 28, U4) must not leak between
	// tests: one that visits ?ticker= would change the next one's default.
	try {
		localStorage.removeItem("qm_market_context");
	} catch {
		/* no storage */
	}
	__resetMarketContext();
});
afterAll(() => server.close());

// jsdom lacks these; several UI primitives (Radix) and charts need them.
if (!window.matchMedia) {
	window.matchMedia = ((query: string) => ({
		matches: false,
		media: query,
		onchange: null,
		addListener: () => {},
		removeListener: () => {},
		addEventListener: () => {},
		removeEventListener: () => {},
		dispatchEvent: () => false,
	})) as typeof window.matchMedia;
}

if (!window.ResizeObserver) {
	window.ResizeObserver = class {
		observe() {}
		unobserve() {}
		disconnect() {}
	};
}

// jsdom does not implement these; TanStack Router scroll restoration calls them.
window.scrollTo = () => {};
if (!Element.prototype.scrollIntoView) {
	Element.prototype.scrollIntoView = () => {};
}
