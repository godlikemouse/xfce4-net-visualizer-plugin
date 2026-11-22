# xfce4-net-visual

A futuristic network monitor for the Xfce panel: a rotating 3D wire-mesh globe
with dotted continents, connection state, ping, and an up/down traffic chart.
Click it to open a full HUD popup.

## Features

- **Globe**: orthographic wire-mesh sphere, dotted land masses, optional coastlines,
  an x-ray far side, depth-faded dots and an atmosphere glow. Pulsing endpoint
  markers for your location and the ping target, joined by an animated link arc.
- **Status**: ONLINE / NO ROUTE / OFFLINE, ping latency, public or LAN IPv4, and
  current rates.
- **Traffic chart**: upload above the baseline and download mirrored below it,
  with one coloured line per device, auto-scaled or logarithmic.
- **Multiple devices**: add any interfaces in *Properties → Appearance*, each
  with its own chart colour. With no devices added, all physical NICs are
  combined (bridges, veth and docker are skipped to avoid double counting).
- **Everything toggleable**: globe, chart, state, ping, IP, rates, upload and
  download, background, dot grid and corner frame.
- **Live traffic**: the places you're connected to light up on the globe as
  traffic flows, located offline.
- **VPN tunnel**: drawn from you to the VPN server while connected.
- Adapts to horizontal, vertical and deskbar panels. With a fixed width or
  height (*Appearance → Size*) the strip is fitted into that length: the globe
  (full size = panel thickness) and the chart scale down together, then text
  shrinks and switches to compact forms, then rate lines, the chart and the
  less important status lines are dropped. The globe is kept to the last.
  The tooltip and popup always show the full details.

## Build & install (Arch)

```sh
cd packaging/arch && makepkg -si
```

Then restart the panel (`xfce4-panel -r`) and add **Net Visual** from
*Panel → Add New Items*.

Development build:

```sh
meson setup build && ninja -C build
./build/nv-demo                # live HUD in a window
./build/nv-demo --png DIR      # render sample PNGs with synthetic data
./build/nv-demo --probe eno1   # print sampled stats for interfaces
```

## External address & location lookup

*Properties → Network → External address & location* picks two services:

- **Address service** returns your public IP. Presets: ipinfo.io (default),
  ifconfig.me, ifconfig.co, ipify, icanhazip, ipwho.is, ipapi.co and ip-api.com,
  or a custom URL. Plain-text and JSON responses are both detected automatically.
- **Location service** is a URL template where `{ip}` is replaced by the address
  to locate, for example `https://ipwho.is/{ip}`. It's used when the address
  service doesn't return a location (ifconfig.me, ipify, icanhazip), and to place
  the ping target on the globe. Set it to *None* to skip location lookups.

JSON responses are read using the common field names (`ip`/`query`,
`loc`/`lat`/`latitude`, `lon`/`longitude`, `city`, `country`/`country_code`,
including a nested `location` object), so most geo-IP services work as custom
URLs. **Look up now** runs the lookup immediately and shows the result.

Lookups repeat every 30 minutes by default. Turn them off entirely, or use a
manual home location instead. Note that ip-api.com's free tier is HTTP only
(unencrypted). Ping uses the system `ping` binary.

## VPN control

*Properties → VPN* takes a name, the device to watch, and connect and
disconnect commands. The VPN counts as connected while that device exists and
is administratively up (`IFF_UP` in `/sys/class/net/<dev>/flags`), which works
for WireGuard and tun devices that report `operstate` as "unknown".

Toggle it from the switch in the popup HUD, the panel's right-click menu, a
middle click on the plugin, or by setting left click to *Toggle the VPN*. The
panel shows `VPN ON` / `VPN OFF`, which you can hide with *Show in panel → VPN
state*. When the state changes, ping and the external address lookup run
again.

Commands run with `/bin/sh -c` without a terminal, so `sudo` can't prompt for
a password. Use `pkexec`, `nmcli`, or a systemd unit (polkit prompts instead),
for example `pkexec wg-quick up wg0` or
`systemctl start openvpn-client@office`. A command should return once the
tunnel is up instead of staying in the foreground. If it exits non-zero, the
last line of its output is shown in the HUD, the tooltip and the dialog.

### Tunnel on the globe

While the VPN is up the globe draws a tunnel from your location to the VPN
server, marked with a diamond, and live traffic and the ping arc start from
there. The server is found in one of two ways:

- **Server address command** (*VPN* tab, optional): its output is scanned for
  the first public IP address, preferring a line that mentions server,
  endpoint, peer or gateway. Examples are `nordlayer status`
  ("Server address: …") and `pkexec wg show wg0 endpoints`. It runs when the
  VPN comes up and on every location refresh.
