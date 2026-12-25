#!/usr/bin/env python3
"""Keep the window manager's frame on a named eDrawings Wine desktop."""

import argparse

from Xlib import X, display, error


def find_desktop(connection, name):
    root = connection.screen().root
    client_list = root.get_full_property(connection.intern_atom("_NET_CLIENT_LIST"), X.AnyPropertyType)
    title_atom = connection.intern_atom("_NET_WM_NAME")
    title = f"{name} - Wine Desktop".encode()
    matches = []
    for window_id in client_list.value if client_list else ():
        window = connection.create_resource_object("window", int(window_id))
        try:
            if window.get_wm_class() != ("explorer.exe", "explorer.exe"):
                continue
            prop = window.get_full_property(title_atom, X.AnyPropertyType)
            if prop is not None and prop.value == title:
                matches.append(window)
        except error.BadWindow:
            continue
    if len(matches) != 1:
        raise SystemExit(f"Expected one Wine desktop named {name!r}, found {len(matches)}.")
    return matches[0]


def enable_decorations(window, motif_hints):
    hints = window.get_full_property(motif_hints, motif_hints)
    if hints is None or hints.format != 32 or len(hints.value) < 3:
        return
    values = list(hints.value)
    decorations_flag = 1 << 1
    all_decorations = 1
    if values[0] & decorations_flag and values[2] == 0:
        values[2] = all_decorations
        window.change_property(motif_hints, motif_hints, 32, values)
        window.display.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("desktop", nargs="?", default="eDrawings", help="Wine virtual desktop name")
    args = parser.parse_args()
    connection = display.Display()
    try:
        window = find_desktop(connection, args.desktop)
        motif_hints = connection.intern_atom("_MOTIF_WM_HINTS")
        window.change_attributes(event_mask=X.StructureNotifyMask | X.PropertyChangeMask)
        enable_decorations(window, motif_hints)
        while True:
            event = connection.next_event()
            if event.type == X.DestroyNotify:
                return
            if event.type == X.PropertyNotify and event.atom == motif_hints:
                enable_decorations(window, motif_hints)
    except (error.BadWindow, KeyboardInterrupt):
        pass
    finally:
        connection.close()


if __name__ == "__main__":
    main()
