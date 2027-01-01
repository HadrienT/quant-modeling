import { SITE } from "@/shared/config";
import { ContactLink, LegalPage, Section } from "./LegalPage";

/** How to report a vulnerability, and what may be tested: the Policy that /.well-known/security.txt names. */
export default function SecurityPage() {
	return (
		<LegalPage title="Reporting a vulnerability">
			<Section title="Where to write">
				<p>
					Write to <ContactLink />, in English or in French. Say which page or
					route is concerned, the steps that show the problem and what someone
					could do with it.
				</p>
				<p>
					One person runs this site, in their free time: expect an answer within
					about a week. There is no reward, but you will be thanked by name if
					you wish.
				</p>
			</Section>

			<Section title="What you may test">
				<p>
					Only {SITE.url.replace("https://", "")}, with an account you created
					yourself. The code is public: testing a copy on your own machine is
					the best way, and needs no permission.
				</p>
			</Section>

			<Section title="What to avoid">
				<ul className="list-disc space-y-1 pl-5">
					<li>
						Reading, changing or deleting other people&apos;s data. If you come
						across some, stop, keep no copy and write.
					</li>
					<li>
						Overloading the site: no denial of service, no automated scans, no
						bulk requests to the pricing engines or the assistants.
					</li>
					<li>
						Getting around the rate limits. If you find a way, report it without
						using it further.
					</li>
					<li>Phishing, or anything aimed at a person.</li>
					<li>
						Testing Cloudflare, Google or Anthropic, which have their own rules.
					</li>
					<li>
						Publishing the problem before it is fixed. If it is still not fixed
						90 days after your report, you may publish.
					</li>
				</ul>
			</Section>

			<Section title="If you follow these rules">
				<p>
					The publisher considers your tests authorised and will not take legal
					action against you for them. This binds the publisher only, not the
					companies named above or the authorities.
				</p>
			</Section>
		</LegalPage>
	);
}
