#pragma once
#include <string>
#include <vector>
#include <windows.h>
#include <mmsystem.h>

#include "../shared/midi_ipc.h"

constexpr char kVirtualPort[] = "LeapMIDI";

// Sends to our own virtual port, or to any MIDI output Windows has.
class MidiOut {
public:
    ~MidiOut() { close(); }
    static std::vector<std::string> list();  // the virtual port first
    std::string open(const std::string& name);  // empty = success
    void close();
    void send(const std::vector<uint32_t>& msgs);
    int listeners();  // programs with the virtual port open, or -1 for other outputs
private:
    leapipc::Channel channel_;
    HMIDIOUT out_ = nullptr;
    bool virtual_ = false;
};
