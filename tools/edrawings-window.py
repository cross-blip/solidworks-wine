#!/usr/bin/env python3
"""Restore decorations or fit the size of a named eDrawings Wine desktop."""

import argparse
import select
import subprocess
import sys
import time

from Xlib import X, Xatom, Xutil, display, error
from Xlib.protocol import event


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


class FixedSizeHints:
    """Keep Wine's fixed-size axes compatible with the requested client size."""

    def __init__(self, window):
        self.window = window
        self.original = self.applied = None

    def read(self):
        hints = self.window.get_full_property(Xatom.WM_NORMAL_HINTS, Xatom.WM_SIZE_HINTS)
        if hints is not None and hints.format == 32 and len(hints.value) >= 9:
            return list(hints.value)
        return None

    def write(self, values):
        self.window.change_property(Xatom.WM_NORMAL_HINTS, Xatom.WM_SIZE_HINTS, 32, values)
        self.window.display.flush()

    def fit(self, size):
        current = self.read()
        if current != self.applied:
            self.original, self.applied = current, None
        flags = Xutil.PMinSize | Xutil.PMaxSize
        if current is None or (current[0] & flags) != flags:
            return
        values = current.copy()
        # ICCCM WM_SIZE_HINTS stores the min width/height at 5/6 and the max at 7/8.
        for axis, length in enumerate(size):
            if values[5 + axis] == values[7 + axis]:
                values[5 + axis] = values[7 + axis] = length
        if values != current:
            self.write(values)
            self.applied = values

    def restore(self):
        if self.applied is not None and self.read() == self.applied:
            self.write(self.original)


def request_client_size(root, window, moveresize, size):
    width, height = size
    # EWMH: set width and height only, with NorthWest gravity and application source.
    flags = X.NorthWestGravity | (1 << 10) | (1 << 11) | (1 << 12)
    message = event.ClientMessage(window=window.id, client_type=moveresize,
                                  data=(32, [flags, 0, 0, width, height]))
    root.send_event(message, event_mask=X.SubstructureNotifyMask | X.SubstructureRedirectMask)
    root.display.flush()


def wine_desktop_size(bridge, client_size):
    width, height = client_size
    try:
        bridge.stdin.write(f"{width} {height}\n".encode("ascii"))
    except BrokenPipeError:
        return None
    if not select.select([bridge.stdout], [], [], 5)[0]:
        raise SystemExit("Timed out waiting for the Wine sizing helper.")
    line = bridge.stdout.readline(64)
    if not line:
        return None
    try:
        width, height = map(int, line.split())
        if line.endswith(b"\n") and 0 <= width <= 65535 and 0 <= height <= 65535:
            return width, height
    except ValueError:
        pass
    raise SystemExit("The Wine sizing helper returned invalid desktop bounds.")


def fit_desktop(connection, window, bridge, size_hints):
    root = connection.screen().root
    state_atom = connection.intern_atom("_NET_WM_STATE")
    moveresize = connection.intern_atom("_NET_MOVERESIZE_WINDOW")
    hidden = connection.intern_atom("_NET_WM_STATE_HIDDEN")
    fixed_states = {connection.intern_atom(f"_NET_WM_STATE_{name}")
                    for name in ("FULLSCREEN", "MAXIMIZED_HORZ", "MAXIMIZED_VERT", "SHADED")}
    preferred = previous_target = None

    while True:
        state = window.get_full_property(state_atom, X.AnyPropertyType)
        states = state.value if state is not None else ()
        visible = window.get_attributes().map_state == X.IsViewable and hidden not in states
        geometry = window.get_geometry()
        actual = (geometry.width, geometry.height)
        bounds = wine_desktop_size(bridge, actual if visible else (0, 0))
        if bounds is None:
            if bridge.wait(timeout=2):
                raise SystemExit("The Wine sizing helper exited with an error.")
            return

        if visible and all(bounds) and fixed_states.isdisjoint(states):
            if preferred is None:
                preferred = actual
            target = min(preferred[0], bounds[0]), min(preferred[1], bounds[1])
            # Request once per change. Leave manual resizes alone while Wine's bounds are stable.
            if target != previous_target and target != actual:
                size_hints.fit(target)
                request_client_size(root, window, moveresize, target)
            previous_target = target
        time.sleep(0.25)


def run_sizing(connection, window, name, command):
    size_hints = FixedSizeHints(window)
    with subprocess.Popen([*command, "--fit-desktop", name], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, bufsize=0) as bridge:
        try:
            fit_desktop(connection, window, bridge, size_hints)
        finally:
            bridge.stdin.close()
            try:
                bridge.wait(timeout=2)
            except subprocess.TimeoutExpired:
                bridge.kill()
            size_hints.restore()


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog="Sizing example: %(prog)s --fit-desktop eDrawings -- wine tools/build/edrawings-input.exe")
    parser.add_argument("desktop", nargs="?", default="eDrawings", help="Wine virtual desktop name")
    parser.add_argument("--fit-desktop", action="store_true", help="fit the viewer and outer X11 window")
    arguments = sys.argv[1:]
    separator = arguments.index("--") if "--" in arguments else len(arguments)
    args = parser.parse_args(arguments[:separator])
    command = arguments[separator + 1:]
    if args.fit_desktop and not command:
        parser.error("--fit-desktop needs a Wine command after --")
    if args.fit_desktop and args.desktop.casefold() in ("", "default"):
        parser.error("--fit-desktop needs a named Wine virtual desktop")
    if not args.fit_desktop and separator < len(arguments):
        # Keep argparse's standard `--` handling for the title-bar-only invocation.
        args = parser.parse_args(arguments)
    connection = display.Display()
    try:
        window = find_desktop(connection, args.desktop)
        if args.fit_desktop:
            try:
                run_sizing(connection, window, args.desktop, command)
            except (OSError, subprocess.TimeoutExpired) as exc:
                raise SystemExit(f"Could not run the Wine sizing helper: {exc}") from None
            return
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
