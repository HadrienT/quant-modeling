import { Link } from "@tanstack/react-router";
import { SITE } from "@/shared/config";
import { ContactLink, LegalPage, Section } from "./LegalPage";

/** Mentions légales: what French law (LCEN art. 1-1, formerly 6-III) asks a site to state. */
export default function LegalNoticePage() {
	return (
		<LegalPage title="Legal notice">
			<Section title="Publisher">
				<p>
					{SITE.name} ({SITE.url.replace("https://", "")}) is a personal,
					non-commercial project published by {SITE.publisher}, a private
					individual. Publication director: {SITE.publisher}.
				</p>
				<p>
					Contact: <ContactLink />. A postal address is given on request at the
					same address.
				</p>
			</Section>

			<Section title="Hosting">
				<p>
					The site is self-hosted: the application, its database and its logs
					run on a server operated by the publisher, in France. Contact the host
					at <ContactLink />.
				</p>
				<p>
					Traffic reaches that server through a tunnel operated by Cloudflare,
					Inc., 101 Townsend St, San Francisco, CA 94107, USA (cloudflare.com),
					which terminates HTTPS and filters attacks. No port of the server is
					open to the internet.
				</p>
			</Section>

			<Section title="Intellectual property">
				<p>
					The publisher&apos;s own source code is published under the MIT
					licence on{" "}
					<a
						className="text-accent hover:underline"
						href={SITE.repository}
						target="_blank"
						rel="noreferrer"
					>
						GitHub
					</a>
					. That licence covers this code only. The publisher claims no right
					over the market data, the third-party software, the names and
					trademarks, or the papers and books cited: they belong to their
					owners. The texts of the site are the publisher&apos;s.
				</p>
				<p>
					The site is built with open-source software and fonts. Their authors
					and licences are in the{" "}
					<a
						className="text-accent hover:underline"
						href="/third-party-notices.txt"
						target="_blank"
						rel="noreferrer"
					>
						third-party notices
					</a>
					. Some charts are drawn with TradingView Lightweight Charts™,
					Copyright (c) TradingView, Inc.,{" "}
					<a
						className="text-accent hover:underline"
						href="https://www.tradingview.com/"
						target="_blank"
						rel="noreferrer"
					>
						tradingview.com
					</a>
					.
				</p>
			</Section>

			<Section title="Market data">
				<p>
					The market data shown come from third parties. They remain the
					property of their providers or owners, and the MIT licence of the code
					does not cover them. They are shown for illustration, and may be
					delayed, incomplete or wrong. They must not be used to trade.
				</p>
				<p>
					This product uses the FRED® API but is not endorsed or certified by
					the Federal Reserve Bank of St. Louis.
				</p>
			</Section>

			<Section title="See also">
				<p>
					How the site handles personal data is in the{" "}
					<Link to="/privacy" className="text-accent hover:underline">
						privacy policy
					</Link>
					; what its numbers are and are not, in the{" "}
					<Link to="/terms" className="text-accent hover:underline">
						terms and disclaimer
					</Link>
					.
				</p>
			</Section>
		</LegalPage>
	);
}
