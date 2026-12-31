# SOLIDWORKS on Linux with Wine

How to install and run SOLIDWORKS natively on Linux under Wine, without a virtual machine. Two editions are covered, each in its own Wine prefix:

| Edition | Licence | Installer | Guide |
|---|---|---|---|
| **3DEXPERIENCE SOLIDWORKS for Makers** (R2027x HF0.7, SOLIDWORKS 2027; earlier R2026x) | 3DEXPERIENCE subscription, you sign in | Dassault's 3DEXPERIENCE installer | [Part A](#part-a-solidworks-for-makers) below, details in [docs/INSTALL.md](docs/INSTALL.md) |
| **Desktop SOLIDWORKS** (commercial, tested with Design Standard 2026 SP5.2) | Serial number, activated online | SOLIDWORKS Installation Manager | [Part B](#part-b-desktop-solidworks-with-a-serial-number) below, details in [docs/INSTALL-STANDALONE.md](docs/INSTALL-STANDALONE.md) |

It covers the tools, scripts and every fix that the working installs needed.

> Not affiliated with or endorsed by Dassault Systèmes or Microsoft. SOLIDWORKS, 3DEXPERIENCE and WebView2 are their owners' trademarks.
> **You need your own valid SOLIDWORKS licence**: a 3DEXPERIENCE subscription you sign in to, or a serial number you activate, exactly as on Windows. Nothing here removes, bypasses or alters any licensing. The fixes only add Windows behaviour that Wine is missing. This repository contains no Dassault or Microsoft files. You download those yourself.

![SOLIDWORKS 2026 for Makers running under Wine](docs/screenshot-part.jpg)

## Contents

- [Status](#status)
- [Tested versions and dependencies](#tested-versions-and-dependencies)
- [How it works](#how-it-works)
- [Common steps for both editions](#common-steps-for-both-editions)
- [Part A: SOLIDWORKS for Makers](#part-a-solidworks-for-makers)
- [Part B: desktop SOLIDWORKS with a serial number](#part-b-desktop-solidworks-with-a-serial-number)
- [Configuration reference](#configuration-reference)
- [After a Wine update](#after-a-wine-update)
- [Known issues](#known-issues)
- [Repository layout](#repository-layout)

## Status

This is the result of working installs on one laptop, not a polished installer. Read the whole page before you start.

| | |
|---|---|
| Makers: works | R2027x HotFix 0.7 (SOLIDWORKS 2027) installed fresh on Wine 11.22 with `install/install-makers.sh`, signed in and started; earlier R2026x (2026 SP4) in daily use: installing with Dassault's own installer; the real 3DEXPERIENCE sign-in page; licence accepted ("Professional for Makers 2026 SP4.0"); new part, sketch, extrude, fillet; PropertyManager buttons and number boxes; menus, right-click menus and toolbar flyouts; the right-drag gesture wheel; saving, Save As and STEP export; opening parts from File > Open, the Recent list and by double-clicking them in the file manager; KDE's own Open/Save dialogs; the Measure window; one taskbar entry per open document; plugging and unplugging displays |
| Serial number: works | SOLIDWORKS Design Standard 2026 SP5.2 with a standalone serial: the Installation Manager's pages, serial entry and server check, its prerequisites, the SOLIDWORKS MSI installed directly, activation over the Internet, a new part with sketch and extrude, the API; eDrawings and File Utilities. A user also reports the 2027 SP0 student edition working on Wine 11.23 ([report](docs/INSTALL-STANDALONE.md#compatibility-reports)) |
| NVIDIA GPU | `SW_GPU=nvidia` draws the 3D view on the NVIDIA GPU of a hybrid laptop (PRIME render offload). Tested on an RTX 3070 laptop GPU: parts, sketches, FeatureManager hover highlight, dimension and selection-box drags, extrudes, view changes, saving. It needs extra patches, all applied by the wrapper (see [FIXES.md](docs/FIXES.md)). The default is the integrated GPU |
| Not tested | Assemblies and drawings beyond quick checks, Simulation, Visualize, CAM, PDM, network (SolidNetWork) licences; other distributions; a fresh install done only with these scripts (see below) |
| Proton | Tried with Valve's Proton 11.0: the Makers launcher (`swxdesktoplauncher`) crashed at start with an access violation. Use the distribution's Wine Staging |

**About the scripts:** the original installs were done by hand, step by step, and the scripts in `install/` were written from them afterwards. Each script was checked on its own against a scratch prefix and the files of the working install (the prefix setup run from scratch; the MSI patches give the same tables as the working install; the answer file comes out identical; the patched Wine files are byte-identical). The full chain from a blank prefix to a running SOLIDWORKS has **not** been re-run with the scripts. Expect to read logs. Issues and fixes are welcome.

## Tested versions and dependencies

| Component | Tested version | Notes |
|---|---|---|
| Distribution | Fedora 44 KDE Plasma (Wayland) | SOLIDWORKS runs through XWayland. KDE is needed only for the optional KDE file dialog and the display script |
| Wine | Fedora `wine-core` 11.20, 11.21 and 11.22 (Wine Staging, WoW64 build) | Must be 11.x. The binary patches match exact code patterns; see [After a Wine update](#after-a-wine-update) |
| winetricks | 20260125 | Installs `dotnet48`, `corefonts`, `msxml6`, `win11` |
| WebView2 runtime | 157.0.4341.42 (Fixed Version) | For the sign-in page (Makers) and the Installation Manager's pages (serial). Not redistributable, you supply it |
| Visual C++ runtimes | Microsoft's, installed by Dassault's installer | Wine's are overridden to `native,builtin` |
| Graphics | Intel Iris Xe (Mesa 26.2); NVIDIA RTX 3070 laptop (drivers 615.71, 620.70) | OpenGL through GLX (not EGL). Direct3D (only used by embedded web panels and WPF) goes through Wine's DXVK |
| DXVK / VKD3D | Whatever your Wine ships | No separate DXVK or VKD3D install is needed. In NVIDIA mode the wrapper keeps DXVK on the integrated GPU (`DXVK_FILTER_DEVICE_NAME`) |
| Other packages | `bubblewrap`, `python3`, `gcc`, `binutils`, `curl`, `unzip` or `7z`, `cabextract`; `podman` for the Windows-side helpers; `kdialog` for KDE's file dialog | |
| Disk and memory | about 45 GB free per prefix (a prefix ends up around 36 GB); tested with 23 GB RAM | |

## How it works

SOLIDWORKS always runs through `bin/sw-wine`. This wrapper starts Wine inside [bubblewrap](https://github.com/containers/bubblewrap) and, for that process tree only:

- hides `/dev/ntsync` (Wine 11's in-process sync asserts under .NET load);
- runs in the user namespace of the prefix's running wineserver, so programs started by separate `sw-wine` commands can debug and read each other (as on Windows), and restarts a wineserver that kept an old screen layout before it starts SOLIDWORKS;
- gives Wine's computer name a hosts entry (otherwise SOLIDWORKS hangs at "Loading registry…");
- swaps in patched private copies of Wine files: `ntdll.dll`, `wininet.dll` (64- and 32-bit), `shell32.dll`, `uxtheme.dll`, `user32.dll`, `kernelbase.dll`, `sechost.dll`, `dwmapi.dll`, `opengl32.dll`, `combase.dll`, `comctl32_v6.dll`, `win32u.so`, `winex11.so` and `wineserver`;
- registers `swfiledlg.dll` (KDE's file dialog for Open, Save As and Export), `swtaskbar.dll` (one taskbar entry per document, Recent list, window placement across displays) and `swopenfolder.exe` (folders open in Dolphin, "Show in Folder" works);
- sets the per-application registry values SOLIDWORKS needs (see [Configuration reference](#configuration-reference)).

The patched copies are generated from *your* Wine's own files on first use and regenerated after a Wine update. Your system's Wine is never modified. [docs/FIXES.md](docs/FIXES.md) explains every fix: what broke, why, and what was changed.

## Common steps for both editions

Every Wine command for a SOLIDWORKS prefix goes through `bin/sw-wine`: `wine`, `winetricks`, `regedit` and `wineserver -k` included. Starting anything in the prefix with plain `wine` skips the fixes, and can start a wineserver that sees `/dev/ntsync`, which breaks later commands.

**1. Install the packages** (Fedora; other distributions need the same set):

```bash
sudo dnf install wine winetricks bubblewrap gcc binutils python3 curl unzip p7zip-plugins cabextract podman kdialog
```

**2. Get this repository and build the Wine additions:**

```bash
git clone https://github.com/ezeren76neptune/solidworks-wine.git ~/solidworks-wine
cd ~/solidworks-wine
tools/build.sh       # the blobs injected into Wine's DLLs (needs gcc, binutils)
tools/build-pe.sh    # swfiledlg.dll, swtaskbar.dll, swplaces.dll, swopenfolder.exe, swmonitors.exe, autoattach.exe, glu32.dll (MinGW in a podman container)
```

**3. Pick a prefix.** The default is `~/solidworks-wine/prefix`. To keep both editions, give each its own and export it before every command of that edition:

```bash
export WINEPREFIX=~/solidworks-wine/prefix            # Makers
export WINEPREFIX=~/solidworks-wine/prefix-standalone # serial number
```

**4. Make the prefix** (about 5 minutes; downloads .NET 4.8, core fonts and MSXML 6 from Microsoft through winetricks):

```bash
install/setup-prefix.sh
```

It reports Windows 11 (the installers refuse Windows 10), fakes the .NET 4.8.1 release number the installer checks, sets native Visual C++ runtimes, GLX instead of EGL, Segoe UI font replacements, no crash dialogs and a WebView2 compatibility setting. Each is explained in the script.

**5. Install WebView2.** Copy `C:\Program Files (x86)\Microsoft\EdgeWebView\Application\<version>` from a Windows PC (tested), or download Microsoft's x64 "Fixed Version" runtime `.cab` (untested, equivalent):

```bash
install/install-webview2.sh /path/to/157.0.4341.42
install/install-webview2.sh Microsoft.WebView2.FixedVersionRuntime.<ver>.x64.cab
```

Then follow Part A or Part B.

## Part A: SOLIDWORKS for Makers

Since December 2026 the Makers platform only accepts **R2027x** ("An update is required … 3DEXPERIENCE R2027x HotFix 0.6"). The Launcher's own update fails under Wine after it has already uninstalled R2026x, so install R2027x fresh as below. If you still have a working R2026x, copy the prefix before letting it update (`cp -a --reflink=always prefix prefix-backup`).

You need: a 3DEXPERIENCE SOLIDWORKS for Makers subscription, your platform ID (the first part of your platform's web address: `https://oi000123456-us1-makers-space…` gives `OI000123456`), and the SOLIDWORKS "bootstrap" media zip (about 27 MB, e.g. `SOLIDWORKS_3DEXP_Desktop.Full-CP0490V6R2027x.HF0.7.Windows64.zip`).

**A1. Get the media zip from the 3DEXPERIENCE Launcher, on Linux.** Only the Launcher can download it, after you sign in on the platform. The Launcher is installed by the media itself, or from `3DEXPERIENCELauncher.msi`; once it is in the prefix it runs as a Windows service and listens on `127.0.0.1:20250`.

1. Start the prefix so the Launcher service runs, and keep it running while you do the next steps:

   ```bash
   bin/sw-wine wine net start 3DEXPERIENCELauncher
   bin/sw-wine wine cmd /c "ping -n 3600 127.0.0.1 >nul" &    # keeps the prefix up for an hour
   ```

2. The platform hides **Install** on Linux ("MS Windows required"). In Firefox, open `about:config` and add two **String** settings so the site sees Windows:

   | Setting | Value |
   |---|---|
   | `general.useragent.override` | `Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:140.0) Gecko/20100101 Firefox/140.0` |
   | `general.platform.override` | `Win32` |

   The user agent alone is not enough: the site also checks the browser's platform.
3. Open your platform in a new tab (Ctrl+Shift+R), sign in, open the compass, click **SOLIDWORKS Design** and press **Install**. The Launcher downloads the zip, then fails to unpack it ("Failed to unzip the media's archive" in its log); that is expected under Wine.
4. Copy the zip out of the prefix, then delete the two Firefox settings again:

   ```bash
   cp prefix/drive_c/ProgramData/DassaultSystemes/3DEXPERIENCELauncher/defaultDataStore/Media/*/win_b64/CODE/*.zip ~/
   ```

The platform may hand out a newer HotFix than the one it asks for (it gave HF0.7 when asking for HF0.6). The install needs an archive list for that exact HotFix: `install/cafs-R2027x-HF0.6.tsv` and `install/cafs-R2027x-HF0.7.tsv` are included. For another one, make the list from the zip's `inst/cafs.data` (it has every archive's name, size and BLAKE3 hash; keep the names in the HF0.7 list) and the package path `V6/<line>/PINPOINT/T<a>PP<b>/` from its `1.txt` (`REL_DELIVERY_PRODUCTLINE`, `REL_DELIVERY_INDEX`, `REL_SUBDELIVERY_INDEX`).

**A2. Install it, in one command:**

```bash
install/install-makers.sh ~/SOLIDWORKS_3DEXP_Desktop.Full-CP0490V6R2027x.HF0.7.Windows64.zip <your platform ID>
```

It reads the release from the zip and runs every step of [INSTALL.md](docs/INSTALL.md) 3 to 8 in order:

1. stages the media in `C:\DSInstall` and patches out an "Internet Explorer 10" check in the installer stubs;
2. downloads the installer archives (about 7.6 GB, resumable) from Dassault's public bucket;
3. writes the installer's answer file (pass `--region eu1` etc. after the platform ID if your address is not `us1`);
4. runs Dassault's installer once. Its window opens: click through it. **It is expected to stop with "SOLIDWORKS Install failed code:1603"**: Wine's MSI can't install the SOLIDWORKS MSI unmodified, and the MSI only exists once this pass has unpacked it from Dassault's checksummed archives, so it can't be patched beforehand;
5. patches the SOLIDWORKS and Visualize MSIs (InstallSpatialIOP off, unzipped with 7z instead; SWRegistration continues on error; feature fixes) and installs them with msiexec. No window, several minutes;
6. runs the installer again. If it says "An incomplete installation has been found", choose **Restart installation**. It finishes with "The installation program has finished installing 3DEXPERIENCE R2027x HotFix 0.7";
7. points the desktop icons, menu entries and `.sldprt`/`.sldasm`/`.slddrw` associations at `bin/sw-wine`.

Each step is also its own script in `install/`; the detailed walkthrough is [docs/INSTALL.md](docs/INSTALL.md).

**A3. First start:**

```bash
bin/sw-wine wine 'C:\users\Public\Desktop\SOLIDWORKS Design.lnk'
```

1. Sign in on the 3DEXPERIENCE page (a WebView2 window). If a grey Wine "username/password" box appears instead, close it **without typing your password** and redo common step 5.
2. Make sure **Tools > Options > System Options > Performance > Enhanced graphics performance** is **off** (otherwise the 3D view stays black, or on NVIDIA sketches don't show). Before the first start you can set it with `bin/sw-wine wine reg add 'HKCU\Software\SolidWorks\SOLIDWORKS 2027\Performance' /v 'Use Performance Pipeline 2020' /t REG_DWORD /d 0 /f`.

## Part B: desktop SOLIDWORKS with a serial number

You need: the serial number (24 characters, `9000…` for a standalone licence; deactivate it on any other computer first), and `SolidWorksSetup_<version>.exe` from the SOLIDWORKS downloads page (your SOLIDWORKS ID must be linked to the licence's company). Use a prefix of its own (common step 3).

**B1. Unpack and start the Installation Manager.** It is a WinZip self-extractor: press **Unzip**. It unpacks to `C:\swdist\SOLIDWORKS_<version>\` and starts `sldim\sldIM.exe`:

```bash
bin/sw-wine wine /path/to/SolidWorksSetup_2026_SP5.2.exe
```

On each start it first installs its own WebView2 (about a minute) and rebuilds its page; wait for that. If it then says **"A Windows reboot is pending"**, clear it (don't use `wineboot -r`):

```bash
bin/sw-wine wine reg delete 'HKLM\System\CurrentControlSet\Control\Session Manager' /v PendingFileRenameOperations /f
```

**B2. Let typing reach its pages.** While the Installation Manager is open, run:

```bash
bin/sw-wine wine tools/build/autoattach.exe &
```

**B3. Serial number and products.** Choose **Install on this computer**, type the serial into the six boxes, **Next**. On the Summary page pick your products (tested: SOLIDWORKS Design, eDrawings, File Utilities) and "Download and install", accept the licence agreement, **Download and Install**. If it crashes right after the download, start `sldim\sldIM.exe` from the download folder and go through the pages again.

**B4. Install SOLIDWORKS itself.** The Installation Manager stops on SOLIDWORKS Design with "Unzip failed" (expected). Press OK, finish it, then:

```bash
install/install-sim-msi.sh "$HOME/Downloads/SOLIDWORKS Downloads/SOLIDWORKS 2026 SP05.2"
install/install-sim-extras.sh "$HOME/Downloads/SOLIDWORKS Downloads/SOLIDWORKS 2026 SP05.2"
install/wpf-fixes.sh
```

`install-sim-msi.sh` asks for the serial with a hidden prompt (or reads `SW_SERIAL`) and never prints it. The MSI log `C:\swtools\solidworks-sim-msi.log` does record it, so don't share that log.

**B5. Launchers, first start and activation:**

```bash
install/fix-desktop-entries.sh
bin/sw-wine wine 'C:\Program Files\SOLIDWORKS Corp\SOLIDWORKS\SLDWORKS.exe'
```

The Product Activation wizard opens: **Automatically over the Internet**, your e-mail, **Next**. Before you wipe or replace the prefix, deactivate with **Help > Licenses > Deactivate**, as on Windows.

The Installation Manager's pages can also be driven from a terminal with `tools/sim-cdp.py`; see [INSTALL-STANDALONE.md step 6](docs/INSTALL-STANDALONE.md#6-optional-drive-the-pages-from-a-terminal).

## Configuration reference

### Environment variables (`bin/sw-wine`)

| Variable | Effect |
|---|---|
| `WINEPREFIX` | Prefix to use (default `<repo>/prefix`) |
| `SW_GPU=nvidia` | 3D view on the NVIDIA GPU of a hybrid laptop (PRIME render offload). Close everything with `bin/sw-wine wineserver -k` before switching modes |
| `SW_FILEDLG=wine` | Wine's own Open/Save dialogs instead of KDE's |
| `SW_TASKBAR=wine` | No per-document taskbar entries |
| `SW_FAST=0` | Without the speed-ups for SOLIDWORKS' window checks and pictures ([FIXES.md](docs/FIXES.md#speed)) |
| `SW_PAGES=0` | Without the memory savings: every process keeps its own copy of the big program files ([FIXES.md](docs/FIXES.md#memory)) |
| `SW_STAT=<prefix>` | Count and time wineserver requests into `<prefix>.<pid>`; read them with `tools/perf/swperf.py calls`. Also read from `~/.config/sw-wine/stat`, for a start from the desktop icon |
| `SW_GUARD=0` | A fault or X11 error ends SOLIDWORKS as before, instead of only the command ([FIXES.md](docs/FIXES.md#crashes-only-the-command-fails)) |
| `SW_SYNC=ntsync` | Leave `/dev/ntsync` visible (experimental); takes effect when the prefix's wineserver starts |
| `SW_WINE_PE` | Wine's `x86_64-windows` folder, if not found automatically |
| `SW_WV2_EXTRA` | Extra WebView2 arguments, e.g. `--remote-debugging-port=9222` for `tools/sim-cdp.py` |

Add folders to Wine's file dialog with lines like `CAD=~/Documents/CAD` in `~/.config/sw-wine/places`.

### Registry settings

Set once by `install/setup-prefix.sh`:

| Key | Value | Why |
|---|---|---|
| `HKCU\Software\Wine\DllOverrides` | Visual C++ 2012/2015+ DLLs = `native,builtin` | Wine's stubs lack version resources and `GetProcessorCount` |
| `HKCU\Software\Wine\X11 Driver` | `UseEGL=N` | With EGL the viewport stayed black or hung |
| `HKLM\Software\Microsoft\NET Framework Setup\NDP\v4\Full` (and Wow6432Node) | `Release=533320` | The installer wants 4.8.1; 4.8 runs everything |
| `HKCU\Software\Wine\Fonts\Replacements` | Segoe UI family = Noto Sans / DejaVu Sans | Missing-font prompts and boxes |
| `HKCU\...\Policies\Explorer` | `NoRecentDocsHistory=1` | Wine litters `.lnk` files next to documents |
| `HKCU\Software\Wine\WineDbg` | `ShowCrashDialog=0` | Helpers crash-probe a lot |
| `HKCU\Software\Wine\AppDefaults\msedgewebview2.exe` | `Version=win7` | The WebView2 sign-in page only started with this |

Set by hand in SOLIDWORKS (or the registry):

| Key | Value | Why |
|---|---|---|
| `HKCU\Software\SolidWorks\SOLIDWORKS <year>\Performance` (2026, 2027) | `Use Performance Pipeline 2020=0` ("Enhanced graphics performance" off) | Black view on Intel; no sketches on NVIDIA |

Kept in place by `bin/sw-wine` on every start:

| Key | Value | Why |
|---|---|---|
| `HKLM\Software\Policies\Microsoft\Edge\WebView2\AdditionalBrowserArguments` | `--no-sandbox --disable-gpu --disable-gpu-compositing` | WebView2's GPU process and sandbox don't work under Wine |
| `HKCU\Software\Wine\AppDefaults\sldworks.exe\OpenGL` | `DisabledExtensions=GL_KTX_buffer_region` | Dimension and box drags left copies behind |
| `HKCU\Software\Wine\AppDefaults\sldworks.exe\X11 Driver` | `EmulateModeset` removed (only a fallback if the fbsurface patch does not fit) | It froze stale display modes after unplugging a display |
| File-dialog, folder and shell CLSIDs | point at `swfiledlg.dll` / `swopenfolder.exe` | KDE dialog, Dolphin for folders |

`install/wpf-fixes.sh` (run it for either edition; `install-makers.sh` does not) sets `HKCU\Software\Microsoft\Avalon.Graphics\DisableHWAcceleration=1` so eDrawings' WPF window is not black.

### Graphics: OpenGL, DXVK and VKD3D

- SOLIDWORKS' 3D view is OpenGL, through Wine's GLX path. Nothing extra is installed.
- Direct3D is only used by the embedded web panels (task pane, sign-in) and WPF (eDrawings). Wine's built-in DXVK handles it. VKD3D (Direct3D 12) is not used.
- `SW_GPU=nvidia` sets `__NV_PRIME_RENDER_OFFLOAD=1` and `__GLX_VENDOR_LIBRARY_NAME=nvidia`, and keeps DXVK on the integrated GPU with `DXVK_FILTER_DEVICE_NAME=Intel` or `AMD` (detected from `/sys/class/drm`): with DXVK on NVIDIA too, opening a part hung. The patched `opengl32.dll` retries SOLIDWORKS' NVIDIA-only pixel-format request without accumulation buffers and keeps front-buffer drawing (hover highlight) visible.

## After a Wine update

The patchers look for exact byte patterns in Wine's files. After a distribution Wine update:

1. Close SOLIDWORKS and run `bin/sw-wine wineserver -k`. A running wineserver keeps the DLL files it saw when it started, so new patched copies only take effect after a restart.
2. Start SOLIDWORKS from a terminal and read the wrapper's output. A patcher that no longer fits says "not found" or "unexpected …", and that fix is skipped (for `ntdll` the wrapper stops; NVIDIA mode falls back to the integrated GPU with a notification).
3. If a UI behaviour regressed (for example PropertyManager OK buttons stop working), run each `tools/patch-*.py` by hand against the new system file into a scratch folder to see which one failed, then port it. [FIXES.md](docs/FIXES.md#how-the-patched-files-are-made) explains how the patchers work.

Example: the Wine 11.21 → 11.22 update moved code in `win32u.so`; `patch-win32u.py` had to put its stub in the code segment's tail instead of after `.plt`.

## Known issues

- **Makers updates:** the Launcher's in-place update fails under Wine (it can't unpack the media); install the new release fresh (Part A).
- **Enhanced graphics performance** must stay off.
- **Proton** 11.0 crashes the Makers launcher at start.
- The full install chain has not been re-run from a blank prefix with only these scripts.
- NVIDIA mode has not been tested with the serial-number install.
- After a crash, one start reported "no license"; `bin/sw-wine wineserver -k` and starting again fixed it.
- `wineserver -w` never returns once the 3DEXPERIENCE Launcher service has run: use `-k`.
- A taskbar preview can be black for an entry that comes back after it was picked.
- More symptoms and fixes: [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md).

## Uninstall

```bash
bin/sw-wine wineserver -k
rm -rf "$WINEPREFIX" ~/solidworks-wine/tools/build ~/.cache/sw-wine
```

Deactivate a serial licence first. Then delete the Wine-made launchers: the SOLIDWORKS `.desktop` files on your desktop, `~/.local/share/applications/wine/Programs/*SOLIDWORKS*` and `~/.local/share/applications/wine-extension-sld*.desktop`.

## Repository layout

| Path | What |
|---|---|
| `bin/sw-wine` | the wrapper every Wine command for a SOLIDWORKS prefix goes through |
| `install/` | prefix setup, WebView2, media staging, archive download and list, answer-file generator, MSI fixes and installs; `install-sim-*.sh` and `wpf-fixes.sh` for the serial-number install |
| `tools/` | the Wine additions (C sources, PE/ELF patchers), Windows-side helpers, KWin display script, MSI tools, tests; `autoattach.c` and `sim-cdp.py` for the Installation Manager |
| `docs/` | detailed install guides (Makers, serial number), explanation of every fix, troubleshooting |

## Credits

- Denis Bonnenfant's patch for [Wine bug 27403](https://bugs.winehq.org/show_bug.cgi?id=27403) (`WM_CAPTURECHANGED`), applied here in binary form.
- [cryinkfly's SOLIDWORKS-on-Linux project](https://codeberg.org/cryinkfly/SolidWorks-on-Linux) and the WineHQ AppDB reports, for earlier groundwork on SOLIDWORKS under Wine.
- The Wine project. `tools/ntdll_add.c` mirrors parts of Wine's `dlls/ntdll/loader.c`.

## License

LGPL-2.1-or-later (see [LICENSE](LICENSE)), the same as Wine, because parts are derived from Wine's code.
