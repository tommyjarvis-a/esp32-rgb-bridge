# ESP32 RGB bridge

By Steven Moran · Warp Works Lab

I wanted my outdoor Eco Eve RGB lights to run on a schedule without leaving my Mac on. This project turns an ESP32-S3 into an always-on bridge. It talks Bluetooth LE to the MELK controller that came with the lights and serves its own web page over Wi-Fi. From that page I can turn the lights on and off, set colors and brightness, run the controller's effects, draw repeating patterns, save routines, and schedule them by time, sunrise, or sunset.

The Bluetooth connection is the weak part. Mine sometimes drops when the controller has been idle, and the controller only accepts one connection at a time. When the ESP32 first scanned, it found about 30 Bluetooth devices but not the lights, because my Mac was still connected to them. In that same test the signal was about -83 dBm, which worked but was weak. Put the ESP32 close to the light controller. After several flaky stretches I added the connection log under Experimental (Extra on a phone), so I could see whether the board had restarted, lost the Bluetooth link, or failed to send a command.

## Status: early, untested on hardware

**This is an early pre-release. I haven't run it on real ESP32-S3 hardware yet.**

- The security features (sign-in and sessions, lockout, the update password, the cross-site and Host checks, and the upload timeout) have been checked by source review only. None of them has been tested on a running board.
- The build-time checks on your secrets (placeholder values, length, and allowed characters) have not been verified on hardware. I've only seen them in local builds.
- Use it at your own risk. It's provided as-is under the MIT License, with no warranty. There won't be a tagged release until hardware testing is done.

## Security

**The board requires an access token, but it still uses unencrypted HTTP.** The token, the update password, and everything else you send travel in plain text on your network. Anyone who can watch that traffic can read them. Anyone who has the token can control the lights and change settings. Treat the board as safe only on a network you trust.

What the firmware checks on every request:

