# WP 35 — Visual identity: direction A, "desk terminal"

| | |
|---|---|
| **Status** | *Done* (2026-12-10). Lot 1 (design guide and tokens) done: the `web-design` skill (`.claude/skills/web-design/SKILL.md`, with `capture.cjs` for its screenshot check) states the direction and its rules; `theme.css` carries the new values in both themes (near-black surfaces, amber accent `#f2a93b` dark / `#9a5b00` light, IBM Plex Sans and Mono self-hosted, 2-6 px radii, control heights, page width); the series palette is unchanged and revalidated on the new surfaces. Lot 2 (`shared/ui` to the guide) done: `controlBox` gives `Input`, the new `Select` (every native select of the site now uses it) and the `Combobox` trigger one height and border; `Button` sizes on the control heights; `Segmented` joined at `h-control-sm` with the accent-soft selected state, scrolling sideways on a phone; `LabelText` (sentence-case field labels), `SectionLabel` and `PanelHeader` added; the page widths are `max-w-page`; on a phone, controls are 40 px tall with 16 px input text and the header keeps the site's name. Lot 3 (home page) done: the hero carries a live headline price, the textbook at-the-money call on typed inputs (no vendor data, D3) priced by GPU Monte Carlo with its standard error and its distance to the closed form; the modules on one hairline grid labelled by space; a strip of counted figures (tests, datasets, rows, GPUs) from the Infrastructure page's sources, "—" when a source is missing. The SSVI surface keeps its current look until lot 6. Lot 4 (Pricing) done: the product list with a filter box on a large screen and a searchable picker above the form below `lg` (#508, the Products page too); the form's sections numbered, Call / Put and the engine as joined segments (the engines' short names, the full one under them), long option lists on the whole row and their labels shortened with the explanation as a hint (#510); the results panel with a header row (engine, device, provenance), the price with its error, the time split and the greeks table, whose units move under the names on a phone. The workbench layout keeps its auto-pricing: no Price button to make sticky. Lot 5 (Scripting) done: the library as a toolbar over the editor, the parser's summary and the results in the main column; the run settings (01 model and market, 02 engine) in a Run tab beside the Assistant and the Reference, with Validate and Price pinned to the bottom of the panel; the state in `useScriptingForm`; the panel's selects at full width in two columns (the Sampler cut on a phone, #510); the result panel with the price first and the engine's details folded. The parser's event timeline of the mockup is not built: the validation summary already lists the events. Lot 6 (the other pages and the charts) done: the pages on `max-w-page`; the market, period, currency, scenario and device toggles in the shared joined style; section labels and table headers in mono upper case, with symbols whose case carries meaning kept out of it (the portfolio's ρ had become Ρ); the by-rating credit table down to rating, spread, 5-year PD and the link on a phone (#509); the 3D surface's ramp without its lightest fifth, which on the light theme was the page's own colour, and its holes note only when there are holes; the canvas charts' axis font resolved (a CSS variable is not a font name to a canvas). All six lots are delivered; #513 closes with lot 6. Lot 7 (conformance to the mockups, #538) done: a side-by-side comparison with the canvas showed lots 1 to 6 had applied the tokens but kept the pages' old structure, so the header, the home page, Pricing and Scripting were rebuilt as the artboards draw them: the `qm` badge, the current space as a filled amber pill and its pages as tabs in the header, a search field opening the ⌘K palette (which now finds products), an API status light; the sequential ramp in amber, the home SSVI surface as an SVG wireframe with 3D / smile / term views; Pricing's ruled columns, folded families with counts, two-line engine tabs, the engine panel (`EnginePanel`) with Compute as segments, short enums as segments, a sticky action bar, the amber headline figure with the Monte Carlo error budget as bars, the model and market notes as one definition list, the diagnostics as tabs; Scripting's toolbar (library, description, Validate ⌘S, Price ⌘↵), the editor with a file tab, the parser's strip with the event timeline (built after all), the Run panel's engine panel with sampler segments, variance-reduction chips and an Advanced fold. Departure kept: Pricing has no Price button, since it prices as the inputs change. |
| **Depends on** | [01](01-design-system.md) (the token structure, the palette validation, the WebGL bridge), [03](03-app-shell.md) |
| **Unlocks** | a site with one recognisable look, and a written guide so that later changes keep it |
| **Tracking** | #513; the audit's bugs #508, #509, #510, #511 and #514 |

## 1. Why

The 2026-12-10 audit (Playwright, 13 pages, desktop and phone, both themes) found a
site that works but reads as a default Tailwind theme: system font, the stock blue,
small inconsistencies everywhere (field labels in upper case on one form and sentence
case on the next, selects 32 px high beside 36 px inputs, product sidebars of 220 and
260 px, two chart typographies), results pages built as stacks of identical prose
cards, and a phone layout that puts a 1,300 px product list before the pricer. The
Infrastructure page, built later, showed that the site can do much better.

Three directions were mocked up on the home, Pricing and Scripting pages (design
canvas https://claude.ai/artifact/EnUTLbhbJABcz68gPCjXpU): A "desk terminal", B
"scientific editorial", C "showcase". The maintainer chose **A**.

## 2. Decisions

| # | Decision | Taken |
|---|---|---|
| D1 | Direction A: near-black surfaces, dense layouts, numbers in IBM Plex Mono, one amber accent | maintainer, 2026-12-10 |
| D2 | The accent is for the interface only; data keeps the WP 01 series palette, which stays validated for colour blindness and contrast | lot 1 |
| D3 | No decorative market data (ticker tape, live-quote widget) on the home page or in the chrome: vendor prices shown as decoration could read as redistributing them | maintainer, 2026-12-10 |
| D4 | The workbench form has three fixed sections (Contract, Market, Engine) and one engine panel per engine; settings that do not apply are absent, rare ones under a closed "Advanced" row that summarises them | maintainer, 2026-12-10 (mockup "A · Engine panel") |
| D5 | Fonts are self-hosted with `@fontsource` (Latin subset, weights 400/500/600 sans and 400/500 mono): the production CSP serves fonts from `'self'` only | lot 1 |
| D7 | The phone is first-class: every page must look designed at 390 px (and hold at 360 px), not merely unbroken; rules in §5 of the skill (one column in order of use, sticky action, 40 px targets, 16 px inputs, nothing wider than the screen, no hover-only information) | maintainer, 2026-12-10 |
| D6 | The rules live in a project skill, `web-design`, which Claude loads before any visual change, rather than in a document nobody opens; a departure from it is written into it in the same PR | maintainer, 2026-12-10 |

## 3. Tokens (lot 1)

| Role | Dark | Light | Contrast on surface (dark / light) |
|---|---|---|---|
| Canvas | `#0b0d10` | `#f4f4f2` | — |
| Surface | `#111418` | `#fafaf9` | — |
| Surface raised | `#171b21` | `#ffffff` | — |
| Ink | `#e6e8eb` | `#0b0d10` | 15.0 / 18.6 |
| Ink secondary | `#a8b0bc` | `#4b5563` | 8.4 / 7.2 |
| Ink muted | `#8a94a3` | `#636c7a` | 6.0 / 5.1 |
| Hairline | `#222831` | `#e2e2de` | 1.25 / 1.24 |
| Axis | `#2c333d` | `#c4c3ba` | 1.45 / 1.70 |
| Control border | `#3a424e` | `#c9c8c0` | 1.82 / 1.61 |
| Accent | `#f2a93b` | `#9a5b00` | 9.3 / 5.2 |
| Accent ink (text on accent) | `#0b0d10` | `#ffffff` | 9.7 / 5.4 |
| Accent soft (selected segment) | `#2a2418` | `#fbefd9` | accent on it: 7.7 / 4.8 |
| Accent line (selected border) | `#6b4a16` | `#e3c48a` | — |
| Focus | `#ffc56b` | `#9a5b00` | 11.8 / 5.2 |

Radii 2, 3, 4, 6 px (were 3, 5, 8, 12). Control heights `h-control-sm` 32 px,
`h-control` 36 px, `h-control-lg` 40 px. Page width `max-w-page` 1,400 px. The series,
status, P&L, divergent and sequential palettes are those of WP 01; on the new dark
surface every series colour passes 3:1 (3.7 to 6.0, `web/palette-report.txt`).

## 4. Lots

| Lot | Content | Status |
|---|---|---|
| 1 | Guide (`web-design` skill) and tokens | Done |
| 2 | `shared/ui` to the guide: control heights on `Input`, `Field`, `Combobox`, selects and `Button`; field labels in sentence case; `Segmented` at `h-control-sm` with the accent-soft selected state; panel header row; replace the three arbitrary page widths with `max-w-page`; the phone sizes of D7 in the components (40 px targets, 16 px input text, the header keeping the site's name) | Done |
| 3 | Home page: hero with the headline price, the surface in the new look, the module grid, the code and test figures; no market tape (D3) | Done |
| 4 | Pricing: the workbench form (D4), the product picker as a searchable list that becomes a picker above the form on a phone (#508), results as headline figure, error and bias rows, time split, sensitivity table, model `dl`, diagnostics tabs; the truncated selects (#510) | Done |
| 5 | Scripting: the editor layout of the mockup (library picker in a toolbar, editor, parser status and event timeline, results under the editor, Run / Assistant / Reference panel) | Done |
| 6 | The other pages and the charts: Market, Credit (the table on a phone, #509), Simulation, Products, About, Infrastructure; one chart look across visx, lightweight-charts and the 3D surfaces | Done |

Each lot is one PR, checked with the skill's screenshot procedure in both themes at
1440 and 390 px.