- Without a command, the location found by the external address lookup is
  used. With the VPN up, that location is the VPN exit.

Home is remembered from the last lookup made with the VPN off, so a lookup
through the tunnel never moves it.

## Live traffic

The globe shows the places you're exchanging traffic with as they happen:

- **Points**: one dot per city, sized by its current rate. A ring flashes when
  a burst starts, and the dot fades when the connections close.
- **Arcs**: the busiest places get arcs with moving packets, from you or, for
  traffic carried by the VPN, from the VPN server.
- **HUD**: the popup lists the three busiest places.
- **Tooltip**: lists the four busiest.

**Labels for new places** (*Globe → Layers*, on by default): when a place
first appears, or becomes busy again after 30 s of quiet, a callout with its
location, remote address and the programs talking to it (for example
`▸ firefox, slack +1`, busiest first) fades in next to it. It stays for *Show labels
for* seconds (5 by default), then fades out.

- **Steady traffic:** places with ongoing traffic aren't relabelled.
- **Already connected:** places that exist when the plugin starts aren't
  labelled.
- **VPN server:** gets a label when the tunnel comes up.
- **Which program:** each socket's inode is matched to a process through
  `/proc/PID/fd`. Without root only your own processes can be inspected,
  which covers browsers and desktop apps. Other users' and system sockets
  show the owning account instead (`root`, `systemd-resolve`, ...). The
  lookup runs only when new connections appear, at most once a second, and
  the result is cached. The tooltip lists the programs too.
- **Layout:** up to four labels show at once, newest first. They stack
  without overlapping and stay readable at the zoom viewport's rim.
- **Where:** they appear in the popup. The panel globe is too small for them.

**Focus on traffic** (*Globe → Motion*, on by default) works like this:

- **Stops on busy places:** while any place moves more than the focus
  threshold (2 KB/s by default), the globe stops rotating and turns to it,
  centring its longitude and latitude without zooming.
- **Groups nearby places:** busy places within about 50° of each other are
  framed as one area, together with your end of the arcs when it's close by.
- **Cycles between areas:** with several areas it moves between them, busiest
  first, staying *Stay on each area* seconds (6 by default) on each.
- **Resumes rotating:** four seconds after the traffic stops, it eases back
  into rotation from where it is.
- **Popup caption:** shows the area in focus, for example
  `◎ Ashburn, US +1 · AREA 1 / 3`.

**Zoom to fit the traffic** (under *Focus on traffic*, on by default):

- **Fits the area:** while focusing, the globe also zooms until the area's
  places (and your end of the arcs, when it's close) fill the view, up to
  *Maximum zoom* (×4 by default).
- **Round viewport:** the zoomed globe is seen through a viewport the size of
  the whole globe, with a rim that fades in as you zoom.
- **More detail when zoomed:** finer land dots and mesh lines crossfade in,
  one level per doubling.
- **Moving between areas:** the move is one continuous fly-to. It zooms out
  as it sets off, pans while far away (slowing the pan until the zoom-out has
  caught up, so the ground never streaks past), and zooms in on arrival.
- **Smooth motion:** pan, tilt and zoom (in log scale) each run through two
  critically damped springs in series. Every move eases in and out with
  continuous acceleration: no kicks at the start, no overshoot at the end.

Untick it to keep the focus behaviour without zoom.

Raise the threshold if background traffic keeps the globe from rotating.

Connections come from the kernel's `sock_diag` netlink interface, which
needs no root. TCP has exact per-socket byte counters. UDP (QUIC) has none,
so each interface's traffic that TCP doesn't explain is shared between its
connected UDP sockets. When devices are listed in *Appearance*, only
connections on those devices (and the VPN device) are shown.

Addresses are located **offline only**, with a city-level MaxMind DB
(`.mmdb`), so the addresses you connect to are never sent to a lookup service.
*Network → Live traffic locations → Download DB-IP City Lite* fetches the free
[DB-IP](https://db-ip.com) database (about 60 MB, CC BY 4.0) to
`~/.local/share/xfce4-net-visual/`. GeoLite2-City or any other city `.mmdb` in
`/usr/share/GeoIP` or `/var/lib/GeoIP` is picked up too. With a database,
your own location and the ping target are also located offline, and the
location service is only asked when the database has no answer.

## Land data

`src/nv-earth-data.h` is generated from Natural Earth's 1:110m land polygons
(public domain):

```sh
curl -LO https://raw.githubusercontent.com/nvkelso/natural-earth-vector/master/geojson/ne_110m_land.geojson
python3 tools/gen-earth.py ne_110m_land.geojson src/nv-earth-data.h
```

## Settings

Settings are stored per plugin instance in
`~/.config/xfce4/panel/netvisual-<id>.rc`.
