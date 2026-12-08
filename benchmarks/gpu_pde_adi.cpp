// WP 33 lot G (#463): a strip of European strikes under Heston by the 2D ADI
// PDE, the CPU's steps one problem after another against the GPU batch, on
// the same grid and plan.
//
//     build-cuda/qm_gpu_pde_adi_bench [strikes=64] [nx=200] [nv=100] [steps=100] [repeat=3]
//
// Prints the median times, the speed-up and the largest relative CPU/GPU
// difference (WP 26 tolerance: 1e-12).

#include "quantModeling/engines/pde/pde_solver_2d.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace quantModeling;

int main(int argc, char **argv)
{
    std::map<std::string, std::string> kv{{"strikes", "64"}, {"nx", "200"}, {"nv", "100"}, {"steps", "100"}, {"repeat", "3"}};
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        const auto eq = a.find('=');
        if (eq == std::string::npos || !kv.count(a.substr(0, eq)))
        {
            std::fprintf(stderr, "unknown argument %s\n", argv[i]);
            return 2;
        }
        kv[a.substr(0, eq)] = a.substr(eq + 1);
    }
    pde::PdeModel2D m;
    m.curve = ForwardCurve::flat(100.0, 0.03, 0.01);
    m.heston = HestonParams{0.0406, 4.025, 0.0539, 1.569, -0.746};
    const int nk = std::stoi(kv["strikes"]);
    std::vector<Real> K;
    for (int i = 0; i < nk; ++i)
        K.push_back(60.0 + 80.0 * i / std::max(1, nk - 1));
    pde::PdeSettings2D s;
    s.x_intervals = std::stoul(kv["nx"]);
    s.v_intervals = std::stoul(kv["nv"]);
    s.time_steps = std::stoul(kv["steps"]);
    const int repeat = std::stoi(kv["repeat"]);

    const auto time = [&](bool gpu, std::vector<Real> &values)
    {
        std::vector<double> t;
        for (int r = 0; r < repeat; ++r)
        {
            const auto t0 = std::chrono::steady_clock::now();
            values = pde::solve_pde_2d_strip(m, 1.0, K, false, s, gpu).values;
            t.push_back(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        }
        std::sort(t.begin(), t.end());
        return t[t.size() / 2];
    };
    std::vector<Real> cpu, gpu;
    const double tc = time(false, cpu);
    const double tg = time(true, gpu);
    double worst = 0.0;
    for (std::size_t b = 0; b < K.size(); ++b)
        worst = std::max(worst, std::abs(gpu[b] - cpu[b]) / std::max(1.0, std::abs(cpu[b])));
    std::printf("strip of %d puts, grid %s x %s, %s steps: CPU (one core) %.3f s, GPU %.4f s, x%.1f; "
                "worst |GPU - CPU| / max(1, CPU) = %.2e\n",
                nk, kv["nx"].c_str(), kv["nv"].c_str(), kv["steps"].c_str(), tc, tg, tc / tg, worst);
    std::printf("put(K=%.1f) = %.17g\n", K[nk / 2], gpu[static_cast<std::size_t>(nk / 2)]);
    return 0;
}
