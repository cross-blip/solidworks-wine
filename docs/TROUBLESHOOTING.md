# Troubleshooting

Start with logs. Prefix the command with `WINEDEBUG=err+all,warn+module`, or a channel list such as `+loaddll,+seh`:

```bash
WINEDEBUG=err+all,warn+module bin/sw-wine wine 'C:\users\Public\Desktop\SOLIDWORKS Design.lnk' 2>&1 | tee sw.log
```

Dassault's own logs are in:

- `prefix/drive_c/users/<you>/AppData/Local/DassaultSystemes/CATTemp/` (`AbendTrace_*` files after a crash);
- `…\SOLIDWORKS 3DEXPERIENCE R2026x\InstallData\log\` for the installer.

**Before you post one of these logs, remove your sign-in tickets and cookies from it.**

| What you see | Look at |
|---|---|
| Started from an icon, SOLIDWORKS fails where `bin/sw-wine` works | The icon uses plain `wine`. Run `install/fix-desktop-entries.sh` |
| `sw-wine: run tools/build.sh first` | Run `tools/build.sh` (needs gcc and binutils) |
| `sw-wine: set SW_WINE_PE …` | Your Wine is somewhere unusual. Point `SW_WINE_PE` at its `x86_64-windows` folder (the one with `ntdll.dll`) |
| A patcher says "not found" or "unexpected …" | Your Wine build differs from the tested one. That fix is skipped, or for ntdll the wrapper stops. See [FIXES.md](FIXES.md) for what the patch does, so it can be ported |
| `pe-inject: … symbol` errors | Your Wine's PE DLLs have no COFF symbol table (some distros strip them). The TLS fix needs `tls_dirs` and `tls_module_count` from it |
| Grey Wine username/password box ("Authentication Required") | Don't enter your password into that box, because it is never sent. On a first sign-in it means WebView2 is missing or not registered: redo `install/install-webview2.sh`. When an earlier sign-in has expired, it means the patched wininet isn't in use: look for `replaced: InternetErrorDlg` in the wrapper's output, and run `tools/build.sh` after updating this repo. If you ticked "save" in that box, Wine stored the password in the prefix (`HKCU\Software\Wine\Wine\Mpr`) |
| The sign-in page goes white a few seconds after it draws, or shows no text cursor | The patched wineserver isn't in use. A wineserver that was already running (from plain `wine`, or started before an update) keeps serving the prefix: run `bin/sw-wine wineserver -k` and start again. If `patch-wineserver` printed "not found", your Wine build differs from the tested one |
| A fix to a Windows DLL (ntdll, wininet, shell32, uxtheme, comctl32) has no effect after updating this repo | Wine opens DLL files through the wineserver, so they come from the mount namespace of the `sw-wine` run that started it. Until it stops, every later start gets that run's copies (the patched Linux libraries, win32u and winex11, are per run). Close SOLIDWORKS, run `bin/sw-wine wineserver -k`, and start again |
| `cannot load JS0PCC.dll` | The patched ntdll isn't in use. Did you start with plain `wine`? |
| Stuck at "Loading registry…" | The first 15 characters of `hostname -s` must resolve. The wrapper adds them to the hosts file it uses. Check `tools/build/.hosts` |
| NVIDIA mode starts on the integrated GPU, with a "NVIDIA mode unavailable" notification | After a Wine update, the NVIDIA patches (`tools/patch-win32u-nvidia.py`, `tools/patch-win32u-memdc.py`) didn't fit the new `win32u.so`, so the wrapper fell back instead of starting a session whose 3D view never updates. Run the patchers by hand on `tools/build/win32u-<hash>.so` to see which pattern they missed |
| NVIDIA mode: the 3D view freezes or never updates | The patched `win32u.so` isn't in use: start with `SW_GPU=nvidia`, after closing every SOLIDWORKS and Wine process (`bin/sw-wine wineserver -k`). Look for a `patch-win32u` message in the wrapper's output. Check with `nvidia-smi` that `sldworks.exe` is listed |
| NVIDIA mode: dragging a dimension or a selection box leaves copies of it behind | The wrapper didn't set `DisabledExtensions` (see [FIXES.md](FIXES.md)). Check with `bin/sw-wine wine reg query 'HKCU\Software\Wine\AppDefaults\sldworks.exe\OpenGL'`, then restart SOLIDWORKS |
| Black 3D view | Enhanced graphics performance is on (Tools > Options > Performance), or Wine is using EGL (`setup-prefix.sh` sets `X11 Driver\UseEGL=N`) |
| On a PC whose only GPU is NVIDIA, SOLIDWORKS disappears when it saves or renders an image (`X_GLXMakeContextCurrent` BadMatch) | NVIDIA's GLX takes the default mode there too, and NVIDIA mode's patch needs Wine 11.21. Use Mesa: `SW_GPU=software`, or `echo software > ~/.config/sw-wine/gpu` to make it the default. The view is slower but draws and saves |
| Green check / OK buttons do nothing | The win32u patch isn't applied. Look for a `patch-win32u` message in the wrapper's output |
| PropertyManager group headers ("Direction 1", ...) vanish right after the page opens | The win32u patch isn't applied, or SOLIDWORKS was started before it was: look for "child HWND_TOPMOST keeps position" in the `patch-win32u` output, and restart SOLIDWORKS and Wine (`bin/sw-wine wineserver -k`) |
| PropertyManager check boxes ("Draft outward", the one before "Direction 2") are blank | The patched `uxtheme.dll` isn't in use: look for "replaced: DrawThemeParentBackground" in the wrapper's output, run `tools/build.sh` after updating this repo, and restart Wine (`bin/sw-wine wineserver -k`), since Windows DLLs only change with a new wineserver |
| A "no license" error on the next start | Seen once, after a start that had crashed. Stopping everything with `bin/sw-wine wineserver -k` and starting again got past it |
| "Segoe UI is not available" when opening parts | The font replacements are missing from the prefix (older installs): re-run the font lines of `install/setup-prefix.sh`. The message itself is harmless |
| Typing in a PropertyManager box keeps only the first character | The patched `winex11.so` isn't in use: look for a `patch-winex11-focus` message in the wrapper's output |
| An empty error box when placing a component from Insert Component's "Open documents" | The patched `user32.dll` isn't in use: look for "replaced: OpenClipboard" in the wrapper's output, run `tools/build.sh` after updating this repo, close SOLIDWORKS and restart Wine (`bin/sw-wine wineserver -k`). See [FIXES.md](FIXES.md) |
| Open/Save show Wine's dialog instead of KDE's | `tools/build/swfiledlg.dll` is missing (run `tools/build-pe.sh`), `kdialog` isn't installed, or `SW_FILEDLG=wine` is set. The wrapper re-registers the DLL on the next start |
| The spline tool closes SOLIDWORKS, or "Assertion failed! … glu32/glu.c" | `tools/build/glu32.dll` is missing: run `tools/build-pe.sh` and restart SOLIDWORKS. The wrapper puts it in the prefix on the next start |
| Hovering the SOLIDWORKS taskbar button shows no entry per document | `tools/build/swtaskbar.dll` is missing (run `tools/build-pe.sh`), or `SW_TASKBAR=wine` is set. The wrapper registers the DLL when it starts, so restart SOLIDWORKS after building it |
| SOLIDWORKS uses a full CPU core or stops responding after you pick a document in the taskbar | A restore loop between Wine and the window manager in the first `swtaskbar.dll`: run `tools/build-pe.sh` and restart SOLIDWORKS. `SW_TASKBAR=wine` turns the entries off. `tools/tests/taskbar-harness.sh` checks for it without SOLIDWORKS or your desktop |
| Each open document also shows up in Alt+Tab | The patched `winex11.so` isn't in use: look for "taskbar-only tool windows skip Alt+Tab" in the `patch-winex11-focus` output |
| The document you are working in has no entry of its own under the SOLIDWORKS taskbar button | Expected: SOLIDWORKS' own entry, with its live preview and the document's name first in its title, stands for the active document (see [FIXES.md](FIXES.md)) |
| A document's taskbar preview is black | Known limit for an entry that comes back after it was picked. Otherwise create `C:\swtaskbar.log` in the prefix and restart SOLIDWORKS: the DLL appends what happened to each picture |
| The McMaster-Carr task pane is blank | The patched `kernelbase.dll`, `user32.dll` or `ntdll.dll` isn't in use: look for "replaced: OpenFileMappingW", "exports added: GetPointerDevice" and a `patch-ntdll-setjmp` error in the wrapper's output, and restart the prefix (`bin/sw-wine wineserver -k`) |
| A SOLIDWORKS window is half off screen after dragging it out of maximized | Fixed in `swtaskbar.dll` (a stored normal size that is too small is ignored). To rescue a window now: maximize it from the taskbar button's menu, or move it with a KWin script, then restart SOLIDWORKS |
| `wineserver -w` never returns | Expected once the 3DEXPERIENCE Launcher service runs. Use `bin/sw-wine wineserver -k` |
| The installer stops on an MSI other than SOLIDWORKS | Find the failing action in the MSI log (`/l*v`). The tools `C:\swtools\msisql.exe` and `msifeat.exe` (from `install/build-msi-tools.sh`) can query and edit MSI tables under Wine, as `install/patch-msis.sh` does |

### Serial-number install ([INSTALL-STANDALONE.md](INSTALL-STANDALONE.md))

The Installation Manager's own logs are in `prefix/drive_c/users/<you>/AppData/Roaming/SOLIDWORKS/Installation Logs/<version>/` (`Other Logs\sldIMLog_*.txt` is UTF-16: `iconv -f utf-16le -t utf-8`). The MSI logs from the install scripts are in `C:\swtools`. **`solidworks-sim-msi.log` contains your serial number.**

| What you see | Look at |
|---|---|
| Typing into the Installation Manager does nothing | `tools/build/autoattach.exe` isn't running (`bin/sw-wine wine tools/build/autoattach.exe &`), or `tools/build-pe.sh` hasn't been run since updating |
| "Could not connect to the SOLIDWORKS server…" | The 32-bit `wininet.dll` isn't the patched one. Look for `InternetSetFilePointer keeps buffered data (32-bit …)` in the wrapper's output and restart Wine (`bin/sw-wine wineserver -k`): Wine keeps the DLLs it loaded first. `tools/tests/seektest.c` replays the request |
| "A Windows reboot is pending…" | Delete `PendingFileRenameOperations` (INSTALL-STANDALONE step 2). Don't use `wineboot -r` |
| "Cannot start SOLIDWORKS Installation Manager without Microsoft WebView2 runtime" | Its page rebuild failed. Start it again; when using `SW_WV2_EXTRA`, pass the same value to every `sw-wine` command and don't connect before the rebuild |
| "Unzip failed" on SOLIDWORKS Design | Expected. Finish the Installation Manager and run `install/install-sim-msi.sh` |
| `install-sim-msi.sh` ends with `msiexec-exit=1603` | Run it again with `WINEDEBUG=err+msi` and look for `execute_script … halted; action …` in `C:\swtools\solidworks-sim-msi-wine.err`: that is the step that failed. Make it continue on error the way the script does for the Toolbox steps |
| eDrawings: "Could not load file or assembly 'PresentationFramework.Aero2'", or a black window | `install/wpf-fixes.sh` |
| eDrawings opened from the icon while already open doesn't show the file | Open it from inside eDrawings (File > Open), or start eDrawings with the file when it isn't running |

### Updating SOLIDWORKS for Makers

Before running a mandatory update under Wine:

```bash
# let the launcher's confirmation box show on the desktop
bin/sw-wine wine reg add 'HKLM\System\CurrentControlSet\Services\3DEXPERIENCELauncher' /v Type /t REG_DWORD /d 0x110 /f
# a leftover folder must not fail the uninstall (exit code 145)
sed -i 's|del "%~f0" \&\& rd /Q "%DSYInstallationDir%" \&\&|del "%~f0" \&\& (rd /Q "%DSYInstallationDir%" \|\| cd .) \&\&|' \
    "$WINEPREFIX/drive_c/Program Files/Dassault Systemes/SOLIDWORKS 3DEXPERIENCE R2026x/Uninstall.bat"
