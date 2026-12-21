# App icon

Rendered from the original app's artwork (`icons.app_icon()`) by its
[`packaging/make_icon.py`](https://github.com/crustovsky/Simple-Lossless-Video-Trimmer-python/blob/main/packaging/make_icon.py);
that script documents its own usage. Committed as binaries here
because this repo has no Qt to render them at build time. That repo
is archived but clones fine; regenerate from a local checkout if the
artwork ever changes.

## multicam

`multicam.svg` is the source: the trimmer icon's tile, 24-unit grid,
palette and playhead, with three camera lanes and the programme stepping
between them in place of the single cut track. The lane colours are the
editor's first three angle colours. Regenerate the bitmaps with:

```sh
for s in 16 32 48 64 128 256; do
    rsvg-convert -w $s -h $s multicam.svg -o multicam-$s.png
done
```

Installed by `cmake --install` along with the SVG (hicolor `scalable`).
