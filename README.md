# Ptolemy

Ptolemy is a Windows 10/11 wallpaper app. It shows different parts of one large space photo across your monitors, then picks a new view at the interval you set.

## Get started

1. **Download an image directly from NASA.** Start with the [NASA Image and Video Library](https://images.nasa.gov/) or [NASA's Webb image gallery](https://science.nasa.gov/mission/webb/multimedia/images/#search). Open the image's detail page and choose the **largest JPEG you’re comfortable downloading and storing**. Pick the full-resolution download if practical, not a thumbnail or screenshot. More pixels give Ptolemy more views to choose from.
2. **Make a library folder.** Create a folder such as `Space Wallpapers` and put your downloaded `.jpg` or `.jpeg` files directly in it.
3. **Open `Ptolemy.exe`.** In this project, the built app is at `build\Release\Ptolemy.exe`. If it isn't there, see [Build from source](#build-from-source) below.
4. **Set your wallpaper.** Click **Browse**, choose your library folder, pick one image, and set the rotation interval in minutes. Click **Save** and watch **Status** for confirmation. The first render can take a while for very large images.

Close Settings to leave Ptolemy running in the Windows notification area (check the **^** near the clock if the icon is hidden). Click the icon or open `Ptolemy.exe` again to reopen Settings. **Rotate now** picks another view without saving any edits. Right-click the icon and choose **Exit** to stop rotation and keep the last wallpaper. Ptolemy doesn't start automatically when you sign in.

## If an image doesn't work

- **Unsupported image:** Ptolemy needs a standard (baseline, non-progressive) JPEG. It can't open PNG, TIFF, FITS, or progressive JPEG files. If NASA only offers another format, export a copy as a baseline JPEG with the progressive option off; don't just rename the file.
- **Image too small:** The photo must cover the full spread of your monitors at their native resolutions. Download a larger version instead of enlarging a preview.
- **No suitable view:** Ptolemy skips flat black gaps in telescope mosaics. If it can't find a suitable view for every monitor, it keeps the current wallpaper. Try an image with more of the frame filled.

Ptolemy reads your chosen image where you saved it. It doesn't move, change, or copy the full image. It keeps only the monitor-sized files Windows needs, and retains existing settings in `%LOCALAPPDATA%\RomanWallpaper`.

## Build from source

Install CMake 3.27+ and Visual Studio 2022 Build Tools with **Desktop development with C++** and a Windows SDK. Put NASM on `PATH` to enable libjpeg-turbo's x64 SIMD paths; the app also builds without it. The first build downloads a pinned, checksum-verified libjpeg-turbo source release.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
.\build\Release\Ptolemy.exe
```

The icon is embedded from `assets\Ptolemy.ico`. To recreate its nine sizes (16–256 px), run `.\assets\Generate-Icon.ps1` in PowerShell on Windows. It is not needed for a normal build.

## Validate without changing the desktop

```powershell
ctest --test-dir build -C Release --output-on-failure
.\build\Release\PtolemyDryRun.exe 'C:\path\to\original.jpg'
```

The dry run renders two distinct crops for a simulated offset 1920×1080 and 2560×1440 pair. It reports timings, memory, per-monitor dimensions and gap counts, and temporary disk use. It removes its output and does not change your wallpaper or settings.

