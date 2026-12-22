// multicam: sync several recordings of one event and cut between them.
//
// `multicam PROJECT` opens the editor; the subcommands do the import and
// proxy work from the shell.

#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "app.h"
#include "export.h"
#include "project.h"
#include "proxy.h"

namespace {

const char *USAGE =
    "usage:\n"
    "  multicam\n"
    "      Start window: make a project from recordings, or open one.\n"
    "  multicam PROJECT.multicam.json\n"
    "      Open the editor.\n"
    "  multicam PROJECT.multicam.json --smoke OUT.ppm [\"KEYS\"]\n"
    "      Self-test: run hidden, optionally press KEYS, save a screenshot.\n"
    "  multicam import PROJECT.multicam.json [--main DEVICE] [--audio ID]\n"
    "                  [DEVICE=]FILE...\n"
    "      Probe and sync the files and write a new project. Files in\n"
    "      separate folders are grouped by folder; DEVICE= overrides.\n"
    "      The main camera and the master audio are guessed (see what\n"
    "      was picked in the output); --main and --audio say otherwise,\n"
    "      --audio by a file's name without its extension.\n"
    "  multicam add PROJECT.multicam.json [DEVICE=]FILE...\n"
    "      Sync more recordings into a project that is already being\n"
    "      edited. Cuts, nudges and everything already placed stay.\n"
    "  multicam proxies PROJECT.multicam.json\n"
    "      Build the preview proxies that are missing.\n"
    "  multicam match PROJECT.multicam.json DEVICE TARGET\n"
    "      Set DEVICE's colour correction so that it resembles TARGET,\n"
    "      measured where both were recording. Needs the proxies.\n"
    "  multicam export PROJECT.multicam.json OUT.mp4 [FROM TO]\n"
    "      Render the programme from the original files.\n"
    "  multicam show PROJECT.multicam.json\n";

void print(const multicam::Project &p) {
    std::printf("output  %dx%d @ %d/%d fps, main %s, master audio %s\n",
                p.width, p.height, p.fps_num, p.fps_den,
                p.main_device.c_str(),
                p.master_audio.empty() ? "(none)" : p.master_audio.c_str());
    std::printf("length  %d frames, %zu cut(s)\n", programme_frames(p),
                p.cuts.size());
    std::printf("%-20s %-12s %12s %12s %8s\n", "source", "device",
                "offset s", "rate ppm", "conf");
    for (const multicam::Source &s : p.sources) {
        const bool ref = s.id == p.sync_reference;
        std::printf("%-20s %-12s %12.4f %+12.1f %8.1f%s\n", s.id.c_str(),
                    s.device.c_str(), s.offset, (s.rate - 1.0) * 1e6,
                    s.confidence,
                    ref ? "  reference"
                    : s.confidence >= audiosync::MIN_CONFIDENCE ? ""
                    : s.by_clock
                        ? "  CHECK: short, placed by its recording time"
                        : "  CHECK: low confidence");
    }
}

// The windowed runs: started from a desktop, where stderr goes nowhere,
// so a failure (a project that will not load, a missing recording) gets
// a window of its own.
int run_windowed(const std::string &project_or_empty) {
    try {
        const std::string project = project_or_empty.empty()
                                        ? multicam::run_launcher("")
                                        : project_or_empty;
        if (project.empty())
            return 0;
        int code;
        do
            code = multicam::run_app(project, "", "");
        while (code == multicam::REOPEN);
        return code;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "multicam: %s\n", e.what());
        try {
            multicam::show_error(e.what());
        } catch (const std::exception &) {
            // No display either: stderr above is all there is.
        }
        return 1;
    }
}

