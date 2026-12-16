// Screenshots of quant-modeling pages in both themes, desktop and phone width,
// for the web-design skill's check (§10). Prints, per page, any element that
// sticks out past the viewport's right edge.
//
//   node .claude/skills/web-design/capture.cjs <base url> <out dir> [/route ...]
//   node .claude/skills/web-design/capture.cjs http://localhost:5207 /tmp/shots / /price /scripting
//
// Playwright comes from web/node_modules; Chromium is in ~/.cache/ms-playwright.
const path = require("node:path");
const fs = require("node:fs");
const { chromium } = require(
	path.resolve(__dirname, "../../../web/node_modules/playwright"),
);

const [base, out, ...routes] = process.argv.slice(2);
if (!base || !out) {
	console.error("usage: capture.cjs <base url> <out dir> [/route ...]");
	process.exit(2);
}
const pages = routes.length ? routes : ["/"];
const VIEWPORTS = [
	["desk", 1440, 900],
	["phone", 390, 844],
];

(async () => {
	fs.mkdirSync(out, { recursive: true });
	const browser = await chromium.launch();
	for (const theme of ["dark", "light"]) {
		for (const [name, width, height] of VIEWPORTS) {
			const ctx = await browser.newContext({ viewport: { width, height } });
			await ctx.addInitScript((t) => localStorage.setItem("qm-theme", t), theme);
			for (const route of pages) {
				const page = await ctx.newPage();
				await page.goto(base + route, { waitUntil: "networkidle", timeout: 60000 });
				await page.waitForTimeout(1500);
				const overflow = await page.evaluate(() => {
					const vw = document.documentElement.clientWidth;
					const out = [];
					for (const el of document.querySelectorAll("body *")) {
						const r = el.getBoundingClientRect();
						// what a closed <details> holds is not on screen
						if (el.closest("details:not([open]) > :not(summary)")) continue;
						if (!(r.width && r.right > vw + 1) || getComputedStyle(el).position === "fixed")
							continue;
						// inside a horizontally scrolling row (a tab bar, a table's
						// box), or clipped by a box that ends inside the page (a
						// truncated line): it does not widen the page; the scroller
						// itself is still checked
						let clipped = false;
						for (let a = el.parentElement; a && !clipped; a = a.parentElement) {
							const ox = getComputedStyle(a).overflowX;
							clipped =
								/(auto|scroll)/.test(ox) ||
								(/(hidden|clip)/.test(ox) && a.getBoundingClientRect().right <= vw + 1);
						}
						if (!clipped) out.push(`${el.tagName.toLowerCase()} right=${Math.round(r.right)}`);
					}
					return out.slice(0, 5);
				});
				// a link's encoded form values (`p=`) would make the name too long
				const slug =
					route.replace(/\W+/g, "-").replace(/^-|-$/g, "").slice(0, 60) || "home";
				const file = path.join(out, `${slug}-${theme}-${name}.png`);
				await page.screenshot({ path: file, fullPage: true });
				console.log(`${file}${overflow.length ? `  OVERFLOW ${overflow.join(", ")}` : ""}`);
				await page.close();
			}
			await ctx.close();
		}
	}
	await browser.close();
})();
