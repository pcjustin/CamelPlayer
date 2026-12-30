# Test fixtures

Encoded audio the tests read, so that neither the build nor the tests need FFmpeg. Every file was written by FFmpeg 9.0.2 unless told below. "The test signal" is `makeSignal` in `src/Tools/testaudio/TestAudio.cpp`, a deterministic sine and noise that reaches every bit.

| File | What it carries | Bytes | SHA-256 |
|---|---|---|---|
| `aac.m4a` | AAC-LC, 256 kbit/s, M4A, 3 s of two modulated tones, 44.1 kHz stereo | 87,196 | `a9566026a163661c800ba9a33028c65512039dc3ed2648eca221f9cdf69225f4` |
| `aac.aac` | The same as ADTS | 86,783 | `cc6c1ad549766e8d1faea009250fc4a8a267af4e39188f1ed24ae180d5d57c76` |
| `aac-loud.m4a` | The same M4A at 1.6 times the level, clipped to 24 bits before encoding | 90,065 | `495e023c41aa8c874afc1a7ac2bb8c17ac8568f8d8cd9cbe968ceef2843116a1` |
| `aac-short.m4a` | AAC-LC, 256 kbit/s, M4A, 0.1 s of the test signal, 44.1 kHz stereo | 3,961 | `ba0ae0933f95b37e80e9f2e9857603eba273a4df25c5664980daf25a83ed6305` |
| `aac-short.aac` | The same as ADTS | 3,173 | `b9ebcc13ef02061695c6078ecd4772cdbbef8f9dee84d78379eb06ea0a3afc48` |
| `aac-six.m4a` | AAC-LC, 256 kbit/s, M4A, 0.5 s of six tones, 5.1 at 48 kHz: L 300, R 400, C 500, LFE 50, Ls 600, Rs 700 Hz | 18,423 | `f6993adaaacbf207e3da34700c2ae970d9b864349aaa26031b7af025d3540213` |
| `aac-22k-mono.m4a` | AAC-LC, 32 kbit/s, M4A, 0.5 s of a 440 Hz tone, 22.05 kHz mono, without noise substitution | 2,679 | `1c29dee6ff0c9f270ad107c1eaeb0b6c07bd01cd301692a12ea7c7e3f9da3e87` |
| `aac-22k-mono.f32` | Symphonia 0.6.1's decode of it, trimmed: 32-bit little-endian float | 44,100 | `e336bd39913e3b1a4710db9e8f9712f6d92e9afc2187e715c21c83f7453a406c` |
| `aac-fragmented.m4a` | The first 0.25 s of the packets of `aac.m4a` in movie fragments of 50 ms | 8,857 | `3ab82413f8385ea509f5121c126f6f3cf9b0ac93d9108eee0067f8533d213420` |
| `aac-tools-8000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 8 kHz stereo | 5,066 | `9de345880f4d33d31828193c5a768e0b1030d4e84f817074704ca3ba9223f6ae` |
| `aac-tools-11025-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 11.025 kHz stereo | 3,055 | `629e5d8e3719ca1717b300d683175277ee2da9b07e5f2275b9cbd24970366006` |
| `aac-tools-12000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 12 kHz stereo | 2,871 | `25558a75ac622773cfa8c15ef38b0eff2907c336d589ad964185ec7534a1ae8b` |
| `aac-tools-16000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 16 kHz stereo | 2,605 | `375ddd7de9e6b98d4db30d436884393407dcdd67b982dbcb81e03c94739d666e` |
| `aac-tools-22050-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 22.05 kHz stereo | 4,005 | `62f1266b2ae152209fa0f5fb8d31bd9aaa3e34c7c89580084a5b1884f645a845` |
| `aac-tools-24000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 24 kHz stereo | 3,705 | `75b41f97359adcf586fc23a7fd13e197956f5b51cb46ebe53534013dbe947c3c` |
| `aac-tools-32000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 32 kHz stereo | 2,874 | `0516476a10a9621f4315b22a9fb831f19d5c2b98326633e507f73662dcdcc6fb` |
| `aac-tools-44100-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 44.1 kHz stereo | 4,218 | `d299491392b18c451c9fd45cec7bab3f429948f6eb7b8f6d256a1c8f6755f08f` |
| `aac-tools-48000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 48 kHz stereo | 3,981 | `6464eeba16212c923097453f0cd8e2d22154dca394ae964dcd747126a425e291` |
| `aac-tools-64000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 64 kHz stereo | 3,811 | `ac3b8b21170ec7b8fd5df908dfd8a7481c39703dae1a7975c0767e7a5ca9aa91` |
| `aac-tools-88200-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 88.2 kHz stereo | 3,465 | `d2ebc8a479b2875970e533db95f07028bdae038db48e27ee12dbe86ca5958310` |
| `aac-tools-96000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 96 kHz stereo | 1,741 | `05bf9fac452c20ecb9922041b4882e9e1b05943926a9eeb30fa8b142476d49ca` |
| `aac-tools-48000-1.aac` | The same at 48 kHz, mono | 2,477 | `4a644cfdc4b40255f625b6cddda6a71589e12882840c180e9d8cf623fd6f61a5` |
| `aac-tools-48000-3.aac` | The same at 48 kHz, 3 channels | 6,182 | `38c954766026b49438d142c3819d567439f2adbdad023d24350fcfc854ecc892` |
| `aac-tools-48000-5.aac` | The same at 48 kHz, 5 channels | 8,103 | `62d45d698c4d52685f46f88969bb51983cf15d48dd1da3c278d6a80981c9a353` |
| `aac-tools-48000-6.aac` | The same at 48 kHz, 5.1 | 10,179 | `fefaa8583e6fc6dc1cf6614294e01c86ec82ada74dc787c8e22cca6b76db08be` |
| `aac-tools-noise.aac` | The same, 24 packets with noise substitution as well, 44.1 kHz stereo | 11,132 | `f9192638a4a637b33cacbff1c550940db7c8acabe726d827bf44a716f4cec4a9` |
| `aac-he.m4a` | HE-AAC, 27 kbit/s, M4A, 10 s of quiet tones, 44.1 kHz stereo with a 22.05 kHz core, whose iTunSMPB tag counts at the core's rate; written by macOS 27.2's `afconvert` | 36,870 | `7448a8ac437bdd16ac82580ebc31f76086a2a8db7535898a65df523a3182eeac` |
| `aac-he-v2.aac` | HE-AAC v2, 32 kbit/s, ADTS, the first 44 packets of quiet tones, 44.1 kHz stereo with a 22.05 kHz mono core; written by macOS 27.2's `afconvert` | 4,379 | `91ee8139e1e8a6ea174fc5b3553a5d6ab568619ce87ee97884873637158dd0a2` |
| `alac-16-44.1k.m4a` | ALAC, 0.5 s of the test signal, 16-bit, 44.1 kHz stereo | 83,850 | `1e7cbcf6f39ec05cbc7df46225a35d37b4aaacddf614be3aaaf38cba3b633345` |
| `alac-24-96k.m4a` | ALAC, 0.25 s of the test signal, 24-bit, 96 kHz stereo | 138,393 | `c9451b62358cd4c7eec83d64b9d481cc9dd06d8feecfae0b240419121649389e` |
| `alac-24-192k.m4a` | ALAC, 0.25 s of the test signal, 24-bit, 192 kHz stereo | 275,472 | `bd733b6f2171045acbfa4dc9b38eb83fd2132bb18dfa9ec1e33dbb8e9440db8a` |
| `alac-short.m4a` | ALAC, 0.1 s of the test signal, 16-bit, 44.1 kHz stereo | 17,417 | `768ddfe046842bfb758e9b01a0e996db68277ca0522b2585c4d9c2a0f219b9c5` |
| `ape-16-44.1k.ape` | APE by Monkey's Audio 13.74: 0.5 s of the test signal, 16-bit, 44.1 kHz stereo, Extra High | 85,280 | `ea4a02aa0dc1cadaa5ccf93a13cd0779fa450c7cbee8d724edc950faf476a052` |
| `ape-24-96k.ape` | APE by Monkey's Audio 13.74: 0.25 s of the test signal, 24-bit, 96 kHz stereo, Normal | 142,136 | `ee61b2a8bb887512273fb79a8f759de2695796daf4f8a7761b9298fb216e13a7` |
| `ape-24-192k.ape` | APE by Monkey's Audio 13.74: 0.25 s of the test signal, 24-bit, 192 kHz stereo, High | 279,772 | `23e524a637041bcafa80f97c3a761a862436866fa3d9f5f77efff4752d766acb` |
| `ape-short.ape` | APE by Monkey's Audio 13.74: 0.1 s of the test signal, 16-bit, 44.1 kHz stereo, Fast | 20,812 | `65684b5b5e4be8c399efc70e221a309b607c052833605a5628b496f3c2925715` |
| `dts-cd.wav` | DTS-CD: 0.5 s of six tones, 5.1 at 1234.8 kbit/s, 14-bit words in 44.1 kHz 16-bit stereo WAVE | 88,108 | `301cbd7493ddee9a28adb312e322fad9b8e419b156c6957d80171abd513f491f` |
| `dts-cd.f32` | FFmpeg's decode of that stream: 32-bit little-endian float, interleaved L R C LFE Ls Rs | 528,384 | `df8dbcc0303b4a55ee8309cf1b0957b53ea136fdb3d1b48dd71867b8cc32e0c9` |
| `dts-51-lfe.bin` | DTS core, 16-bit big-endian: 10 frames of 5.1 at 48 kHz | 10,240 | `66a05fbbded0aec7d329940a4fd24a31eb15a0d45f2998dc0a5c06d0a96195d9` |
| `dts-51-lfe.s32` | FFmpeg's decode of it: 32-bit little-endian integers, interleaved as above | 122,880 | `4a8151f03a851204481ea0b2443bc98d422426d29a3de32b1ea0b94063e580d1` |
| `dts-stereo.bin` | DTS core, 16-bit big-endian: 5 stereo frames | 5,120 | `8d4dd33e58cf969bf4d7fdd3c9fc60f1f92764546d7156c705bbb3dbac5becd3` |
| `mp3-joint.mp3` | MP3 by LAME 3.100, `-m j -b 128`: 0.3 s of a 440 Hz tone with 3 kHz clicks every 0.09 s and a 660 + 5100 Hz pair, 44.1 kHz stereo; long, start, short and stop blocks | 5,850 | `091375938cc438355ec484e7a1df4fd1d1e7070f87611936a7c5deb5c7ffa0aa` |
| `mp3-joint.f32` | mpg123 1.33.7's decode of it with `--no-gapless -e f32`: every frame after the Info frame, 32-bit little-endian float, interleaved | 119,808 | `95939959df29e705e31596e9192f51f68f630371a778146769891691f48c9f59` |
| `mp3-mpeg2-mono.mp3` | MP3 by LAME 3.100, `-m m -b 32`: 0.3 s of a 330 Hz tone with 2.5 kHz clicks every 0.07 s, MPEG-2 at 22.05 kHz mono, frames too short for an Info frame | 1,463 | `e225477a4c81b49ca273df4ffd8cb3b1944a15037bf88de3ac484f15e6af3fb0` |
| `mp3-mpeg2-mono.f32` | mpg123 1.33.7's decode of it, as above | 32,256 | `d19c9777b09b67898f7304a55723015a61f9d22a637644c77d73b4657a9c8edc` |

