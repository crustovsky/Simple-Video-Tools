#include "project.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <ctime>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "paths.h"
#include "subprocess.h"

namespace multicam {

namespace fs = std::filesystem;
using json = nlohmann::ordered_json;

namespace {

// "30000/1001" or "25" into a fraction; false for "0/0", "N/A" and junk.
bool parse_fraction(const std::string &text, int &num, int &den) {
    try {
        size_t slash = text.find('/');
        int n = std::stoi(text.substr(0, slash));
        int d = slash == std::string::npos ? 1
                                           : std::stoi(text.substr(slash + 1));
        if (n <= 0 || d <= 0)
            return false;
        num = n;
        den = d;
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

// ffprobe prints numbers as strings, and "N/A" where it has none.
double number(const json &obj, const char *key) {
    if (!obj.contains(key))
        return 0.0;
    const json &v = obj[key];
    if (v.is_number())
        return v.get<double>();
    try {
        return std::stod(v.get<std::string>());
    } catch (const std::exception &) {
        return 0.0;
    }
}

double snap_to_frame(double t, double fps) {
    return std::round(t * fps) / fps;
}

bool is_main_clock_candidate(const Project &p, const Source &s,
                             const std::map<std::string, audiosync::Alignment> &found) {
    if (s.device != p.main_device)
        return false;
    if (s.id == p.sync_reference)
        return true;
    auto it = found.find(s.id);
    return it != found.end() &&
           it->second.confidence >= audiosync::MIN_CONFIDENCE;
}

}  // namespace

const Source *Project::source(const std::string &id) const {
    for (const Source &s : sources)
        if (s.id == id)
            return &s;
    return nullptr;
}

const Look &Project::look(const std::string &device) const {
    static const Look none;
    const auto it = looks.find(device);
    return it == looks.end() ? none : it->second;
}

bool Project::hdr_output() const {
    const Source *ref = nullptr;
    for (const Source &s : sources)
        if (s.device == main_device && s.has_video &&
            (!ref || s.duration > ref->duration))
            ref = &s;
    return ref && is_hdr(ref->color_transfer);
}

double source_time(const Source &s, double t) {
    return (t - s.offset) * s.rate + s.nudge;
}

double global_time(const Source &s, double source_t) {
    return (source_t - s.nudge) / s.rate + s.offset;
}

std::vector<std::string> devices(const Project &p) {
    std::vector<std::string> out;
    for (const Source &s : p.sources)
        if (s.has_video &&
            std::find(out.begin(), out.end(), s.device) == out.end())
            out.push_back(s.device);
    return out;
}

int programme_frames(const Project &p) {
    double end = 0.0;
    if (const Source *master = p.source(p.master_audio))
        end = global_time(*master, master->duration);
    else
        for (const Source &s : p.sources)
            end = std::max(end, global_time(s, s.duration));
    return std::max(0, static_cast<int>(std::floor(end * p.fps() + 1e-6)));
}

std::pair<int, int> clip_frames(const Project &p, const Source &s) {
    const double fps = p.fps();
    const int end = programme_frames(p);
    // A frame counts when its start time falls inside the clip. The
    // margin (a thousandth of a frame) is for a clip that sits exactly
    // on the grid, whose edge would otherwise fall either way.
    auto edge = [&](double source_time_s) {
        return static_cast<int>(
            std::ceil(global_time(s, source_time_s) * fps - 1e-3));
    };
    const int first = std::clamp(edge(0.0), 0, end);
    return {first, std::clamp(edge(s.duration), first, end)};
}

const Source *coverage(const Project &p, const std::string &device,
                       int frame) {
    for (const Source &s : p.sources) {
        if (s.device != device || !s.has_video)
            continue;
        const auto [first, last] = clip_frames(p, s);
        if (frame >= first && frame < last)
            return &s;
    }
    return nullptr;
}

int cut_at(const Project &p, int frame) {
    int i = 0;
    while (i + 1 < static_cast<int>(p.cuts.size()) &&
           p.cuts[i + 1].frame <= frame)
        i++;
    return i;
}

// --- import -------------------------------------------------------------

// "2026-01-31T15:06:27.000000Z" as seconds since 1970; 0 if it is not
// that.
double parse_created(const std::string &text) {
    std::tm tm{};
    std::istringstream in(text);
    in >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%S");
    if (in.fail() || tm.tm_year < 80)  // unset clocks say 1904 or 1970
        return 0.0;
    return static_cast<double>(timegm(&tm));
}

Source probe_source(const std::string &path) {
    subprocess::RunResult r = subprocess::run({
        paths::binary_path("ffprobe"), "-v", "error", "-show_entries",
        "format=duration,start_time:format_tags=creation_time:"
        "stream=codec_type,r_frame_rate,width,height,color_transfer:"
        "stream_disposition=attached_pic:stream_side_data=rotation",
        "-of", "json", path});
    if (r.status != 0)
        throw std::runtime_error("ffprobe failed for " + path + ":\n" +
                                 r.err);
    const json data = json::parse(r.out);
    const json format = data.value("format", json::object());

    Source s;
    s.path = fs::absolute(path).lexically_normal().string();
    s.duration = number(format, "duration");
    s.start_time = number(format, "start_time");
    s.created = parse_created(
        format.value("tags", json::object()).value("creation_time", ""));
    for (const json &st : data.value("streams", json::array())) {
        const std::string type = st.value("codec_type", "");
        if (type == "audio") {
            s.has_audio = true;
        } else if (type == "video" && !s.has_video) {
            // Cover art is a "video" stream too.
            if (st.value("disposition", json::object())
                    .value("attached_pic", 0))
                continue;
            s.has_video = true;
            parse_fraction(st.value("r_frame_rate", ""), s.fps_num,
                           s.fps_den);
            s.width = st.value("width", 0);
            s.height = st.value("height", 0);
            s.color_transfer = st.value("color_transfer", "");
            for (const json &sd : st.value("side_data_list", json::array()))
                if (sd.contains("rotation") &&
                    std::lround(std::abs(number(sd, "rotation"))) % 180 ==
                        90)
                    std::swap(s.width, s.height);
        }
    }
    if (!s.has_video && !s.has_audio)
        throw std::runtime_error("No video or audio in " + path);
    if (s.duration <= 0.0)
        throw std::runtime_error("Unknown duration for " + path);
    return s;
}

Project import_sources(
    const std::vector<std::pair<std::string, std::string>> &inputs) {
    Project p;
    std::set<std::string> folders;
    for (const auto &[device, path] : inputs) {
        Source s = probe_source(path);
        s.device = device;
        folders.insert(fs::path(s.path).parent_path().string());
        p.sources.push_back(std::move(s));
    }
    std::set<std::string> ids;
    for (Source &s : p.sources) {
        const fs::path file(s.path);
        if (s.device.empty())
            s.device = folders.size() > 1
                           ? file.parent_path().filename().string()
                           : file.stem().string();
        s.id = file.stem().string();
        for (int n = 2; !ids.insert(s.id).second; n++)
            s.id = file.stem().string() + "-" + std::to_string(n);
    }

    // The master audio: a recorder's file if there is one (the longest),
    // else the longest file with sound.
    const Source *recorder = nullptr, *longest = nullptr;
    for (const Source &s : p.sources) {
        if (!s.has_audio)
            continue;
        if (!s.has_video && (!recorder || s.duration > recorder->duration))
            recorder = &s;
        if (!longest || s.duration > longest->duration)
            longest = &s;
    }
    const Source *master = recorder ? recorder : longest;
    choose_roles(p, guess_main_device(p), master ? master->id : "");
    return p;
}

std::string guess_main_device(const Project &p) {
    // The one with the most footage, but an upright phone left running
    // all evening does not win over a camera that has at least half as
    // much.
    std::map<std::string, double> footage, landscape;
    for (const Source &s : p.sources)
        if (s.has_video) {
            footage[s.device] += s.duration;
            if (s.width >= s.height)
                landscape[s.device] += s.duration;
        }
    if (footage.empty())
        throw std::runtime_error("None of the files has video.");
    auto most = [](const std::map<std::string, double> &of) {
        return std::max_element(of.begin(), of.end(),
                                [](const auto &a, const auto &b) {
                                    return a.second < b.second;
                                });
    };
    if (!landscape.empty() &&
        most(landscape)->second >= 0.5 * most(footage)->second)
        return most(landscape)->first;
    return most(footage)->first;
}

void choose_roles(Project &p, const std::string &main_device,
                  const std::string &master_audio) {
    const Source *main = nullptr;
    for (const Source &s : p.sources)
        if (s.device == main_device && s.has_video &&
            (!main || s.duration > main->duration))
            main = &s;
    if (!main)
        throw std::runtime_error("No camera named '" + main_device +
                                 "' among the recordings.");
    if (main->fps_num <= 0)
        throw std::runtime_error("Unknown frame rate for " + main->path);
    if (!master_audio.empty()) {
        const Source *master = p.source(master_audio);
        if (!master || !master->has_audio)
            throw std::runtime_error("No recording with sound named '" +
                                     master_audio + "'.");
    }
    p.main_device = main_device;
    p.fps_num = main->fps_num;
    p.fps_den = main->fps_den;
    p.width = main->width;
    p.height = main->height;
    p.master_audio = master_audio;
    p.sync_reference = master_audio;
    p.cuts = {{0, p.main_device}};
}

void place_on_timeline(Project &p,
                       const std::map<std::string, audiosync::Alignment> &found) {
    // The clock: the main camera's longest clip that actually synced. If
    // none did, fall back to the reference's own clock.
    const Source *clock = nullptr;
    for (const Source &s : p.sources)
        if (is_main_clock_candidate(p, s, found) &&
            (!clock || s.duration > clock->duration))
            clock = &s;
    audiosync::Alignment base;  // the clock source against the reference
    if (clock && clock->id != p.sync_reference)
        base = found.at(clock->id);

    // Against the reference: src = (ref_t - a) * r. With the clock source
    // at src = g (rate 1), ref_t = base.offset + g / base.rate, so
    // src = (g - (a - base.offset) * base.rate) * (r / base.rate).
    for (Source &s : p.sources) {
        audiosync::Alignment a;
        if (auto it = found.find(s.id); it != found.end())
            a = it->second;
        s.offset = (a.offset - base.offset) * base.rate;
        s.rate = a.rate / base.rate;
        s.confidence = a.confidence;
    }

    // Programme start at 0...
    double start = 0.0;
    if (const Source *master = p.source(p.master_audio)) {
        start = master->offset;
    } else {
        start = p.sources.empty() ? 0.0 : p.sources.front().offset;
        for (const Source &s : p.sources)
            start = std::min(start, s.offset);
    }
    // ...moved by up to half a frame so the clock source lands on the
    // frame grid without disturbing anyone's sync to it.
    double shift = -start;
    if (clock)
        shift = snap_to_frame(clock->offset - start, p.fps()) -
                clock->offset;
    for (Source &s : p.sources)
        s.offset += shift;

    // The main camera's other clips share its clock, and must sit on the
    // grid too (at the cost of up to half a frame of sync each).
    for (Source &s : p.sources)
        if (s.device == p.main_device) {
            s.rate = 1.0;
            s.offset = snap_to_frame(s.offset, p.fps());
        }
}

// Clips the sound could not place, put where their device's clock says
// they are relative to a clip of the same device that was placed, and
// then matched by sound within a few seconds of there. A clip of a few
// seconds has too little in it to be found in a whole event.
void place_by_clock(Project &p, const Source &ref,
                    const std::vector<float> &ref_pcm,
                    std::map<std::string, audiosync::Alignment> &found,
                    const std::set<std::string> &only,
                    const std::atomic<bool> *cancel) {
    // Recording times are whole seconds on both clips.
    constexpr double SLACK = 3.0;
    auto sure = [&](const Source &s) {
        auto it = found.find(s.id);
        return it != found.end() &&
               it->second.confidence >= audiosync::MIN_CONFIDENCE;
    };
    for (Source &s : p.sources) {
        if (!only.empty() && !only.count(s.id))
            continue;
        s.by_clock = false;
        if (s.id == ref.id || !s.has_audio || s.created <= 0.0 || sure(s))
            continue;
        const Source *anchor = nullptr;
        for (const Source &o : p.sources)
            if (o.device == s.device && o.created > 0.0 && sure(o) &&
                (!anchor || std::abs(o.created - s.created) <
                                std::abs(anchor->created - s.created)))
                anchor = &o;
        if (!anchor)
            continue;
        const double expected =
            found.at(anchor->id).offset + (s.created - anchor->created);
        audiosync::Alignment near = audiosync::align_near(
            ref_pcm, audiosync::decode_audio(s.path, s.start_time, cancel),
            expected, SLACK, cancel);
        if (near.confidence <= 0.0)
            near.offset = expected;  // nothing to hear there: the clock's word
        found[s.id] = near;
        s.by_clock = true;
    }
}

void sync_sources(Project &p, const Progress &progress,
                  const std::atomic<bool> *cancel) {
    std::map<std::string, audiosync::Alignment> found;
    const Source *ref = p.source(p.sync_reference);
    if (ref) {
        std::vector<const Source *> others;
        for (const Source &s : p.sources)
            if (s.has_audio && s.id != ref->id)
                others.push_back(&s);
        const int total = static_cast<int>(others.size()) + 1;
        auto report = [&](int done, const Source &s) {
            if (progress)
                progress(done, total, fs::path(s.path).filename().string());
        };
        report(0, *ref);
        const std::vector<float> ref_pcm =
            audiosync::decode_audio(ref->path, ref->start_time, cancel);
        for (size_t i = 0; i < others.size(); i++) {
            const Source &s = *others[i];
            report(static_cast<int>(i) + 1, s);
            found[s.id] = audiosync::align(
                ref_pcm, audiosync::decode_audio(s.path, s.start_time, cancel),
                cancel);
        }
        place_by_clock(p, *ref, ref_pcm, found, {}, cancel);
    }
    place_on_timeline(p, found);
}

// --- project file -------------------------------------------------------

std::string to_json(const Project &p, const std::string &dir) {
    json sources = json::array();
    for (const Source &s : p.sources) {
        sources.push_back({
            {"id", s.id},
            {"device", s.device},
            {"path", fs::path(s.path).lexically_proximate(dir).string()},
            {"probe",
             {{"has_video", s.has_video},
              {"has_audio", s.has_audio},
              {"duration", s.duration},
              {"start_time", s.start_time},
              {"fps", std::to_string(s.fps_num) + "/" +
                          std::to_string(s.fps_den)},
              {"width", s.width},
              {"height", s.height},
              {"color_transfer", s.color_transfer},
              {"created", s.created}}},
            {"offset", s.offset},
            {"rate", s.rate},
            {"confidence", s.confidence},
            {"nudge", s.nudge},
        });
        if (s.by_clock)
            sources.back()["by_clock"] = true;
        if (s.turn)
            sources.back()["turn"] = s.turn;
    }
    json cuts = json::array();
    for (const Cut &c : p.cuts)
        cuts.push_back({{"frame", c.frame}, {"angle", c.angle}});
    json doc = {
        {"version", SCHEMA_VERSION},
        {"output",
         {{"fps",
           std::to_string(p.fps_num) + "/" + std::to_string(p.fps_den)},
          {"width", p.width},
          {"height", p.height},
          {"main_device", p.main_device}}},
        {"master_audio", p.master_audio},
        {"sync_reference", p.sync_reference},
        {"sources", sources},
        {"cuts", cuts},
    };
    if (p.crf > 0)
        doc["output"]["crf"] = p.crf;
    json looks = json::object();
    for (const auto &[device, l] : p.looks)
        if (!l.neutral())
            looks[device] = {{"warmth", l.warmth},
                             {"tint", l.tint},
                             {"brightness", l.brightness},
                             {"contrast", l.contrast},
                             {"saturation", l.saturation}};
    if (!looks.empty())
        doc["looks"] = looks;
    return doc.dump(2) + "\n";
}

Project from_json(const std::string &text, const std::string &dir) {
    json doc;
    try {
        doc = json::parse(text);
    } catch (const json::exception &e) {
        throw std::runtime_error(std::string("Not a multicam project: ") +
                                 e.what());
    }
    try {
        if (doc.at("version").get<int>() != SCHEMA_VERSION)
            throw std::runtime_error(
                "Unsupported multicam project version " +
                doc.at("version").dump());
        Project p;
        const json &out = doc.at("output");
        if (!parse_fraction(out.at("fps").get<std::string>(), p.fps_num,
                            p.fps_den))
            throw std::runtime_error("Bad output fps in project");
        p.width = out.at("width").get<int>();
        p.height = out.at("height").get<int>();
        p.main_device = out.at("main_device").get<std::string>();
        p.crf = std::clamp(out.value("crf", 0), 0, 30);
        p.master_audio = doc.at("master_audio").get<std::string>();
        p.sync_reference = doc.at("sync_reference").get<std::string>();

        std::set<std::string> ids, video_devices;
        for (const json &j : doc.at("sources")) {
            Source s;
            s.id = j.at("id").get<std::string>();
            s.device = j.at("device").get<std::string>();
            s.path = (fs::path(dir) / j.at("path").get<std::string>())
                         .lexically_normal()
                         .string();
            const json &probe = j.at("probe");
            s.has_video = probe.at("has_video").get<bool>();
            s.has_audio = probe.at("has_audio").get<bool>();
            s.duration = probe.at("duration").get<double>();
            s.start_time = probe.at("start_time").get<double>();
            parse_fraction(probe.at("fps").get<std::string>(), s.fps_num,
                           s.fps_den);
            s.width = probe.at("width").get<int>();
            s.height = probe.at("height").get<int>();
            s.color_transfer = probe.value("color_transfer", "");
            s.created = probe.value("created", 0.0);
            s.by_clock = j.value("by_clock", false);
            s.turn = ((j.value("turn", 0) % 4) + 4) % 4;
            s.offset = j.at("offset").get<double>();
            s.rate = j.at("rate").get<double>();
            s.confidence = j.at("confidence").get<double>();
            s.nudge = j.at("nudge").get<double>();
            if (!ids.insert(s.id).second)
                throw std::runtime_error("Duplicate source id " + s.id);
            if (s.rate <= 0.0 || s.duration <= 0.0)
                throw std::runtime_error("Bad rate or duration for " + s.id);
            if (s.has_video)
                video_devices.insert(s.device);
            p.sources.push_back(std::move(s));
        }
        for (const std::string *id : {&p.master_audio, &p.sync_reference})
            if (!id->empty() && !ids.count(*id))
                throw std::runtime_error("Unknown source " + *id);
        if (!video_devices.count(p.main_device))
            throw std::runtime_error("Unknown main device " + p.main_device);

        if (doc.contains("looks"))
            for (const auto &[device, j] : doc.at("looks").items()) {
                Look l;
                l.warmth = j.value("warmth", 0.0);
                l.tint = j.value("tint", 0.0);
                l.brightness = j.value("brightness", 0.0);
                l.contrast = j.value("contrast", 1.0);
                l.saturation = j.value("saturation", 1.0);
                if (video_devices.count(device) && !l.neutral())
                    p.looks[device] = l;
            }

        for (const json &j : doc.at("cuts")) {
            Cut c{j.at("frame").get<int>(), j.at("angle").get<std::string>()};
            if (!video_devices.count(c.angle))
                throw std::runtime_error("Cut to unknown angle " + c.angle);
            if (p.cuts.empty() ? c.frame != 0
                               : c.frame <= p.cuts.back().frame)
                throw std::runtime_error(
                    "Cuts must start at frame 0 and strictly increase");
            p.cuts.push_back(std::move(c));
        }
        if (p.cuts.empty())
            throw std::runtime_error("Project has no cuts");
        return p;
    } catch (const json::exception &e) {
        throw std::runtime_error(std::string("Bad multicam project: ") +
                                 e.what());
    }
}

void save(const Project &p, const std::string &path) {
    const std::string dir =
        fs::absolute(path).lexically_normal().parent_path().string();
    // Temp file + rename, so a full disk or a crash can't leave a
    // truncated project behind.
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << to_json(p, dir);
        f.flush();
        if (f.fail()) {
            std::error_code ec;
            fs::remove(tmp, ec);
            throw std::runtime_error("Cannot write " + path);
        }
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        throw std::runtime_error("Cannot write " + path);
    }
}

Project load(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        throw std::runtime_error("Cannot read " + path);
    std::ostringstream text;
    text << f.rdbuf();
    return from_json(
        text.str(),
        fs::absolute(path).lexically_normal().parent_path().string());
}

std::vector<std::string> add_sources(
    Project &p, const std::string &project_dir,
    const std::vector<std::pair<std::string, std::string>> &inputs,
    const Progress &progress, const std::atomic<bool> *cancel) {
    const Source *ref_now = p.source(p.sync_reference);
    if (!ref_now)
        throw std::runtime_error(
            "The project has no sync reference to place new recordings "
            "against.");
    const std::string ref_id = ref_now->id;

    std::set<std::string> ids, paths_have;
    for (const Source &s : p.sources) {
        ids.insert(s.id);
        paths_have.insert(s.path);
    }
    std::vector<Source> fresh;
    for (const auto &[device, path] : inputs) {
        Source s = probe_source(path);
        if (!paths_have.insert(s.path).second)
            continue;  // already in the project (or given twice)
        const fs::path file(s.path);
        // A file in its own folder is that folder's device; one lying
        // beside the project file is a device of its own.
        const fs::path folder = file.parent_path();
        s.device = !device.empty() ? device
                   : fs::path(project_dir).lexically_normal() ==
                             folder.lexically_normal()
                       ? file.stem().string()
                       : folder.filename().string();
        s.id = file.stem().string();
        for (int n = 2; !ids.insert(s.id).second; n++)
            s.id = file.stem().string() + "-" + std::to_string(n);
        fresh.push_back(std::move(s));
    }
    std::vector<std::string> added;
    if (fresh.empty())
        return added;

    // Everything below works in the reference's own time, as the first
    // sync did. Where the sources already placed sit in it follows from
    // the timeline: ref_time = source_time(ref, t).
    const Source ref = *p.source(ref_id);
    auto to_ref_time = [&](double t) { return source_time(ref, t); };
    std::map<std::string, audiosync::Alignment> found;
    for (const Source &s : p.sources) {
        audiosync::Alignment a;
        a.offset = to_ref_time(s.offset);
        a.rate = s.rate / ref.rate;
        a.confidence = s.confidence;
        found[s.id] = a;
    }

    const int total = static_cast<int>(fresh.size()) + 1;
    auto report = [&](int done, const Source &s) {
        if (progress)
            progress(done, total, fs::path(s.path).filename().string());
    };
    report(0, ref);
    const std::vector<float> ref_pcm =
        audiosync::decode_audio(ref.path, ref.start_time, cancel);
    std::set<std::string> fresh_ids;
    for (size_t i = 0; i < fresh.size(); i++) {
        const Source &s = fresh[i];
        report(static_cast<int>(i) + 1, s);
        if (s.has_audio)
            found[s.id] = audiosync::align(
                ref_pcm, audiosync::decode_audio(s.path, s.start_time, cancel),
                cancel);
        fresh_ids.insert(s.id);
        added.push_back(s.id);
    }
    for (Source &s : fresh)
        p.sources.push_back(std::move(s));
    place_by_clock(p, ref, ref_pcm, found, fresh_ids, cancel);

    // Back onto the timeline. A source at reference time a with rate r:
    // src = (ref_time - a) * r and ref_time = (t - R) * ref.rate + nudge,
    // so its first frame is at t = R + (a - nudge) / ref.rate.
    for (Source &s : p.sources) {
        if (!fresh_ids.count(s.id))
            continue;
        audiosync::Alignment a;
        if (auto it = found.find(s.id); it != found.end())
            a = it->second;
        s.offset = ref.offset + (a.offset - ref.nudge) / ref.rate;
        s.rate = a.rate * ref.rate;
        s.confidence = a.confidence;
        // The main camera's clips sit on the frame grid at its own clock.
        if (s.device == p.main_device) {
            s.rate = 1.0;
            s.offset = snap_to_frame(s.offset, p.fps());
        }
    }
    return added;
}

Project create_project(
    const std::vector<std::pair<std::string, std::string>> &inputs,
    const std::string &project_path, const Progress &progress,
    const std::atomic<bool> *cancel, bool replace,
    const std::string &main_device, const std::string &master_audio) {
    if (!replace && std::filesystem::exists(project_path))
        throw std::runtime_error(project_path + " already exists.");
    Project p = import_sources(inputs);
    if (!main_device.empty() || !master_audio.empty())
        choose_roles(p, main_device.empty() ? p.main_device : main_device,
                     master_audio.empty() ? p.master_audio : master_audio);
    sync_sources(p, progress, cancel);
    save(p, project_path);
    return p;
}

}  // namespace multicam
