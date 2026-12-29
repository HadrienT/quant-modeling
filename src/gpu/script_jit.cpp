#include "script_jit.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <tuple>
#include <mutex>
#include <utility>

#include <cuda.h>
#include <cudaTypedefs.h>
#include <cuda_runtime_api.h>
#include <nvJitLink.h>
#include <nvrtc.h>

#include "quantModeling/gpu/compile_slot.hpp"
#include "quantModeling/gpu/device.hpp"
#include "quantModeling/gpu/script.hpp"
#include "quantModeling/gpu/thread_locale.hpp"

// The LTO-IR fatbins of script_jit_kernel.cu, one per kernel (0 prices,
// 1 tangent, 2 adjoint), embedded by CMake.
extern "C" const unsigned char qm_script_jit_fatbin_0[];
extern "C" const unsigned long long qm_script_jit_fatbin_0_size;
extern "C" const unsigned char qm_script_jit_fatbin_1[];
extern "C" const unsigned long long qm_script_jit_fatbin_1_size;
extern "C" const unsigned char qm_script_jit_fatbin_2[];
extern "C" const unsigned long long qm_script_jit_fatbin_2_size;

namespace quantModeling::gpu::jit
{

    namespace
    {
        /// The driver functions this module needs, from the runtime's entry
        /// points: no link against libcuda.so, whose absence must leave the
        /// module importable (the CPU-only fallback).
        struct Driver
        {
            PFN_cuModuleLoadData load = nullptr;
            PFN_cuModuleGetFunction get_function = nullptr;
            PFN_cuLaunchKernel launch = nullptr;
            PFN_cuGetErrorString error_string = nullptr;
            PFN_cuFuncGetAttribute attribute = nullptr;
            bool ok = false;

            Driver()
            {
                auto get = [](const char *symbol, void **fn)
                {
                    cudaDriverEntryPointQueryResult status{};
                    return cudaGetDriverEntryPoint(symbol, fn, cudaEnableDefault, &status) == cudaSuccess &&
                           status == cudaDriverEntryPointSuccess && *fn != nullptr;
                };
                ok = get("cuModuleLoadData", reinterpret_cast<void **>(&load)) &&
                     get("cuModuleGetFunction", reinterpret_cast<void **>(&get_function)) &&
                     get("cuLaunchKernel", reinterpret_cast<void **>(&launch)) &&
                     get("cuGetErrorString", reinterpret_cast<void **>(&error_string)) &&
                     get("cuFuncGetAttribute", reinterpret_cast<void **>(&attribute));
            }

            std::string message(CUresult r) const
            {
                const char *s = nullptr;
                if (error_string && error_string(r, &s) == CUDA_SUCCESS && s)
                    return s;
                return "CUDA driver error " + std::to_string(static_cast<int>(r));
            }
        };

        const Driver &driver()
        {
            static const Driver d;
            return d;
        }

        /// FMA contraction in the compiled scripts (lead 6 of issue #419):
        /// -4 to -6 % on local vol's compiled prices (one V100, Philox,
        /// 2026-12-01). The interpreter keeps --fmad=false (CMakeLists.txt);
        /// the compiled kernel is within the 2026-11-16 tolerance of it, no
        /// longer its bits. Both in the disk cache's key (kernel_hash).
        constexpr const char *kNvrtcFma = "--fmad=true";
        constexpr const char *kLinkFma = "-fma=1";

        struct Fatbin
        {
            const unsigned char *data;
            std::size_t size;
        };

        Fatbin fatbin_of(int kernel)
        {
            switch (kernel)
            {
                case 1:
                    return {qm_script_jit_fatbin_1, static_cast<std::size_t>(qm_script_jit_fatbin_1_size)};
                case 2:
                    return {qm_script_jit_fatbin_2, static_cast<std::size_t>(qm_script_jit_fatbin_2_size)};
                default:
                    return {qm_script_jit_fatbin_0, static_cast<std::size_t>(qm_script_jit_fatbin_0_size)};
            }
        }

