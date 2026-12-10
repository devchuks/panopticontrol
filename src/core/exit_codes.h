#pragma once

// Process exit codes, so scripts and tests can tell why the program stopped.
namespace pc::exit_code {

inline constexpr int ok = 0;
inline constexpr int error = 1;             // unexpected failure (see the log)
inline constexpr int already_running = 2;   // another copy holds the single-instance lock
inline constexpr int over_budget = 3;       // memory or another resource went over its limit
inline constexpr int limits_failed = 4;     // could not put the process under its Job Object limits

}  // namespace pc::exit_code
