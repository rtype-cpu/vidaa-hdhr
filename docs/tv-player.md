# How the TV's own player handles Live TV HDHR

What has been learned, on the Hisense 100U7 (MT9655 family, firmware V02.09.50U.Q0311), about how the
TV's own media player treats the relay's stream, in the "TV's own player" picture modes. Gathered on
2026-12-01 to break the picture-quality question down.

**Known** = measured or logged on the TV. **Think** = fits the evidence but not proven.
**Unknown** = looked for and not found.

## How the stream gets in

| # | Fact | Status | Evidence |
|---|---|---|---|
| 1 | The TV's player plays the relay's trimmed stream (one picture, one sound track) given to it as `video/mpeg` | Known | Used daily in the TV's-own-player modes |
| 2 | It does not freeze on the untrimmed stream either | Known | An earlier claim that it froze came from faulty testing |
| 3 | Every web route tried gets the same "media file" treatment: A/V object with a file, A/V object with HLS, `<video>` with HLS, `<video>` with a plain TS | Known | All loaded category 188 `MM_4K2K_I_PI_Seamless` |
| 4 | The broadcast route (`video/broadcast` `createChannelObject`, IPTV) and Media Source Extensions do not work on this firmware | Known | The channel object came back null; MSE took data but never played |
| 5 | The player gets nothing but the address and works everything else out from the stream | Think | No route accepted extra hints; `MM_TYPE=NETFLIX` was accepted and changed nothing |

## Picture categories

| # | Fact | Status | Evidence |
|---|---|---|---|
| 6 | The TV has 215 picture categories ("input types"), each choosing a preset for 357 processing blocks | Known | `/vendormodel/pq/Main.bin` with `Main_Text.bin` |
| 7 | `echo FORCE_SRC_IDX=<n> > /proc/utopia_mdb/pq` forces any category; `FORCE_SRC_IDX=RESET` gives the choice back | Known | The chip's `[Load PQ] ... Source index=N` line (DebugLevel=MADI) matched every forced value |
| 8 | The TV reads the category only when a channel starts; forcing one mid-play does nothing until the next start | Known | Forced 168, then 105, during play: no new load logged |
| 9 | The relay's force arrives about 1.2 s before the TV loads the category, so it applies from the first picture | Known | Timed log after a channel key: reset +0.7 s, force +2.4 s, TV loads +3.6 s |
| 10 | Left alone, the TV picks 188 (film detection on), which combs ordinary interlaced video | Known | Logged; combing cured by forcing 168 |
| 11 | On HD, 168 `DTV_FHD_I_DS` looks better than the exact match 126 `DTV_1080i_50hz_H264`, which still looks fine | Known | Viewing, channel 30 |
| 12 | On SD, every SD category (576i / 576p, MPEG-2 / H.264) looks unprocessed; 168 looks best | Known | Viewing, channel 2, every category stepped through with Green |
| 13 | The deinterlacer and film-detection presets are identical in 105, 120, 126, 168 and 180 | Known | Table comparison (`pq_table.py`, panel 2) |
| 14 | The SD categories differ from 168 only in later blocks: SD-band sharpening (VIP_Peaking SD), anti-PAL filters (AntiPAL_filter, AI_Antipal PAL_2), mosquito-noise reduction (SPF_NMR on), edge enhancer SDtoHD (168: 4Kto4K), colour-edge CTI SD mid (168: HD high), dynamic-scaling filters C8/C9 (168: C10/C11), driver profile SD_new (168: 1080i_DIPF2_DTV_V2) | Known | Table comparison |
| 15 | 168 and 180 `NetWork_FHD_I_DS` differ from 188 mainly in film detection (off and on) | Known | Table comparison, earlier |

## The picture's path inside the player (SD channel)