- **Access token.** Set `BRIDGE_API_TOKEN` in `include/secrets.h` (16 to 64 characters). Every request that changes something, and every read of network names, IP addresses, location, the Bluetooth address, the schedule, or the connection log, needs that token. Send it as `Authorization: Bearer <token>` or as the `X-RGB-Token` header. API clients such as Home Assistant can send the token on every request this way.
- **Sessions and sign-out.** The web page asks for the token when you sign in and does not store it. A correct token creates a random session ID on the board, and the browser keeps only that ID in a cookie marked `HttpOnly` and `SameSite=Strict`. A session lasts 12 hours, and all sessions end when the board restarts. **Sign out** (on the Experimental tab, and on the pairing page) ends the session on the board, clears the cookie, and clears any older stored token from the browser.
- **Lockout.** Wrong access tokens (including wrong sign-in attempts) and wrong update passwords are counted separately, per client address. After 5 failures of one kind, that address gets HTTP 429 for that kind of request for 60 seconds. Each further lockout of the same kind doubles the wait, up to 1 hour. A correct credential resets only that kind's count. Every upload request, including a POST that contains no file, is checked against both lockouts and gets HTTP 429 while either one is active. A failed upload request is counted exactly once: on the first file chunk, or at the end of the request if no file was sent. When a lockout table is full, the oldest entry that is not locked out is replaced first; a locked-out entry is replaced only if every entry is locked. The counts are kept per client network address, so every device behind the same router or NAT shares them, and a few mistyped tokens or passwords on any of them can lock all of them out for a while. The page itself, its scripts, styles, icons, and the sign-in page load without the token and contain no settings.
- **Wireless updates.** Firmware and web page uploads need the access token **and** the separate `BRIDGE_OTA_PASSWORD` (12 to 64 characters), sent as the `X-OTA-Password` header. The Host, Origin, cross-site, token, and password checks all run on the first upload chunk, before the upload slot is claimed and before anything is written to flash. Firmware and web page uploads share one slot. Updates are still accepted only from the home Wi-Fi network, not from the setup network. Only one upload runs at a time, and each request may carry only one file. A second upload that arrives while one is running is refused. If the client disconnects, the slot is released immediately, even if the whole file arrived but the request hadn't completed. If the firmware is being verified and selected, or the web page storage is being rewritten, the slot is released when that work ends. The new firmware is selected as the boot image only after the whole upload request has succeeded. If the request fails or the client disconnects before then, the current firmware stays selected. Upload endpoints accept only their exact paths. After the usual security checks, unknown paths return 404 and known paths called with the wrong method return 405. Firmware images must be named warpworks-rgb-bridge and must end exactly where the firmware image ends. The slot is also released after 45 seconds with no data, including when the whole file arrived but the request hasn't completed, or when an upload lasts more than 5 minutes. These timeouts pause while the upload is being written, verified, or installed, including during a rewrite of the web page storage. The web page sends the file size in `X-Firmware-Size`, and the board rejects a size larger than the firmware slot or a byte count that doesn't match it. The board hashes the received bytes as they arrive. If the client sends `X-Firmware-SHA256` (64 hexadecimal characters), the upload is rejected when the hashes differ. Browsers can compute that hash only on a secure connection, so the page omits it over plain HTTP. API clients can omit both headers; the board then accepts any size within the slot and still checks the image. When the whole request succeeds, finishing the update writes the remaining bytes and ESP-IDF checks the image header, chip type, layout, checksum, and embedded hash before selecting the new firmware. Uploaded firmware is checked for integrity, but it is **not** signature-checked. See "Signed firmware" below.
- **Cross-site requests.** The board's own pages send the `X-Requested-With: RGBLights` header on their requests, which a web form on another site cannot add. A request that changes something must carry `X-Requested-With`, `X-RGB-Token`, or `Authorization`. The Wi-Fi setup form sends a per-boot value in a hidden field instead. If a browser sends an `Origin` or `Referer` header that names another site, the request is refused. Requests with a JSON body must use `Content-Type: application/json`.
- **Host names.** The board answers only when the request's `Host` header is `rgb-lights.local`, its current home Wi-Fi address, or its setup-network address. This blocks DNS rebinding, where another website's name is pointed at the board.
- **Setup network.** The `RGB-ESP32` setup network starts when the board starts. After the board joins your home Wi-Fi, the setup network stays on for a 60-second grace period, so the setup page can show the new address, and then turns off. If the home Wi-Fi stays lost for about a minute, the setup network comes back so you can reach the board again.
- **Browser protections.** Responses include a Content-Security-Policy that allows only the board's own scripts and styles and forbids framing (`frame-ancestors 'none'`), plus `X-Frame-Options: DENY` and `X-Content-Type-Options: nosniff`.

- Use the board only on a trusted, separate IoT network, and allow access only from devices you trust, such as Home Assistant and your phone.
- Never forward ports to the board or expose it to the internet. For remote access, connect through a VPN.
- Choose a unique password for the board's `RGB-ESP32` setup network, and unique values for the access token and the update password.
- Keep `include/secrets.h` private. Do not share compiled firmware or flash dumps, because they can contain your Wi-Fi passwords, access token, and update password.

### Signed firmware

The wireless firmware update does not yet verify a signature. A next step is to sign `firmware.bin` with an RSA or ECDSA key and have the board reject images that do not match the public key built into it, for example with ESP-IDF Secure Boot v2 and signed-app verification. Until then, only upload firmware files you built yourself, and keep the update password private.

## Hardware and supported controllers

- Lonely Binary ESP32-S3 N16R8 development board (16 MB flash, 8 MB octal PSRAM). I mounted mine on the matching terminal base, but the base is optional.
- USB data cable and a 5 V USB power supply.
- A Bluetooth LE RGB controller and its own lights and power supply.

This firmware has been used with the **MELK-OF21** controller on my Eco Eve outdoor lights. That controller advertises itself as MELK-OF21 and uses the BLE characteristics fff3 (write) and fff4 (notify). Other MELK or ELK controllers, other lights that use Lotus Lamp X, and other ESP32 boards are **untested**. A controller using the same phone app does not necessarily use the same commands.

