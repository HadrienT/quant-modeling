import { StrictMode } from "react";
import { createRoot } from "react-dom/client";
import { loadConfig } from "@/shared/config";
// IBM Plex, Latin subset, self-hosted: the CSP serves fonts from 'self' only
import "@fontsource/ibm-plex-sans/latin-400.css";
import "@fontsource/ibm-plex-sans/latin-500.css";
import "@fontsource/ibm-plex-sans/latin-600.css";
import "@fontsource/ibm-plex-mono/latin-400.css";
import "@fontsource/ibm-plex-mono/latin-500.css";
import "@/shared/styles/theme.css";
// KaTeX CSS is loaded lazily by shared/products/Formula when a doc card opens.
import { App } from "@/app/App";

const root = document.getElementById("root");
if (!root) throw new Error("#root not found");

// Resolve runtime config (API base URL) before the first request.
loadConfig().finally(() => {
	createRoot(root).render(
		<StrictMode>
			<App />
		</StrictMode>,
	);
});
