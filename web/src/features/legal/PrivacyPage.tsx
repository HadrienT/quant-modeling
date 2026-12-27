import { Link } from "@tanstack/react-router";
import { SITE } from "@/shared/config";
import { ContactLink, LegalPage, Section } from "./LegalPage";
import { ProcessingTable } from "./ProcessingTable";

/** Privacy policy (GDPR art. 13): who, what, why, how long, and your rights. */
export default function PrivacyPage() {
	return (
		<LegalPage title="Privacy policy">
			<Section title="In short">
				<p>
					No advertising, no analytics, no third-party scripts, no tracking
					cookies. The site collects what it needs to run, keeps it on its own
					server, and sells none of it. Three companies see part of it, only to
					carry the traffic, to sign you in with Google if you choose to, and to
					answer your messages to the assistants.
				</p>
			</Section>

			<Section title="Controller">
				<p>
					{SITE.publisher}, publisher of {SITE.name}. Contact: <ContactLink />.
				</p>
			</Section>

			<Section title="What is processed, and for how long">
				<ProcessingTable />
			</Section>

			<Section title="Stored in your browser">
				<p>
					The site keeps a few items in your browser&apos;s local storage: your
					session token when you sign in, the light or dark theme, the last
					underlying you picked, and portfolios made without an account. The
					token is sent to the API to identify you. A portfolio is sent to the
					server when you open it or run a computation on it: the server
					computes and does not save it, but an xVA run records the trades it
					used in the audit trail.
				</p>
				<p>
					The only cookie is set while you sign in with Google: it holds a
					random value that protects the sign-in against forgery, and lasts ten
					minutes. Both are strictly necessary to the service you ask for, so
					they need no consent and there is no cookie banner.
				</p>
			</Section>

			<Section title="Who else sees it">
				<p>
					<strong className="text-ink">Cloudflare</strong> carries the traffic
					to the server (see the{" "}
					<Link to="/legal" className="text-accent hover:underline">
						legal notice
					</Link>
					) and so sees IP addresses and requests in transit, under its own
					privacy policy; it is certified under the EU-US Data Privacy
					Framework. <strong className="text-ink">Google</strong> takes part
					only if you choose to sign in with it.{" "}
					<strong className="text-ink">Anthropic</strong> runs Claude, the
					language model of the scripting and strategy assistants. When you
					write to one of them, it receives the conversation, the script you are
					editing and its last error, without your username, email address or IP
					address. It{" "}
					<a
						href="https://privacy.claude.com/en/articles/7996866-how-long-do-you-store-my-organization-s-data"
						target="_blank"
						rel="noreferrer"
						className="text-accent hover:underline"
					>
						deletes them within 30 days
					</a>
					, except in the cases its policy lists. Nobody else: the servers, the
					database and the logs are all run by the publisher.
				</p>
			</Section>

			<Section title="Your rights">
				<p>
					You may access, correct, export or erase your data, object to its
					processing or restrict it. The{" "}
					<Link to="/profile" className="text-accent hover:underline">
						profile page
					</Link>{" "}
					downloads a copy of your account, its portfolios, its research
					families and their backtest runs, and deletes the account with its
					portfolios at once. The copy does not include the logs, the traces or
					the audit trail, and the deletion does not remove them, nor the
					entries of the trial ledger: they are kept as the table above says.
					What you delete also stays in the nightly backups, normally for up to
					14 days. For a copy of those, or for anything else, write to{" "}
					<ContactLink />; you will get an answer within a month.
				</p>
				<p>
					If you think your data is mishandled, you may also complain to the
					CNIL (cnil.fr), the French data protection authority.
				</p>
			</Section>

			<Section title="Security">
				<p>
					HTTPS everywhere, passwords stored only as bcrypt hashes, IP addresses
					hashed in the audit trail, no port of the server open to the internet,
					and a strict content security policy that forbids any third-party
					script.
				</p>
			</Section>
		</LegalPage>
	);
}
