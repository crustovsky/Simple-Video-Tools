# Screenshots

Every screenshot the README shows, for both tools, lives here. The README
has one Screenshots section that lists them all.

| File | Shows | Made by |
|---|---|---|
| `trimmer.png` | the trimmer on a real recording | by hand |
| `multicam.png` | the multicam editor mid-edit | `tools/screenshots.sh` |
| `multicam-sync.png` | multicam's sync and settings window | same |
| `multicam-look.png` | the Look panel, one camera matched to another | same |
| `multicam-export.png` | the export window with a marked range | same |

The multicam shots are of a staged shoot. Run with a recording and three
times in seconds,

```sh
tools/screenshots.sh ~/Videos/gig.mp4 110 385 785
```

the script cuts three stretches out of it to stand for a wide camera, a
close one and a phone, and puts the same sound under all of them so that
they sync. Run with no arguments it draws a scene of its own instead,
which shows the interface but looks like a test card. Either way it
overwrites all four files.

A shot taken by hand of a real project can replace any of them: save it
under the same name and the README needs no change. A new screenshot
gets a row here and a cell in the README's table.
