#ifndef QM_BINDINGS_DICTIONARIES_HPP
#define QM_BINDINGS_DICTIONARIES_HPP

// Reading a position or a trade given as a plain dictionary.

#include "common.hpp"

#include <algorithm>
#include <initializer_list>
#include <string>

namespace dictionaries
{
    inline std::string text(const py::handle &h)
    {
        return py::cast<std::string>(h);
    }

    /// Refuses a key the function does not read: a misspelt one would
    /// otherwise be ignored and change the capital in silence.
    inline void check_keys(const py::dict &d, std::initializer_list<const char *> known)
    {
        for (const auto &item : d)
        {
            const std::string k = text(item.first);
            if (std::find_if(known.begin(), known.end(), [&](const char *x)
                             { return k == x; }) == known.end())
                throw qm_::InvalidInput("unknown key '" + k + "'");
        }
    }

    inline py::handle need(const py::dict &d, const char *key)
    {
        if (!d.contains(key))
            throw qm_::InvalidInput(std::string("a position or a trade has no '") + key + "'");
        return d[key];
    }

    template <class T>
    T optional(const py::dict &d, const char *key, T fallback)
    {
        return d.contains(key) && !d[key].is_none() ? py::cast<T>(d[key]) : fallback;
    }
} // namespace dictionaries

#endif // QM_BINDINGS_DICTIONARIES_HPP
