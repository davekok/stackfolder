# stackfolder

A small GTK4 file manager with vertical tabs, a sibling of
[stackterm](https://github.com/davekok/stackterm).

![StackFolder with two folder bars open on Pictures and 2026, a picture selected and previewed in the details pane](docs/screenshot.png)

The strip on the left holds locations: your home folder and the file system
root, which stay fixed at the top, and any mounted media (USB sticks and the
like appear and disappear as they are mounted and unmounted). Selecting one
lists its files with icon, name, type, size and modification date on a black
background, without column headers: right-click a column to sort by it,
ascending or descending, and hover between two columns to find a grip that resizes them. Selecting a
file shows its details on the right, with a preview below them that fills the
rest of the pane: images, text and code (scrollable, with syntax highlighting),
video and audio, and a
hex dump of the start of binary files. When a file can be shown more than one
way, tabs above the preview switch between them (an SVG shows Image and Text,
a PNG Image and Hex); the most specific view comes first. Scroll over an
image to zoom in around the pointer, drag to pan, double-click to fit it again.
Selecting nothing shows the folder itself; selecting several sums them up.
Drag the line at the pane's left edge to resize it.

Double-click a folder to open it: a **folder bar** appears to the left of the
list with that folder highlighted among its siblings, centred and scrollable.
Up to three bars are visible; opening a fourth slides the older ones out to
the left. Click a folder in a bar to switch to it (the bars to its right
close). **Back** (the ‹ button, Alt+←, Alt+↑, Backspace or the mouse's back
button) closes the last bar, bringing hidden bars back into view; it stops at
the tab's starting folder. Each tab keeps its own bars; double-click a tab to
send it back to where it
started. Middle-click a folder, in the list or a bar, to open it as a new tab
and switch to it.

The path on the left of the title bar is a location field: click it or press
Ctrl+L to edit it. Enter goes there (a file opens its folder with the file
selected), Tab completes, Escape cancels. `~` and paths relative to the shown
folder work, as do URIs such as `sftp://host/path`. A new tab starts empty
and asks for a location here.

## Files

Select with click, Ctrl+click, Shift+click or Ctrl+A. Right-click for Open,
Open with…, Open in new tab, Cut, Copy, Paste, Rename…, Delete…, Copy
location; right-click empty space for New folder…, Paste,
Show hidden files. Either way the menu ends with Sort ascending / Sort
descending for the column you clicked in. Copy, cut and paste work with other file
managers too.

Drag files to other apps, or drop files from them: on a folder row (into that
folder), on empty list space (into the folder shown), on a folder in a bar, or
on a tab icon (into that tab's folder). Hover a tab icon while dragging to
switch to it. Dropping moves within one file system and copies across file
systems; hold Shift to move or Ctrl to copy.

Copies and moves run in the background, with a progress strip at the bottom
and a button to cancel. When a name is taken you choose Replace (Merge for
folders), Keep both (adds "(copy)") or Skip, optionally for all. Copying into
the same folder makes a "(copy)" right away. There is no trash: Delete removes
files for good, after asking once.

Bar, pane and column widths, sorting and whether hidden files are shown are
kept in `~/.config/stackfolder/settings.ini`.

## Build

    su -c 'apt install build-essential pkg-config libgtk-4-dev libgtksourceview-5-dev'
    make
    ./stackfolder [FOLDER...]
    make install        # to ~/.local: binary, .desktop file and icon
                        # (PREFIX=/usr/local to change)

Video and audio previews use GTK's GStreamer media backend when it is
installed.

## Keys

| Keys                        | Action                              |
|-----------------------------|-------------------------------------|
| Ctrl+T                      | New (empty) tab                     |
| Ctrl+W                      | Close tab                           |
| Ctrl+N                      | New window                          |
| Ctrl+PgUp / Ctrl+PgDn       | Previous / next tab                 |
| Ctrl+Shift+PgUp / PgDn      | Move tab up / down                  |
| Alt+1 … Alt+9               | Go to tab 1–9                       |
| Ctrl+L                      | Edit the location                   |
| Alt+← / Alt+↑ / Backspace   | Back: close the last folder bar     |
| Enter / double-click        | Open folder in a new bar, or file   |
| Ctrl+C / Ctrl+X / Ctrl+V    | Copy / cut / paste files            |
| F2                          | Rename                              |
| Delete                      | Delete (asks first; no trash)       |
| Ctrl+Shift+N                | New folder                          |
| Ctrl+A                      | Select all                          |
| Ctrl+H                      | Show / hide hidden files            |
| Ctrl+Shift+B                | Toggle sidebar                      |
| F11                         | Toggle full screen                  |

## Tabs

Home and the file system root stay at the top: they can't be moved, parked
or closed. Drag any other tab icon to reorder it; drop it in the empty space
at the bottom to park it, or drag a parked tab up among the others to unpark it.
Middle-click a tab icon to park it (or unpark it); Shift+middle-click closes
it. Middle-click empty sidebar space for a new tab. Double-click a tab to
close its folder bars and return to its starting folder. Right-click a tab
icon for Move to top / up / down / to bottom, Park, Back to start,
Unmount (or Eject, for media) and Close tab. Hover a tab icon to see its name
and current folder on the right of the title bar.

## License

StackFolder is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version. See [LICENSE](LICENSE).
