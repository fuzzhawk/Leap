#pragma once
#include <string>

// Installs or removes the "LeapMIDI" virtual MIDI port (see src/driver).
namespace driver {
bool installed();              // registered, and the DLL is in place
bool upToDate();               // the installed DLL matches the one inside this exe
std::wstring installElevated();    // needs administrator; empty string = success
std::wstring uninstallElevated();  // needs administrator; empty string = success
// Relaunches this exe as administrator to do it. False if the user said no or it failed.
bool runElevated(bool install, void* hwndOwner);
}  // namespace driver
