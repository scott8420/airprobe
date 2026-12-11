// SPDX-License-Identifier: GPL-2.0-or-later
//
// format.js -- every decision about what words go on the tile, and NOTHING
// else. No `gi://` imports, no `resource:///` imports, no side effects.
//
// WHY THIS FILE EXISTS SEPARATELY, and it is the same argument that put
// libairprobe behind a seam at s3: the container has no GNOME Shell, so any
// logic living in extension.js can only be read, never run. Pulled out here,
// the interesting half runs under plain `gjs` against synthetic states --
// which is the only trace channel this session has. Everything in
// extension.js is then plumbing thin enough to review by eye.
//
// The input is a plain object, deliberately not a D-Bus proxy:
//
//   {
//     daemonPresent : bool        // does anyone own the well-known name
//     phase         : string      // closed / wait-handshake-ack /
//                                 // wait-features-ack / listening
//     channelOpen   : bool        // is the AAP channel up RIGHT NOW
//     status        : string      // the daemon's own words, for the menu
//     haveBattery   : bool
//     parseRefusals : int
//     ageMs         : int64       // -1 when there is no cached reading
//     components    : { left?: {status, level?, rawLevel, framingAnomaly?},
//                       right?: ..., case?: ... }
//   }
//
// A MISSING KEY AND A MISSING LEVEL ARE DIFFERENT THINGS and that distinction
// is carried all the way from aap_battery.h through State to the bus. Here it
// finally reaches a human: on the tile both render as an em dash, because the
// tile has no room to explain; in the menu they get different words. That is
// the right place to collapse it -- visibly, once, at the last moment.

const DASH = '\u2014';        // em dash: "no reading", never 0%
const SEP  = '\u00b7';        // middle dot

// ---------------------------------------------------------------------------
// Age
//
// Rendered coarsely on purpose. "4 min ago" invites no more trust than it has
// earned; "4:12" would imply a precision the pods do not offer, since they
// push on their own schedule roughly every nine seconds and only when
// something changed.
export function formatAge(ms) {
    if (ms === null || ms === undefined || ms < 0)
        return 'age unknown';

    const s = Math.floor(ms / 1000);
    if (s < 45)
        return 'just now';

    const m = Math.round(s / 60);
    if (m < 60)
        return `${m} min ago`;

    const h = Math.round(m / 60);
    if (h < 24)
        return h === 1 ? '1 hr ago' : `${h} hr ago`;

    const d = Math.round(h / 24);
    return d === 1 ? '1 day ago' : `${d} days ago`;
}

// One component as a short string. Absent, present-but-unreadable and
// disconnected all come out as the dash.
export function levelText(component) {
    if (!component)
        return DASH;
    if (component.level === null || component.level === undefined)
        return DASH;
    return `${component.level}%`;
}

// Does the snapshot contain anything worth putting a number next to.
function anyPodReading(components) {
    const l = components?.left;
    const r = components?.right;
    return (l && l.level !== undefined && l.level !== null) ||
           (r && r.level !== undefined && r.level !== null);
}

// ---------------------------------------------------------------------------
// The subtitle -- the one line under "AirPods" on the tile.
//
// THE TILE IS HALF THE GRID WIDE AND THE SUBTITLE ELLIPSIZES RATHER THAN
// WRAPPING. That constraint decides the word order, and the rule is worth
// stating because it is not obvious:
//
//   WHEN A FIELD CAN BE TRUNCATED, PUT THE DOUBT AT THE FRONT.
//
// A stale reading rendered "L 86% - R 83% -- 4 min ago" clips to
// "L 86% - R 83% ..." on a narrow tile, and what survives is exactly the part
// that lies. Rendered "4 min ago - L 86% - R 83%" it clips to "4 min ago ..."
// and what survives is the caveat. Truncation must eat the number, never the
// qualifier. Same instinct as THE FIELD THAT LIES, one layer further out
// again: where the format cannot carry the whole truth, keep the half that
// stops a reader being wrong.
//
// When the channel IS open there is no qualifier, because there is nothing to
// doubt -- the reading is live and the numbers get the whole line.
export function subtitle(view) {
    if (!view.daemonPresent)
        return 'airprobed not running';

    if (view.haveBattery && anyPodReading(view.components)) {
        const pods = `L ${levelText(view.components.left)} ${SEP} ` +
                     `R ${levelText(view.components.right)}`;
        if (view.channelOpen)
            return pods;
        return `${formatAge(view.ageMs)} ${SEP} ${pods}`;
    }

    // No usable pod number. Say WHY, since "nothing" is the state a person is
    // most likely to read as a broken extension.
    if (view.channelOpen) {
        if (view.phase === 'listening')
            return view.haveBattery ? 'No pod reading' : 'Waiting for a reading';
        return 'Connecting\u2026';
    }

    if (view.haveBattery)
        return `${formatAge(view.ageMs)} ${SEP} no pod reading`;

    return 'Not connected';
}

