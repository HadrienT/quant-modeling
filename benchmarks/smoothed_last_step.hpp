#ifndef QM_BENCHMARKS_SMOOTHED_LAST_STEP_HPP
#define QM_BENCHMARKS_SMOOTHED_LAST_STEP_HPP

#include <cstdio>
#include <sstream>
#include <stdexcept>
#include <string>

// The rewriting the Pricing page does before it smooths a script's greeks run,
// for the benchmarks that compare with it.
namespace quantModeling::bench
{
    inline std::string number(double x)
    {
        char b[32];
        std::snprintf(b, sizeof b, "%.12g", x);
        return b;
    }
    /// product_templates.smoothed_last_step, on one underlying: every
    /// lastStepDigital(K) and lastStepPut(K), whatever K; comments left.
    inline std::string smoothed_last_step(const std::string &script, double eps)
    {
        std::stringstream lines(script);
        std::string out, line;
        while (std::getline(lines, line))
        {
            const std::size_t hash = line.find('#');
            std::string code = line.substr(0, hash);
            for (const std::string name : {"lastStepDigital(", "lastStepPut("})
                for (std::size_t at = 0; (at = code.find(name, at)) != std::string::npos;)
                {
                    std::size_t end = at + name.size();
                    for (int depth = 1; depth > 0; ++end)
                    {
                        if (end >= code.size())
                            throw std::runtime_error("unbalanced parentheses");
                        depth += (code[end] == '(') - (code[end] == ')');
                    }
                    const std::string k = "(" + code.substr(at + name.size(), end - 1 - at - name.size()) + ")";
                    const std::string text = name == "lastStepPut("
                                                 ? "(" + k + " - spot()) * smooth(" + k + " - spot(), " + number(eps) + ")"
                                                 : "smooth(spot() - " + k + ", " + number(eps) + ")";
                    code.replace(at, end - at, text);
                    at += text.size();
                }
            if (code.find("lastStep") != std::string::npos)
                throw std::runtime_error("a last-step quantity is left: " + code);
            out += code + (hash == std::string::npos ? "" : line.substr(hash)) + "\n";
        }
        return out;
    }
} // namespace quantModeling::bench

#endif // QM_BENCHMARKS_SMOOTHED_LAST_STEP_HPP
