#include "export.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>

#include <stdlib.h>

#include "cutter.h"
#include "edit.h"
#include "paths.h"
#include "proxy.h"

namespace multicam {

namespace fs = std::filesystem;

namespace {

std::string join(const std::vector<std::string> &words) {
    std::string out;
    for (const std::string &w : words)
        out += w + " ";
    return out;
}

// What the export knows about one source file.
struct Scan {
    cutter::VideoInfo info;
    std::vector<double> keyframes;
    bool copyable = false;  // may be stream-copied into the output
};

// Hidden folder next to the output for the parts that aren't cached
// (stream copies are as large as what they copy).
struct TempDir {
    fs::path path;
    explicit TempDir(const fs::path &next_to) {
        std::string tmpl = (next_to / ".multicam-export-XXXXXX").string();
        if (!mkdtemp(tmpl.data()))
            throw std::runtime_error("Cannot create a temp folder in " +
                                     next_to.string());
        path = tmpl;
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

class Exporter {
public:
    Exporter(const Project &p, const std::string &project_dir,
             const std::string &out_path, const Progress &progress,
             const std::atomic<bool> *cancel, size_t join_limit, int first,
             int last)
        : p_(p), project_dir_(project_dir), join_limit_(join_limit),
          out_(fs::absolute(out_path).lexically_normal()),
          cache_(fs::path(project_dir) / "proxies" / "render"),
          temp_(out_.parent_path()), progress_(progress), cancel_(cancel),
          first_(std::clamp(first, 0, programme_frames(p))),
          last_(last < 0 ? programme_frames(p)
                         : std::clamp(last, first_, programme_frames(p))),
          total_(last_ - first_) {}

    void run() {
        check_target();
        fs::create_directories(cache_);
        scan_main_camera();
        for (Piece piece : plan_pieces(p_)) {
            piece.first = std::max(piece.first, first_);
            piece.last = std::min(piece.last, last_);
            if (piece.first < piece.last)
                render(piece);
        }
        join_and_mux();
        if (total_ == programme_frames(p_))
            prune_cache();
    }

private:
    void check(bool ok, const std::string &why) const {
        if (!ok)
            throw std::runtime_error(why);
    }
    void check_cancel() const {
        if (cancel_ && cancel_->load())
            throw cutter::ExportCancelled();
    }
    void report(int extra, const std::string &label) const {
        if (progress_)
            progress_(std::min(done_ + extra, total_), total_, label);
    }

    void check_target() const {
        const std::string ext = out_.extension().string();
        check(ext == ".mp4" || ext == ".mkv" || ext == ".mov",
              "Export to .mp4, .mkv or .mov.");
        check(total_ > 0, programme_frames(p_) > 0
                              ? "There is nothing in that range."
                              : "The programme is empty.");
        for (const Source &s : p_.sources)
            check(fs::path(s.path).lexically_normal() != out_,
                  "That would overwrite a source file.");
        // The concat: protocol reads '|' as its separator.
        check((cache_.string() + temp_.path.string()).find('|') ==
                  std::string::npos,
              "Folder names with '|' in them can't be exported from.");
    }

    // The main camera sets the output format. Probe its clips, and work
    // out which of them can be stream-copied.
    void scan_main_camera() {
        const Source *ref = nullptr;
        for (const Source &s : p_.sources)
            if (s.device == p_.main_device && s.has_video &&
                (!ref || s.duration > ref->duration))
                ref = &s;
        check(ref, "The main camera has no clips.");
        report(0, "Scanning " + p_.main_device);
        format_ = cutter::probe(ref->path, cancel_);
        format_.acodec.reset();  // parts carry video only
        cutter::assert_supported(format_);
        const bool upright = !format_.rotation || *format_.rotation == 0;

        for (const Source &s : p_.sources) {
            if (s.device != p_.main_device || !s.has_video)
                continue;
            check_cancel();
            Scan scan;
            scan.info = s.id == ref->id ? format_
                                        : cutter::probe(s.path, cancel_);
            scan.info.acodec.reset();
            const cutter::VideoInfo &i = scan.info;
            // Copied frames must already be exactly what the output is:
            // same stream format, constant frame rate at the output's,
            // no rotation to undo, and seekable to the frame.
            scan.copyable =
                upright && (!i.rotation || *i.rotation == 0) && !i.vfr &&
                !cutter::seeks_imprecisely(i) && i.vcodec == format_.vcodec &&
                i.pix_fmt == format_.pix_fmt && s.width == ref->width &&
                s.height == ref->height &&
                std::abs(i.fps - p_.fps()) < 1e-6;
            // A corrected or turned picture is new pixels: it cannot
            // be copied, only encoded.
            scan.copyable = scan.copyable && s.turn == 0 &&
                            p_.look(s.device).neutral();
            // Nor can open GOPs be cut and joined (core finding 5).
            // Those clips go the way of every other angle, whose parts
            // are kept for the next export. Asked first: it reads a few
            // seconds, the keyframe scan the whole file.
            if (scan.copyable)
                scan.copyable = !open_gop(s, i.vcodec);
            if (scan.copyable)
                scan.keyframes = keyframes(s);
            scans_[s.id] = std::move(scan);
        }
        width_ = ref->width;
        height_ = ref->height;

        encode_ = cutter::encode_args(format_);
        if (p_.crf > 0)
            for (size_t i = 0; i + 1 < encode_.size(); i++)
                if (encode_[i] == "-crf")
                    encode_[i + 1] = std::to_string(p_.crf);
        if (format_.vcodec == "hevc")  // keep the result trimmer-friendly
            encode_.insert(encode_.end(), {"-x265-params", "open-gop=0"});
        encode_.push_back("-an");
        // The same decode lead as the copied parts (core finding 12).
        const std::vector<std::string> lead =
            cutter::uniform_lead_args(p_.fps());
        encode_.insert(encode_.end(), lead.begin(), lead.end());
    }

    // What a scan of a main-camera clip found, kept beside the rendered
    // parts: reading an hour-long file from end to end before every
    // export is a wait of its own. The key holds the file's size, and
    // its time of writing guards against a same-sized replacement.
    fs::path scan_file(const Source &s, const char *what) const {
        std::error_code ec;
        const auto written = fs::last_write_time(s.path, ec);
        return cache_ /
               (hash_hex(file_key(s.path, project_dir_) + "|" +
                         std::to_string(
                             written.time_since_epoch().count())) +
                "." + what);
    }
    bool open_gop(const Source &s, const std::string &vcodec) const {
        const fs::path file = scan_file(s, "gop");
        if (std::ifstream in(file); in.good()) {
            char c = 0;
            if (in.get(c) && (c == '0' || c == '1'))
                return c == '1';
        }
        const bool open = cutter::is_open_gop(s.path, vcodec, cancel_);
        std::ofstream(file) << (open ? '1' : '0');
        return open;
    }
    std::vector<double> keyframes(const Source &s) const {
        const fs::path file = scan_file(s, "keys");
        std::vector<double> times;
        if (std::ifstream in(file, std::ios::binary); in.good()) {
            uint64_t n = 0;
            in.read(reinterpret_cast<char *>(&n), sizeof n);
            if (in.good() && n < (1u << 28)) {
                times.resize(n);
                in.read(reinterpret_cast<char *>(times.data()),
                        static_cast<std::streamsize>(n * sizeof(double)));
                if (in.good() && in.peek() == EOF)
                    return times;
            }
        }
        times = cutter::keyframes(s.path, cancel_);
        const fs::path tmp = file.string() + ".part";
        {
            std::ofstream out(tmp, std::ios::binary);
            const uint64_t n = times.size();
            out.write(reinterpret_cast<const char *>(&n), sizeof n);
            out.write(reinterpret_cast<const char *>(times.data()),
                      static_cast<std::streamsize>(n * sizeof(double)));
        }
        std::error_code ec;
        fs::rename(tmp, file, ec);
        return times;
    }

    // After a whole export the parts it did not use are leftovers of
    // earlier edits. Those untouched for a day go; newer ones may be
    // what an undo, or a range being tried out, comes back to.
    void prune_cache() const {
        const std::set<std::string> used(parts_.begin(), parts_.end());
        const auto old =
            fs::file_time_type::clock::now() - std::chrono::hours(24);
        std::error_code ec;
        for (const auto &e : fs::directory_iterator(cache_, ec)) {
            if (e.path().extension() != ".ts" ||
                used.contains(e.path().string()))
                continue;
            if (fs::last_write_time(e.path(), ec) < old && !ec)
                fs::remove(e.path(), ec);
        }
    }

    // A re-encoded part, from the cache or rendered into it. `key` must
    // name everything that decides its content.
    void cached(const std::string &key, int frames,
                std::vector<std::string> cmd, const std::string &label) {
        const std::string path =
            (cache_ / (hash_hex(key + "|" + join(encode_)) + ".ts")).string();
        if (!fs::exists(path)) {
            const std::string tmp = path + ".part";
            cmd.insert(cmd.end(), {"-frames:v", std::to_string(frames)});
            cmd.insert(cmd.end(), encode_.begin(), encode_.end());
            cmd.insert(cmd.end(), {"-f", "mpegts", tmp});
            try {
                cutter::run_ffmpeg(std::move(cmd), cancel_, [&](int f) {
                    report(std::min(f, frames), label);
                });
                fs::rename(tmp, path);
            } catch (...) {
                std::error_code ec;
                fs::remove(tmp, ec);
                throw;
            }
        }
        else {
            // Used: the pruning goes by when a part was last wanted.
            std::error_code ec;
            fs::last_write_time(path, fs::file_time_type::clock::now(), ec);
        }
        parts_.push_back(path);
        done_ += frames;
        report(0, label);
    }

    std::vector<std::string> ffmpeg() const {
        return {paths::binary_path("ffmpeg"), "-v", "error", "-y"};
    }
    std::string fps_text() const {
        return std::to_string(p_.fps_num) + "/" + std::to_string(p_.fps_den);
    }
    std::string size_text(char sep) const {
        return std::to_string(width_) + sep + std::to_string(height_);
    }

    void render_black(int frames) {
        std::vector<std::string> cmd = ffmpeg();
        cmd.insert(cmd.end(),
                   {"-f", "lavfi", "-i",
                    "color=black:s=" + size_text('x') + ":r=" + fps_text()});
        cached("black|" + size_text('x') + "|" + fps_text() + "|" +
                   std::to_string(frames),
               frames, std::move(cmd), "black");
    }

    // Any clip as output frames: decoded from the mapped time, made the
    // output's rate and size, and held on its last frame if it runs out
    // so the part is never short (a short part would pull everything
    // after it earlier).
    void render_reencoded(const Source &s, int first, int frames) {
        // A little before the moment wanted, where the clip has that
        // much: a seek yields the first frame at or after it, and the
        // frame wanted is the one a continuous render would show there,
        // which lies up to one of the clip's own frames earlier (more
        // than an output frame, for a 25 fps clip in a 50 fps
        // programme). A fifth of a second covers any rate down to 5.
        const double want = std::max(0.0, source_time(s, first / p_.fps()));
        const double lead = std::min(want, 0.2);
        const std::string start = cutter::fmt_seconds(want - lead);
        std::string vf;
        // The clip's clock against the main camera's, as in the preview
        // copies: without it a long piece drifts (50 ppm is two frames in
        // half an hour) and jumps back at the next cut.
        if (s.rate != 1.0) {
            char rate[48];
            std::snprintf(rate, sizeof rate, "setpts=PTS/%.9f,", s.rate);
            vf += rate;
        }
        vf += turn_filter(s.turn);
        if (is_hdr(s.color_transfer) &&
            !is_hdr(format_.color_transfer.value_or("")))
            vf += tonemap_filter(s.color_transfer);
        // The device's colour correction, as the preview showed it.
        vf += look_filter(p_.look(s.device), true);
        // start_time says where output frame 0 is: at the moment
        // wanted, that lead after the seek. Left to itself the filter
        // starts counting at the first frame it is given, which lies
        // anywhere within a frame of the seek, and a part could then
        // play one frame early from start to end.
        vf += "fps=" + fps_text() + ":start_time=" +
              cutter::fmt_seconds(lead / s.rate) + "," +
              fit_filter(width_, height_) + ",tpad=stop=-1:stop_mode=clone";
        std::vector<std::string> cmd = ffmpeg();
        cmd.insert(cmd.end(),
                   {"-ss", start, "-i", s.path, "-map", "0:v:0", "-vf", vf});
        cached(file_key(s.path, project_dir_) + "|" + start + "|" + std::to_string(frames) +
                   "|" + vf,
               frames, std::move(cmd),
               fs::path(s.path).filename().string());
    }

    // The main camera, frame for frame: copy what lies between keyframes
    // and re-encode only the edges.
    void render_copied(const Source &s, const Scan &scan, int first,
                       int frames) {
        const double fps = p_.fps();
        // Whole frames by construction: the main camera sits on the grid.
        const int in = static_cast<int>(
            std::lround(source_time(s, first / fps) * fps));
        const std::string label = fs::path(s.path).filename().string();
        std::vector<cutter::Part> plan =
            cutter::plan_segment(in, in + frames, fps, scan.keyframes);
        for (const cutter::Part &part : plan) {
            check_cancel();
            const std::string path =
                (temp_.path / (std::to_string(parts_.size()) + ".ts"))
                    .string();
            cutter::render_part(
                s.path, part, scan.info, path, cancel_,
                [&](int f) { report(std::min(f, part.frames), label); },
                false, false);
            parts_.push_back(path);
            done_ += part.frames;
            report(0, label);
        }
    }

    void render(const Piece &piece) {
        check_cancel();
        const int frames = piece.last - piece.first;
        if (!piece.source) {
            render_black(frames);
            return;
        }
        const Source &s = *piece.source;
        auto scan = scans_.find(s.id);
        if (scan == scans_.end() || !scan->second.copyable) {
            if (is_hdr(format_.color_transfer.value_or("")) &&
                !is_hdr(s.color_transfer))
                throw std::runtime_error(
                    "The main camera is HDR and " + s.id +
                    " is not; mixing SDR into an HDR programme isn't "
                    "supported. Pick an SDR main camera.");
            // In stretches that begin on fixed frames of the programme,
            // so that the parts away from a moved cut are found again.
            for (int f = piece.first; f < piece.last;) {
                const int stop = std::min(
                    piece.last, (f / RENDER_CHUNK + 1) * RENDER_CHUNK);
                check_cancel();
                render_reencoded(s, f, stop - f);
                f = stop;
            }
            return;
        }
        // The probe's frame count is the limit of what can be copied; a
        // piece that reaches past it ends in black.
        const int in = static_cast<int>(std::lround(
            source_time(s, piece.first / p_.fps()) * p_.fps()));
        const int have =
            std::clamp(scan->second.info.total_frames - in, 0, frames);
        if (have > 0)
            render_copied(s, scan->second, piece.first, have);
        if (have < frames)
            render_black(frames - have);
    }

    // What the concat: protocol is given. It opens every file at once
    // and takes them all in one argument, so a long edit (three parts a
    // cut) would run into the limit on open files (1024 on many systems)
    // or on an argument's length (128 KiB) after everything is rendered.
    // Past `join_limit_` parts they are laid end to end in one file
    // first, which is byte for byte what the protocol would have read.
    // Parts of this export are deleted as they go in, so the extra disk
    // use is only that of the cached parts.
    std::vector<std::string> join_inputs() {
        if (parts_.size() <= join_limit_)
            return parts_;
        report(0, "Joining");
        const std::string joined = (temp_.path / "joined.ts").string();
        std::ofstream out(joined, std::ios::binary);
        std::vector<char> buffer(1 << 20);
        for (const std::string &part : parts_) {
            check_cancel();
            std::ifstream in(part, std::ios::binary);
            check(in.good(), "Cannot read " + part);
            while (in.read(buffer.data(), buffer.size()) || in.gcount() > 0)
                out.write(buffer.data(), in.gcount());
            in.close();
            if (fs::path(part).parent_path() == temp_.path) {
                std::error_code ec;
                fs::remove(part, ec);
            }
        }
        out.close();
        check(out.good(), "Cannot write " + joined + " (disk full?)");
        return {joined};
    }

    void join_and_mux() {
        check_cancel();
        report(0, "Joining");
        const std::vector<std::string> inputs = join_inputs();
        std::string concat = "concat:";
        for (size_t i = 0; i < inputs.size(); i++)
            concat += (i ? "|" : "") + inputs[i];
        // Written under a hidden name and renamed when complete, so a
        // failed export never leaves a broken file where the good one
        // was expected. The real extension stays last for ffmpeg.
        const fs::path tmp =
            out_.parent_path() /
            ("." + out_.stem().string() + ".part" + out_.extension().string());
        std::vector<std::string> cmd = ffmpeg();
        // Every part starts its timestamps afresh and ffmpeg chains them
        // by noticing the jump back. By default it only notices jumps of
        // more than 0.1 s, so a part of a few frames would be laid over
        // the one before it and frames lost. A jump is anything over
        // 5 ms here; within a part, constant frame rate keeps it at 0.
        cmd.insert(cmd.end(), {"-dts_delta_threshold", "0.005"});
        cmd.insert(cmd.end(), {"-i", concat});
        const Source *master = p_.source(p_.master_audio);
        if (master) {
            std::string af = programme_audio_filter(p_, *master);
            if (total_ != programme_frames(p_))
                af += ",atrim=start=" +
                      cutter::fmt_seconds(first_ / p_.fps()) + ":end=" +
                      cutter::fmt_seconds(last_ / p_.fps()) +
                      ",asetpts=PTS-STARTPTS";
            cmd.insert(cmd.end(),
                       {"-i", master->path, "-map", "0:v:0", "-map", "1:a:0",
                        "-af", af, "-c:a", "aac", "-b:a", "256k"});
        }
        else
            cmd.insert(cmd.end(), {"-map", "0:v:0"});
        // That chaining goes by decode time, which leaves the first
        // picture a couple of frames after zero (the encoder's reorder
        // delay) while the audio starts at zero. Put the first picture
        // at zero; every part starts on a keyframe, so the first packet
        // is the first picture.
        cmd.insert(cmd.end(),
                   {"-c:v", "copy", "-bsf:v",
                    "setts=pts=PTS-STARTPTS:dts=DTS-STARTPTS"});
        if (out_.extension() != ".mkv")
            cmd.insert(cmd.end(), {"-movflags", "+faststart"});
        cmd.push_back(tmp.string());
        try {
            cutter::run_ffmpeg(std::move(cmd), cancel_, nullptr);
            fs::rename(tmp, out_);
        } catch (...) {
            std::error_code ec;
            fs::remove(tmp, ec);
            throw;
        }
        report(0, "Done");
    }

    const Project &p_;
    const std::string project_dir_;
    const size_t join_limit_;
    const fs::path out_;
    const fs::path cache_;
    TempDir temp_;
    const Progress &progress_;
    const std::atomic<bool> *cancel_;
    const int first_, last_;  // the frames of the programme to export
    const int total_;
    int done_ = 0;

    cutter::VideoInfo format_;  // the main camera's: what the output is
    int width_ = 0, height_ = 0;
    std::vector<std::string> encode_;
    std::map<std::string, Scan> scans_;  // main-camera clips, by source id
    std::vector<std::string> parts_;
};

}  // namespace

std::vector<Piece> plan_pieces(const Project &p) {
    const int end = programme_frames(p);
    std::vector<Piece> out;
    for (size_t c = 0, next = 0; c < p.cuts.size(); c = next) {
        const std::string &device = p.cuts[c].angle;
        // A cut between two segments on one angle changes nothing in the
        // picture: run through it, so a copy is not broken up there.
        next = c + 1;
        while (next < p.cuts.size() && p.cuts[next].angle == device)
            next++;
        const int stop =
            std::min(end, next < p.cuts.size() ? p.cuts[next].frame : end);
        const auto ranges = covered_ranges(p, device);
        int f = p.cuts[c].frame;
        while (f < stop) {
            int last = stop;
            const Source *s = coverage(p, device, f);
            if (s) {
                // To the end of this clip.
                last = std::min(stop, clip_frames(p, *s).second);
            } else {
                // To the start of the next clip, if one begins in time.
                for (const auto &[first, unused] : ranges)
                    if (first > f)
                        last = std::min(last, first);
            }
            last = std::max(last, f + 1);
            out.push_back({f, last, s});
            f = last;
        }
    }
    return out;
}

void export_programme(const Project &p, const std::string &project_dir,
                      const std::string &out_path, const Progress &progress,
                      const std::atomic<bool> *cancel, size_t join_limit,
                      int first, int last) {
    Exporter(p, project_dir, out_path, progress, cancel, join_limit, first,
             last)
        .run();
}

std::string main_copy_blocker(const Project &p,
                              const std::atomic<bool> *cancel) {
    const Source *ref = nullptr;
    for (const Source &s : p.sources)
        if (s.device == p.main_device && s.has_video &&
            (!ref || s.duration > ref->duration))
            ref = &s;
    if (!ref)
        return "";
    const cutter::VideoInfo i = cutter::probe(ref->path, cancel);
    if (i.rotation && *i.rotation != 0)
        return "its clips are stored turned";
    if (i.vfr)
        return "its frame rate varies";
    if (cutter::seeks_imprecisely(i))
        return "its files cannot be cut to the frame";
    if (cutter::is_open_gop(ref->path, i.vcodec, cancel))
        return "its files use open GOPs, which cannot be cut and joined";
    return "";
}

}  // namespace multicam
