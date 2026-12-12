// KWin script, loaded by bin/sw-wine when SOLIDWORKS starts: re-place SOLIDWORKS windows when a
// display is plugged in or unplugged.
//
// After such a change Wine keeps its old idea of the screens until its server restarts, so the
// SOLIDWORKS window could end up larger than the display it was moved to, between displays, or
// hidden. KWin knows the real layout: for each SOLIDWORKS main window it puts the window on a
// display that exists and fits it there, maximized if it was maximized (filled its display's
// work area), otherwise shrunk to fit and centred if it no longer fits. Wine follows the window
// manager's placement. A window dragged onto another display that it does not fit is shrunk and
// centred here too (Wine's screens can be stale after a plug or unplug); maximizing again a window
// that was maximized before the drag is done inside SOLIDWORKS (tools/swtaskbar.c).

function isSolidworks(w) {
    return w && w.normalWindow && !w.minimized && String(w.resourceClass).toLowerCase().indexOf("sldworks") >= 0 &&
           String(w.caption).indexOf("SOLIDWORKS") >= 0;
}

function area(output) {
    return workspace.clientArea(KWin.MaximizeArea, output, workspace.currentDesktop);
}

function filled(g, a) {
    return Math.abs(g.x - a.x) < 8 && Math.abs(g.y - a.y) < 8 &&
           Math.abs(g.width - a.width) < 16 && Math.abs(g.height - a.height) < 16;
}

// geometry and "maximized" of each SOLIDWORKS window before the layout changed
var before = {};

// only settled states count: while KWin moves windows off a removed display they are neither
// filling nor inside their new display, and the old "maximized" must survive that
function remember() {
    workspace.windowList().forEach(function (w) {
        if (!isSolidworks(w)) return;
        var g = w.frameGeometry, a = area(w.output), id = w.internalId;
        var inside = g.x >= a.x - 8 && g.y >= a.y - 8 && g.x + g.width <= a.x + a.width + 8 && g.y + g.height <= a.y + a.height + 8;
        if (w.maximizeMode == 3 || filled(g, a)) before[id] = { maximized: true };
        else if (inside || !before[id]) before[id] = { maximized: false };
    });
}

function fit(w) {
    var outputs = workspace.screens, out = w.output, ok = false;
    for (var i = 0; i < outputs.length; i++) if (outputs[i] == out) ok = true;
    if (!ok) out = workspace.activeScreen;
    var a = area(out), g = w.frameGeometry, was = before[w.internalId];
    var inside = g.x >= a.x - 8 && g.y >= a.y - 8 && g.x + g.width <= a.x + a.width + 8 && g.y + g.height <= a.y + a.height + 8;
    if (was && was.maximized) {
        if (w.output != out) workspace.sendClientToScreen(w, out);
        // toggle, so KWin applies its maximized geometry for this display even if it still had the state
        w.setMaximize(false, false);
        w.setMaximize(true, true);
        return;
    }
    if (inside && w.output == out) return;
    var nw = Math.min(g.width, a.width), nh = Math.min(g.height, a.height);
    if (nw < g.width || nh < g.height) {
        nw = Math.min(nw, Math.round(a.width * 0.9));
        nh = Math.min(nh, Math.round(a.height * 0.9));
    }
    w.frameGeometry = { x: a.x + Math.round((a.width - nw) / 2), y: a.y + Math.round((a.height - nh) / 2), width: nw, height: nh };
}

function layoutChanged() {
    workspace.windowList().forEach(function (w) { if (isSolidworks(w)) fit(w); });
    remember();
}

// a drag onto another display: shrink and centre the window there if it does not fit
var moveStart = {};
function watchMoves(w) {
    w.interactiveMoveResizeStarted.connect(function () { moveStart[w.internalId] = w.output; });
    w.interactiveMoveResizeFinished.connect(function () {
        var from = moveStart[w.internalId];
        delete moveStart[w.internalId];
        if (!from || from == w.output || w.maximizeMode == 3) return;
        var a = area(w.output), g = w.frameGeometry;
        if (g.width <= a.width && g.height <= a.height) return;
        var nw = Math.min(g.width, Math.round(a.width * 0.9)), nh = Math.min(g.height, Math.round(a.height * 0.9));
        w.frameGeometry = { x: a.x + Math.round((a.width - nw) / 2), y: a.y + Math.round((a.height - nh) / 2), width: nw, height: nh };
    });
}

remember();
workspace.screensChanged.connect(layoutChanged);
workspace.windowList().forEach(function (w) { if (isSolidworks(w)) watchMoves(w); });
workspace.windowAdded.connect(function (w) { if (isSolidworks(w)) watchMoves(w); });
workspace.windowAdded.connect(function (w) { if (isSolidworks(w)) remember(); });
// keep "maximized" current between layout changes
workspace.windowList().forEach(function (w) { if (isSolidworks(w)) w.frameGeometryChanged.connect(remember); });
workspace.windowAdded.connect(function (w) { if (isSolidworks(w)) w.frameGeometryChanged.connect(remember); });
