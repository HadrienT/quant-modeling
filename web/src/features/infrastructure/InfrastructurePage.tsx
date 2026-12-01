import type { ReactNode } from "react";
import { Link } from "@tanstack/react-router";
import { useInfrastructure } from "@/shared/api";
import { CodeSection } from "./CodeSection";
import { DataGraph } from "./DataGraph";
import { JourneyDiagram } from "./JourneyDiagram";
import { LiveFigures } from "./LiveFigures";
import { MachineSection } from "./MachineSection";
import { REPOS } from "./topology";

function Section({
	n,
	title,
	lead,
	children,
}: {
	n: number;
	title: string;
	lead: string;
	children: ReactNode;
}) {
	return (
		<section className="flex flex-col gap-3">
			<header className="flex items-baseline gap-3">
				<span className="font-mono text-2xs text-accent">0{n}</span>
				<div className="flex flex-col">
					<h2 className="text-base font-semibold text-ink">{title}</h2>
					<p className="text-sm text-ink-secondary">{lead}</p>
				</div>
			</header>
			{children}
		</section>
	);
}

/**
 * The system behind the site (issue 404): the machine, a request's journey,
 * the data and its sources, the live figures, the code. Each part is drawn
 * from data (topology.ts, journey*.ts, the API's dataset description), and
 * every live number comes from a query.
 */
export default function InfrastructurePage() {
	const q = useInfrastructure();
	return (
		<div className="mx-auto flex max-w-[1200px] flex-col gap-10 pb-10">
			<header className="flex flex-col gap-3">
				<span className="text-2xs text-ink-muted uppercase">
					Infrastructure
				</span>
				<h1 className="text-2xl font-semibold text-ink">
					Four repositories, one server, two GPUs
				</h1>
				<p className="max-w-3xl text-sm text-ink-secondary">
					The Pricing page is the tip: behind it run a data platform that
					ingests every market dataset, an audit and observability platform that
					records every valuation, and a C++ library compiled to CUDA kernels at
					run time.
				</p>
				<div className="flex flex-wrap gap-3 text-2xs">
					{Object.values(REPOS)
						.filter((r) => r.name !== "outside the server")
						.map((r) => (
							<span
								key={r.name}
								className="flex items-center gap-1.5 text-ink-secondary"
							>
								<span
									className="inline-block size-2.5 rounded-sm"
									style={{ background: r.color }}
								/>
								{r.name}
							</span>
						))}
				</div>
			</header>
			<Section
				n={1}
				title="The machine"
				lead="Everything runs on one self-hosted server, reached only through a Cloudflare tunnel."
			>
				<MachineSection gpus={q.data?.gpus} gpuName={q.data?.gpu_name} />
			</Section>
			<Section
				n={2}
				title="A request's journey"
				lead="One pricing, hop by hop: the market read, the calibration, the GPU, and the trail it leaves."
			>
				<JourneyDiagram />
			</Section>
			<Section
				n={3}
				title="The data and their sources"
				lead="Every dataset, from its public source through its Airflow DAG and table to what reads it."
			>
				{q.data ? (
					<>
						<DataGraph datasets={q.data.datasets} />
						{q.data.undescribed.length > 0 && (
							<p className="text-2xs text-warning">
								Tables not described on this page yet:{" "}
								{q.data.undescribed.join(", ")}
							</p>
						)}
					</>
				) : (
					<p className="text-sm text-ink-muted">
						{q.isLoading ? "…" : "— (the API is unreachable)"}
					</p>
				)}
			</Section>
			<Section
				n={4}
				title="Live figures"
				lead="Aggregates read from the databases in the last five minutes: no ticker, no user."
			>
				<LiveFigures data={q.data} />
			</Section>
			<Section
				n={5}
				title="The code"
				lead="The size of each layer, the C++ split, the tests every push runs."
			>
				<CodeSection />
			</Section>
			<p className="text-2xs text-ink-muted">
				More on how the site is built:{" "}
				<Link to="/about" className="text-accent hover:underline">
					About
				</Link>
				.
			</p>
		</div>
	);
}