| # | Fact | Status | Evidence |
|---|---|---|---|
| 16 | The decoder gives the broadcast's own size: 720x576 interlaced, 25 a second (HD: 1920x1088) | Known | Scaler log (DebugLevel=HVSP) |
| 17 | It is captured at that size, with no shrinking before deinterlacing | Known | Scaler log: 576 to 576, 720 to 720 |
| 18 | The player uses dynamic scaling (DS), its way of resizing on the fly | Known | "HVSP DS" lines in the log |
| 19 | The TV's AI upscaler is on for SD: 720x576 in, 2160x1728 out (3x), before the main scaler | Known | Log (DebugLevel=AISR): `AI SR input H:720, V:576, output H:2160, V:1728, Forcebypass:0` |
| 20 | The main scaler then enlarges 2160x1728 to 3840x2160 (1.78x wide, 1.25x tall), and chooses its filters for that | Known | Log: `HRatio:1777, VRatio:1250`; "Resolution is Changed! PreCropV:576, CropV:1728" about eight frames in |
| 21 | On HD the AI upscaler does the whole enlargement: 1920x1080 in, 3840x2160 out (2x); the main scaler then works 1:1 | Known | Log on channel 5: `AI SR input H:1920, V:1080, output H:3840, V:2160`; scaler `HRatio:1000, VRatio:1000` |
| 22 | The order is decode, deinterlace, AI upscale, main scale, then clean-up and sharpening | Think (strong) | The scaling steps are logged; the AI upscaler is given 576 (SD) or 1080 (HD) lines, whole frames rather than 288- or 540-line fields, so deinterlacing comes before it |
| 23 | The clean-up and sharpening blocks work on the enlarged 4K picture | Think | They follow the scaler in this chip family; the tables name their settings "SDtoHD" and "4Kto4K"; fits the results |
| 24 | The SD categories look wrong because their settings are tuned for SD-sized detail, not an AI-upscaled 4K picture | Think | Fits 12, 14 and 19; not proven |

## Switches that changed nothing visible

All are the maker's debug switches in `/proc/utopia_mdb/pq` (`echo help > /proc/utopia_mdb/pq` lists
them in the kernel log). Each was tried on channel 2 with a channel restart.

| # | Fact | Status | Evidence |
|---|---|---|---|
| 25 | `PQ_DS=BYPASS_MMDS` changes nothing | Known | Log identical to normal |
| 26 | `PQ_DS=BYPASS_HVSP` stops the 2160x1728 re-description (the scaler keeps 5.33x / 3.75x), but the picture looked the same | Known | Log and viewing |
| 27 | `PQ_DS=BYPASS_AISRHVSP` stops the AI upscaler's set-up step (no "AI SR input" line), but the picture looked the same | Known | Log and viewing |
| 28 | Whether that bypass really stops the AI upscaling, or the hardware keeps its last set-up | Unknown | The log cannot tell these apart |
| 29 | `AISR_LEVEL=LV4`, `AISR_LEVEL=OFF` and `AIPQ=OFF` do not stop the AI upscaler and made no visible difference | Known | It still logged 720x576 to 2160x1728 |
| 30 | `AISR_LEVEL`'s value before the tests | Unknown | No way to read it was found; a TV restart restores it |
| 31 | `MMDS_Force_Frame=0..3` (frame counts 0, 1, 5, 9 for the player's DS path) exists | Known that it exists; not tried | Help text |

## More of the player's path, from the scaler's own log

`echo DebugLevel=0x183 > /proc/utopia_mdb/xc` (and `DebugLevel=0` to stop) while a channel starts.

| # | Fact | Status | Evidence |
|---|---|---|---|
| 38 | The decoder reports the broadcast's shape: SD 720x576 interlaced, sample aspect 64:45, picture 16:9; HD 1920x1088 interlaced, 1:1, 16:9 | Known | `capture fmt ... interlace 1 SarWidth 64 SarHeight 45 ... AspectWidth 16 AspectHeight 9` |
| 39 | The player books a 4K decoding resource and runs the decoder-to-scaler hand-over at 3840x2160, whatever the channel | Known | `acquire decode resource {3840 2160 25000}`, `set fmt 3840 2160`, MVOP `vde = 2160` |
| 40 | Dynamic scaling works as a 4K "box" with the real picture cropped out of it: capture window 3840x2160, crop 720x576 (HD 1920x1080), shown 3840x2160 | Known | `CapWin w: 3840 h: 2160`, `CropWin w: 720 h: 576`, `[DS] u16VBox_Htotal:3840 u16VBox_Vtotal:2160` |
| 41 | The scaler is told the picture is interlaced | Known | `HMirror/VMirror/Interlace/Hdup = 0/0/1/0` |
| 42 | The scaler's input type stays "media" (source 34, picture source 9) whatever category is forced; forcing a category changes only the table number | Known | `PQSetSource:Input src=34`, `PQ src=9` with category 105 and 126 forced |
| 43 | The AI upscaler's strength is chosen from that media input type and the picture size (level 15 for 720x576) | Known | `_MDrv_PQ_AISRLevel_Remaping: u16HSize=720, u16VSize=576, u16AisrLevel: 15, ... _enInputSourceType=9` |
| 44 | Motion smoothing (MEMC) is on, level 3, in the player path | Known | `Set memc level:3`, `MEMC enable!` |
| 45 | The tuner path would tell the scaler a DTV input type instead of media, and that drives rules beyond the category (AI upscaler level, and likely others) | Think | Facts 42 and 43; the tuner path not observed |

## The TV's own tuner, for comparison

There is no aerial at the TV, so the tuner path has not been observed.

| # | Fact | Status | Evidence |
|---|---|---|---|
| 32 | The tuner path uses the DTV categories (105, 126 ...) | Think | Their names; never seen in use |
| 33 | The tuner path sets up something more that the player path does not, and a stream cannot ask for it | Think | The DTV categories are presumably right there and are wrong here; the scaler's input type (fact 42) is one concrete difference; unverified |
| 34 | That something is a fixed (non-dynamic) scaling set-up | Think, now weaker | Bypassing the dynamic-scaling rules did not help |

## The channels here

| # | Fact | Status | Evidence |
|---|---|---|---|
| 35 | All the HD channels here are H.264 1920x1080 (coded 1920x1088), interlaced, 25 a second; no 720p, 1080p or HEVC | Known | A few seconds of each read from the HDHomeRun, once (sequence headers) |
| 36 | Some broadcasters code both fields in one frame (MBAFF), the rest each field as its own picture; both kinds are among the HD channels | Known | The same read |
| 37 | SD channels are 720x576, 25 a second: MPEG-2 interlaced on some, H.264 coded for interlacing (some MBAFF) on the rest, with the odd one at 640x576 or progressive only | Known | Sequence headers read from the HDHomeRun, once |

## The TV's software: where the tuner path lives (research, 2026-12-01)

Read from copies of the TV's libraries and services (text and symbol names only; nothing changed on the
TV). The firmware is MediaTek's MT9655 platform with Hisense's TV middleware on top (named "kilby",
"vamp", "tisto" inside).

