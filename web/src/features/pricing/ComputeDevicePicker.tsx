import { type ComputeDevice, useComputeDevices } from "@/shared/api";
import { Segmented } from "@/shared/ui";

const CHOICES: { key: ComputeDevice; label: string }[] = [
	{ key: "cpu", label: "CPU" },
	{ key: "gpu", label: "GPU" },
	{ key: "auto", label: "Auto" },
];

/**
 * Where the Monte-Carlo paths run (blueprint WP 19 §8). GPU is greyed, with
 * the reason, when the server has no usable CUDA device. With no `device`
 * picked (the scripting page's start) the request leaves the choice to the
 * server: the GPU for a multilevel price, the CPU for every other run
 * (blueprint WP 26 §10).
 */
export function ComputeDevicePicker({
	device,
	onChange,
}: {
	device: ComputeDevice | undefined;
	onChange: (d: ComputeDevice) => void;
}) {
	const q = useComputeDevices();
	const gpus = q.data?.gpus ?? [];
	const noGpu = !q.isLoading && gpus.length === 0;
	const why = q.data?.gpu_compiled
		? "The server sees no CUDA device right now."
		: "This server's pricing library was built without the CUDA backend.";

	return (
		<div className="flex flex-col gap-1">
			<span className="text-xs text-ink-secondary">Compute</span>
			<div className="flex flex-wrap items-center gap-x-3 gap-y-1">
				<div className="min-w-0 flex-1 basis-48">
					<Segmented
						label="Compute"
						fill
						value={device}
						onChange={onChange}
						options={CHOICES.map((c) => {
							const disabled = c.key === "gpu" && noGpu;
							return {
								value: c.key,
								label: c.label,
								disabled,
								title: disabled
									? why
									: c.key === "auto"
										? "GPU when the server has one, CPU otherwise"
										: c.key === "gpu"
											? gpus[0]
											: `${q.data?.cpu ?? "CPU"} — one thread`,
							};
						})}
					/>
				</div>
				<span className="font-mono text-2xs text-ink-muted">
					{device === undefined ? "default: GPU for multilevel · " : ""}
					{gpus.length > 0
						? `${gpus.length} × ${shortGpu(gpus[0]!)} ready`
						: noGpu
							? "no GPU on this server"
							: ""}
				</span>
			</div>
		</div>
	);
}

/** "Tesla V100-PCIE-16GB" → "V100": the card, not its board variant. */
function shortGpu(name: string): string {
	return name.match(/[A-Z]\d{2,4}/)?.[0] ?? name;
}
