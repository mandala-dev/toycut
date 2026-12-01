# ToyCut

ToyCut is a small desktop video editor built with SDL3, OpenGL 3.3 Core, MLT 7, and BitGUI. Assemble one picture track with its original sound, mix in a soundtrack, and apply single-pass ToyFix shaders to individual clips. This first version works in memory and exports 1280 × 720, 25 fps H.264 video with 48 kHz stereo AAC audio.

## Use

Drop a video into the window to append it. Drop a file onto the SOUND row to replace the soundtrack. The soundtrack starts at time zero. Picture edits close gaps and determine the movie's duration.

| Action | Control |
|---|---|
| Play or pause | Space or Play |
| Seek | Click or drag on the picture track |
| Step one frame, jump to start | Left / Right, Home |
| Split the current clip | S |
| Trim clip start or end to the displayed frame (inclusive) | I / O |
| Remove the current picture clip | Delete |
| Add half-invert to the current clip | F or + Half invert |
| Add a custom effect | Drop a .shadertoy onto a clip or the preview |
| Select the next effect | Click the FX index |
| Toggle the selected effect | B or Bypass |
| Adjust strength or move an effect up the stack | Mix − / Mix + / Earlier |
| Export the timeline | E or Export MP4 |
| Cancel an interactive export | Escape |

The exporter chooses a new numbered MP4 next to the first clip. Edits and effect settings last for the current session. A split copies the effect stack to both pieces and preserves source-relative shader time.

## Build

Clone with submodules, or run `git submodule update --init --recursive` in an existing checkout. Build with CMake 3.21+, Ninja, Clang with C++17 support, SDL3 development files, and desktop OpenGL.

    cmake --preset clang
    cmake --build --preset clang

The preset builds Release into `build/clang` using `clang` and `clang++`. On Windows, use an x64 developer shell that exposes the Windows SDK and C++ standard library to Clang, as in ToyFix.

To build SDL from a checkout, pass `-DTOYCUT_SDL_SOURCE=/path/to/SDL` when configuring. For an installed SDL package outside the default search path, pass `-DSDL3_DIR=/path/to/SDL3Config-directory`.

ToyCut loads the MLT 7 shared library at runtime. Supply the core and avformat modules, the standard MLT data and profiles, and an avformat build with the H.264 and AAC encoders. Linux can use a system installation. Set TOYCUT_MLT_DIR to the shared-library directory for a custom installation. MLT_REPOSITORY and MLT_DATA can identify its module and data directories.

On Windows, a portable Shotcut installation supplies a compatible runtime. Point the CMake option TOYCUT_MLT_DIR at the directory containing libmlt-7.dll, or set that environment variable when launching. For a Shotcut layout, set MLT_DATA in the launching shell so every plugin sees its data directory during initialization:

    $env:TOYCUT_MLT_DIR = 'C:\prg\Shotcut'
    $env:MLT_DATA = Join-Path $env:TOYCUT_MLT_DIR 'share\mlt'
    .\build\clang\toycut.exe

## Command line

    toycut shot1.mp4 shot2.mp4 --audio music.wav
    toycut shot.mp4 --effect look.shadertoy --export preview.mp4 --frames 125

Repeated --effect arguments build a stack on the first clip. Batch export uses a hidden GL window and requires a working graphics driver. An existing output path is refused.

## Effect format

Use an Image tab or bare mainImage function. Common and Info tabs are accepted. The preceding image in a clip's stack is available as iChannel0. ToyFix's coordinate rule is preserved: a channel declaration or use of iResolution selects pixel coordinates, otherwise mainImage receives normalized UVs. The included Half-Invert shader shows how to sample the source. Frame channels support nearest or linear filtering and clamp or repeat wrapping. Buffer passes, external channel textures, mipmap filtering and vertical channel flips are outside this first version.

The MLT tractor supplies the picture playlist and mixed audio. Both preview and export call the same GL effect stack on the SDL thread. Export reads the final texture into the writable MLT frame and feeds it to MLT's avformat consumer. This keeps GL context ownership in the application.

## Verify

With Python, ffmpeg and ffprobe on PATH, run the end-to-end export check against the built application:

    python tests/export.py build/clang/toycut.exe

It generates two test tones and a moving picture, exports five seconds, checks both halves of the filtered image, and checks when each audio source is audible.