// The menu header's second line. Roomier than the tile, so it can afford the
// daemon's own words -- which carry the connect diagnosis on failure, and
// "it didn't connect" is not actionable while "ENODEV at stage 2" is.
export function headerSubtitle(view) {
    if (!view.daemonPresent)
        return 'The Airprobe daemon is not on the session bus';
    if (view.channelOpen)
        return view.status || 'Connected';
    if (view.haveBattery)
        return `Last reading ${formatAge(view.ageMs)} ${SEP} ${view.status || 'not connected'}`;
    return view.status || 'Not connected';
}

// True when the tile should fly a warning. parse_refusals is the daemon
// saying it saw a 0x0004 packet whose shape it refused: the cached number may
// predate whatever changed, so a consumer showing it should say so rather
// than serve it quietly.
export function hasWarning(view) {
    if (!view.daemonPresent)
        return false;
    if (view.parseRefusals > 0)
        return true;
    for (const key of ['left', 'right', 'case']) {
        if (view.components?.[key]?.framingAnomaly)
            return true;
    }
    return false;
}

export function warningText(view) {
    const bits = [];
    if (view.parseRefusals > 0) {
        bits.push(view.parseRefusals === 1
            ? '1 battery packet was refused by the parser'
            : `${view.parseRefusals} battery packets were refused by the parser`);
    }
    const odd = ['left', 'right', 'case']
        .filter(k => view.components?.[k]?.framingAnomaly);
    if (odd.length)
        bits.push(`unexpected framing on: ${odd.join(', ')}`);
    return bits.join('; ');
}

export const Glyphs = {DASH, SEP};

// ---------------------------------------------------------------------------
// The Components property arrives as a{sa{sv}} and comes out of
// recursiveUnpack() with the daemon's capitalised key names. Translate once,
// here, rather than teaching every render site two vocabularies.
//
// The one rule that matters: WHEN THERE IS NO "Level" KEY, DO NOT INVENT ONE.
// Not 0, not null-with-a-flag -- absent. The whole chain from aap_battery.h
// down has kept "present but unreadable" distinct from "0%", and a `?? 0` on
// this line would throw it away at the last possible moment.
export function componentsFromDbus(raw) {
    const out = {};
    if (!raw)
        return out;
    for (const [key, dict] of Object.entries(raw)) {
        const c = {
            status: dict.Status ?? 'unknown',
            rawLevel: dict.RawLevel ?? 0,
            framingAnomaly: dict.FramingAnomaly === true,
        };
        if (dict.Charging === true)
            c.charging = true;
        if (dict.Level !== undefined && dict.Level !== null)
            c.level = dict.Level;
        out[key] = c;
    }
    return out;
}

// ---------------------------------------------------------------------------
// OTHER EARBUDS
//
// When some other pair of Bluetooth earbuds or a headset is connected -- JBL,
// Sony, anything BlueZ knows about -- the tile shows THAT device instead of
// the AirPods. Whatever is in your ears is what you want the number for.
//
// Those devices do not speak AAP, so there is no per-pod split: the most
// BlueZ offers is org.bluez.Battery1, one byte, and only when the device
// reports it (HFP battery indicators or the GATT Battery Service). A device
// that reports nothing gets the word "Connected", never an invented 0%.
//
// The input here is a plain object per BlueZ Device1 object, built by
// extension.js from the system bus:
//
//   { address, name, icon, connected, uuids: [..], percentage? }
//
// `percentage` is absent when the object has no Battery1 interface.
//
// `fastPair`, when present, is airprobed's per-bud reading for this device
// over Google Fast Pair (the daemon's FastPair property, see
// fastpair_watch.h), already through fastPairFromDbus():
//
//   { channelOpen, haveBattery, status, components: {left?, right?, case?} }
//
// It beats `percentage` whenever it has a bud level: BlueZ's Battery1 is one
// byte that flips between the two buds, Fast Pair gives both.

// Profiles that mean "this thing plays audio into your ears":
// A2DP sink, HFP hands-free, HSP headset.
const EARBUD_UUIDS = [
    '0000110b-0000-1000-8000-00805f9b34fb',   // A2DP Audio Sink
    '0000111e-0000-1000-8000-00805f9b34fb',   // Handsfree (HFP HF)
    '00001108-0000-1000-8000-00805f9b34fb',   // Headset (HSP HS)
];

// BlueZ derives Icon from the Class of Device. These two are the classes an
// earbud or headset reports; 'audio-card' is a speaker or a car and is not
// what this tile is for.
const EARBUD_ICONS = ['audio-headset', 'audio-headphones'];

function sameAddress(a, b) {
    return !!a && !!b && a.toUpperCase() === b.toUpperCase();
}

