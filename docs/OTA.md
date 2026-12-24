# Online update from GitHub Releases (OTA over WLAN)

Firmware 20261224v01 (`main/firmware/rtcore/ota.c`, the TLS / file-system / date layer in `rtcore/wlan_inc.c`, MENU in
`app/menu.c`). The radio itself reads the release list of the public repository `sq6emm/open705`, lets the operator pick a
release, downloads that release's package over the WLAN station, checks it and hands it to the open705 bootloader, which installs
it exactly as it installs a `\recovery.dat` copied by hand.

Status: **emulator-verified only** (suite `fw-ota`, below). The TLS part runs inside the CC3120 and has never run on the radio:
see "Hardware test" at the end.

## Owner decisions (2026-12-17, 2026-12-24)

- The update runs **in the radio** over WLAN (CC3120), not as a PC tool.
- The package variant is selectable; the **default is the package without the bootloader** (`_UPD.dat`, package B); the
  `_UPD_WITH_BLxx.dat` package only on an explicit choice, with a warning.
- **No GitHub token** of any kind: unauthenticated requests only (the repository is public since 2026-12-24).
- The radio's **region** (family E / J of the bootloader that started it, docs/REGIONS.md) picks the packages; the other family's
  packages are never offered. An unknown family offers nothing.
- The install path is the bootloader's own recovery path: `\recovery.dat` + `\OPEN705\CMD.TXT`. **No application code runs from
  the SD card**: the card only carries the package the bootloader verifies and installs (as with POWER held 10 s).

## What happens

1. **Check for releases** (`otacheck=1`, console `ota check`): one HTTPS request
   `GET https://api.github.com/repos/sq6emm/open705/releases?per_page=10` with `User-Agent: open705/<fw>`,
   `Accept: application/vnd.github+json`, `X-GitHub-Api-Version: 2022-11-28`, `Accept-Encoding: identity`, `Connection: close`
   and no `Authorization` header. GitHub answers ~27 kB of JSON per release, chunked. The radio parses it as it arrives (a byte-wise
   tokenizer with bounded buffers: strings cut at 95 characters, 12 levels): per release `tag_name`, `published_at`, `prerelease`,
   `draft` (drafts dropped), and of the assets `name`, `size`, `digest` - only these names count:

   | Family E (export) | Family J (Japan) | Meaning |
   |---|---|---|
   | `OPEN705_<fw>_UPD.dat` | `OPEN705_<fw>_JA_UPD.dat` | package B, the update (default) |
   | `OPEN705_<fw>_UPD_WITH_BL<xy>.dat` | `OPEN705_<fw>_JA_UPD_WITH_BL<xy>.dat` | package B that may also rewrite the bootloader |
   | `OPEN705_BOOTLOADER_<x.y>_<id>.bin` | `OPEN705_BOOTLOADER_<x.y>_<id>_JA.bin` | not downloaded: its name gives the bootloader build id |
   | `*.sha256` | `*.sha256` | the release's checksum file |

   Package A (`_EU.dat` / `_JA.dat`, for a stock ICOM radio) is never offered. A release without this family's update package is
   listed as "no package for this radio" and cannot be installed. The bootloader variant is offered only when the release also
   carries this family's `OPEN705_BOOTLOADER_*.bin` with the same `x.y` (its build id is the installer's token, step 3).
   Compared with the running firmware (`YYYYMMDDvNN` order): installed / newer / older; pre-releases (the `nightly`) are shown and
   marked. A downgrade is allowed, with a warning.