| # | Fact | Status | Evidence |
|---|---|---|---|
| 46 | Broadcast TV is run by the service `tvmain` (`/usr/local/bin/tvmain`, about 28 MB), which is running all the time | Known | Process list; `start-tvmain.sh` |
| 47 | The web page's media player is a different service: `mi_daemon_sys` with MediaTek's media libraries (`libmmsdk`, `libmmp`), which connects its picture as "storage" | Known | Process libraries; `mik.ko` logs "Set STORAGE SRC", "input source type is storage" |
| 48 | Both end in the same chip layer (MI / DMS / scaler); what differs is the input type they connect with and who sets the picture up | Think (strong) | Both load `libmi`; the scaler log names the input type (fact 42) |
| 49 | The TV can record broadcasts to USB ("HDR", hard-disk recorder): plain `.ts` files named `<channel>-<freq>MHz-<date>-<time>.ts` with `.info` metadata and a database, played back by `tvmain` (`HDR_PLAYBACK_START`) | Known that the code is there | `tvmain` strings; the system UI has `pvr` and `pvr-media` apps that call `kilby.sl2.hdr.player.play` with a file's path |
| 50 | A recording played back goes through the broadcast path, not the media player | Think | It is played by `tvmain`'s recorder module, the same service as live TV; not observed |
| 51 | `tvmain` has a network client for "multiroom": playing another TV's live channel or recording over the network (`playerPlayMultiroom`, `HDRNETCLIENT`, an `http://` address) | Known that the code is there | `tvmain` strings and symbols |
| 52 | `tvmain` has DVB-IPTV code (`IPTVSCAN`, "IPTV %sabled", `DVB-IPTV.png`) that is switched off on this TV | Known that the code is there; Think that it is off | Strings; the browser's IPTV channel object returned null earlier |
| 53 | The recorder module also has MediaTek's push-mode player for recordings (`IMtkPb_Pvr_Ctrl_SetURL`, `_GetBuffer`, `_SendData`), run inside the broadcast service | Known that it exists | `libmediatek_tv_cmpb_pvr.so` strings: "run in dtv_svc process" |