        /// The compute capability of `device` as a number (70 for a V100).
        int arch_of(int device)
        {
            int major = 0, minor = 0;
            if (cudaDeviceGetAttribute(&major, cudaDevAttrComputeCapabilityMajor, device) != cudaSuccess ||
                cudaDeviceGetAttribute(&minor, cudaDevAttrComputeCapabilityMinor, device) != cudaSuccess)
                return 0;
            return 10 * major + minor;
        }

        std::string nvrtc_log(nvrtcProgram p)
        {
            std::size_t n = 0;
            if (nvrtcGetProgramLogSize(p, &n) != NVRTC_SUCCESS || n <= 1)
                return "";
            std::string log(n, '\0');
            nvrtcGetProgramLog(p, log.data());
            log.resize(n - 1);
            return log;
        }

        std::string link_log(nvJitLinkHandle h)
        {
            std::size_t n = 0;
            if (nvJitLinkGetErrorLogSize(h, &n) != NVJITLINK_SUCCESS || n <= 1)
                return "";
            std::string log(n, '\0');
            nvJitLinkGetErrorLog(h, log.data());
            log.resize(n - 1);
            return log;
        }

        /// The events' LTO-IR, then the link with the kernel's.
        std::shared_ptr<Compiled> build(const std::string &source, int kernel, int arch, std::string &why)
        {
            const ThreadLocaleGuard locale; // nvrtcCompileProgram changes the thread's (#875)
            const auto t0 = std::chrono::steady_clock::now();
            nvrtcProgram prog = nullptr;
            if (nvrtcCreateProgram(&prog, source.c_str(), "qm_script_events.cu", 0, nullptr, nullptr) !=
                NVRTC_SUCCESS)
            {
                why = "NVRTC could not create the program";
                return nullptr;
            }
            const std::string arch_opt = "-arch=compute_" + std::to_string(arch);
            const char *opts[] = {arch_opt.c_str(), "-dlto", "-rdc=true", "-std=c++17", kNvrtcFma};
            const nvrtcResult rc = nvrtcCompileProgram(prog, 5, opts);
            std::vector<char> ir;
            if (rc == NVRTC_SUCCESS)
            {
                std::size_t n = 0;
                if (nvrtcGetLTOIRSize(prog, &n) == NVRTC_SUCCESS)
                {
                    ir.resize(n);
                    if (nvrtcGetLTOIR(prog, ir.data()) != NVRTC_SUCCESS)
                        ir.clear();
                }
            }
            else
                why = "NVRTC failed to compile the script: " + nvrtc_log(prog);
            nvrtcDestroyProgram(&prog);
            if (ir.empty())
            {
                if (why.empty())
                    why = "NVRTC gave no LTO-IR";
                return nullptr;
            }

            const auto t1 = std::chrono::steady_clock::now();
            const std::string sm_opt = "-arch=sm_" + std::to_string(arch);
            const char *link_opts[] = {sm_opt.c_str(), "-lto", kLinkFma};
            nvJitLinkHandle h = nullptr;
            if (nvJitLinkCreate(&h, 3, link_opts) != NVJITLINK_SUCCESS)
            {
                why = "nvJitLink could not start";
                return nullptr;
            }
            auto out = std::make_shared<Compiled>();
            const bool linked =
                nvJitLinkAddData(h, NVJITLINK_INPUT_FATBIN, fatbin_of(kernel).data, fatbin_of(kernel).size,
                                 "script_jit_kernel") == NVJITLINK_SUCCESS &&
                nvJitLinkAddData(h, NVJITLINK_INPUT_LTOIR, ir.data(), ir.size(), "qm_script_events") ==
                    NVJITLINK_SUCCESS &&
                nvJitLinkComplete(h) == NVJITLINK_SUCCESS;
            if (linked)
            {
                std::size_t n = 0;
                if (nvJitLinkGetLinkedCubinSize(h, &n) == NVJITLINK_SUCCESS)
                {
                    out->cubin.resize(n);
                    if (nvJitLinkGetLinkedCubin(h, out->cubin.data()) != NVJITLINK_SUCCESS)
                        out->cubin.clear();
                }
            }
            else
                why = "nvJitLink failed to link the script: " + link_log(h);
            nvJitLinkDestroy(&h);
            if (out->cubin.empty())
            {
                if (why.empty())
                    why = "nvJitLink gave no cubin";
                return nullptr;
            }
            const auto t2 = std::chrono::steady_clock::now();
            out->nvrtc_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            out->link_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
            out->compile_ms = out->nvrtc_ms + out->link_ms;
            return out;
        }

