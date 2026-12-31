# Media Foundation experiment

Standalone Windows x64 proof of concept, separate from TinyDroid. It reads three synthetic, unencrypted H.264 MP4 files through IMFSourceReader and requests NV12 output with hardware transforms disabled. It does not render, deinterlace, process audio, use DRM, access a network, or change the existing TinyDroid decoder.

Run `run-tests.cmd` in the extracted artifact folder (no FFmpeg or SDK needed locally). It writes `mf-report.txt` and returns nonzero if any clip fails. Each successful probe must reach end of stream and return at least 30 nonempty NV12 samples. Interlace metadata may be missing; the FFprobe report establishes the generated input format.

The experiment tests Windows Media Foundation availability and decoded output. It does not yet demonstrate a working MediaCodec fallback, display quality, real-time performance in TinyDroid, or GPU acceleration. The runner may lack the media components available on a consumer Windows installation; run the same bundle locally if the runner fails.

Inputs: two seconds of generated testsrc2, 720p30, 1080p30, and 1080i59.94 (29.97 frames/s, upper field first), 8-bit 4:2:0. FFmpeg is used only in CI to create fixtures.

Reference: https://learn.microsoft.com/en-us/windows/win32/medfound/processing-media-data-with-the-source-reader
