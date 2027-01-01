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
| `aac-tools-8000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 8 kHz stereo | 3,575 | `f90bab9f8ba25a55970c5cc04cc8719ef001b352962bdce65a5e19b0802b5f25` |
| `aac-tools-11025-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 11.025 kHz stereo | 3,055 | `629e5d8e3719ca1717b300d683175277ee2da9b07e5f2275b9cbd24970366006` |
| `aac-tools-12000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 12 kHz stereo | 2,916 | `f1d41f48ff715e69cc9af37a7a39842abe0dde97e2d92b5195b13368dfd67edf` |
| `aac-tools-16000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 16 kHz stereo | 4,043 | `9db3d302b08b2914b0f8ada10c7de9a12e3850941478940c135c342f0cbde409` |
| `aac-tools-22050-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 22.05 kHz stereo | 4,273 | `1903409cb73802e5a9775dfad266022577d9cff47b9cb7e398a31b6be741cf4a` |
| `aac-tools-24000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 24 kHz stereo | 3,705 | `75b41f97359adcf586fc23a7fd13e197956f5b51cb46ebe53534013dbe947c3c` |
| `aac-tools-32000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 32 kHz stereo | 2,874 | `0516476a10a9621f4315b22a9fb831f19d5c2b98326633e507f73662dcdcc6fb` |
| `aac-tools-44100-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 44.1 kHz stereo | 4,976 | `7c094987cd883ac7065e072021baf22d457722c264766103e6d282eedf975cf7` |
| `aac-tools-48000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 48 kHz stereo | 3,328 | `3c6a72124905d795f6282bb87041b39a44c35866df5a5628746b033b2371a71a` |
| `aac-tools-64000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 64 kHz stereo | 3,811 | `ac3b8b21170ec7b8fd5df908dfd8a7481c39703dae1a7975c0767e7a5ca9aa91` |
| `aac-tools-88200-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 88.2 kHz stereo | 3,465 | `86050754bfa95c3fbac50ac442ae5390db35672d695c5105719badd4b9f88b2b` |
| `aac-tools-96000-2.aac` | AAC-LC, ADTS, 8 packets of random, valid content with pulses, intensity and mid-side stereo, temporal noise shaping, escapes and extra elements, 96 kHz stereo | 1,741 | `e0b5350ce3143d5920264b45b3e2fe417f9f05947b1d8f91c057ab9f466be9a5` |
| `aac-tools-48000-1.aac` | The same at 48 kHz, mono | 2,477 | `f84558a7cfe27973d5792b6fff5be42db1677b2eb96c3223c5c5061fa234aef1` |
| `aac-tools-48000-3.aac` | The same at 48 kHz, 3 channels | 6,182 | `38c954766026b49438d142c3819d567439f2adbdad023d24350fcfc854ecc892` |
| `aac-tools-48000-5.aac` | The same at 48 kHz, 5 channels | 9,771 | `9dfbcf789bfd16e6ddf2f547348ee0207738137cbd7cc82d3135532ec82fa407` |
| `aac-tools-48000-6.aac` | The same at 48 kHz, 5.1 | 10,204 | `ec7d17564d42885dac530c21c5526cd403d9995bb4167009551336281d10bdc7` |
| `aac-tools-noise.aac` | The same, 24 packets with noise substitution as well, 44.1 kHz stereo | 10,654 | `5c97a7dc5f7e8cc84145b5b024ebdde2650845edbf616efa3eb846bc0b27c746` |
| `aac-he.m4a` | HE-AAC, 27 kbit/s, M4A, 10 s of quiet tones, 44.1 kHz stereo with a 22.05 kHz core, whose iTunSMPB tag counts at the core's rate; written by macOS 27.2's `afconvert` | 36,870 | `7448a8ac437bdd16ac82580ebc31f76086a2a8db7535898a65df523a3182eeac` |
| `aac-he-v2.aac` | HE-AAC v2, 32 kbit/s, ADTS, the first 44 packets of quiet tones, 44.1 kHz stereo with a 22.05 kHz mono core; written by macOS 27.2's `afconvert` | 4,379 | `91ee8139e1e8a6ea174fc5b3553a5d6ab568619ce87ee97884873637158dd0a2` |
| `aac-he-v2.m4a` | HE-AAC v2, M4A, 0.6 s of tones, 48 kHz stereo with a 24 kHz mono core; written by macOS 27.2's `afconvert` | 7,147 | `2c0eeaad4c375f84ee0d761733be5d04e445b5f8d42ccd71df849e5878dca5bd` |
| `aac-he-core-rate.f32` | FFmpeg 8.1's decode of `aac-he.m4a` told to have its highs at the core's rate: 2,048 frames from frame 22,050 of CamelPlayer's decode on, 32-bit little-endian float, interleaved | 16,384 | `5215d7429e933eeb5650a1f62fee8445b5a36cd1c11998fb8217ae2114cf671d` |
| `aac-he-v2-core-rate.f32` | The same of `aac-he-v2.m4a`, from frame 6,000 on | 16,384 | `9e6cc112b010230040c84113473edc8c72567f29037678ba7ee197231031c8a2` |
| `aac-eight.m4a` | AAC-LC, M4A, 0.25 s of eight tones, eight channels at 48 kHz under channel configuration 7; written by FFmpeg 8.1 | 7,104 | `c0190ff9a3e71b35b83541bd2960431b92cec4dc959dda7258f8bf14b99ff22f` |
| `aac-eight-top.m4a` | The same packets with the bass element before the third pair, under channel configuration 14 | 7,104 | `2fcb88a753d35c295f492f3345442c9eee8549da4b603bb7e98d5e03b8e76634` |
| `aac-tools-8000-2.f32` | macOS 27.2's AudioToolbox's decode of `aac-tools-8000-2.aac`: 32-bit little-endian float, interleaved | 65,536 | `d69b0dad8ef353f9b378be1a8f61807204a0f7c389933a8670141cfdb57717a9` |
| `aac-tools-11025-2.f32` | The same of `aac-tools-11025-2.aac` | 65,536 | `c9d7486fb46fb62471d714790ed46f05124a1644bf412e5867851938381044fc` |
| `aac-tools-12000-2.f32` | The same of `aac-tools-12000-2.aac` | 65,536 | `1cafb1907944cc14ddcbc3b246b023fdcca4be873e2409610b38b9d752b0d48d` |
| `aac-tools-16000-2.f32` | The same of `aac-tools-16000-2.aac` | 65,536 | `39366b9740dcce688bbe223fb6b80a8a4aae48ec93c791b1bb6a90119e35e192` |
| `aac-tools-22050-2.f32` | The same of `aac-tools-22050-2.aac` | 65,536 | `1020127b3baeb2cb30dd1f4b9f0a657dc58059e0ece24c3dd609679ea7c8782c` |
| `aac-tools-24000-2.f32` | The same of `aac-tools-24000-2.aac` | 65,536 | `b301558d3102621254476c1a19eb4f20627be120ca25e41fd03938c7046012cb` |
| `aac-tools-32000-2.f32` | The same of `aac-tools-32000-2.aac` | 65,536 | `8691f5e325fe48dde6689c31dcbd5834ecea814c25b15f675b37aebf9c4bb540` |
| `aac-tools-44100-2.f32` | The same of `aac-tools-44100-2.aac` | 65,536 | `867bfed1d9d63831df951fcba9100f3d98e0b29b6ee58add16b2470a68fda828` |
| `aac-tools-48000-2.f32` | The same of `aac-tools-48000-2.aac` | 65,536 | `38f81c89cd726ffb5860c533be2b31be96597d29b7d661e12fdd0a8e9abc2936` |
| `aac-tools-64000-2.f32` | The same of `aac-tools-64000-2.aac` | 65,536 | `fe69c6560444771a2c2f53d43251e172a6405cbf6b4adaaeb4c2860378b01492` |
| `aac-tools-88200-2.f32` | The same of `aac-tools-88200-2.aac` | 65,536 | `6a5b73ed9fa0ca599cbb571c8c2e65551ebe9f2c5cac08c40dd50b3fce82bfb5` |
| `aac-tools-96000-2.f32` | The same of `aac-tools-96000-2.aac` | 65,536 | `57a0dafeee33590c4386bb8065103c11d06999251cf0702fec9cf785964fe4bd` |
| `aac-tools-48000-1.f32` | The same of `aac-tools-48000-1.aac` | 32,768 | `a134d429190479255beaa7eab2025a28bd3d25d377e4780e719f8196e28d36b4` |
| `aac-tools-48000-3.f32` | The same of `aac-tools-48000-3.aac` | 98,304 | `e1c5ad342d62d49d76c35cb4c04bf739273c9f10f9fd84858947da312152ce74` |
| `aac-tools-48000-5.f32` | The same of `aac-tools-48000-5.aac` | 163,840 | `7d752037028ac9584482d860e107fd8033efbf2a9e541c2527f4c48404610c7b` |
| `aac-tools-48000-6.f32` | The same of `aac-tools-48000-6.aac` | 196,608 | `eebaad3e9fd384350f693d7d834103c8978393eb92fb83dfe0d28d85df8f5ce5` |
| `aac-tools-noise.f32` | The same of `aac-tools-noise.aac` | 196,608 | `b9a03024263e3b0d2f6e429c018bf1a8cec5e55be51ff25d6b191da0263be8e0` |
| `aac-he.f32` | The same of `aac-he.m4a`, its first second | 352,800 | `b7a8f78e9adb30503b680153387494dbbc2d8e16d85b49870ee6ec7713e4d3ff` |
| `aac-he-v2.f32` | The same of `aac-he-v2.aac`, its first second | 352,800 | `584a52e341807b8177cd393a6083b421aa78bc05ed32fbe413583e6fe604a85f` |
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

The `aac-tools` files were written by a generator of random packets that is not kept, as no encoder at hand uses all of these tools; they need not be made again. Intensity stereo never comes with mid-side stereo in every band there, as AudioToolbox and Media Foundation decode that differently.

The `.f32` files beside the `aac-tools` files, `aac-he.f32` and `aac-he-v2.f32` are what macOS's own AAC decoder gave for the packets CamelPlayer's reader handed it, stored on 2027-01-02 before that path left the program; it cannot be run again from this repository.

To write them again, restore the generator from commit `5c308e3`, where it is `tests/fixtures/generator` with its own `vcpkg.json` and `build.cmd`; its `vcpkg install` was never run. AAC and ALAC files depend on the encoder's version, so new ones can differ from the hashes above. Update this list with them.