        // ── the cache on disk (WP 27 lot L1b) ───────────────────────────────

        constexpr char kMagic[8] = {'Q', 'M', 'K', 'E', 'R', 'N', '0', '2'};

        std::uint64_t fnv1a(const void *data, std::size_t n, std::uint64_t h = 0xcbf29ce484222325ull)
        {
            const auto *p = static_cast<const unsigned char *>(data);
            for (std::size_t i = 0; i < n; ++i)
            {
                h ^= p[i];
                h *= 0x100000001b3ull;
            }
            return h;
        }

        /// The embedded kernels' hash, and the options NVRTC and nvJitLink
        /// compile a script with: a cubin is only valid for the kernel and
        /// the options it was built with.
        std::uint64_t kernel_hash(int kernel)
        {
            const auto with_options = [](const Fatbin &f)
            {
                std::uint64_t h = fnv1a(f.data, f.size);
                h = fnv1a(kNvrtcFma, std::strlen(kNvrtcFma), h);
                return fnv1a(kLinkFma, std::strlen(kLinkFma), h);
            };
            static const std::uint64_t h[3] = {with_options(fatbin_of(0)), with_options(fatbin_of(1)),
                                               with_options(fatbin_of(2))};
            return h[kernel >= 0 && kernel < 3 ? kernel : 0];
        }

        std::filesystem::path disk_path(const std::string &source, int kernel, int arch,
                                        const std::string &dir = disk_cache_dir())
        {
            if (dir.empty())
                return {};
            std::uint64_t h = fnv1a(&arch, sizeof arch, kernel_hash(kernel));
            h = fnv1a(source.data(), source.size(), h);
            char name[40];
            std::snprintf(name, sizeof name, "%016llx-sm%d.qmk", static_cast<unsigned long long>(h), arch);
            return std::filesystem::path(dir) / name;
        }

