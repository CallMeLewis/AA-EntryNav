// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs a command without a shell, with bounded time and output.
#ifndef AA_ENTRYNAV_PLATFORM_EVO_PROCESS_HPP
#define AA_ENTRYNAV_PLATFORM_EVO_PROCESS_HPP
#include <string>
#include <vector>
namespace evo {
// Diagnostic copy only: partial/failed text must never be used by the normal scene/AP parsers.
struct CommandReport {
    std::string text;
    int exitCode, signal, spawnError;
    bool timedOut, truncated;
    CommandReport() : exitCode(-1), signal(0), spawnError(0), timedOut(false), truncated(false) {}
};
// No shell; bounded output/time; reap the child on every exit path.
// Uses posix_spawnp: safe to call while the AA/D-Bus worker threads are alive.
bool runCommand(const std::string& executable, const std::vector<std::string>& args, std::string& output,
                int timeoutMs = 2000, CommandReport* diagnostic = nullptr);
// Closes every descriptor from 3 up. The supervisor calls it first thing: HmiMain3D starts it with only 0 to 2 set up
// (hmiapp/service_link.cpp), and anything else it inherited (Wayland, D-Bus, DRM...) would pass on to the service and
// every program the service starts. Never in the service: libxsvideo opens /dev/kmsg before main, and keeps writing
// to that number.
void closeInheritedDescriptors();
}  // namespace evo
#endif
