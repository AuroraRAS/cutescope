# CuteScope

CuteScope is a Linux desktop microscope viewer and real-time image-processing application built with **Qt 6**, **Video4Linux2 (V4L2)**, **libudev**, **FFmpeg** (`libavcodec` / `libswscale`), and **`libgmic`**.

![Screenshot of CuteScope in operation](docs/screenshot.png "CuteScope")

## Features

- **Camera Discovery & USB Hot-Plugging**: Enumerates all V4L2 video capture devices via `libudev` (filtering out metadata-only `/dev/video*` nodes) and automatically updates camera lists on USB plug/unplug events.
- **Output Formats & Resolutions**: Displays supported pixel formats (e.g., `MJPG`, `YUYV`, `H264`, `NV12`, `RGB24`), resolutions, and frame rates per camera both inline in the **View & Camera** panel and in **Camera → Output Formats & Resolutions...**.
- **Dynamic Viewport & Native Sizing**:
  - Dynamically scales the microscope image to fit the viewport on window resize.
  - Automatically (or on demand via `Ctrl+1` / **Native 1:1**) resizes the window to match the camera's native output resolution, clamped to the screen's available geometry.
  - Double-click the image (or press `F11`) to enter or exit full-screen mode (`Esc` also exits full-screen).
- **Digital Zoom & Panning (`1.0×`–`20.0×`)**:
  - Scroll wheel zooms centered on the mouse pointer.
  - `Up` / `Down` arrow keys zoom centered on the image/viewport.
  - `W` / `A` / `S` / `D` keys or left-click dragging pan the zoomed view smoothly.
- **Image Stabilization (with Digital Zoom)**:
  - Lock onto **one or multiple** high-contrast feature points (up to 12) using the mouse (**Add Feature Point** / `Ctrl+T` for persistent multi-point picking, or `Shift+Left-Click`), with **Remove Last** and **Unlock All** controls.
  - Sub-pixel template tracking (coarse-to-fine ZNCC with parabolic refinement) solves a strictly **rigid Euclidean (`SE(2)`)** transform (translation + optional rotation via pairwise geometric consensus and weighted 2D Kabsch refit), preserving exact pairwise distances and angles between features with zero stretching, shearing, or zoom distortion.
  - Rejects geometrically inconsistent outliers or occluded points automatically, respects active rotation/flip transforms, pauses cleanly at `1.0×` zoom, and draws a color-coded constellation overlay (green for rigid inliers, amber for geometric outliers or paused at `1.0×`, red if tracking is lost).
- **Dark Correction**:
  - Captures and averages a configurable sequence of dark frames (`4`–`200` frames, default `30`) to build a master dark frame and subtract fixed-pattern noise and hot pixels in real time.
  - Enforces fixed exposure time and gain/ISO settings (**Lock Exposure & Gain**), automatically disabling dark correction if exposure or gain/ISO is changed or switched back to Auto.
- **Rotation & Flipping**: Arbitrary `0°–360°` rotation (`QDial`, spinbox, and `-90°` / `+90°` / `180°` / `0°` quick buttons) plus horizontal and vertical flipping.
- **Manual Locking of Camera Parameters**: Dynamically inspects V4L2 hardware controls and provides a one-click **Lock All Auto Parameters** toggle (`Ctrl+L`) to disable auto-focus, auto-white balance, auto-exposure, auto-gain, etc., unlocking dependent manual sliders and restoring saved values on unlock.
- **Digital Color Adjustments**: Real-time software **Brightness** (`-100` to `+100`), **Contrast** (`-100` to `+100`), and **Hue** (`-180°` to `+180°`) adjustments.
- **`libgmic` Microscopy Filters**: Asynchronous `libgmic` processing pipeline with 22 curated microscopy presets plus a **Custom G'MIC Pipeline** input:
  - **Sharpen & Deconvolution**: Edge Enhancement (Unsharp Mask), Shock Filter Sharpening (PDE), Laplacian Detail Boost, Richardson-Lucy Deconvolution
  - **Contrast & Illumination**: Local Adaptive Contrast (CLAHE-like), Histogram Equalization (Luminance), Illumination Flattening (Shading Correction), Multi-Scale Retinex
  - **Denoise**: Guided Edge-Preserving Denoise, Bilateral Denoise, Median Filter (Hot-Pixel Removal)
  - **Edges, Features & Relief**: Sobel Gradient Magnitude, Canny Edge Detector, Difference of Gaussians (DoG), DIC Directional Relief Shading
  - **Morphology & Segmentation**: White Top-Hat (Bright Particles), Black Top-Hat (Dark Pits/Cracks), Otsu Auto-Threshold Segmentation
  - **False Color & Polarity**: Thermal LUT, Parula Scientific LUT, Jet LUT, Negative / Polarity Invert
