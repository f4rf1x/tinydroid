# Experimental Windows AVC fallback

This build uses the original Rust H.264 decoder first. The optional td-mf.dll is loaded from the executable directory only if the original decoder rejects the codec configuration and the Android property debug.mf is true. MediaCodec configurations with a MediaCrypto object are excluded. This experiment does not implement DRM.

Keep the DLL beside the executable; extract into a new directory. Close other TinyDroid instances first.

Enable via ADB before opening OTT Navigator:
```powershell
.\adb.exe connect localhost:5555
.\adb.exe -s localhost:5555 shell setprop debug.mf true
.\adb.exe -s localhost:5555 shell getprop debug.mf
```
The property is read at codec configuration. Reopen the player/channel after changing it.
Expected log: `Using experimental Windows Media Foundation AVC decoder`.
Disable via `adb -s localhost:5555 shell setprop debug.mf false`.

Test a known clear progressive channel, then a clear rejected interlaced channel, then switch between them several times. Record picture/audio, memory, CPU, stability. On failure, collect only relevant sanitized codec logs. Never commit or share provider URLs, credentials, or keys.

Limitations: no deinterlacing, no GPU/D3D manager, no DRM, fixed initial visible dimensions, HD defaults to limited BT.709, synchronous VM-to-worker requests and eager frame copies. Memory and latency are not yet measured. The experimental route is disabled by default. The original decoder and main branch remain the baseline.