bin/sw-wine wineserver -k
```

The update first uninstalls the old version, then downloads and installs the new one. Make a copy of the prefix first (`cp -a --reflink=always prefix prefix-before-update` on btrfs takes seconds): if the new install fails, you can go back.

| Symptom | Fix |
|---|---|
| The update window stays blank or "loading" | The launcher's confirmation box is on a hidden desktop: the first command above, then start again |
| "Uninstallation Error: Please check all Microsoft Office applications are closed" | Read `C:\ProgramData\DassaultSystemes\3DEXPERIENCELauncher\logs\uninstall_logs\*.stderr.txt`. "must be run from an elevated Command Prompt": the patched `sechost.dll` isn't in use (look for "replaced: StartServiceCtrlDispatcherW"). "Directory is not empty": the `Uninstall.bat` change above |
| "cannot update because the 3DEXPERIENCE Launcher is not installed" | The update runs through the Launcher's service: `bin/sw-wine wine msiexec /i 3DEXPERIENCELauncher.msi /qn` (the MSI ships in `win_b64\resources\MSI`), then the commands above |
| The Launcher's log says "Failed to unzip the media's archive" right after the download | Its unzip doesn't work under Wine. Copy the downloaded zip out of `defaultDataStore\Media` and install the new release fresh ([INSTALL.md](INSTALL.md), "R2027x") |
| Starting the updater by hand after the old version is gone gives a blank page | It only updates an existing installation. Go back to the copy of the prefix |
