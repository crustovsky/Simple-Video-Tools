// A kept [in, out) range of a source, in frame numbers.

#pragma once

struct Segment {
    int in_frame;
    int out_frame;  // exclusive

    int length() const { return out_frame - in_frame; }
    bool operator==(const Segment &) const = default;
};