        /// The cubin stored for exactly this source, architecture and
        /// kernel in `dir`; null when there is none (or the file is not ours).
        std::shared_ptr<Compiled> read_file(const std::string &source, int kernel, int arch, const std::string &dir)
        {
            const std::filesystem::path path = disk_path(source, kernel, arch, dir);
            if (path.empty())
                return nullptr;
            const auto t0 = std::chrono::steady_clock::now();
            std::ifstream in(path, std::ios::binary);
            if (!in)
                return nullptr;
            char magic[sizeof kMagic];
            std::uint64_t linked_with = 0, source_size = 0, cubin_size = 0;
            std::int32_t stored_arch = 0, stored_kernel = -1;
            in.read(magic, sizeof magic);
            in.read(reinterpret_cast<char *>(&linked_with), sizeof linked_with);
            in.read(reinterpret_cast<char *>(&stored_arch), sizeof stored_arch);
            in.read(reinterpret_cast<char *>(&stored_kernel), sizeof stored_kernel);
            in.read(reinterpret_cast<char *>(&source_size), sizeof source_size);
            in.read(reinterpret_cast<char *>(&cubin_size), sizeof cubin_size);
            if (!in || std::memcmp(magic, kMagic, sizeof kMagic) != 0 || linked_with != kernel_hash(kernel) ||
                stored_arch != arch || stored_kernel != kernel || source_size != source.size() || cubin_size == 0 ||
                cubin_size > (std::uint64_t{1} << 30))
                return nullptr;
            std::string stored(source_size, '\0');
            in.read(stored.data(), static_cast<std::streamsize>(source_size));
            if (!in || stored != source)
                return nullptr;
            auto out = std::make_shared<Compiled>();
            out->cubin.resize(cubin_size);
            in.read(out->cubin.data(), static_cast<std::streamsize>(cubin_size));
            if (!in)
                return nullptr;
            out->from_disk = true;
            // The age prune_stale() reads is that of the last use.
            std::error_code touched;
            std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), touched);
            out->compile_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            return out;
        }

        /// Written to a temporary file and renamed: a reader never sees half
        /// a file, and two processes writing the same kernel write the same
        /// bytes. False when the file
        /// could not be written, a full disk for instance (the cache is an
        /// optimisation: a request goes on without it).
        bool write_disk(const std::string &source, int kernel, int arch, const Compiled &c)
        {
            const std::filesystem::path path = disk_path(source, kernel, arch);
            if (path.empty())
                return false;
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec)
                return false;
            std::filesystem::path tmp = path;
            static std::atomic<unsigned> serial{0};
            tmp += ".tmp" + std::to_string(static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count())) +
                   "-" + std::to_string(serial++); // two threads may write the same kernel
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (!out)
                    return false;
                const std::uint64_t linked_with = kernel_hash(kernel), source_size = source.size(),
                                    cubin_size = c.cubin.size();
                const std::int32_t stored_arch = arch, stored_kernel = kernel;
                out.write(kMagic, sizeof kMagic);
                out.write(reinterpret_cast<const char *>(&linked_with), sizeof linked_with);
                out.write(reinterpret_cast<const char *>(&stored_arch), sizeof stored_arch);
                out.write(reinterpret_cast<const char *>(&stored_kernel), sizeof stored_kernel);
                out.write(reinterpret_cast<const char *>(&source_size), sizeof source_size);
                out.write(reinterpret_cast<const char *>(&cubin_size), sizeof cubin_size);
                out.write(source.data(), static_cast<std::streamsize>(source.size()));
                out.write(c.cubin.data(), static_cast<std::streamsize>(c.cubin.size()));
                out.close(); // the last bytes reach the disk here
                if (!out)
                {
                    std::filesystem::remove(tmp, ec);
                    return false;
                }
            }
            std::filesystem::rename(tmp, path, ec);
            if (ec)
            {
                std::filesystem::remove(tmp, ec);
                return false;
            }
            return true;
        }

        /// The cubin stored for this source in the kernel cache, else among
        /// the kernels the image was built with (QM_KERNEL_BAKED_DIR, issue
        /// #560), which is then copied into the cache: the cache keeps what
        /// the process used, the baked directory stays read-only.
        std::shared_ptr<Compiled> read_disk(const std::string &source, int kernel, int arch)
        {
            if (auto c = read_file(source, kernel, arch, disk_cache_dir()))
                return c;
            const std::string baked = disk_baked_dir();
            if (baked.empty() || baked == disk_cache_dir())
                return nullptr;
            auto c = read_file(source, kernel, arch, baked);
            if (c)
                write_disk(source, kernel, arch, *c);
            return c;
        }

        struct Cache
        {
            /// The maps', never held through a disk read or a compilation: a
            /// script whose kernel is ready takes it several times a run.
            std::mutex mu;
            /// (architecture, source) -> its cubin, or the reason it failed.
            std::map<std::tuple<int, int, std::string>, std::pair<std::shared_ptr<const Compiled>, std::string>> built;
            /// (cubin, device, kernel name) -> CUfunction.
            std::map<std::tuple<const Compiled *, int, std::string>, CUfunction> loaded;
            /// Cubins forgotten by forget_compiled(), kept alive for `loaded`.
            std::vector<std::shared_ptr<const Compiled>> retired;
        };

        Cache &cache()
        {
            static Cache c;
            return c;
        }

        /// Where the compilations queue: one at a time, a request's first.
        CompileSlot &compile_slot()
        {
            static CompileSlot s;
            return s;
        }

        /// The architecture to compile for; 0 and `why` when it is unknown.
        int target_arch(int device, std::string &why)
        {
            // A compile-only process (issue #560) names its architecture and
            // never asks the driver: NVRTC and nvJitLink need neither a GPU nor
            // the driver, only the target.
            if (const int only = compile_only_arch(); only != 0)
                return only;
            if (!driver().ok)
            {
                why = "the CUDA driver does not expose the module functions";
                return 0;
            }
            const int arch = arch_of(device);
            if (arch == 0)
                why = "the device's architecture is unknown";
            return arch;
        }

        /// A stale kernel's source compiled again onto the disk, after every
        /// request that waits for a compilation. Not kept in memory: the
        /// process may never price the script, and there can be thousands.
        enum class OnDisk
        {
            Ready,
            DoesNotCompile,
            NotWritten
        };
        OnDisk rebuild_on_disk(const std::string &source, int kernel, int arch)
        {
            if (read_disk(source, kernel, arch)) // the image's, or a request built it already
                return OnDisk::Ready;
            const CompileSlot::Hold hold(compile_slot(), CompileSlot::Caller::Background);
            if (read_disk(source, kernel, arch)) // while this waited
                return OnDisk::Ready;
            std::string why;
            const std::shared_ptr<const Compiled> built = build(source, kernel, arch, why);
            if (!built)
                return OnDisk::DoesNotCompile;
            return write_disk(source, kernel, arch, *built) ? OnDisk::Ready : OnDisk::NotWritten;
        }
    } // namespace

    bool enabled()
    {
        return script_jit_enabled();
    }

    std::string disk_cache_dir()
    {
        const char *on = std::getenv("QM_KERNEL_CACHE");
        if (on && std::strcmp(on, "0") == 0)
            return "";
        if (const char *dir = std::getenv("QM_KERNEL_CACHE_DIR"); dir && *dir)
            return dir;
        if (const char *xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg)
            return std::string(xdg) + "/quantmodeling/kernels";
        if (const char *home = std::getenv("HOME"); home && *home)
            return std::string(home) + "/.cache/quantmodeling/kernels";
        return "";
    }

    std::string disk_baked_dir()
    {
        if (disk_cache_dir().empty())
            return "";
        const char *dir = std::getenv("QM_KERNEL_BAKED_DIR");
        return dir && *dir ? dir : "";
    }

    Rebuilt rebuild_stale(int device, int max_age_days, const bool *stop)
    {
        Rebuilt out;
        const std::string dir = disk_cache_dir();
        std::string no_arch;
        const int arch = target_arch(device, no_arch);
        std::error_code ec;
        if (dir.empty() || arch == 0 || !std::filesystem::is_directory(dir, ec))
            return out;
        using Clock = std::filesystem::file_time_type::clock;
        std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
        for (const auto &entry : std::filesystem::directory_iterator(dir, ec))
            if (entry.path().extension() == ".qmk")
            {
                std::error_code unreadable;
                const auto used = std::filesystem::last_write_time(entry.path(), unreadable);
                if (!unreadable)
                    files.emplace_back(used, entry.path());
            }
        std::sort(files.begin(), files.end(), std::greater<>()); // last used first
        const auto now = Clock::now();
        for (const auto &[used, path] : files)
        {
            if (stop && *stop)
                break;
            std::string source;
            std::int32_t kernel = -1;
            {
                std::ifstream in(path, std::ios::binary);
                char magic[sizeof kMagic];
                std::uint64_t linked_with = 0, source_size = 0, cubin_size = 0;
                std::int32_t stored_arch = 0;
                in.read(magic, sizeof magic);
                in.read(reinterpret_cast<char *>(&linked_with), sizeof linked_with);
                in.read(reinterpret_cast<char *>(&stored_arch), sizeof stored_arch);
                in.read(reinterpret_cast<char *>(&kernel), sizeof kernel);
                in.read(reinterpret_cast<char *>(&source_size), sizeof source_size);
                in.read(reinterpret_cast<char *>(&cubin_size), sizeof cubin_size);
                if (!in || std::memcmp(magic, kMagic, sizeof kMagic) != 0 || stored_arch != arch ||
                    source_size > (std::uint64_t{1} << 26))
                    continue; // not ours, or another card's
                if (kernel < 0 || kernel > 2)
                    continue;
                if (linked_with == kernel_hash(kernel))
                {
                    ++out.current;
                    continue;
                }
                if (max_age_days >= 0 && now - used > std::chrono::hours(24) * max_age_days)
                {
                    in.close();
                    std::filesystem::remove(path, ec);
                    ++out.dropped;
                    continue;
                }
                source.resize(source_size);
                in.read(source.data(), static_cast<std::streamsize>(source_size));
                if (!in)
                    continue;
            }
            const std::filesystem::path target = disk_path(source, kernel, arch);
            std::error_code absent;
            const auto target_used = std::filesystem::last_write_time(target, absent); // a request may have built it already
            const OnDisk result = rebuild_on_disk(source, kernel, arch);
            const bool ok = result == OnDisk::Ready;
            ok ? ++out.rebuilt : ++out.failed;
            if (result == OnDisk::NotWritten)
                break; // a full disk: the stale files keep their sources for the next start
            if (ok)    // a rebuild is not a use: the age is the script's
                std::filesystem::last_write_time(target, absent ? used : std::max(used, target_used), ec);
            std::filesystem::remove(path, ec);
        }
        return out;
    }

    Pruned prune_stale(int max_age_days)
    {
        Pruned out;
        const std::string dir = disk_cache_dir();
        std::error_code ec;
        if (dir.empty() || !std::filesystem::is_directory(dir, ec))
            return out;
        const auto now = std::filesystem::file_time_type::clock::now();
        const auto limit = std::chrono::hours(24) * std::max(max_age_days, 0);
        std::vector<std::filesystem::path> files;
        for (const auto &entry : std::filesystem::directory_iterator(dir, ec))
            if (entry.is_regular_file(ec))
                files.push_back(entry.path());
        for (const std::filesystem::path &path : files)
        {
            const std::uintmax_t bytes = std::filesystem::file_size(path, ec);
            const auto written = std::filesystem::last_write_time(path, ec);
            if (ec)
                continue;
            const bool old = now - written > limit;
            const std::string name = path.filename().string();
            const bool ours = path.extension() == ".qmk";
            const bool temporary = name.find(".qmk.tmp") != std::string::npos;
            if (!ours && !temporary)
                continue; // not the cache's
            bool current = false;
            if (ours)
            {
                std::ifstream in(path, std::ios::binary);
                char magic[sizeof kMagic];
                std::uint64_t linked_with = 0;
                std::int32_t stored_arch = 0, kernel = -1;
                in.read(magic, sizeof magic);
                in.read(reinterpret_cast<char *>(&linked_with), sizeof linked_with);
                in.read(reinterpret_cast<char *>(&stored_arch), sizeof stored_arch);
                in.read(reinterpret_cast<char *>(&kernel), sizeof kernel);
                if (in && std::memcmp(magic, kMagic, sizeof kMagic) == 0 && kernel >= 0 && kernel <= 2)
                    current = linked_with == kernel_hash(kernel);
            }
            if (current)
            {
                ++out.current;
                out.kept_bytes += bytes;
            }
            else if (!old)
            {
                ++out.recent;
                out.kept_bytes += bytes;
            }
            else if (std::filesystem::remove(path, ec))
            {
                ++out.removed;
                out.removed_bytes += bytes;
            }
        }
        return out;
    }

    void forget_compiled()
    {
        Cache &c = cache();
        const std::lock_guard<std::mutex> lock(c.mu);
        // The loaded modules keep their cubins alive (`loaded` is keyed by
        // the owner's address): only the lookup by source is dropped.
        for (auto &entry : c.built)
            if (entry.second.first)
                c.retired.push_back(entry.second.first);
        c.built.clear();
    }

    std::shared_ptr<const Compiled> compile(const std::string &events_source, int kernel, int device,
                                            std::string &why, bool *cached)
    {
        if (cached)
            *cached = false;
        const int arch = target_arch(device, why);
        if (arch == 0)
            return nullptr;
        Cache &c = cache();
        const auto key = std::make_tuple(kernel, arch, events_source);
        // This source's entry, a failure's included (null and its reason).
        const auto in_memory = [&](std::shared_ptr<const Compiled> &found)
        {
            const std::lock_guard<std::mutex> lock(c.mu);
            const auto it = c.built.find(key);
            if (it == c.built.end())
                return false;
            found = it->second.first;
            why = it->second.second;
            if (cached)
                *cached = found != nullptr;
            return true;
        };
        // Kept for the life of the process. Two threads may have read the same
        // file: both get the first one's cubin, which `loaded` is keyed by.
        const auto keep = [&](std::shared_ptr<const Compiled> built)
        {
            const std::lock_guard<std::mutex> lock(c.mu);
            const auto &entry = c.built.emplace(key, std::make_pair(std::move(built), why)).first->second;
            why = entry.second;
            return entry.first;
        };
        std::shared_ptr<const Compiled> found;
        if (in_memory(found))
            return found;
        if (auto read = read_disk(events_source, kernel, arch))
            return keep(std::move(read));
        // One compilation at a time: the same script asked twice at once is
        // built once, the second finds it when its turn comes.
        const CompileSlot::Hold hold(compile_slot(), CompileSlot::Caller::Request);
        if (in_memory(found))
            return found;
        if (auto read = read_disk(events_source, kernel, arch)) // the rebuild's, meanwhile
            return keep(std::move(read));
        std::shared_ptr<const Compiled> built = build(events_source, kernel, arch, why);
        if (built)
            write_disk(events_source, kernel, arch, *built);
        return keep(std::move(built));
    }

    void *kernel(const std::shared_ptr<const Compiled> &c, int device, const char *name, std::string &why)
    {
        if (compile_only_arch() != 0)
            throw GpuUnavailable("this process only compiles GPU kernels (QM_KERNEL_COMPILE_ONLY)");
        const Driver &d = driver();
        Cache &cc = cache();
        const std::lock_guard<std::mutex> lock(cc.mu);
        const Compiled *owner = c.get(); // cached for the life of the process
        const auto key = std::make_tuple(owner, device, std::string(name));
        const auto it = cc.loaded.find(key);
        if (it != cc.loaded.end())
            return reinterpret_cast<void *>(it->second);

        // A card that cannot take a context or the module (out of memory:
        // the cards are shared) would fail the interpreted kernels too: a
        // device failure, which Auto answers on the CPU (#485), not a
        // reason to fall back to them.
        cudaError_t e = cudaSetDevice(device);
        if (e == cudaSuccess)
            e = cudaFree(nullptr); // the primary context current
        if (e != cudaSuccess)
        {
            cudaGetLastError();
            throw GpuUnavailable("cannot make device " + std::to_string(device) +
                                 " current: " + cudaGetErrorString(e));
        }
        CUmodule module = nullptr;
        CUresult r = d.load(&module, owner->cubin.data());
        if (r == CUDA_ERROR_OUT_OF_MEMORY)
            throw GpuUnavailable("loading the compiled script on device " + std::to_string(device) +
                                 ": " + d.message(r));
        if (r != CUDA_SUCCESS)
        {
            why = "loading the compiled script failed: " + d.message(r);
            return nullptr;
        }
        CUfunction fn = nullptr;
        r = d.get_function(&fn, module, name);
        if (r != CUDA_SUCCESS)
        {
            why = std::string("the compiled script has no kernel ") + name + ": " + d.message(r);
            return nullptr;
        }
        cc.loaded.emplace(key, fn);
        return reinterpret_cast<void *>(fn);
    }

    int registers(void *function)
    {
        const Driver &d = driver();
        int n = 0;
        if (!d.ok || function == nullptr ||
            d.attribute(&n, CU_FUNC_ATTRIBUTE_NUM_REGS, reinterpret_cast<CUfunction>(function)) != CUDA_SUCCESS)
            return 0;
        return n;
    }

    void launch(void *function, unsigned grid, unsigned block, void **args)
    {
        const Driver &d = driver();
        const CUresult r =
            d.launch(reinterpret_cast<CUfunction>(function), grid, 1, 1, block, 1, 1, 0, nullptr, args, nullptr);
        if (r != CUDA_SUCCESS)
            throw GpuUnavailable("CUDA error in compiled script launch: " + d.message(r));
    }

} // namespace quantModeling::gpu::jit
