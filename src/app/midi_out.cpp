#include "midi_out.h"

#include "log.h"

std::vector<std::string> MidiOut::list() {
    std::vector<std::string> names = {kVirtualPort};
    for (UINT i = 0; i < midiOutGetNumDevs(); i++) {
        MIDIOUTCAPSW c{};
        if (midiOutGetDevCapsW(i, &c, sizeof c) == MMSYSERR_NOERROR) names.push_back(utf8(c.szPname));
    }
    return names;
}

std::string MidiOut::open(const std::string& name) {
    close();
    if (name == kVirtualPort) {
        virtual_ = channel_.open();
        return virtual_ ? "" : "Could not create the shared memory for the virtual MIDI port";
    }
    for (UINT i = 0; i < midiOutGetNumDevs(); i++) {
        MIDIOUTCAPSW c{};
        if (midiOutGetDevCapsW(i, &c, sizeof c) != MMSYSERR_NOERROR || utf8(c.szPname) != name) continue;
        const MMRESULT r = midiOutOpen(&out_, i, 0, 0, CALLBACK_NULL);
        if (r == MMSYSERR_NOERROR) return "";
        out_ = nullptr;
        return "\"" + name + "\" could not be opened (error " + std::to_string(r) + "). Another program may be using it.";
    }
    return "MIDI output \"" + name + "\" is not there any more";
}

void MidiOut::close() {
    if (out_) {
        midiOutReset(out_);
        midiOutClose(out_);
        out_ = nullptr;
    }
    virtual_ = false;
}

void MidiOut::send(const std::vector<uint32_t>& msgs) {
    if (msgs.empty()) return;
    if (virtual_) channel_.publish(msgs.data(), static_cast<uint32_t>(msgs.size()));
    else if (out_)
        for (uint32_t m : msgs) midiOutShortMsg(out_, m);
}

int MidiOut::listeners() { return virtual_ && channel_.ring() ? static_cast<int>(channel_.ring()->listeners) : -1; }