- **On-Screen Grid**: Toggleable grid (`G`) supporting **Screen Reticle** (with optional center crosshair and ticks) and **Image Pixel Grid** modes with configurable pixel spacing.
- **Freeze & Snapshots**: Pause/resume live processing (`Space`) and export processed snapshots (`Ctrl+S`) as PNG, JPEG, or TIFF.

## Controls & Shortcuts

| Input | Action |
| --- | --- |
| **Mouse Wheel** | Digital zoom centered on mouse pointer |
| **`Up` / `Down` Arrows** | Digital zoom centered on image |
| **`W` / `A` / `S` / `D`** or **Left Drag** | Pan zoomed view |
| **Double-Click Image** or **`F11`** | Toggle full-screen mode (`Esc` exits) |
| **`Ctrl+T`** or **`Shift+Left-Click`** | Add stabilization feature point(s) (requires digital zoom `> 1.0×`; Right-click / `Esc` finishes pick mode) |
| **`G`** | Toggle on-screen grid |
| **`Space`** | Freeze / unfreeze frame |
| **`Ctrl+1`** | Resize window to camera's native resolution (`1:1`) |
| **`Ctrl+L`** | Toggle **Lock All Auto Parameters** |
| **`Ctrl+S`** | Save snapshot |
| **`F5`** | Refresh camera list |
| **`Ctrl+Q`** | Exit |

## Dependencies

- **Build tools**: CMake (`>= 3.19`), Ninja or Make, C++17 compiler, `pkg-config`, Linux V4L2 kernel headers (`<linux/videodev2.h>`)
- **Qt 6 (`>= 6.5`)**: `Core`, `Gui`, `Widgets` (optional `Test` for the automated test suite)
- **`libgmic`**: G'MIC C++ library and headers (`gmic.h`, `libgmic`)
- **`libudev`**: Device enumeration and USB hot-plug monitoring
- **FFmpeg**: `libavcodec`, `libswscale`, `libavutil`

On Fedora:

```bash
sudo dnf install cmake ninja-build gcc-c++ pkgconf-pkg-config kernel-headers \
  qt6-qtbase-devel gmic-devel systemd-devel ffmpeg-devel
```

On Debian / Ubuntu:

```bash
sudo apt install cmake ninja-build g++ pkg-config linux-libc-dev \
  qt6-base-dev libgmic-dev libudev-dev libavcodec-dev libswscale-dev libavutil-dev
```

## Building, Running, and Testing

```bash
# Configure and build
cmake -S . -B build -G Ninja
cmake --build build

# Run the application
./build/cutescope

# Run the Qt Test suite (headless offscreen UI + live /dev/video0 tests if present)
ctest --test-dir build --output-on-failure
```

When `/dev/video0` is present, the live tests briefly stream from it and change hardware controls. They attempt to restore the original format, frame rate, and control values on exit. Close other camera applications before running these tests.

## Architecture & Project Structure

CuteScope uses a 3-thread asynchronous pipeline (`V4L2Camera` capture thread → drop-oldest `FrameProcessorWorker` running `libgmic` and color adjustments → Qt GUI thread):

- `main.cpp` — Application entry point
- `mainwindow.h` / `mainwindow.cpp` / `mainwindow.ui` — Main window, menus, status bar, and 3-tab controls dock (`View & Camera`, `Adjust & Filters`, `Camera Controls`)
- `microscopeview.h` / `microscopeview.cpp` — Interactive viewport widget (`QTransform` scaling, zoom, pan, stabilization shift compensation & reticle overlay, rotation, flipping, fullscreen double-click, and grid/crosshair overlay)
- `v4l2camera.h` / `v4l2camera.cpp` — V4L2 MMAP capture loop, FFmpeg frame decoding/color conversion, hardware V4L2 control management, and exposure/gain locking
- `rawframe.h` — Raw image stride, plane offset, and buffer size validation
- `cameramonitor.h` / `cameramonitor.cpp` — V4L2 capability probing and `libudev` hot-plug monitoring
- `camerainfo.h` — Device, format, resolution, V4L2 control, and exposure/gain calibration metadata structures
- `imageprocessor.h` / `imageprocessor.cpp` — Dark-frame averager/subtractor (`DarkFrameCorrector`), sub-pixel feature tracker (`FeatureStabilizer`), persistent `libgmic` engine, microscopy filter catalog, software brightness/contrast/hue processing, and async worker thread
- `formatdialog.h` / `formatdialog.cpp` / `formatdialog.ui` — Multi-camera output formats, resolutions, and frame rate dialog
- `tests/test_cutescope.cpp` — Unit and live-camera integration tests
