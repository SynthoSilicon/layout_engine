#pragma once

// A test mode that catches stale saved (cached) values: while it is on,
// every read answered from a saved value also computes the value afresh and
// fails if the two differ. A saved value goes stale when it depends on
// something its key leaves out, which a test only notices by reading it,
// changing just that, and reading it again; this notices whenever any test
// happens to do so.
//
// Each place that saves a value calls check() where it returns one:
//
//     saved_values::check("the net index", [&] { return difference(saved, compute()); });
//
// Debug builds only, and off there unless LE_CHECK_SAVED_VALUES is set to
// something other than 0 (ctest sets it: cmake/check_saved_values.cmake), as
// a fresh value can take far longer than the saved one. With NDEBUG check()
// is empty and the callable is never compiled in.

#include <string>
#include <utility>

#ifndef NDEBUG
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string_view>
#endif

namespace le::saved_values
{
#ifdef NDEBUG
    template <typename Difference>
    void check(const char *, Difference &&)
    {
    }
#else
    namespace detail
    {
        inline std::atomic<bool> &enabled()
        {
            static std::atomic<bool> on = []
            {
                const char *value = std::getenv("LE_CHECK_SAVED_VALUES");
                return value && *value && std::string_view(value) != "0";
            }();
            return on;
        }

        inline std::function<void(const std::string &)> &handler()
        {
            static std::function<void(const std::string &)> report;
            return report;
        }
    }

    inline bool enabled() { return detail::enabled().load(std::memory_order_relaxed); }

    /// @brief Turns the checks on or off, whatever the environment says.
    inline void set_enabled(bool on) { detail::enabled().store(on, std::memory_order_relaxed); }

    /// @brief Calls `report` for a stale value instead of aborting (nullptr
    /// aborts again). Not thread-safe: set it before anything reads.
    inline void set_failure_handler(std::function<void(const std::string &message)> report) { detail::handler() = std::move(report); }

    /// @brief While the mode is on, calls `difference`, which computes the
    /// value `what` names afresh and says how the saved one differs ("" when
    /// it doesn't); a difference aborts, saying so.
    template <typename Difference>
    void check(const char *what, Difference &&difference)
    {
        if (!enabled())
            return;
        const std::string found = std::forward<Difference>(difference)();
        if (found.empty())
            return;
        const std::string message = std::string("stale saved value: ") + what + ": " + found;
        if (detail::handler())
            return detail::handler()(message);
        std::fprintf(stderr, "%s\n", message.c_str());
        std::fflush(stderr);
        std::abort();
    }
#endif
}
