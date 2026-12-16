import { readFileSync, readdirSync, statSync } from "node:fs";
import { join, relative } from "node:path";
import { describe, expect, it } from "vitest";
import { ROUTES } from "@/app/router";

/**
 * Architecture-discipline tests — blueprint WP 12 §3. Cheap, and they stop the
 * structure dissolving in six months. They complement the eslint
 * import/no-restricted-paths rule (which enforces the dependency direction).
 */

const SRC = join(__dirname, "..", "src");

function walk(dir: string): string[] {
	const out: string[] = [];
	for (const entry of readdirSync(dir)) {
		const p = join(dir, entry);
		if (statSync(p).isDirectory()) out.push(...walk(p));
		else if (/\.(ts|tsx)$/.test(entry)) out.push(p);
	}
	return out;
}

const files = walk(SRC).filter((f) => !/\.(test|spec|stories)\.tsx?$/.test(f));
const read = (f: string) => readFileSync(f, "utf8");
const rel = (f: string) => relative(SRC, f);

describe("no wild fetch", () => {
	it("only shared/api and shared/config call fetch()", () => {
		const offenders = files.filter((f) => {
			if (/shared[/\\](api|config|test)[/\\]/.test(f)) return false;
			return /\bfetch\(/.test(read(f).replace(/\/\/.*$/gm, ""));
		});
		expect(offenders.map(rel)).toEqual([]);
	});
});

describe("no hard-coded colours outside theme.css", () => {
	it("no hex literals in .ts/.tsx", () => {
		const HEX = /#[0-9a-fA-F]{3,8}\b/;
		const offenders = files.filter((f) => {
			// the CSS→JS bridges' defensive fallbacks are the sanctioned exception
			if (/shared[/\\]viz[/\\]theme\.ts$/.test(f)) return false;
			if (/shared[/\\]styles[/\\]tokens\.ts$/.test(f)) return false;
			if (/scripts[/\\]/.test(f)) return false;
			return read(f)
				.split("\n")
				.some((line) => HEX.test(line) && !line.includes("eslint"));
		});
		expect(offenders.map(rel)).toEqual([]);
	});
});

describe("no console.log outside a logger", () => {
	it("uses console.warn/error only", () => {
		const offenders = files.filter((f) => /\bconsole\.log\(/.test(read(f)));
		expect(offenders.map(rel)).toEqual([]);
	});
});

describe("dependency direction", () => {
	it("shared/ never imports features/ or app/", () => {
		const offenders = files
			.filter((f) => /[/\\]shared[/\\]/.test(f))
			.filter((f) => /from ["']@\/(features|app)\//.test(read(f)));
		expect(offenders.map(rel)).toEqual([]);
	});

	it("a feature never imports another feature", () => {
		const offenders: string[] = [];
		for (const f of files) {
			const m = f.match(/features[/\\]([^/\\]+)[/\\]/);
			if (!m) continue;
			const own = m[1];
			const imports = [...read(f).matchAll(/from ["']@\/features\/([^/"']+)/g)];
			for (const im of imports)
				if (im[1] !== own) offenders.push(`${rel(f)} → features/${im[1]}`);
		}
		expect(offenders).toEqual([]);
	});
});

describe("routes are exhaustive", () => {
	it("every declared route has a label", () => {
		for (const r of ROUTES) {
			expect(r.path).toMatch(/^\//);
			expect(r.label.length).toBeGreaterThan(0);
		}
	});
});

describe("feature files stay small (WP 07 / 11 pitfalls)", () => {
	it("no feature file exceeds 230 lines", () => {
		const big = files
			.filter((f) => /[/\\]features[/\\]/.test(f))
			.map((f) => [rel(f), read(f).split("\n").length] as const)
			.filter(([, n]) => n > 230);
		expect(big).toEqual([]);
	});
});

describe("segmented groups use the shared component (web-design §6, issue 717)", () => {
	// A hand-rolled segmented group: a `.map(` whose callback returns a raw
	// <button> (or a shared <Button>, possibly inside a Tooltip) as its first
	// element, styled by a ternary that picks the accent for the selected one.
	// Tabs (role="tab", an underlined tab bar is another pattern) and list or
	// table rows (whose first element is an <li>/<tr>) are not segments.
	const ACCENT_TERNARY =
		/\?\s*["'`][^"'`]*\b(bg-accent|text-accent|border-accent)\b/;
	const VARIANT_TERNARY = /variant=\{[^}]*\?\s*["']primary["']/;
	// §6.5: the engine tabs are one filled-amber group with a two-line label
	// and greyed, struck-through methods: not a Segmented.
	const ALLOWED = [/pricing[/\\]EngineChoice\.tsx$/];

	function mapCallbacks(src: string): string[] {
		const out: string[] = [];
		for (const m of src.matchAll(/\.map\(/g)) {
			let depth = 0;
			let i = m.index + 4;
			for (; i < src.length; i++) {
				if (src[i] === "(") depth++;
				else if (src[i] === ")" && --depth === 0) break;
			}
			out.push(src.slice(m.index, i));
		}
		return out;
	}

	function handRolled(src: string): boolean {
		const code = src
			.replace(/\/\*[\s\S]*?\*\//g, "")
			.replace(/^\s*\/\/.*$/gm, "");
		return mapCallbacks(code).some((cb) => {
			const first = /<([A-Za-z][\w.]*)[\s>]/.exec(cb)?.[1];
			const el =
				first === "Tooltip"
					? /<TooltipTrigger[^>]*>\s*<(\w+)/.exec(cb)?.[1]
					: first;
			if (el !== "button" && el !== "Button") return false;
			if (/role=["']tab["']/.test(cb)) return false;
			return el === "button"
				? ACCENT_TERNARY.test(cb)
				: VARIANT_TERNARY.test(cb);
		});
	}

	it("detects the patterns it is meant to catch", () => {
		const raw = `{VIEWS.map(([key, label]) => (
			<button key={key} onClick={() => setView(key)}
				className={\`px-3 \${view === key ? "bg-accent text-accent-ink" : "text-ink-secondary"}\`}>
				{label}
			</button>
		))}`;
		const soft = `{CCYS.map((c) => (
			<button aria-pressed={c === value} className={
				"border " + (c === value ? "border-accent bg-accent-soft" : "border-control-border")}>
				{c}
			</button>
		))}`;
		const variant = `{(["buy", "sell"] as const).map((s) => (
			<Button key={s} variant={side === s ? "primary" : "secondary"}>{s}</Button>
		))}`;
		const tabs = `{tabs.map((x) => (
			<button role="tab" className={on ? "border-accent text-ink" : "border-transparent"}>{x.label}</button>
		))}`;
		const rows = `{rows.map((b) => (
			<tr key={b.id}><td><button className={b.id === id ? "text-accent" : ""}>history</button></td></tr>
		))}`;
		expect([raw, soft, variant].map(handRolled)).toEqual([true, true, true]);
		expect([tabs, rows].map(handRolled)).toEqual([false, false]);
	});

	it("no feature hand-rolls a segmented group", () => {
		const offenders = files
			.filter((f) => /[/\\]features[/\\]/.test(f) && f.endsWith(".tsx"))
			.filter((f) => !ALLOWED.some((a) => a.test(f)))
			.filter((f) => handRolled(read(f)));
		expect(offenders.map(rel)).toEqual([]);
	});
});