| 54 | The broadcast service is Loewe's TV software ("KILBY", "sl200" project, Loewe logo checks) adapted by Hisense; its multiroom feature is Loewe's "DR+" streaming | Known | `tvmain` strings: "KILBY. DR+", "Video DR+", "such as Loewe TV" |
| 55 | `tvmain` contains its own UPnP/DLNA control point that finds media servers on the network, browses them and maps them as volumes | Known that the code is there | `controlpoint/src/cp_browser.cpp`, "Start UPNP DMC", `DLNA_RESOURCE_TYPE_VIDEO`, "Unknown upnp device" |
| 56 | Streams found on another TV's server are added to the local recordings database ("DR+ database") and played by the recorder playback, by UUID and start position | Known that the code is there; Think about how a server is recognised | "Remote streams ... will be added to DR+ database", `playerPlayMultiroom` "UUID source / position source" |
| 57 | Recordings are not plain `.ts` files: each is a folder with `REC<n>` plus `.idx`, `.suoyin` (index), `.xinxi` (information), `.auth`, `.lic`, `.pin`, `.uri`, `.cip`, `.rc`, tied to the TV's network MAC address ("not same Television") | Known that the code is there | `tvmain` strings; the `name-freqMHz-date-time.ts` form belongs to a separate raw stream recorder |
| 58 | The TV publishes its own recordings over UPnP only from an internal disk, which this TV does not have | Known | "UPNP publishing only for streams residing on internal disk!" |

