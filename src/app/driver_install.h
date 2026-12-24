#pragma once
#include <string>

// Installs or removes the "LeapMIDI" virtual MIDI port (see src/driver).
namespace driver {
enum class State {
    NotInstalled,
    Removed,   // our DLL is in place, but Windows has dropped it from its list (see registerDll)
    Outdated,  // works, but differs from the copy inside this exe
    Ready,
};
State state();
std::string slotList();            // what Windows' list contains, for the report
std::wstring installElevated();    // needs administrator; empty string = success
std::wstring uninstallElevated();  // needs administrator; empty string = success
// Relaunches this exe as administrator to do it. False if the user said no or it failed.
bool runElevated(bool install, void* hwndOwner);
}  // namespace driver