2. **Pick, Package, Install** (`otapick=<n>`, `otavar=upd|bl`, `otaget=1`; console `ota get <tag> [bl]`). Preconditions (checked
   again before the staging): the family known, the WLAN station up, the UTC known (certificate dates), the SD card mounted with
   room (the FAT's cached free count - never a FAT scan), no `\OPEN705\CMD.TXT` waiting, not transmitting, and a supply (DC jack or
   USB) or the pack at >= 50 % and not LOW BATTERY (`power.c power_ota_ok`). While the job runs the transmitter refuses ARM and PTT
   (`tx.c`, "a firmware update is running").
   - The release's `.sha256` file: `GET https://github.com/sq6emm/open705/releases/download/<tag>/<name>` -> 302 -> a signed URL on
     `release-assets.githubusercontent.com` -> the file. The line whose last path part is the package's name gives the SHA-256. If the
     API gave a `digest` for the package, both must agree, else refused before any download.
   - The package the same way, streamed into `\OPEN705\OTA.PRT` (8 kB card writes), its SHA-256 computed on the way. A lost
     connection / 20 s without data is resumed with `Range: bytes=<received>-` (`206` with the matching `Content-Range`; a `200`
     instead = the file and the hash from byte 0 again), up to 5 times. Redirects: at most 4, only to `github.com`,
     `api.github.com` or `<name>.githubusercontent.com`, https only, no port; anything else is refused.
   - Then the size (the API's `size`) and the SHA-256 are compared. A mismatch deletes `OTA.PRT`; nothing is installed.
3. **Staging**: an existing `\recovery.dat` (e.g. an ICOM file) is renamed to `\recovery.sav` (both present = refused), `OTA.PRT` is
   renamed to `\recovery.dat`; for the bootloader variant `\OPEN705\ALLOW_BL.TXT` = the bootloader build id (else a stale one is
   deleted); last `\OPEN705\CMD.TXT`:

   ```
   # open705 online update: <tag> <package name>, written by fw <fw>
   nonce ota-<first 16 hex of the package SHA-256>-<unix time>
   recovery
   boot
   ```

   3 s later the reset (as the console's `bootmenu`: operating state saved, receiver off, watchdog reset).
4. **The bootloader** (unchanged, docs/BOOTLOADER.md) runs `CMD.TXT` once: `recovery` installs `\recovery.dat` (a firmware-main
   package: it verifies the whole package before writing) and renames it to `\recovery.done`; `boot` hands over to it after the file is
   retired (`CMD.DONE`, "nonce ... consumed" in `LOG.TXT`, so the same file never runs twice). Package B's installer then does what it
   always does (docs/RELEASE_PACKAGES.md "What the installer does": sub-CPU, bootloader only with the flag and `ALLOW_BL.TXT`,
   firmware-main, `confirm()`, restart). A failure there leaves the bootloader menu ("the last operation failed"), as by hand.

## TLS on the CC3120

The CC3120's network processor has the whole TLS stack (the stock firmware has no host TLS library either). The host opens a socket
with protocol 100 (`SL_SEC_SOCKET`) and sets, before `sl_Connect`, the options of TI's host driver `socket.h` (values from the TI
SimpleLink host driver as mirrored in Zephyr's `hal_ti`, read 2026-12-24; wire layout `{u8 Sd, u8 Level, u8 OptionName,
u8 OptionLen} + value`, opcode 0x9408):

| Option | Value | Why |
|---|---|---|
| `SL_SO_SECMETHOD` (25) | `SL_SO_SEC_METHOD_TLSV1_2` (3) | GitHub accepts TLS 1.2 and 1.3; the NWP has no TLS 1.3 |
| `SL_SO_SECURE_MASK` (26) | `ECDHE_RSA_AES128_GCM_SHA256` (bit 16), `_AES256_GCM_SHA384` (17), `ECDHE_RSA_AES128_CBC_SHA256` (8), `RSA_AES128_GCM_SHA256` (12), `RSA_AES256_GCM_SHA384` (13) | every one accepted by all three hosts; RSA only, so the servers send their RSA chains (the ECDSA chains end at a P-384 root) |
| `SL_SO_SECURE_FILES_CA_FILE_NAME` (32) | the pinned root of that host | the server's chain must end at it |
| `SL_SO_SECURE_DISABLE_CERTIFICATE_STORE` (38) | 1 | verify against the pinned file only, not the module's own root catalog (an older service pack refuses the option: logged, then the catalog is checked too) |
| `SL_SO_SECURE_DOMAIN_NAME_VERIFICATION` (42) | the host name | the certificate must be for that host |

The module's date is set from our UTC before each connection (`sl_DeviceSet` 0x84B7, `SL_DEVICE_GENERAL` / `DATE_TIME`): without it
the NWP reports `-461` (date error). **Only status 0 counts.** The NWP reports some failures while leaving the socket connected
(`-453` connected without verification, `-461` date, `-467` revoked, `-468` root unknown to the catalog): all of them close the
socket and fail the request. There is no "accept any certificate" mode, not even as an option. On a certificate error (`-688` no
signer, `-342`, `-346`, `-468`, `-454` / `-456` file) the other pinned root is tried once (both are trusted roots; this covers GitHub
moving a host to the other CA), then the request fails.

### What GitHub presents (checked from a Docker container, `openssl s_client`, 2026-12-24)

| Host | RSA chain (leaf <- ... <- the root it ends at) | ECDSA chain |
|---|---|---|
| `api.github.com` | `*.github.com` <- Sectigo Public Server Authentication CA DV R36 <- Sectigo Public Server Authentication Root R46 (cross-signed by) <- **USERTrust RSA Certification Authority** | ... Root E46 <- USERTrust ECC |
| `github.com` | `github.com` <- the same R36 / R46 <- **USERTrust RSA** | the same E36 / E46 |
| `release-assets.githubusercontent.com` (where the 302 of a download goes; `objects.githubusercontent.com` the same) | `*.github.io` (SAN `*.githubusercontent.com`) <- Let's Encrypt YR2 <- ISRG Root YR (cross-signed by) <- **ISRG Root X1** | none (refused) |

With `-tls1_2 -sigalgs RSA+SHA256:RSA+SHA384 -curves P-256`, no SNI and `-CAfile` = only that root: `Verify return code: 0` for
ECDHE-RSA-AES128-GCM-SHA256, ECDHE-RSA-AES256-GCM-SHA384, ECDHE-RSA-AES128-SHA256, AES128-GCM-SHA256 on all four hosts;
ECDHE-RSA-AES256-SHA and AES256-SHA (SHA-1 CBC) are refused by all. No host needs SNI to send the right chain.

### Pinned roots

| File (repo) | On the module | Subject | Valid until | SHA-256 of the DER |
|---|---|---|---|---|
| `main/firmware/rtcore/ca/usertrust_rsa.der` (1506 B) | `/cert/open705/usertrust_rsa.der` | C=US, ST=New Jersey, L=Jersey City, O=The USERTRUST Network, CN=USERTrust RSA Certification Authority | 2038-01-18 | `e793c9b02fd8aa13e21c31228accb08119643b749c898964b1746d46c3d4cbd2` |
| `main/firmware/rtcore/ca/isrg_root_x1.der` (1391 B) | `/cert/open705/isrg_root_x1.der` | C=US, O=Internet Security Research Group, CN=ISRG Root X1 | 2035-06-04 | `96bcec06264976f37460779acf28c5a7cfe8a3c0aae11a8ffcee05c0bddf08c6` |

Exported from the Debian CA bundle of the tools container, fingerprints compared with the published values. `tools/ca2inc.py` turns
them into `rtcore/ota_ca.inc` (and refuses a file with another fingerprint); `fw-ota ca_pins` checks the include, the files and the
pins against each other. The firmware writes both files to the module's serial flash (`sl_FsOpen` create/overwrite, non-secure,
`sl_FsWrite` 1 kB a command, `sl_FsClose`) once per power-up of the module, before its first TLS connection. They stay on the
module's flash: two public certificates, nothing secret; `ota ca` shows them, `ota ca del` deletes them (e.g. before a return to
stock - ICOM's firmware does not use them; restoring the ICOM `.dat` does not touch the CC3120's flash either way).

**If GitHub changes CA**: the request fails with "the server certificate is not signed by a pinned root"; nothing is installed. The
fix is a firmware with the new root (installed from the card as before: package B as `\recovery.dat`).

## Limits, errors

- GitHub's unauthenticated limit: 60 API requests an hour per address (only the release list counts; downloads from github.com
  do not). `403` / `429` with `X-RateLimit-Remaining: 0` -> "GitHub rate limit (60 an hour): try again after HH:MM UTC" (from
  `X-RateLimit-Reset`).
- No network / DNS failure / refused / 25 s without a TLS handshake / 20 s without data: the request fails with that text (the
  download is resumed instead, up to 5 times, while the station is up).
- HTTP/1.1 with `Content-Length` or `Transfer-Encoding: chunked` (both handled), a closed connection ends a body without either.
- Package size: at most 8 MiB (the B packages are ~2 MB). The card needs the size + 256 kB free (when the FAT knows its free count).
- Everything runs in `ota_poll()` from the main loop: at most 6 module receives (1400 bytes each) and ~4 ms a pass, one 8 kB card
  write; `ota_poll_us_max` is the longest pass (the tests require < 20 ms). The connect / send / receive are the non-blocking
  calls of `wlan_inc.c` (as WSPRnet's POST, `spot.c`).

## MENU, keys, console

MENU > System > **Firmware update** (a row of System; the group has no tile, BACK returns to System):

| Row | What |
|---|---|
| Check for releases | `otacheck=1` |
| Release | the list (`<tag> <fw> installed / newer / older[, pre-release]`, or `<tag> - no package for this radio`); a pick = `otapick=<n>` |
| Package | `Update (no bootloader)` (default, after every pick) / `Update with bootloader <x.y>` (`otavar`) |
| Install | a confirmation list: **Cancel** (selected), `Install <tag> Update` or `Install <tag> + bootloader`, `<n> kB`, then note rows: "WARNING: rewrites the bootloader too" + "(power cut = flash programmer needed)", "WARNING: older than installed (downgrade)", "WARNING: a pre-release (nightly) build", "note: this version is installed already", always "SHA-256 checked, then the radio restarts" (the message line repeats the first warning). Only OK on the Install row starts it (`otaget=1`); Cancel or a note row does nothing |
| Status | `otastat`, every second while the group is shown |

Settings keys (all RT-core, **none stored**; docs/API.md 19.6):

| Key | Access | Value |
|---|---|---|
| `otacheck` | PUT `1` | read the release list (ESTATE while a download runs, EDENIED family unknown) |
| `otalist` | GET | `busy`, the number of releases, or why not |
| `otarel<n>` | GET | `<tag>,<fw>,<date>,<flags>,<update bytes>,<bootloader bytes>,<bl x.y>`; flags: `I` installed, `N` newer, `O` older, `P` pre-release, `X` no package for this radio, `B` a bootloader package |
| `otapick` | PUT / GET | the release (index into the list), `-1` none |
| `otavar` | PUT / GET | `upd` (default) / `bl` (EDENIED when the release has no bootloader package) |
| `otaget` | PUT | `1` start (EDENIED a precondition: otastat says which), `0` cancel the download |
| `otastat` | GET | one line: the state, the progress (`downloading 45 % (930 of 2017 kB)`), or `failed: <why>` |
| `otafam` | GET | `EU`, `JA` or `unknown` |

Console (USB / WLAN service console): `ota [stat]`, `ota check`, `ota list` (the table; starts a check when there is none),
`ota get <tag> [bl]`, `ota cancel`, `ota ca [del]`.

## Tests

`scripts/test_all.sh fw-ota` (`emu/fw/test_fw_ota.py`; the simulated GitHub `emu/fw/ghfake.py`; the module model
`emu/diag/models/cc3120_net.py` got secure sockets, the verification outcome of `sl_Connect`, `sl_Fs*` files and `sl_DeviceSet`):
`ca_pins`, `list`, `ja`, `install` (ends with the real bootloader installing and starting the package from the card the radio left),
`refuse`, `resume`, `preconds`, `menu` - see the file's docstring. The packages served are firmware-main packages of ~40-100 kB, so
the download, the resume and the bootloader's install run for real in the emulator.

## Hardware test (owner) - what has not run on the radio

The emulator models the CC3120's answers from TI's documentation; these are the open risks, in the order to try them:

1. **TLS to GitHub at all** (service pack, cipher suites, the RSA-4096 roots, the Sectigo / ISRG cross-signs): WLAN station up,
   time set (GPS / NTP), USB console: `ota check`, wait ~10 s, `ota list`. Then `log` - the lines `ota: TLS 1.2 to api.github.com
   verified (...)`, or `ota: api.github.com:443 with /cert/open705/...: sl_Connect <n>` with the module's status. If option 38 is
   refused the log says so. Report the numbers.
2. **The module's files**: `ota ca` must show both files with the right sizes (1506 / 1391).
3. **A download**: `ota get <tag>` of the release you want (default package), watch `ota stat` (progress, resumes), the radio
   restarts by itself into the bootloader, which installs and starts the package (screen "installing recovery.dat ...").
   Afterwards on the card: `\recovery.done`, `\OPEN705\CMD.DONE`, `\OPEN705\INSTALL.TXT`; `ver` shows the new version.
4. Speed: the time of the download (`ota: ...: N bytes in M ms, SHA-256 verified` in the log) and `ota stat`'s poll maximum.
5. Optional: the bootloader variant only when a new bootloader is really wanted (`ota get <tag> bl`; the installer writes it only
   when the build ids differ and `\OPEN705\ALLOW_BL.TXT` matches; one copy of the bootloader: no power cut during those seconds).
