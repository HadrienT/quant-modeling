/**
 * Unexpected console output fails a test (issue 735): a React `act` warning, a
 * jsdom "not implemented" error or a router warning is a bug in the test or
 * in the code, and a full run used to bury them in stderr. `tests/setup.ts`
 * installs the guard; a test that provokes an error on purpose declares it
 * with `expectConsole`, and that output is then neither printed nor failed.
 */

type Level = "error" | "warn";

const allowed: RegExp[] = [];
const unexpected: string[] = [];

/** Declare the console output this test provokes on purpose. */
export function expectConsole(...patterns: RegExp[]): void {
	allowed.push(...patterns);
}

function describe(args: unknown[]): string {
	return args
		.map((a) => (a instanceof Error ? (a.stack ?? a.message) : String(a)))
		.join(" ");
}

function guard(
	level: Level,
	original: (...args: unknown[]) => void,
): (...args: unknown[]) => void {
	return (...args) => {
		const text = describe(args);
		if (allowed.some((p) => p.test(text))) return;
		unexpected.push(`console.${level}: ${text.split("\n")[0]}`);
		original(...args);
	};
}

/** Wrap console.error and console.warn; call once, from the setup file. */
export function installConsoleGuard(): void {
	console.error = guard("error", console.error.bind(console));
	console.warn = guard("warn", console.warn.bind(console));
}

/** The unexpected output of the test that just ended; resets the guard. */
export function takeUnexpectedConsole(): string[] {
	allowed.length = 0;
	return unexpected.splice(0);
}
