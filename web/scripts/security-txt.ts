import type { Plugin } from "vite";
import { SITE } from "../src/shared/config/site";

/** RFC 9116 asks for an expiry less than a year ahead; each build moves it. */
const VALID_DAYS = 330;

export function securityTxt(now: Date): string {
	const expires = new Date(now.getTime() + VALID_DAYS * 86_400_000);
	return [
		`Contact: mailto:${SITE.contact}`,
		`Expires: ${expires.toISOString().replace(/\.\d+Z$/, "Z")}`,
		"Preferred-Languages: en, fr",
		`Canonical: ${SITE.url}/.well-known/security.txt`,
		`Policy: ${SITE.url}/security`,
		"",
	].join("\n");
}

export function securityTxtFile(): Plugin {
	return {
		name: "security-txt",
		apply: "build",
		generateBundle() {
			this.emitFile({
				type: "asset",
				fileName: ".well-known/security.txt",
				source: securityTxt(new Date()),
			});
		},
	};
}