int run(const std::vector<std::string> &args) {
    if (args.empty())
        return run_windowed("");
    if (args.size() == 2 && args[0] == "--smoke") {
        multicam::run_launcher(args[1]);
        return 0;
    }
    if (args.size() == 1 && args[0].ends_with(".json"))
        return run_windowed(args[0]);
    if ((args.size() == 3 || args.size() == 4) && args[1] == "--smoke")
        return multicam::run_app(args[0], args[2],
                                 args.size() == 4 ? args[3] : "");
    if (args.size() == 2 && args[0] == "show") {
        print(multicam::load(args[1]));
        return 0;
    }
    if (args.size() == 2 && args[0] == "proxies") {
        const multicam::Project p = multicam::load(args[1]);
        const multicam::Grid g = multicam::grid_for(p);
        const multicam::ProxySet set = multicam::proxy_paths(
            p, g,
            std::filesystem::absolute(args[1]).parent_path().string());
        multicam::build_proxies(
            p, g, set, [](int done, int total, const std::string &label) {
                std::fprintf(stderr, "\rproxies %3d%%  %-40s",
                             total ? done * 100 / total : 100,
                             label.c_str());
            });
        std::fprintf(stderr, "\n");
        std::printf("%s\n--lavfi-complex=%s\n", set.edl.c_str(),
                    multicam::lavfi_graph(g, !set.audio.empty()).c_str());
        return 0;
    }
    if (args.size() == 4 && args[0] == "match") {
        multicam::Project p = multicam::load(args[1]);
        const multicam::Grid g = multicam::grid_for(p);
        const multicam::ProxySet set = multicam::proxy_paths(
            p, g, std::filesystem::absolute(args[1]).parent_path().string());
        const multicam::Look l =
            multicam::match_devices(p, set, args[2], args[3]);
        p.looks[args[2]] = l;
        multicam::save(p, args[1]);
        std::printf("%s to %s: warmth %+.2f  tint %+.2f  brightness %+.2f  "
                    "contrast %.2f  saturation %.2f\n",
                    args[2].c_str(), args[3].c_str(), l.warmth, l.tint,
                    l.brightness, l.contrast, l.saturation);
        return 0;
    }
    if ((args.size() == 3 || args.size() == 5) && args[0] == "export") {
        const multicam::Project p = multicam::load(args[1]);
        // Optionally only a stretch: FROM and TO in seconds.
        int first = 0, last = -1;
        if (args.size() == 5) {
            first = static_cast<int>(std::lround(std::stod(args[3]) * p.fps()));
            last = static_cast<int>(std::lround(std::stod(args[4]) * p.fps()));
        }
        multicam::export_programme(
            p, std::filesystem::absolute(args[1]).parent_path().string(),
            args[2],
            [](int done, int total, const std::string &label) {
                std::fprintf(stderr, "\rexport %3d%%  %-40s",
                             total ? done * 100 / total : 100,
                             label.c_str());
            },
            nullptr, 200, first, last);
        std::fprintf(stderr, "\n");
        return 0;
    }
    if (args.size() >= 3 && (args[0] == "import" || args[0] == "add")) {
        std::vector<std::pair<std::string, std::string>> inputs;
        std::string main_device, master_audio;
        for (size_t i = 2; i < args.size(); i++) {
            const std::string &arg = args[i];
            if ((arg == "--main" || arg == "--audio") &&
                i + 1 < args.size() && args[0] == "import") {
                (arg == "--main" ? main_device : master_audio) = args[++i];
                continue;
            }
            const size_t eq = arg.find('=');
            // A real file named "a=b.mp4" wins over the DEVICE= reading.
            if (eq == std::string::npos || std::filesystem::exists(arg))
                inputs.emplace_back("", arg);
            else
                inputs.emplace_back(arg.substr(0, eq), arg.substr(eq + 1));
        }
        const auto progress = [](int done, int total,
                                 const std::string &label) {
            std::fprintf(stderr, "sync %d/%d  %s\n", done + 1, total,
                         label.c_str());
        };
        if (args[0] == "add") {
            multicam::Project p = multicam::load(args[1]);
            const std::vector<std::string> added = multicam::add_sources(
                p, std::filesystem::absolute(args[1]).parent_path().string(),
                inputs, progress);
            multicam::save(p, args[1]);
            print(p);
            std::printf("added   %zu recording(s)%s\n", added.size(),
                        added.size() < inputs.size()
                            ? " (the rest were already in the project)"
                            : "");
            return 0;
        }
        const multicam::Project p = multicam::create_project(
            inputs, args[1], progress, nullptr, false, main_device,
            master_audio);
        print(p);
        return 0;
    }
    std::fputs(USAGE, stderr);
    return 2;
}

}  // namespace

int main(int argc, char **argv) {
    try {
        return run({argv + 1, argv + argc});
    } catch (const std::exception &e) {
        std::fprintf(stderr, "multicam: %s\n", e.what());
        return 1;
    }
}
