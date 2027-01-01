---
name: web-design
description: Use before changing what the quant-modeling website looks like: any component, page, form, table or chart under web/src, theme.css or the tokens, a new page or panel, or a restyle. It holds the site's visual direction (WP 35, direction A "desk terminal"), the tokens and the layout, form, result and chart patterns, the things never to do, and how to check a change with screenshots.
---

# Web design: direction A, "desk terminal"

The site is a pricing library shown as a desk tool: near-black surfaces, dense
layouts, numbers in a monospace face, **one amber accent** for the interface, and
the colour-blind-validated series palette for data. The maintainer chose it on
2026-12-10 from three mockups; the reference artboards (home, Pricing with Monte
Carlo, the engine panel's states, Scripting) are on the design canvas
https://claude.ai/artifact/EnUTLbhbJABcz68gPCjXpU. The work package is
`blueprint/wp/35-visual-identity.md`, the tracking issue #513.

Consistency beats invention. When a screen needs something this guide does not
cover, extend the guide in the same PR, then build it; never solve it ad hoc in
one page.

## 1. Tokens: the only source of colour, size and type

Everything comes from `web/src/shared/styles/theme.css` through Tailwind
utilities. `tests/discipline.test.ts` fails on a hex literal in `.ts`/`.tsx`;
do not dodge it with arbitrary values either (`bg-[#…]`, `h-[37px]`,
`text-[13px]`, `rounded-[7px]`).

| Role | Utility | Dark | Light |
|---|---|---|---|
| Page background | `bg-canvas` | `#0b0d10` | `#f4f4f2` |
| Panel, card, chart | `bg-surface` | `#111418` | `#fafaf9` |
| Header row, input fill, hover | `bg-surface-raised` | `#171b21` | `#ffffff` |
| Primary text | `text-ink` | `#e6e8eb` | `#0b0d10` |
| Secondary text, field labels | `text-ink-secondary` | `#a8b0bc` | `#4b5563` |
| Section labels, units, captions | `text-ink-muted` | `#8a94a3` | `#636c7a` |
| Dividers, panel borders, grid lines | `border-hairline` | `#222831` | `#e2e2de` |
| Axes, baselines | `border-axis` / `t.axis` | `#2c333d` | `#c4c3ba` |
| Input, select and button borders | `border-control-border` | `#3a424e` | `#c9c8c0` |
| Accent (see §2) | `bg-accent`, `text-accent` | `#f2a93b` | `#9a5b00` |
| Text on the accent | `text-accent-ink` | `#0b0d10` | `#ffffff` |
| Selected segment, active chip | `bg-accent-soft` | `#2a2418` | `#fbefd9` |
| Border of a selected or engine panel | `border-accent-line` | `#6b4a16` | `#e3c48a` |
| Focus ring | `--color-focus` (global) | `#ffc56b` | `#9a5b00` |

Every ink passes WCAG AA (4.5:1) on every surface in both themes; keep it so
when a value changes, and re-run `node web/scripts/validate_palette.js` after
touching the series palette (it rewrites `web/palette-report.txt`, commit it).
A change to `theme.css` also goes to the dark defaults in
`shared/styles/tokens.ts` and `shared/viz/theme.ts` (WebGL and canvas charts
cannot read CSS variables).

- **Type**: `font-sans` is IBM Plex Sans, `font-mono` IBM Plex Mono, both
  self-hosted (`@fontsource`, imported in `main.tsx`; the CSP allows fonts from
  `'self'` only, so never a Google Fonts link). Sizes: `text-2xs` (11 px),
  `text-xs` (12), `text-sm` (13), `text-base` (15), `text-lg` (18), `text-xl`
  (24), nothing else. Weights 400, 500, 600 (the ones loaded).
- **Radii**: `rounded-sm` (3 px) for controls, `rounded-md` (4 px) for panels,
  `rounded-lg` (6 px) at most. No pills except toggle chips (`rounded-full`).
- **Control heights**: `h-control-sm` (32 px) for segmented controls and
  toolbars, `h-control` (36 px) for every field, `h-control-lg` (40 px) for a
  page's primary action. A select and the input beside it always share a height.
- **Page width**: `max-w-page` (1,400 px).
- **No shadows, no gradients, no blur.** Depth is a hairline border and a step
  between `canvas`, `surface` and `surface-raised`.

## 2. Colour rules

1. **The accent is for the interface, never for data**: the primary button, the
   selected tab or segment, the focus ring, links, the engine panel's frame, and
   the one figure a page exists to show (the present value). A chart series, a
   bar or a heat map never uses it.
2. **Magnitudes use the amber sequential ramp** (`seq-0` to `seq-4`, read
   through `sequentialColor`): from the background towards full contrast, so
   `seq-4` stands out most in both themes. It is the mockups' surface colour
   (a wireframe or a heat map), a ramp, not the flat accent: the flat accent
   still never draws a series, a bar or a line.
3. **Categories use the series palette in its fixed order** (`series-1` first, never
   cycled, never picked for looks), sequential and divergent ramps for
   magnitudes. In light mode series 3, 4 and 5 are below 3:1: label those lines
   directly, not only through a legend.
4. **Status colours are reserved**: `good`, `warning`, `serious`, `critical`
   only mean a state; `pnl-up` / `pnl-down` always come with a sign and an arrow.
   A negative greek is not an error: no red unless the sign itself is the point
   (a theta, a P&L).
5. One accent per screen region. If two things compete for amber, one of them is
   not the point of the screen.

## 3. Text and numbers

- **Numbers that are read as data are mono** (`font-mono`, tabular figures come
  with it): prices, greeks, errors, timings, rates, dates in tables, path
  counts. Prose and labels are sans.
- Format through `shared/format` (`formatNumber`, `formatSigned`,
  `formatDuration`, `ratePct`, `rateBp`, `signedMoney`, `formatDate`), never
  `toFixed` in a component. Signed money follows the cash-flow convention.
- An estimate shows its error next to it in `text-ink-muted`: `69.3003 ± 0.0359`.
  A bias that is not in the ± is shown beside it, not hidden in a tooltip.
- **Section labels**: mono, `text-2xs`, upper case, `tracking-wide`,
  `text-ink-muted` (`CONTRACT`, `PRESENT VALUE · USD PER SHARE`). In a form they
  are numbered: `01 CONTRACT`, `02 MARKET`, `03 ENGINE · MONTE CARLO`.
  Upper-casing changes symbols whose case carries meaning (σ becomes Σ, r and
  K stop being variables): wrap them in a `normal-case` span.
- **Field labels**: sentence case, `text-xs text-ink-secondary`, the unit after a
  comma: "Strike, % of spot", "Maturity, years", "Rate override, %". Never upper
  case, never a colon.
- **Page title**: `text-xl font-semibold`, one per page; a one-line description
  under it at most.
- A value or option label is never cut. If it does not fit, shorten it and move
  the explanation to a hint under the field or to a tooltip.
- All copy in English (see the global rule), units always stated.

## 4. Layout

- The shell lives in `app/layout`; pages do not draw their own. The header
  (48 px) reads, left to right: the `qm` mono badge and the site's name, the
  spaces (the current one a filled amber pill), then, from md up, the
  current space's pages as underlined tabs after a hairline; on the right the
  search field (opens the ⌘K palette, which finds pages and products), the
  API status light, the theme switch and the account. Below md the space's
  pages take their own row under the header.
- The browser-tab icon is that `qm` badge: `web/public/favicon.svg` (the
  glyphs as outlines, a favicon cannot load the web font) and the 180 px
  `apple-touch-icon.png` rendered from it, full square. A change to the
  accent or the badge changes both. The link preview,
  `web/public/og-image.png`, is a 1200×630 dark-theme capture of the live
  home page (`https://quant.tramonihadrien.com/`, the domain `og:image`
  must name): retake it after a change to the home page or the shell.
- Pages are dense: `gap-3`/`gap-4` inside panels, `gap-6` between sections,
  content `max-w-page` (1,400 px) centred; a workbench (Pricing, Scripting) uses the
  full width with fixed side columns.
- **Panels**: `rounded-md border border-hairline bg-surface`. A panel's header
  row is `border-b border-hairline` with the section label left and a mono
  summary right.
- Grids use `minmax(0, 1fr)` tracks and `min-w-0` children so long values wrap
  or scroll instead of overflowing (the Scripting ticker bug, PR #507).
- Every table sits in an `overflow-x-auto` box; on a phone it scrolls rather
  than pushing the page wider.
- Phone width is not an afterthought: §5.
- A feature file stays under 230 lines (`web/tests/discipline.test.ts`):
  extract a component rather than raise the cap.

## 5. Phone: as finished as the desktop

A visitor often opens the site from a link on a phone first. A page that is
merely "not broken" at 390 px is not done: it has to look designed there too.
Check every change at 390 px, and at 360 px for anything dense.

- **One column, in the order of use.** Side columns stack; what the user came
  for comes first. A workbench reads: product picker, form, action, result; a
  long catalogue becomes a searchable picker above the form (never a 1,300 px
  list before the pricer, #508).
- **The primary action stays reachable**: the form's action bar is sticky at the
  bottom of the screen on a phone, full width, `h-control-lg`.
- **Touch targets at least 40 px high** (`h-control-lg`) for buttons, tabs,
  segments and list rows, with 8 px between neighbours; a 32 px desktop control
  grows on a phone, it does not shrink.
- **Inputs at 16 px text on a phone**, so iOS does not zoom into the field on
  focus (`text-base` is 15 px). The `Input`, select and `Combobox` components set
  it (WP 35 lot 2); never set it field by field.
- **Nothing wider than the screen.** Tables scroll inside their box with the
  first column kept visible, or drop to the two or three columns that matter
  (#509); long values wrap or truncate with the full value in a title; charts
  take the full width with fewer ticks and the legend below.
- **No hover-only information**: anything in a tooltip is also reachable by a
  tap (a disclosure or an info button).
- **The header keeps the site's name** next to the mark, and the menu opens as a
  full-height sheet with the same groups as the desktop navigation.
- **Density relaxes, the look does not**: padding `p-4` instead of `p-5`, the
  same tokens, the same mono figures, the same panels. The headline figure stays
  large; secondary diagnostics collapse behind disclosures.
- Engine tabs and segmented controls that do not fit become a horizontally
  scrollable row, never two ragged lines.

## 6. Forms: the workbench pattern

Pricing, Scripting and any new pricer follow the same form, so a user learns it
once (canvas artboards "A · Pricing" and "A · Engine panel").

1. **Sections in a fixed order**: `01 CONTRACT` (the product's terms),
   `02 MARKET` (underlying, model, rate override, inputs), `03 ENGINE · <name>`.
   Contract and market never move when the engine changes.
2. **The engine is a tab bar above the form**, one tab per engine with a short
   sub-label (`PDE · local vol`, `Analytic · Black–Scholes`,
   `Monte Carlo · payoff script`).
3. **Section 03 is one panel per engine, in the same place**, framed with
   `border-accent-line`:
   - a setting that does not apply to the engine is absent, never greyed out;
   - the panel's header summarises what will run (`50,000 paths · auto`);
   - exclusive choices of up to four options are `Segmented` controls (Compute
     CPU/GPU/Auto, Accuracy Paths/Precision, Sampler); longer lists are a select
     or a `Combobox`;
   - independent switches of one group (variance reduction) are toggle chips;
   - rare settings sit under an **Advanced** row, closed by default, whose
     closed state shows their current values in one mono line
     (`adjoint greeks · Philox · 1st order`).
4. **A sticky action bar closes the form**: the primary action
   (`h-control-lg`, accent, with its shortcut), then Copy link and A/B. The
   Pricing workbench prices as the inputs change, so its bar has no Price
   button (a button that does nothing would be a decoration); Scripting,
   which prices on demand, has one.
5. **The engine tabs** are one equal-width group: the engine's name over its
   method in mono (`PDE` / `local vol`), the chosen one filled amber
   (`bg-accent text-accent-ink`), like the current product in the catalogue
   and the current space in the header. A library product always shows the
   three methods (WP 36 D4, the maintainer's decision): one that cannot price
   the form's values (the product, its start case, typed or market inputs,
   the model) is greyed and struck through, its reason in a line under the
   row (no hover needed), read from the catalog's `methods`; it is never
   swapped for another. This is the one exception to "a setting that does
   not apply is absent".
6. **Enums of two or three short options become segments by themselves**:
   `ParamForm` draws a `Segmented fill` for any enum of at most three labels
   of at most 20 characters; keep option labels short ("Number of paths",
   "Precision target") and move the explanation to the field's hint.
7. **Units after a comma**: `ParamForm` writes `label, unit`.
8. **Scripting's toolbar** carries the page's actions on a large screen:
   the library, the product in one line with its sources, Validate (⌘S),
   Compile (the GPU kernels Price will run, compiled without pricing; its
   summary sits under the parser's strip) and Price (⌘↵, captured before
   the editor); on a phone they are the Run
   panel's sticky bar. The editor sits under a file tab, the parser's strip
   (status, "price depends on" tags, `EventTimeline`) under it.
9. **Shared pieces**: `EnginePanel` (the framed section with its summary
   header) and `ToggleChip` (variance reduction and any group of independent
   switches) live in `shared/ui`; never rebuild them in a feature. So does
   `Segmented`, for every group of exclusive choices on any page (a page's
   sections, a window, a currency), with an option's `title` or a richer
   `tooltip`: `tests/discipline.test.ts` fails on a feature that maps
   options to accent-styled buttons of its own. The engine tabs (item 5)
   and underlined tab bars (`role="tab"`) are other patterns.
10. Validation errors sit under their field in `text-critical`, with the reason,
   not a toast.

## 7. Results

1. **The headline figure first**: mono, large, accent (`Uncertainty
   emphasis` draws it so), with its error and, for Monte Carlo, the error
   budget (`ErrorBudget`): statistical ± and time-step bias as two bars on one
   scale, `series-1` and `series-2`, then one sentence on what reduces each.
2. A **time split bar** (market data, calibration, engine, other) with mono
   labels; a one-off cost (script compilation) is named.
3. **Sensitivities as a table**: name, value (mono, right-aligned), ± 1σ (mono,
   muted), unit (`per 1.00 of spot`). Rows the run did not compute say how to get
   them ("second order, off: turn it on in Advanced"), not an empty cell.
4. **Model and inputs as a definition list** (`dl`, label column muted), not a
   stack of prose cards: Model (with an `AUTO` tag when chosen automatically),
   Estimator, Surface, Forward curve, Dividends. Long explanations go behind a
   disclosure.
5. **Diagnostics in tabs** under the result (Convergence, CPU / GPU race,
   Model comparison, Market vega), not in an ever-growing column.
6. Every number shown must be defensible (a computed result with its source and
   error), and market values appear only where the user asked for that data:
   **no decorative ticker tape or live-quote widget** on the home page or in
   the chrome (licensing caution, maintainer's decision of 2026-12-10).

## 8. Charts and 3D

- One chart look across both engines (visx/SVG and lightweight-charts) and the
  three.js surfaces: axis labels mono `text-2xs` `ink-muted`, grid lines
  `hairline`, axes `axis`, series from the palette, values in tooltips mono.
  Charts read their colours through `shared/viz/theme.ts`
  (`useChartTheme`), and lightweight-charts is pushed them on theme change.
- A chart sits in a panel with a header row (title left, table and download
  icons right), the same as any other panel.
- A chart of several series through time is read with `CursorReadout`
  (`shared/viz`): a bar follows the pointer or the finger, and the value of
  every series at that date stands in the top corner away from it.
- A marker the user placed or the current spot may use the accent; data never.
- Holes are drawn as absence, never interpolated (WP 05).
- A small decorative-free model plot (the home page's SSVI surface) is an SVG
  wireframe: grid lines in `axis`, the lines on the sequential ramp, labels
  kept at 11 px on screen whatever the figure's width (scale the font size
  by the viewBox ratio).

## 9. Never

- A hex literal, an arbitrary Tailwind value, a new font or weight, a shadow, a
  gradient, a radius above 6 px.
- A second accent colour, or the accent on data.
- Upper-case field labels, colons after labels, a cut-off option label.
- A select for two or three exclusive options (use `Segmented`).
- Disabled-looking settings that do not apply (remove them); the engine
  tabs' greyed methods (§6.5) are the one exception.
- A stack of identical prose cards for model notes (use a `dl` and disclosures).
- Decorative market data, invented figures, emoji, illustrations of people.
- Restyling a `shared/ui` component inside a feature: change the component, or
  add a variant to it, so every page gets the change.

## 10. Checking a change

1. `cd web && npx tsc --noEmit && npm run lint && npx vitest run tests/discipline.test.ts`.
2. **Look at it.** Run the front end against the production API
   (`VITE_API_PROXY_TARGET=https://quant.tramonihadrien.com npx vite --port <free port> --strictPort`
   in `web/`; check the port is free with `ss -ltn` first), then capture the
   pages you changed in both themes, at 1440 and 390 px:

   ```
   node .claude/skills/web-design/capture.cjs http://localhost:<port> <out dir> /scripting /price
   ```

   Read every screenshot. Check: nothing overflows its panel or the viewport
   (the script prints any element wider than the page), labels and values are
   whole, rows line up, the accent appears only where §2 allows, the light theme
   is as finished as the dark one.
3. Compare with the canvas artboard of the same page; a deliberate departure is
   written into this guide in the same PR.
4. Stop the dev server by its PID (not `pkill -f`).
