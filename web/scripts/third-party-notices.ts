import { existsSync, readdirSync, readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import type { Plugin } from "vite";

/** Where the page linked from the legal notice finds the file. */
export const NOTICES_FILE = "third-party-notices.txt";

/**
 * Shipped, but absent from the module graph: Tailwind's base styles are written
 * into the CSS by its own plugin, and public/mockServiceWorker.js is a copy of MSW's.
 */
const OUTSIDE_THE_GRAPH = ["tailwindcss", "msw"];

const LICENCE_FILE = /^(licen[cs]e|copying|notice|ofl)([.-].*)?$/i;

/** For a package that declares MIT and forgets to ship the text. */
const MIT_TEXT = `(The package ships no licence file; this is the text of the licence it declares.)

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.`;

export type Package = {
	name: string;
	version: string;
	licence: string;
	author: string;
	texts: string[];
};

/** The directory of the npm package a module belongs to, or null for our own code. */
export function packageDir(id: string): string | null {
	const path = id.replace(/^\0/, "").replace(/\?.*$/, "");
	const match = /^(.*\/node_modules\/(?:@[^/]+\/)?[^/]+)\//.exec(path);
	return match?.[1] ?? null;
}

export function readPackage(dir: string): Package {
	const json = JSON.parse(readFileSync(join(dir, "package.json"), "utf8"));
	const author = json.author?.name ?? json.author ?? "";
	return {
		name: json.name,
		version: json.version,
		licence: json.license?.type ?? json.license ?? "",
		author: String(author).replace(/\s*[<(].*$/, ""),
		texts: readdirSync(dir)
			.filter((file) => LICENCE_FILE.test(file))
			.sort()
			.map((file) => readFileSync(join(dir, file), "utf8").trim()),
	};
}

export function renderNotices(packages: Package[]): string {
	const sections = packages
		.sort(
			(a, b) =>
				a.name.localeCompare(b.name) || a.version.localeCompare(b.version),
		)
		.map((p) => {
			if (p.texts.length === 0 && p.licence !== "MIT")
				throw new Error(
					`${p.name}@${p.version} (${p.licence || "no licence declared"}) ships no licence text: add it here`,
				);
			const by = p.author ? `, by ${p.author}` : "";
			const text = p.texts.length ? p.texts.join("\n\n") : MIT_TEXT;
			return `${p.name} ${p.version}${by}\nLicence: ${p.licence || "see below"}\n\n${text}`;
		});
	const rule = `\n\n${"-".repeat(72)}\n\n`;
	const head =
		"Third-party software and fonts in the pages of this site, with their licences.\n" +
		"Generated at each build from the packages that build ships.";
	// The byte-order mark: the server sends text/plain without a charset, and
	// the names of authors are not all ASCII.
	return `\uFEFF${[head, ...sections].join(rule)}\n`;
}

/** Writes the notices of every package the bundle holds (MIT, BSD, Apache and OFL ask for it). */
export function thirdPartyNotices(): Plugin {
	let root = "";
	return {
		name: "third-party-notices",
		apply: "build",
		configResolved(config) {
			root = config.root;
		},
		generateBundle(_options, bundle) {
			const dirs = new Set(
				OUTSIDE_THE_GRAPH.map((name) => join(root, "node_modules", name)),
			);
			for (const output of Object.values(bundle)) {
				if (output.type !== "chunk") continue;
				for (const id of Object.keys(output.modules)) {
					let dir = packageDir(id);
					// A folder of a package can hold a bare package.json of its own.
					while (dir && !existsSync(join(dir, "package.json")))
						dir = packageDir(dirname(dir) + "/");
					if (dir) dirs.add(dir);
				}
			}
			const packages = new Map(
				[...dirs].map(readPackage).map((p) => [`${p.name}@${p.version}`, p]),
			);
			this.emitFile({
				type: "asset",
				fileName: NOTICES_FILE,
				source: renderNotices([...packages.values()]),
			});
		},
	};
}