| 59 | A UPnP media server on the home network is found by `tvmain` within a second, added as a content-directory server, and registered as a network volume (`DLN1://uuid:...`) that the recorder module ("hdr-biz") hears about | Known | Test server (`tools/upnp_test_server.py`), 2026-12-01: `addServer() ... Succeed to create content Directory Server`, `hdr-biz ... got reggie vol event` |
| 60 | Being found is not enough for DR+: neither a plain server nor one describing itself as a Loewe TV was browsed or added to the recordings ("DR+ database") by itself; both were handled identically | Known | Same test; no "Remote streams" or DR+ lines; only `GetSystemUpdateID` was asked, no `Browse` |
| 61 | The HDHomeRun itself is also a DLNA media server, already listed by the TV ("HDHomeRun DMS") | Known | TV log |
| 62 | Items opened from such a server in the TV's media browser are played by the media service (`mediamain`, Hisense's local media player), whatever their UPnP class, including `object.item.folderItem.video.pvr`; `tvmain` never opens the stream | Known | Test 2026-12-01: "Test 3 pvr" and "Test 1 videoItem" both played and looked good; the stream address appears only in `mediamain` (and `biz`, which lists the items) |
| 63 | The TV's media app lists the HDHomeRun but shows nothing in it because the TV always asks for its listing sorted by title (`SortCriteria` `+dc:title`, in `libLinux_dlna.so`) and the HDHomeRun refuses any sort with UPnP error 709 ("unsupported or invalid sort criteria", HTTP 500); the TV does not retry without it. Unsorted, the HDHomeRun answers with "Favorites" and "Channels" (every channel as a `videoBroadcast` item) | Known | TV log: `Post action not success!, code = 500`, `Browse Action fail`; the same request from the PC with and without a sort order |
| 64 | The TV's media app (cast to its DLNA renderer, or opened from its media browser) and the web page's player set the same SD channel up differently. Media app: dynamic-scaling box 1920x1080 (decoder hand-over 1080 lines), and the TV picks category 147 `MM_FHD_I_DS`. Web page: box 3840x2160 (hand-over 2160 lines, the scaler in its 4K 120 Hz "2P" timing), and the TV picks 188 `MM_4K2K_I_PI_Seamless` | Known | Side-by-side captures, channel 2, 2026-12-01: `[DS] u16VBox_Htotal:1920 u16VBox_Vtotal:1080` against `3840/2160`; `Source index=147` against `188` |
| 65 | 147 and 188 share the deinterlacer and film-detection presets; 147 is tuned for an enlarged picture (adaptive "MM_4K" sharpening, black-level extension on, `1080i_DIPF2_MM_offucdi` driver profile), 188 uses fixed "HD" sharpening bands and no black-level extension | Known | Table comparison |
| 66 | The web page's player prepares every stream for 4K, as a streaming app would for resolution changes ("Seamless"), and that, not the stream, is why Live TV HDHR's own-player picture differs from the media app's | Think (strong) | Facts 64, 65; the relay only drops packets; the cast of the HDHomeRun's own stream looked good to the user |
| 67 | In Live TV HDHR (the web page's 4K box), forcing 147 `MM_FHD_I_DS` looks worse than 168 `DTV_FHD_I_DS` on SD; so the media app's good picture does not come from its category alone | Known | Viewing, channel 2, Green 6 against 7 |
| 68 | On SD, the media app's picture (cast, 1080 box, category 147) looks better than Live TV HDHR's best own-player setting (4K box, category 168) | Known | Viewing, channel 2, back to back |
| 69 | Both players are the same media service (`mediamain`). The web page comes in as app "HBBTV" (app type 3, player type 0, media type 0) through its streaming player, which sets the screen resolution to 3840x2160; the TV's media app comes in as "LocalMedia" (app type 6, player type 1, media type 1, video play mode 7) through its local-media player | Known | Services' log, side-by-side captures |
| 70 | The system UI's media app creates its player with `modeljs.invoke("kilby.action.media.create.player", [id, "LocalMedia", type])`; `modeljs` is not offered to ordinary pages such as Live TV HDHR. What a page does get: `Hisense_Get...` information functions, `Hisense{log, VirtualKeyBoard}`, `vowOS{service, tvinfo, store}`, `opera_omi{addPlatformEventListener, sendPlatformMessage}`, `vowOSContext`, and the HbbTV/OIPF objects (`oipfObjectFactory` with `createVideoMpegObject`, `createVideoBroadcastObject`, `createMediaSwitcher`, ...) | Known | Report from Live TV HDHR's page, 2026-12-01 |
| 71 | `vowOS.service`, offered to pages, is a client for the TV's local Node.js service "phoenix" (`http://localhost:9009/service/<name>`, `wss://localhost:9888`), whose services are script folders in `/APPS/pkgs/tv.vidaa.jsservice.basic/current/services` (`hiutils`, `tvinfo`, `ipchandler`, `fetcher`, and the launcher's own `vidaa_app_launcher`). Calls need no identifier from the TV itself | Known | Page report; `serviceList.json`; `hiutils getOSVersion` answered "U09.50" |
| 72 | `tvinfo` can read and set a fixed list of model keys and send app-to-app ("APM") messages as text. The system UI's media-player service plays a stream as "LocalMedia" on a `playMedia` message on its "launcher" channel, but a `playMedia` message sent through `tvinfo` was delivered to the launcher ("launcher handled event") and nothing played | Known | Test 2026-12-01; the listener is lazy-loaded and probably only takes messages from the launcher itself |
| 73 | The kilby model calls the media app uses (`kilby.action.media.create.player`, prepare with `VideoPlayMode` 7) go through the model libraries (`libmodel-api.so`, `libmodel-rpc-client.so`) that native programs can load too; a native program on the TV (the relay, running as root) could in principle create a "LocalMedia" player itself | Think | Library names and the system UI's calls; not tried |
| 74 | A separate Node process, run with phoenix's own binary and library path, can use phoenix's model add-on (`services/tvinfo/build/Release/tvinfo.node`): `init(["<key>/r", "<action key>/x", ...])`, `get(type, key)`, `set("action", key, [args])`. The add-on does not limit the keys to tvinfo's own list | Known | `tools/model_probe.js`: read the software version; invoked media actions |
| 75 | With it, a program of our own can create and drive the TV's media player exactly as the system UI's media app does: `kilby.action.media.create.player` `[reqId, "LocalMedia", "0"]`, then `player.prepare` `[pid, resId, "LocalMedia", url, "1", "0", {"VideoPlayMode":7, ...}]`, `player.start` `[pid, resId, "LocalMedia", "0"]`, `player.stop`, `destroy.player` `[pid, "LocalMedia"]`. The media service treats it as the media app (app type 6, local-media player, video play mode 7). The new player's id is `0x10010000` plus the player number in the media service's log (`createPlayer() plid=...`); "start" only takes once the player is prepared | Known | Test 2026-12-01: channel 2 played; states 1 to 4 (prepared, starting, playing) |
| 76 | That player's picture shows behind a see-through web page in front (the Live TV HDHR tile showing a test page), and looks good; behind the home screen only its sound is heard | Known | Viewing, 2026-12-01 |
| 77 | Built in as the picture mode "TV's media player" (relay `/mp/play`, `/mp/stop`, `/mp/state`; `relay/media-helper.js` run with phoenix's Node.js). Banner, list, guide and settings show over the picture | Known | Viewing, 2026-12-01 |
| 78 | That player, made for files, starts a live channel with almost nothing in hand and then underflows again and again ("Buffering", `HUI_StreamInjectPause`, the sound pausing several times a second) until it has built slack, about ten seconds on HD. Holding the first 2.5 s back and handing them over at once stops it; 1.5 s was not always enough | Known | Sound pauses counted over 8 s on channel 5: no hold 67, 1.5 s 31 or 2, 2.5 s 1 to 3, 3 s 1; in Live TV HDHR with 2.5 s, 0 |
| 79 | Requests to the media service must not overlap: quick channel changes that each created a player made it lose track ("invalid parme", no id given back) and left players nobody could remove; one request at a time, always towards the latest, fixed it (player count steady) | Known | Test with three quick channel-up presses |
| 80 | Some multiplexes (channel 8) do not start when played straight from the HDHomeRun ("Can't typefind stream", 0x200D) but do through the relay, which passes one programme only | Known | Test 2026-12-01 |

The TV's logging level can be raised with its own `/usr/local/bin/log.on` (and put back with `log.off`);
the services then write to `/var/log/log.txt`.

Three possible routes into the broadcast path follow from this, none tried yet:

1. **A recording**: a `.ts` file with a matching `.info` on USB, played by the TV's own recordings
   app. Needs the `.info` and database format (no real recording to copy, since there is no aerial).
2. **Multiroom (DR+)**: `tvmain` as a client of another "TV" on the network. The client side is a UPnP/DLNA
   control point (facts 55, 56), so the server to imitate is a UPnP media server; what is still unknown is
   what marks a server's items as DR+ streams (likely the item class `object.item.folderItem.video.pvr`
   and Loewe-specific details), and whether this firmware still does it. Test: a small UPnP media server on
   the home network offering one channel as such an item, then watching `tvmain`'s log and the TV's
   recordings list. Tried for discovery (facts 59, 60): found and mounted, but not taken as DR+. Next would
   be finding, in `tvmain`'s code, what it checks before adding remote streams, or opening the test
   server in the TV's own media browser to see which player its items go to (done: the media player,
   fact 62). What is left is finding, in `tvmain`'s code, what it checks before adding remote streams.
