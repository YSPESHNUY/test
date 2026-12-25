# ShardLoop 0.1 (not yet compiled or tested)

## Build
Cloud: push this folder to a GitHub repo, open Actions, download the artifact for your OS.
Local (CMake 3.22+, Visual Studio 2022 or Xcode):

    cmake -B build
    cmake --build build --config Release

Copy `ShardLoop.vst3` to `C:\Program Files\Common Files\VST3` or `~/Library/Audio/Plug-Ins/VST3`.

## Use
Drop a loop, then start your DAW transport (or Play / Stop). Click a step to cycle its slice,
right-click for a rest. MIDI notes from 36 (C1 in many DAWs) play slices.
Release the Sensitivity knob to re-slice.
