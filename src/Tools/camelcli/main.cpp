// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// camelcli: command-line companion of CamelPlayer (docs/Plan.md §4, §16).
#include <cstdio>
#include <string>
#include <vector>

#include "Commands.h"
#include "Common/Version.h"
#include "Common/platform/Console.h"

namespace {

void usage() {
    std::puts(
        "camelcli <command> [options]\n"
        "  --version\n"
        "      print the CamelPlayer version\n"
        "  decode <file>...\n"
        "      decode each file whole (FLAC, ALAC, WAV, AIFF, AAC, MP3,\n"
        "      DSD, DTS-CD, ADPCM); FLAC is compared with its STREAMINFO MD5\n"
        "  list-devices\n"
        "      list WASAPI endpoints, ASIO drivers, Kernel Streaming pins and CoreAudio devices\n"
        "  play <file> [--backend wasapi|asio|ks|coreaudio] [--device n|id|default]\n"
        "       [--ks-mode auto|rtevent|rtpoll|standard] [--wasapi-poll 0|1] [--shared 0|1] [--format 16|24|24in32|32|f32]\n"
        "       [--rate Hz] [--convert 0|1] [--dsd native|dop|pcm] [--dsd-rate 88200|176400|352800] [--convert-dsd 0|1]\n"
        "       [--poll-buffer ms] [--mmcss proaudio|playback|disabled] [--mmcss-priority normal|high|critical]\n"
        "       [--predecode s] [--silence ms] [--release s] [--seconds N] [--seek S]\n"
        "      play through a real device (space = pause, s = +10 s, q = quit)\n"
        "  play-queue <file>... [play's device options]\n"
        "      play the files as one queue (gapless where formats match) and report device opens\n"
        "  capture <file.flac> <out.raw> [--accept 16,24,24in32,32] [play's device options]\n"
        "      run the engine into a file and compare it bit for bit with the libFLAC reference\n"
        "  timing <file>... --seconds N [--jumps N] [--out results.json] [--player name|id] [--airplay name|id]\n"
        "       [--log dir] [play's device options]\n"
        "      play the files as one queue and time every request of the device: how long each took and how far\n"
        "      apart they came, frames asked and given, and the position told against the frames handed over;\n"
        "      with --player, to a network player, and with --airplay, to an AirPlay receiver, whose stream the log in --log\n"
        "      tells of\n"
        "  gen-test-audio [dir] [--seconds N] [--tone dBFS [--rate Hz] [--bits N]]\n"
        "      write the FLAC test matrix (docs/Plan.md §16.6), default build\\testaudio, or one tone\n"
        "  gen-library <dir> [--tracks N] [--per-album N]\n"
        "      write a synthetic tagged library with covers for UI measurements (docs/Plan.md §12.1)\n"
        "  split-flac <file.flac> <parts> <dir>\n"
        "      cut one track into consecutive FLAC files, to listen to gapless seams with play-queue\n"
        "  bench-decoders <dir|files...> [--runs N] [--out results.json] [--cold]\n"
        "      measure the decoding of each file (docs/Plan.md §16.5); with --cold, only its start and a seek to\n"
        "      the middle, read past the file cache, as from a NAS\n"
        "  bench-one <file> [--cold]\n"
        "      decode one file and print its time and memory as JSON, as bench-decoders runs it\n"
        "  scan-bench <folder> [--data <dir>]\n"
        "      build a fresh library of a folder as the player does (scan, fingerprints, covers, search text) and time it\n"
        "  load --host <address> [--port 9440] [--code <code>] [--clients 9] [--seconds 300] [--out <dir>]\n"
        "       [--toggle <zone> [--every 10]]\n"
        "      Control points browsing, searching and fetching covers on a Server at once, every call timed; with\n"
        "      --toggle, the first pauses and plays that zone again and each records when it shows it\n");
}

} // namespace

int main() {
    camel::platform::writeUtf8ToConsole();
    auto args = camel::platform::programArguments();
    if (args.empty()) {
        usage();
        return 2;
    }
    std::string cmd = args[0];
    args.erase(args.begin());
    if (cmd == "--version") {
        std::puts("camelcli " CAMEL_VERSION_STRING);
        return 0;
    }
    try {
        if (cmd == "decode") return camelcli::cmdDecode(args);
        if (cmd == "list-devices") return camelcli::cmdListDevices(args);
        if (cmd == "play") return camelcli::cmdPlay(args);
        if (cmd == "play-queue") return camelcli::cmdPlayQueue(args);
        if (cmd == "capture") return camelcli::cmdCapture(args);
        if (cmd == "timing") return camelcli::cmdTiming(args);
        if (cmd == "gen-test-audio") return camelcli::cmdGenTestAudio(args);
        if (cmd == "split-flac") return camelcli::cmdSplitFlac(args);
        if (cmd == "gen-library") return camelcli::cmdGenLibrary(args);
        if (cmd == "bench-one") return camelcli::cmdBenchOne(args);
        if (cmd == "bench-decoders") return camelcli::cmdBenchDecoders(args);
        if (cmd == "scan-bench") return camelcli::cmdScanBench(args);
        if (cmd == "load") return camelcli::cmdLoad(args);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    usage();
    return 2;
}