3. **DVB-IPTV**: switched off; needs the setting that turns it on, if there is one.

## What it means in practice

On this TV `DTV_FHD_I_DS` (168) is the best category for SD and HD alike; the "TV's own player and
picture processing" mode uses it for every interlaced channel. The "matched to each channel" mode is kept
for comparing categories (Green steps through them, Blue twice shows what was chosen), since other TVs
or broadcasts may behave differently.

## Open questions

- What the tuner path sets up that the player path does not (needs an aerial at the TV to observe).
- Whether `BYPASS_AISRHVSP` really stops the AI upscaling (needs a way to see the picture's size after it).
- Whether `MMDS_Force_Frame` (more frames for the player's path) changes deinterlacing quality.
- Switches found in the scaler's help (`echo help > /proc/utopia_mdb/xc`), not yet tried, all needing eyes:
  `AISR=OFF` (the AI upscaler itself), `AISRSwitchLevel=AUTO/GOP/XC/NONE`, and
  `MEMC=OFF/LOW/MID/HIGH` (motion smoothing).
- Tried 2026-12-01: `AISR_DEMO=ON x=0 y=0 w=1920 h=2160` (the maker's split-screen demonstration of the
  AI upscaler, left half different) on SD channels 2 and 3, before and after a channel restart: no
  difference between the halves could be seen (perhaps slightly worse on the left on channel 2, not
  repeatable). The TV logs nothing for it, so whether it worked in this path is unknown. Off again
  with `AISR_DEMO=OFF`.