export function isEarbudDevice(dev) {
    if (!dev || !dev.connected)
        return false;
    if (EARBUD_ICONS.includes(dev.icon))
        return true;
    // Icon is only BlueZ's guess from the Class of Device, and earbuds get
    // it wrong often enough (missing, or 'audio-card') that it cannot be the
    // only test. What the device says it can do is the better evidence: if
    // it takes A2DP audio or speaks hands-free, it is something you listen
    // to. That also lets a speaker through, which is the right side to err
    // on -- a tile showing your speaker beats one saying "Not connected".
    const uuids = (dev.uuids ?? []).map(u => u.toLowerCase());
    return EARBUD_UUIDS.some(u => uuids.includes(u));
}

function hasPercentage(dev) {
    return dev.percentage !== undefined && dev.percentage !== null;
}

// The Fast Pair components when they carry at least one bud level, else null.
function fastPairPods(dev) {
    const fp = dev?.fastPair;
    if (!fp || !fp.haveBattery)
        return null;
    return anyPodReading(fp.components) ? fp.components : null;
}

function hasReading(dev) {
    return !!fastPairPods(dev) || hasPercentage(dev);
}

// One FastPair dict entry from the bus (recursiveUnpack()ed) as format.js's
// shape. Same no-invented-Level rule as componentsFromDbus.
export function fastPairFromDbus(entry) {
    if (!entry)
        return null;
    return {
        channelOpen: entry.ChannelOpen === true,
        haveBattery: entry.HaveBattery === true,
        status: entry.Status ?? '',
        components: componentsFromDbus(entry.Components),
    };
}

// The one non-AirPods device to show, or null. `airpodsAddress` is the
// daemon's Address property -- the AirPods are a BlueZ headset too, and
// without this they would be shown as their own "other" device. When the
// daemon is not running the address is unknown and nothing is excluded,
// which at worst shows the AirPods under their BlueZ name.
//
// Several at once is rare; prefer one that reports a battery, then sort by
// address so the choice does not flicker between renders.
export function pickOtherDevice(devices, airpodsAddress) {
    const candidates = (devices ?? [])
        .filter(d => isEarbudDevice(d) && !sameAddress(d.address, airpodsAddress));
    if (!candidates.length)
        return null;
    candidates.sort((a, b) => {
        const pa = hasReading(a) ? 0 : 1;
        const pb = hasReading(b) ? 0 : 1;
        if (pa !== pb)
            return pa - pb;
        return (a.address ?? '').localeCompare(b.address ?? '');
    });
    return Object.assign({}, candidates[0], {othersCount: candidates.length - 1});
}

export function otherName(dev) {
    return dev.name || dev.address || 'Headphones';
}

// A bud level for the roomy header line: "100%", "90% charging", or the dash.
function budText(c) {
    const t = levelText(c);
    return c?.charging && t !== DASH ? `${t} charging` : t;
}

export function otherSubtitle(dev) {
    const pods = fastPairPods(dev);
    if (pods)
        return `L ${levelText(pods.left)} ${SEP} R ${levelText(pods.right)}`;
    return hasPercentage(dev) ? `${dev.percentage}%` : 'Connected';
}

export function otherHeaderSubtitle(dev) {
    const pods = fastPairPods(dev);
    let base;
    if (pods) {
        base = `Left ${budText(pods.left)} ${SEP} Right ${budText(pods.right)}`;
        // Only when the case actually reports; a case with no battery sends
        // "unknown" forever and a permanent dash would read as a fault.
        if (pods.case?.level !== undefined && pods.case?.level !== null)
            base += ` ${SEP} Case ${budText(pods.case)}`;
    } else if (hasPercentage(dev)) {
        base = `Battery ${dev.percentage}%`;
    } else {
        base = 'Connected · this device does not report its battery';
    }
    if (dev.othersCount > 0)
        return `${base} ${SEP} ${dev.othersCount} more connected`;
    return base;
}

// ---------------------------------------------------------------------------
// Everything the tile shows, in one object, so extension.js only assigns.
//
// `other` is pickOtherDevice()'s result. When it is set it wins, and the
// AirPods state moves down into the menu's detail line so it is not lost.
export function tileModel(view, other) {
    if (other) {
        const name = otherName(other);
        return {
            visible: true,
            title: name,
            subtitle: otherSubtitle(other),
            headerTitle: name,
            headerSubtitle: otherHeaderSubtitle(other),
            // Live: BlueZ withdraws the object when the device disconnects.
            checked: true,
            warning: false,
            detail: view.daemonPresent
                ? `AirPods: ${subtitle(view)}`
                : 'AirPods: airprobed not running',
        };
    }
    const warn = hasWarning(view);
    return {
        visible: view.daemonPresent,
        title: 'AirPods',
        subtitle: subtitle(view),
        headerTitle: 'AirPods',
        headerSubtitle: headerSubtitle(view),
        checked: view.channelOpen && view.haveBattery,
        warning: warn,
        detail: warn ? warningText(view) : `Phase: ${view.phase}`,
    };
}
