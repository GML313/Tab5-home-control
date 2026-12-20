# Video playback feasibility on Tab5

Research date: 2026-12-19. Status: **research only; video playback is not implemented**.
This note records the options considered while planning the Wi-Fi media upload work.
The agreed direction for the current work is audio and pictures; video is deferred.

## Conclusion

The Tab5 can play only a narrow, prepared subset of video. It cannot play a typical
phone MP4 (H.264 High profile or HEVC) from the SD card at a normal frame rate.
Any future video feature must define a "Tab5 video" preset and convert files
before upload, and it needs a new container parser, audio/video scheduler, and
renderer; the video decoder alone is not enough.

## Hardware and decoder facts

- ESP32-P4 has an H.264 **hardware encoder** (about 1080p30), but the H.264
  decoder is **software only** and supports the constrained baseline profile.
  Source: `espressif/esp_h264` 1.4.1 README in this workspace.
- H.264 software decoder performance on ESP32-P4 (decoder only, no display,
  audio, or container work):

  | Resolution | Single task | Dual task | Decoder memory |
  | --- | ---: | ---: | ---: |
  | 1280 x 720 | 7 fps | 10 fps | 6.2 MB |
  | 640 x 480 | 25 fps | 31 fps | 2.5 MB |

  Dual-task is not enabled in the current sdkconfig. The component recommends
  a decoder task stack of about 20 KB and states that memory depends on the
  stream. These numbers are faster than what the complete product will achieve.
- The P4 hardware JPEG decoder is much faster than software JPEG. The ESP-IDF
  6.1.1 P4 performance target is at least 40 fps for 1080p JPEG decode to
  RGB565. This makes **MJPEG** the only compressed video format with a plausible
  smooth full-screen path, although the complete player still has to be built.
  Hardware JPEG is baseline-only and does not scale during decode.
- HEVC/H.265, VP9, and AV1 have no usable hardware or software path on this
  project. H.264 High/Main profile is also unsupported by the software decoder.
- The P4 has 32 MB PSRAM, so the 2.5-6.2 MB decoder working set is feasible in
  principle, but it competes with LVGL, audio, networking, and the current app.
- At the time of this research the app image had 723,072 bytes free in its
  6 MiB partition. The later 2026-12-19 audio/image/upload build leaves 679,312
  bytes free. The H.264 software decoder is present as a component but its
  decoder code is not linked into the current ELF. Adding the decoder, a
  container parser, and a renderer needs a proof build; Flash must not be
  assumed to fit.
- The current app has no video container demuxer, A/V clock, seek/pause policy,
  or dedicated full-screen video render path. The existing LVGL draw path uses
  software drawing for images (PPA/DMA2D acceleration for LVGL draw is off).
  Updating a 1280 x 720 LVGL image at 30 fps is not the intended architecture.

## Feasible tiers

| Input | Verdict |
| --- | --- |
| 1280 x 720 H.264, typical phone MP4 | Software decode is about 7-10 fps; not viable as normal video |
| H.264 constrained baseline 640 x 480 or 640 x 360 | Roughly 25-31 fps at the decoder for 640 x 480; needs re-encode and still needs the missing display/demux/audio path |
| 720p MJPEG | Hardware JPEG makes 30 fps plausible at the decoder; large files, custom container/audio/render work |
| 1080p H.264/HEVC, VP9, AV1 | Not supported; do not store for local playback |
| GIF / short image animations | Possible separately with the LVGL GIF decoder, but not general video and not a substitute for video with sound |

## Options if video is pursued later

1. **Smooth 720p first: MJPEG + audio.**
   Use hardware JPEG. Start with a simple container such as AVI containing
   MJPEG video and PCM or MP3 audio. MJPEG frames are independently coded, so
   seeking and error recovery are easier. The cost is file size: intra-only
   MJPEG is much larger than H.264, and Wi-Fi upload time and SD capacity become
   significant. A PC/phone conversion step is required.
2. **Smaller files first: H.264 constrained baseline at 640 x 480 or 640 x 360.**
   The files are far smaller, but the decoder is software, the raw decoder rate
   is only roughly 25-31 fps for 640 x 480, and display scaling, audio, and UI
   work will reduce it. Enabling the dual-task decoder takes CPU from the other
   core. This also requires a conversion step and a proof build for Flash size.
3. Do not attempt typical phone 720p/1080p H.264 or HEVC originals, and do not
   store 4K clips just for "archiving"; the Tab5 cannot show them usefully.

A proof of concept should start with **720p MJPEG in AVI from SD, video only**,
measure the complete path from SD read through JPEG decode, scaling, and display,
and only then add audio. If that is not fast enough, do not proceed to a general
video feature.

## Source references

- `managed_components/espressif__esp_h264/README.md` (version 1.4.1): P4 software
  decoder profile, performance, memory, and dual-task data.
- ESP-IDF 6.1.1 `components/esp_driver_jpeg/test_apps/jpeg_test_apps/main/test_jpeg_performance.h`:
  P4 JPEG decode target (1080p RGB565, at least 40 fps).
- ESP-IDF 6.1.1 `components/soc/esp32p4/include/soc/soc_caps.h`: H.264 encoder
  capability (no hardware decoder capability macro).
- Current ELF / map and sdkconfig: application flash headroom, decoder link
  state, and LVGL PPA/DMA2D settings as of 2026-12-19.