## Wiring

No GPIO wiring is needed.

1. Mount the ESP32-S3 on the terminal base if you use one.
2. Leave the LED strip connected to its original MELK controller and power supply.
3. Connect the ESP32 to your computer with a USB data cable for the first flash. On my board I used the port labeled **USB**, the right-hand socket next to RESET.
4. After flashing, power the ESP32 from a normal 5 V USB charger.

## Configure the firmware

Copy the example configuration:

```sh
cp include/secrets.example.h include/secrets.h
```

On Windows Command Prompt, use `copy include\secrets.example.h include\secrets.h`. Edit `include/secrets.h`:

- `BRIDGE_API_TOKEN` is required: 16 to 64 characters. `BRIDGE_OTA_PASSWORD` is required: 12 to 64 characters. Wireless firmware and web page updates need this password as well as the access token. Both may use only letters, digits, and `. _ ~ -`. Use long random values, different from each other and from the setup-network password. The build stops if either is too short, uses another character, or still starts with `YOUR_`. Any other setting that still starts with `YOUR_` also stops the build.

  Generate a random value with either of these:

  ```sh
  openssl rand -base64 32 | tr '+/' '-_' | tr -d '='
  python3 -c "import secrets; print(secrets.token_urlsafe(24))"
  ```
- `AP_PASSWORD` is required. Choose 8 to 63 printable ASCII characters (0x20 to 0x7E) for the board's setup network, `RGB-ESP32`. The password is set only in `include/secrets.h` when you build the firmware. The build stops if you leave the placeholder in place.
- `HOME_WIFI_SSID` and `HOME_WIFI_PASSWORD` are optional. Leave them empty and enter your 2.4 GHz Wi-Fi network later through the web page.
- `CONTROLLER_BLE_ADDRESS` can stay empty to discover a MELK-OF21 automatically. If you have several nearby controllers, enter the Bluetooth address of yours as six colon-separated hexadecimal pairs.
- `BRIDGE_TZ_POSIX` sets the time zone for schedules. The default is UTC, `UTC0`. The example file has values for other time zones. Set `BRIDGE_TZ_NAME` to a matching display name. The display name itself does not change the clock.
- `BRIDGE_LOCATION_NAME`, `BRIDGE_LOCATION_LAT`, and `BRIDGE_LOCATION_LON` set the default location for sunrise and sunset. The default coordinates are 0, 0. Set your own location here or in the Routines tab before using solar schedules.

