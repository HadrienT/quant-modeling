// The development kernel cache's clean-up (issue #620).
//
//   qm_kernel_cache prune [days]   remove the kernels of older builds that no
//                                  process read for `days` (7 by default)
//   qm_kernel_cache status         count them, remove nothing
//
// scripts/test_affected.py runs `prune` before the GPU suite. Every change to
// the embedded script kernel (src/gpu/script_jit_kernel.cu and the headers it
// includes) makes each cached cubin stale, and nothing else ever removed them:
// 62,857 files, 9.4 GB, when this tool was written.

#include "quantModeling/gpu/script.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace
{
    double gb(std::uintmax_t bytes)
    {
        return static_cast<double>(bytes) / 1e9;
    }

    int usage()
    {
        std::fprintf(stderr, "usage: qm_kernel_cache prune [days] | status\n");
        return 2;
    }
} // namespace

int main(int argc, char **argv)
{
    if (argc < 2)
        return usage();
    const bool prune = std::strcmp(argv[1], "prune") == 0;
    if (!prune && std::strcmp(argv[1], "status") != 0)
        return usage();
    int days = 7;
    if (prune && argc > 2)
    {
        char *end = nullptr;
        const long d = std::strtol(argv[2], &end, 10);
        if (end == argv[2] || *end != '\0' || d < 0 || d > 100000)
            return usage();
        days = static_cast<int>(d);
    }
    const std::string dir = quantModeling::gpu::script_kernel_cache_dir();
    if (dir.empty())
    {
        std::printf("kernel cache: off (QM_KERNEL_CACHE=0, or no CUDA backend)\n");
        return 0;
    }
    // status: an age limit no file reaches, so nothing is removed.
    const auto r = quantModeling::gpu::prune_script_kernels(prune ? days : 100000);
    std::printf("kernel cache %s: %d current, %d of older builds kept (%.2f GB in all)", dir.c_str(), r.current,
                r.recent, gb(r.kept_bytes));
    if (prune)
        std::printf(", %d unused for %d days removed (%.2f GB)", r.removed, days, gb(r.removed_bytes));
    std::printf("\n");
    if (r.current == 0)
        std::printf("kernel cache: cold -- no kernel is linked with this build's script kernel, so every GPU test "
                    "that prices a script compiles it again (the suite took 42 to 52 min that way, against 9 "
                    "warm)\n");
    return 0;
}
