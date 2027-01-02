# stackfolder

A small GTK4 file manager with vertical tabs, a sibling of
[stackterm](https://github.com/davekok/stackterm).

![StackFolder with two folder bars open on Pictures and 2026, a picture selected and previewed in the details pane](docs/screenshot.png)

The strip on the left holds locations: your home folder and the file system
root, which stay fixed at the top, and any mounted media (USB sticks and the
like appear and disappear as they are mounted and unmounted). Selecting one
lists its files with icon, name, type, size and modification date on a black
background (the top one selected, so its details show; an empty folder leaves
the details pane blank), without column headers: right-click a column to sort by it,
ascending or descending, and hover between two columns to find a grip that resizes them. Selecting a
file shows its details on the right, with a preview below them that fills the
rest of the pane: images, text and code (scrollable, with syntax highlighting),
video and audio, a
hex dump of the start of binary files, and for a folder its contents as
icons with their names beneath; double-click one to open that folder with it
selected. When a file can be shown more than one
way, tabs above the preview switch between them (an SVG shows Image and Text,
a PNG Image and Hex); the most specific view comes first. Scroll over an
image to zoom in around the pointer, drag to pan, double-click to fit it again.
Among the details, **Application** names the app the file opens with; pick
another from its drop-down and press **Open**, before the view tabs, to open
the file with it. It goes back to the default app for every file you select.
**Delete**, after the view tabs (or the Delete key), asks in place: the buttons
make way for "Confirm delete, can't be undone." with a check (or Enter) to
delete and a cross (or Escape, or a click elsewhere) to keep the files. The pen
after the name (or F2) renames in place: type the new name, then the check or Enter to
rename, the cross, Escape or a click elsewhere to cancel. The icon after the pen
copies the location of what the details show. When you may change them, the
pen after Permissions turns rw-r--r-- into a row of buttons, one per letter,
that switch a permission on or off; each execute button goes round -, x,
s, S (t, T for others), adding setuid, setgid or the sticky bit. The check
applies the new mode, the cross keeps the old one. Group (and, for root,
Owner) are drop-downs: pick another value, then the check or the cross.

**New file/folder**, the duller row with a + below the list, turns the details
into a form: type the name in the title, choose Folder or File, permissions
and group, then the save icon or Enter to make it (the cross, Escape or a
click elsewhere cancels). Ctrl+N (or Ctrl+Shift+N) opens the same form.
Selecting nothing shows the folder itself; selecting several sums them up.
Drag the line at the pane's left edge to resize it.

Double-click a folder to open it: a **folder bar** appears to the left of the
list with that folder highlighted among its siblings and scrollable. Up to
two bars are visible; opening a third slides the older ones out to the left. Click a folder in a bar to switch to it (the bars to its right
close). **Back** (the ‹ button, Alt+←, Alt+↑, Backspace or the mouse's back
button) closes the last bar, bringing hidden bars back into view; it stops at
the tab's starting folder. Each tab keeps its own bars; double-click a tab to
send it back to where it
started. Middle-click a folder, in the list or a bar, to open it as a new tab
and switch to it. There is only ever one window: launching StackFolder again
brings it to the front, adding a tab for each folder given.

The path on the left of the title bar is a location field: click it or press
Ctrl+L to edit it. Enter goes there (a file opens its folder with the file
selected), Tab completes, Escape cancels. `~` and paths relative to the shown
folder work, as do URIs such as `sftp://host/path`. A new tab starts empty
and asks for a location here.

## Files

Select with click, Ctrl+click, Shift+click or Ctrl+A. Right-click for Open,
Open in new tab (folders only), Cut, Copy, Paste; right-click empty space for
Paste, Show hidden files. Either way the menu ends with Sort ascending / Sort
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
files for good, after confirming once.

Bar, pane and column widths, sorting and whether hidden files are shown are
kept in `~/.stack/stackfolder/settings.ini`. Up to 0.4.4 they were in
`~/.config/stackfolder/settings.ini`; StackFolder moves that file on its
first start, unless the new one already exists (then the old one is left
alone and no longer read).

## Theme

When the stack-theme library is installed, StackFolder takes its colours
from the selected Stack theme (`~/.stack/themes/default.stack-theme`) and
follows it while running: the red of the folder icons is the theme's
`folder-mark`, and GTK's own widgets switch between light and dark with it. stack-theme is optional, at build
time and at run time: without `libstacktheme.so.0` StackFolder looks as it
always has, in the built-in Stack Dark colours.
[stack-ui](https://github.com/davekok/stack-ui), the library the Stack apps
share, does the loading and the fallback.

## Build

    su -c 'apt install build-essential pkg-config stack-ui-dev libgtk-4-dev libgtksourceview-5-dev'
    make
    ./stackfolder [FOLDER...]   # one tab each; a running StackFolder
                                # opens them in its window
    make install        # to ~/.local: binary, .desktop file and icon
                        # (PREFIX=/usr/local to change)

Video and audio previews use GTK's GStreamer media backend when it is
installed.

## Keys

| Keys                        | Action                              |
|-----------------------------|-------------------------------------|
| Ctrl+T                      | New (empty) tab                     |
| Ctrl+D                      | Close tab                           |
| Ctrl+W                      | Close window                        |
| Ctrl+PgUp / Ctrl+PgDn       | Previous / next tab                 |
| Ctrl+Shift+PgUp / PgDn      | Move tab up / down                  |
| Alt+1 … Alt+9               | Go to the folder tab with that number |
| Ctrl+L                      | Edit the location                   |
| Alt+← / Alt+↑ / Backspace   | Back: close the last folder bar     |
| Enter / double-click        | Open folder in a new bar, or file   |
| Ctrl+C / Ctrl+X / Ctrl+V    | Copy / cut / paste files            |
| F2                          | Rename                              |
| Delete                      | Delete (asks first; no trash)       |
| Ctrl+N, Ctrl+Shift+N        | New file or folder                  |
| Ctrl+A                      | Select all                          |
| Ctrl+H                      | Show / hide hidden files            |
| F11                         | Toggle full screen                  |

## Tabs

A folder tab shows a folder with a number in it; the number stays when the
tab moves, and Alt+number goes to it. The desktop, documents, downloads,
music, pictures, public, templates and videos folders (as set in
`~/.config/user-dirs.dirs`), `/mnt` and `/media` show their own icon instead.

Home and the file system root stay at the top: they can't be moved, parked,
unpinned or closed. Pin a folder tab from its menu, or by dragging it in
among the pins, to keep it below them: a pinned folder opens at every start
(they are kept in `~/.stack/stackfolder/pinned`), isn't parked or closed,
and Back to start takes it to that folder. Unpin it from its menu, or drag
it out of the pins. Drag any other tab icon to reorder it; drop it in the empty space
at the bottom to park it, or drag a parked tab up among the others to unpark it.
Middle-click a tab icon to park it (or unpark it); Shift+middle-click closes
it. Middle-click empty sidebar space for a new tab. Double-click a tab to
close its folder bars and return to its starting folder. Right-click a tab
icon for Park, Pin (or Unpin), Back to start, Unmount (or Eject, for media),
Close tab, and Move to top / up / down / to bottom. Hover a tab icon to see its name
and current folder on the right of the title bar.

## File manager service

StackFolder provides `org.freedesktop.FileManager1`, the D-Bus service apps
use for "Show in folder" (Firefox's downloads, for one): ShowFolders opens
folders as tabs, ShowItems opens the folders holding the items with the
items selected, ShowItemProperties does the same, the details pane showing
their properties. `make install` puts a D-Bus service file in
`~/.local/share/dbus-1/services/`, so D-Bus starts StackFolder for these
rather than another file manager. While another file manager holds the
service, StackFolder takes it over when that one quits.

## License

StackFolder is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version. See [LICENSE](LICENSE).
