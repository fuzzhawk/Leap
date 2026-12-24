# LeapMIDI

Play MIDI instruments, and scan small objects in 3D, with an original (gen 1) **Leap Motion Controller** on Windows 10.
One exe. No Leap Motion software, SDK or drivers, and nothing else to download.

> **Status:** the app, the virtual MIDI port, the hand tracking and the scanner are tested automatically on Windows against a
> *simulated* Leap. It has not been run with a real one yet. If yours does not work first time, press
> **Problem? Make a report** in the app: the report says how far it got.

## Get it

1. Open the [Actions page](../../actions/workflows/build.yml), click the newest run with a green tick, and download
   **LeapMIDI** under *Artifacts* (you must be signed in to GitHub).
2. Unzip it and start `LeapMIDI.exe`. Windows may warn that the publisher is unknown, because the exe is not signed:
   *More info > Run anyway*.
3. Plug in the Leap. The lower right corner says when it is connected.

No Leap at hand? Choose **Demo** or **Mouse** at the lower right.

## Play music

**To hear something at once:** set *Send MIDI to* to *Microsoft GS Wavetable Synth* and open your hand 10 to 40 cm above the Leap.

**With a DAW or synth:** press **Install port** (asks for administrator rights, once), restart the music program, and choose
**LeapMIDI** as a MIDI input there. Keep LeapMIDI running while you play.

| Instrument | How to play |
|---|---|
| Air synth | Open your hand to play, close it to stop. Left-right picks a note from the chosen scale. |
| Air chords | The same, with chords that fit the key. |
| Arpeggiator | Hold your hand open; raise it for more octaves. |
| Air drums | Hit downwards. Left-right picks the drum; speed is loudness. MIDI channel 10. |
| Controllers only | No notes, just MIDI controllers. |

Every movement (left-right, height, forward-back, hand opening, tilt) of both hands can also drive a MIDI controller or the
pitch bend. To assign one in a DAW, start its MIDI learn and press **Learn** beside the movement: for four seconds only that
controller is sent.

If something is off:

- **The button says *Repair port*:** Windows 10 sometimes rebuilds its list of MIDI drivers, for example at start-up, and drops
  LeapMIDI from it. Press the button, then restart the music program.
- **Left and right are swapped:** tick *Flip left-right*.
- **Hands appear that are not there** (lamp, sun, shelf above): take your hands away and press *Learn the empty background
  again*. In a room with sunlight, tick *Sunny room*.
- **Notes start or stop too easily:** move *Hand opening*.

## 3D scanner

Works for objects of about 3 to 12 cm. You need a turntable: a lazy Susan, a cake stand, or a plate you can turn. **Print a
turning dial** makes a disc with one mark per shot to lay under the object.

1. Stand the Leap on its long edge, facing the turntable from about 15 cm. Leave empty space behind the turntable.
2. **Store the empty scene** with no object on the turntable.
3. Put the object near the middle. **Take a shot, then turn** by one mark, always the same way, for a full turn. Or let it
   *Shoot automatically* and turn after each beep.
4. **Build model**, then save as STL (for 3D printing) or PLY.

*Scan one side* takes a single shot, to try things out without a turntable.

What to expect: the Leap has two small infrared cameras 4 cm apart, not a depth sensor. In simulation the model is within about
half a millimetre; expect a few millimetres from a real one, because its lens distortion is not corrected yet. It cannot see into deep hollows, and it finds depth by matching surface detail in the two pictures. Matt objects with some texture work
best; shiny, black, transparent or perfectly plain ones do not, unless dusted with flour or chalk.

## If the Leap is not found

- **Old Leap software was installed at some point.** Its driver may still hold the device. In Device Manager find the Leap,
  *Update driver > Browse my computer > Let me pick from a list*, choose **USB Video Device**, and replug.
- **Camera access is off.** *Settings > Privacy > Camera > Allow desktop apps to access your camera*.
- **It is found but sends no pictures.** Try another USB port, without a hub. Then make a report.

## How it works

- **The Leap is a USB camera.** Windows' built-in camera driver runs it. Its pictures are two 8-bit infrared images,
  interleaved, disguised as YUY2 video. Exposure, LEDs and an internal register window sit behind ordinary camera controls such as
  zoom, contrast and sharpness. Firmware 1.7.0 and older stays silent until it gets a short handshake through that window;
  LeapMIDI performs it every time. It never changes the firmware.
- **The MIDI port is a small DLL**, embedded in the exe. Windows loads it into each program that uses MIDI, from the `Drivers32`
  list in the registry. It is not a kernel driver, so it needs no signing. That list has nine places, and Windows often
  fills them with repeats of its own `wdmaud.drv`; LeapMIDI then borrows one repeat. *Remove port* puts everything back. Programs that only use
  the newer Windows (WinRT) MIDI interface will not see it; those can be reached through any other MIDI output instead.
- **Hand tracking** is plain image processing, with no trained model: bright regions, the largest circle that fits as the palm, and
  its shift between the two eyes as the height. It follows palms and hand opening well, not individual finger joints.
- **The scanner** matches the two pictures (census and semi-global matching), finds the turntable's axis and direction by
  making all views agree, fuses depth and outlines in a voxel grid, and extracts a closed mesh.

## Build it yourself

GitHub Actions builds and tests every push ([build.yml](.github/workflows/build.yml)); pushing a tag such as `v0.1.0` also attaches the
exe to a release. Locally, with Visual Studio 2022 and CMake:

```
cmake -B build32 -A Win32
cmake --build build32 --config Release --target midi_port
cmake -B build64 -A x64 -DLEAPMIDI_DRIVER32=%CD%/build32/Release/leapmidi.dll
cmake --build build64 --config Release
```

`src/core` is portable and its tests also run on Linux.

## Credits

The meaning of the camera controls comes from Leap Motion's LeapUVC manual. The register window and the start-up handshake were
documented by [leap-fw](https://github.com/sachmata/leap-fw) (Martin Dimitrov, MIT licence). The code here is written from scratch. Not
affiliated with Leap Motion or Ultraleap.