`dts-cd.f32` is FFmpeg's decode as the DTS tests stored it, compared with the decoder at -100 dBFS. The files `dts-51-lfe` and `dts-stereo` come from oxideav-dts (MIT, `third_party/licenses/adapted/oxideav-dts.txt`). `aac-22k-mono.f32` was stored from the decoder CamelPlayer used before it was removed. `aac-six.m4a`, `aac-22k-mono.m4a` and `aac-fragmented.m4a` were written by FFmpeg 9.1's own encoder and muxer. The MP3 files' signals came from FFmpeg 8.1's `aevalsrc` on the Mac, and the decodes against which CamelPlayer's MP3 decoder is checked from the mpg123 command. The tests' ADPCM files are written by libsndfile while they run, and their FLAC, WAV, AIFF and MP3 files by libFLAC, CamelPlayer's own writers and LAME.

The `aac-tools` files were written by a generator of random packets that is not kept, as no encoder at hand uses all of these tools; they were checked against AudioToolbox and need not be made again.

To write them again, restore the generator from commit `5c308e3`, where it is `tests/fixtures/generator` with its own `vcpkg.json` and `build.cmd`; its `vcpkg install` was never run. AAC and ALAC files depend on the encoder's version, so new ones can differ from the hashes above. Update this list with them.
