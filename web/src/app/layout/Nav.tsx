import { lazy, Suspense, useEffect, useState } from "react";
import { Link, useRouterState } from "@tanstack/react-router";
import { Menu, Moon, Search, Sun, X } from "lucide-react";
import { Button } from "@/shared/ui";
import { setTheme, useTheme } from "@/app/theme";
import { SessionMenu } from "@/features/auth";
import { ContextChip } from "./ContextChip";
import { ApiStatus } from "./ApiStatus";
import { NavGroups } from "./NavGroups";
import { SpaceTabs } from "./SpaceTabs";

const CommandPalette = lazy(() => import("@/app/command/CommandPalette"));

export function Nav() {
	const theme = useTheme();
	const [paletteOpen, setPaletteOpen] = useState(false);
	// Four spaces fit from md up (WP 28); below, they fold into a menu of
	// sections, closed on navigation and on Escape.
	const [menuOpen, setMenuOpen] = useState(false);
	const pathname = useRouterState({ select: (s) => s.location.pathname });
	useEffect(() => setMenuOpen(false), [pathname]);
	useEffect(() => {
		if (!menuOpen) return;
		const onKey = (e: KeyboardEvent) =>
			e.key === "Escape" && setMenuOpen(false);
		window.addEventListener("keydown", onKey);
		return () => window.removeEventListener("keydown", onKey);
	}, [menuOpen]);

	useEffect(() => {
		const onKey = (e: KeyboardEvent) => {
			if ((e.metaKey || e.ctrlKey) && e.key.toLowerCase() === "k") {
				e.preventDefault();
				setPaletteOpen(true);
			}
		};
		window.addEventListener("keydown", onKey);
		return () => window.removeEventListener("keydown", onKey);
	}, []);

	return (
		<header className="sticky top-0 z-40 border-b border-hairline bg-canvas/95 backdrop-blur-sm">
			<div className="flex h-12 min-w-0 items-center gap-1 px-4">
				<Button
					variant="ghost"
					size="icon"
					className="md:hidden"
					aria-label={menuOpen ? "Close menu" : "Open menu"}
					aria-expanded={menuOpen}
					aria-controls="mobile-nav"
					onClick={() => setMenuOpen((o) => !o)}
				>
					{menuOpen ? <X className="size-4" /> : <Menu className="size-4" />}
				</Button>

				<Link
					to="/"
					aria-label="Quant Modeling — home"
					className="mr-4 flex items-center gap-2.5 text-sm font-semibold text-ink"
				>
					<span
						className="flex size-6.5 items-center justify-center rounded-sm bg-accent font-mono text-xs font-semibold text-accent-ink"
						aria-hidden="true"
					>
						qm
					</span>
					<span className="whitespace-nowrap">Quant Modeling</span>
				</Link>

				<nav
					aria-label="Spaces"
					className="hidden items-center gap-0.5 md:flex"
				>
					<NavGroups layout="bar" />
				</nav>
				<SpaceTabs inline />

				<div className="ml-auto flex items-center gap-2">
					<button
						type="button"
						onClick={() => setPaletteOpen(true)}
						aria-label="Search pages and products"
						className="flex h-control-sm items-center gap-2 rounded-sm border border-hairline bg-surface px-2.5 text-xs text-ink-muted transition-colors hover:border-control-border hover:text-ink-secondary lg:w-60"
					>
						<Search className="size-3.5 shrink-0" aria-hidden="true" />
						<span className="hidden flex-1 text-left lg:inline">
							Product or page…
						</span>
						<kbd className="hidden rounded-xs border border-control-border px-1 font-mono text-2xs sm:inline">
							⌘K
						</kbd>
					</button>
					<ApiStatus />
					<ContextChip />

					<Button
						variant="ghost"
						size="icon"
						aria-label={`Switch to ${theme === "dark" ? "light" : "dark"} theme`}
						onClick={() => setTheme(theme === "dark" ? "light" : "dark")}
					>
						{theme === "dark" ? (
							<Moon className="size-4" />
						) : (
							<Sun className="size-4" />
						)}
					</Button>

					<SessionMenu />
				</div>
			</div>

			{menuOpen && (
				<nav
					id="mobile-nav"
					aria-label="Pages"
					className="flex flex-col gap-0.5 border-t border-hairline px-4 py-2 md:hidden"
				>
					<NavGroups layout="column" />
				</nav>
			)}

			{paletteOpen && (
				<Suspense fallback={null}>
					<CommandPalette open={paletteOpen} onOpenChange={setPaletteOpen} />
				</Suspense>
			)}
		</header>
	);
}