`include/secrets.h` is ignored by Git. See [Security](#security) for how the access token and update password protect the board. Do not share compiled firmware or flash dumps, because they contain the settings you compiled in.

## First installation over USB

Install [PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html), open a terminal in this project folder, and connect the board. The firmware and the web page are stored in separate flash partitions, so a new board needs **both** uploads.

```sh
pio run
pio device list
pio run -t upload
pio run -t uploadfs
```

1. `pio run` builds the firmware into `.pio/build/esp32-s3-devkitc-1/firmware.bin`.
2. `pio run -t upload` writes the bootloader, partition table, and firmware over USB.
3. `pio run -t uploadfs` builds a LittleFS image from the `data/` folder and writes the web page and its assets over USB. Flashing only the firmware does not install the web page.

If PlatformIO picks the wrong port, add `--upload-port PORT` to either upload command, replacing `PORT` with the port shown by `pio device list`. If the board doesn't appear for flashing, try another data cable or hold BOOT while connecting or resetting it.

Firmware builds and filesystem builds, including `pio run -t buildfs`, check the same credentials before building. Both stop if `include/secrets.h` is missing or contains a placeholder or an invalid value.

The board expects the web files in `data/`. If you edit the HTML, JavaScript, or CSS in `data/static/`, the build regenerates the matching `.gz` files automatically, since the board serves the compressed copies first.

**Uploading the filesystem over USB replaces the whole filesystem**, including saved settings, routines, and schedules. Only use `uploadfs` for the first install or when you intend to replace those files. The partition layout is in `default_16MB.csv`.

To watch the startup messages:

```sh
pio device monitor
```

The serial monitor runs at 115200 baud and prints the setup-network address and, once connected, the board's home-network address.

## First setup and Wi-Fi

1. Join the Wi-Fi network **RGB-ESP32** using the `AP_PASSWORD` you set.
2. Open `http://192.168.4.1/` to use the controls directly. While connected to this network, your phone or computer may not have internet access.
3. To join your home Wi-Fi, open `http://192.168.4.1/wifi`, choose your network, enter its password, and select **Save and connect**. The setup page is linked from the Experimental tab (**Extra** on a phone) as **Wi-Fi setup**.
4. The setup page shows the address the router gave the board. Switch your phone or computer back to your home Wi-Fi and open that address, or try `http://rgb-lights.local/`.

The board saves home Wi-Fi credentials only after a successful connection. After it joins your home Wi-Fi, the setup page shows the new IP address and `http://rgb-lights.local/`. The setup network stays on for 60 seconds more so you can read that address, then turns off. It comes back if the home Wi-Fi stays lost for about a minute. The Wi-Fi setup page asks you to sign in with the access token first. You can go to `/wifi` on either address to change networks. Saved web-page settings take priority over the optional home Wi-Fi values compiled into `secrets.h`.

Use addresses that start with `http://`. The board doesn't serve HTTPS. My iPhone once showed a black screen and a warning before loading the page. Safari appeared to be switching the address to HTTPS; clearing that address from Safari's history is worth trying if this happens. If the board is on a separate IoT network, your phone or computer still needs to be able to reach that network.

## Connecting to the lights

1. Power on the lights.
2. Close Lotus Lamp X and any other app connected to the controller. Quit the old app completely; leaving the phone screen on another page may not release the controller.
3. The ESP32 scans automatically when it starts and reconnects after a power cut. There's no Bluetooth pairing step in the phone or computer settings.

To choose a controller from the web page, open `/pair` (linked from Experimental), sign in if asked, and select **Scan for controllers**. The scan lists nearby controllers that advertise the Bluetooth service `0000fff0-0000-1000-8000-00805f9b34fb`, or whose name starts with `MELK` or `ELK-BLEDOM`. Pick one with **Use this controller**. The board saves its address and name and connects to it, including after a restart. **Forget saved controller** clears that choice. The scan runs in the background for about 5 seconds, so the web page and the lights keep responding while it runs. The scan status is `running` until it finishes, then `done`. Scanning only listens for advertisements and does not send commands to any controller. Other MELK or ELK controllers are untested, so a listed controller may still use different commands.

With no saved controller and `CONTROLLER_BLE_ADDRESS` empty, the board looks for a device whose advertised name starts with `MELK-OF21`. If it finds one, it connects and remembers that controller until the ESP32 restarts. If it finds more than one, it won't choose between them. Use a Bluetooth scanner app to find the address of your controller, put it in `include/secrets.h`, and flash again.

The ESP32 retries with increasing delays, up to 30 seconds between attempts, and tries again a minute before a scheduled step. The connection log keeps the last 80 events in memory, combining repeated identical events. It doesn't write to flash and clears whenever the ESP32 restarts.

To use another app temporarily, send a release request (see the HTTP list below). I removed the Disconnect and Release buttons from the page because releasing the lights could leave scheduled changes unapplied.

## Later updates over Wi-Fi

Wireless updates work only when the board is on your home Wi-Fi, not through its `RGB-ESP32` setup network. Enter the update password (`BRIDGE_OTA_PASSWORD`) in **Update password** on the Experimental tab before uploading.

- **Firmware:** run `pio run`, open **Experimental** (**Extra** on a phone), choose `.pio/build/esp32-s3-devkitc-1/firmware.bin` under **Firmware file**, and select **Upload and update**. The board checks the file and writes it to the spare firmware slot before switching.
- **Web page:** run `pio run -t buildfs`, then choose `.pio/build/esp32-s3-devkitc-1/littlefs.bin` under **Web page file** and select **Upload and update page**. This preserves saved settings, routines, and schedules.

A board running an earlier build that uses the generic Arduino project name must be updated once over USB. That earlier build rejects a firmware image with the new project name. Later wireless updates between builds named warpworks-rgb-bridge work normally.

The firmware marks a new image valid after the web server starts and the main loop runs for several seconds. Automatic rollback requires a bootloader with rollback support. USB flashing remains the recovery method.

## Home Assistant and other HTTP clients

The board doesn't appear automatically as a Home Assistant light. Home Assistant can call these endpoints directly, for example with `rest_command` or REST sensors. JSON commands are POST requests with `Content-Type: application/json`. Every API call must send the access token, for example `Authorization: Bearer <BRIDGE_API_TOKEN>`.

```yaml
rest_command:
  rgb_lights_on:
    url: "http://rgb-lights.local/api/power"
    method: post
    content_type: "application/json"
    headers:
      Authorization: "Bearer YOUR_API_TOKEN"
    payload: '{"on": true}'
  rgb_lights_off:
    url: "http://rgb-lights.local/api/power"
    method: post
    content_type: "application/json"
    headers:
      Authorization: "Bearer YOUR_API_TOKEN"
    payload: '{"on": false}'
  rgb_lights_red:
    url: "http://rgb-lights.local/api/color"
    method: post
    content_type: "application/json"
    headers:
      Authorization: "Bearer YOUR_API_TOKEN"
    payload: '{"color": "#ff0000"}'
  rgb_lights_brightness:
    url: "http://rgb-lights.local/api/brightness"
    method: post
    content_type: "application/json"
    headers:
      Authorization: "Bearer YOUR_API_TOKEN"
    payload: '{"value": {{ value }}}'
```

If mDNS names don't resolve from Home Assistant, use the board's IP address.

| Method and path | Body or result |
| --- | --- |
| `GET /api/status` | Bluetooth connection state and command counters |
| `GET /api/state` | Full state used by the web page |
| `GET /api/power-state` | Last power command sent: `on`, `off`, or `null` |
| `POST /api/power` | `{"on": true}` or `{"on": false}` |
| `POST /api/color` | `{"color": "#ff8800"}` |
| `POST /api/brightness` | `{"value": 50}`, integer 0–100 |
| `POST /api/speed` | `{"value": 50}`, integer 0–100 |
| `GET /api/effects` | Built-in effect catalog |
| `POST /api/effect` | `{"code": 193}`, a code from the effect catalog |
| `GET /api/diy` | Pattern modes and gradient options |
| `POST /api/pattern` | `{"colors": ["#ff0000", "#ff0000", "#ff0000", "#ff0000", "#ff0000", "#0000ff", "#0000ff", "#0000ff", "#0000ff", "#0000ff"], "mode": 3, "gradient": 0, "speed": 50}`; 10–30 colors |
| `POST /api/vivid` | `{"colors": ["#ff8800"]}`; previews vivid-color conversion |
| `GET /api/routines` | Saved routines |
| `POST /api/routines` | Create a routine |
| `POST /api/routines/{id}/apply` | Apply a saved routine |
| `PATCH /api/routines/{id}` | Rename a routine with `{"name": "New name"}` |
| `DELETE /api/routines/{id}` | Delete a routine |
| `GET /api/schedule` | Read the schedule |
| `POST /api/schedule/steps` | Add a schedule step |
| `PUT /api/schedule/steps/{id}` | Replace a schedule step |
| `DELETE /api/schedule/steps/{id}` | Delete a schedule step |
| `POST /api/schedule/steps/{id}/run` | Run a schedule step now |
| `POST /api/schedule/location` | `{"name": "Home", "lat": 0.0, "lon": 0.0}`; use your coordinates |
| `GET /api/settings` | Read strip and app settings |
| `POST /api/settings` | Change `total_pixels`, `vivid`, or `strip_rows` (1–4) |
| `POST /api/app-settings` | Change `restore_last_state` or `prestep_lead_s` (5–3600) |
| `GET /api/twinkle` | Read Twinkle status |
| `POST /api/twinkle/start` | Start Twinkle with a Twinkle configuration; easiest to use from the web page |
| `POST /api/twinkle/stop` | Stop Twinkle |
| `POST /api/connect` | Connect to the controller |
| `POST /api/reconnect` | Drop and reestablish the Bluetooth connection |
| `POST /api/release` | Release the controller; optional `{"for_s": 900}` releases it for 1–86400 seconds |
| `POST /api/disconnect` | Same as release |
| `GET /api/connection-log` | Connection log |
| `GET /api/events` | Server-sent events |
| `GET /api/wifi/status` | Wi-Fi state and addresses |
| `GET /wifi`, `POST /wifi` | Wi-Fi setup page; POST takes form fields `ssid`, `pass`, and the hidden `csrf` value from the form |
| `GET /login`, `POST /api/login` | Sign-in page; POST takes `{"token": "..."}` and sets the session cookie |
| `POST /api/logout` | Clears the session cookie |
| `GET /pair` | Bluetooth controller pairing page |
| `GET /api/bluetooth/paired` | Saved controller, if any |
| `POST /api/bluetooth/scan`, `GET /api/bluetooth/scan` | Start a scan; read scan state and compatible controllers |
| `POST /api/bluetooth/pair` | `{"address": "aa:bb:cc:dd:ee:ff"}` from the last scan; saves it |
| `POST /api/bluetooth/forget` | Forget the saved controller |
| `POST /api/device/reboot` | Restart the ESP32; home Wi-Fi only |
| `GET /api/device/update`, `POST /api/device/update` | Firmware update status; POST uploads multipart file `firmware`, with optional `X-Firmware-Size` and `X-Firmware-SHA256` headers |
| `GET /api/device/page-update`, `POST /api/device/page-update` | Web page update status; POST uploads multipart file `page` |

A successful light command means the ESP32 accepted it into its queue. It doesn't confirm that the lights changed.

## Limits

- The firmware controls one controller. The supported default strip length is 72 lights; change **Length** on the page to match your strip.
- The controller doesn't report its current power state. The page remembers the last power command the ESP32 sent, which can be wrong if you use the remote or another app.
- Patterns repeat evenly along the strip. The Pattern Designer doesn't create independent zones for different sides of a house. Reverse chase is untested, and Twinkle is experimental.
- This project doesn't reproduce the audio syncing in Lotus Lamp X.
- Schedules need internet time after startup. On startup, the board applies the most recent applicable schedule step once it has the time and a Bluetooth connection.
- The web interface uses plain HTTP. It requires an access token, but the token is not encrypted in transit. See [Security](#security).

## Safety and warranty

Unplug the board before changing any wiring. Keep the ESP32 and its USB supply dry and use a suitable enclosure if you put it near outdoor lights. Use the light controller and strip with the power supply rated for them. Don't cut into or modify household mains wiring.

This software is provided as is, without warranty. Use it at your own risk.

## License

MIT. Copyright (c) 2026 Steven Moran · Warp Works Lab. See [LICENSE](LICENSE).

PlatformIO downloads the third-party libraries during the build; they are not vendored here. ArduinoJson uses the MIT license. AsyncTCP and ESPAsyncWebServer use LGPL-3.0. Copies of their licenses and the ESP32 PlatformIO platform license are in [licenses](licenses/). If you distribute compiled firmware, follow those licenses as well.

## File notes

- [Effect preview artwork](docs/effect-previews.md)
- [Optional strip artwork](docs/strip-artwork.md)
