#!/usr/bin/env gjs -m
// SPDX-License-Identifier: GPL-2.0-or-later
//
// format-check.js -- runs format.js against synthetic states and prints what
// the tile would say. NOT shipped inside the extension directory; it is a
// development tool, and the extension folder should contain only what GNOME
// Shell loads.
//
//   gjs -m shell-extension/tests/format-check.js
//
// WHY IT EXISTS. Airprobe has no trace channel in the container -- no
// Bluetooth, no pods, and now no GNOME Shell either. This is the first thing
// in the project that can actually be RUN where it is written, and it only
// works because format.js imports nothing. Exit code is nonzero if any
// expectation fails, so it is a check and not just a demo.

import {subtitle, headerSubtitle, formatAge, hasWarning, warningText,
        componentsFromDbus, isEarbudDevice, pickOtherDevice, otherSubtitle,
        otherHeaderSubtitle, tileModel, fastPairFromDbus}
    from '../airprobe@scott8420.github.io/format.js';

let failures = 0;

function expect(label, got, want) {
    const ok = got === want;
    if (!ok)
        failures++;
    print(`${ok ? 'ok  ' : 'FAIL'}  ${label.padEnd(34)} ${JSON.stringify(got)}`);
    if (!ok)
        print(`      wanted: ${JSON.stringify(want)}`);
}

function view(over = {}) {
    return Object.assign({
        daemonPresent: true,
        phase: 'listening',
        channelOpen: true,
        status: 'listening',
        haveBattery: true,
        parseRefusals: 0,
        ageMs: 1200,
        components: {
            left:  {status: 'discharging', level: 86, rawLevel: 86},
            right: {status: 'discharging', level: 83, rawLevel: 83},
            case:  {status: 'disconnected', rawLevel: 0},
        },
    }, over);
}

print('--- subtitle ---');

expect('live, both pods',
    subtitle(view()),
    'L 86% \u00b7 R 83%');

expect('worst case width',
    subtitle(view({components: {
        left:  {status: 'charging', level: 100, rawLevel: 100},
        right: {status: 'charging', level: 100, rawLevel: 100},
    }})),
    'L 100% \u00b7 R 100%');

// One pod reporting. The absent side is a dash, never a silently dropped
// half and never a zero.
expect('right absent from packet',
    subtitle(view({components: {
        left: {status: 'discharging', level: 86, rawLevel: 86},
    }})),
    'L 86% \u00b7 R \u2014');

expect('left present but unreadable',
    subtitle(view({components: {
        left:  {status: 'disconnected', rawLevel: 0},
        right: {status: 'discharging', level: 83, rawLevel: 83},
    }})),
    'L \u2014 \u00b7 R 83%');

// Pods went back to the phone. The caveat leads, so a narrow tile truncates
// the numbers and keeps the doubt.
expect('stale reading',
    subtitle(view({channelOpen: false, phase: 'closed', ageMs: 252000})),
    '4 min ago \u00b7 L 86% \u00b7 R 83%');

expect('stale, seconds old',
    subtitle(view({channelOpen: false, ageMs: 8000})),
    'just now \u00b7 L 86% \u00b7 R 83%');

expect('stale, hours old',
    subtitle(view({channelOpen: false, ageMs: 3 * 3600 * 1000})),
    '3 hr ago \u00b7 L 86% \u00b7 R 83%');

expect('connected, nothing pushed yet',
    subtitle(view({haveBattery: false, ageMs: -1, components: {}})),
    'Waiting for a reading');

expect('mid-handshake',
    subtitle(view({haveBattery: false, phase: 'wait-features-ack',
                   ageMs: -1, components: {}})),
    'Connecting\u2026');

expect('pods elsewhere, never read',
    subtitle(view({channelOpen: false, phase: 'closed', haveBattery: false,
                   ageMs: -1, components: {}})),
    'Not connected');

// Case reporting but both pods absent: the tile is about the pods, so this
// is "no pod reading", not a case percentage wearing a pod's label.
expect('case only',
    subtitle(view({components: {case: {status: 'charging', level: 90, rawLevel: 90}}})),
    'No pod reading');

expect('daemon gone',
    subtitle(view({daemonPresent: false})),
    'airprobed not running');

print('\n--- header subtitle ---');

expect('header, live',
    headerSubtitle(view({status: 'listening on AAP'})),
    'listening on AAP');

expect('header, stale',
    headerSubtitle(view({channelOpen: false, ageMs: 252000,
                         status: 'channel closed by peer'})),
    'Last reading 4 min ago \u00b7 channel closed by peer');

expect('header, connect failure keeps the diagnosis',
    headerSubtitle(view({channelOpen: false, haveBattery: false, ageMs: -1,
                         status: 'connect failed: ECONNREFUSED -- pods are on another host'})),
    'connect failed: ECONNREFUSED -- pods are on another host');

print('\n--- age ---');

expect('no reading at all', formatAge(-1), 'age unknown');
expect('undefined age', formatAge(undefined), 'age unknown');
expect('under a minute', formatAge(30000), 'just now');
expect('one minute', formatAge(61000), '1 min ago');
expect('one hour', formatAge(3600 * 1000), '1 hr ago');
expect('one day', formatAge(26 * 3600 * 1000), '1 day ago');

print('\n--- warnings ---');

expect('clean', hasWarning(view()), false);
expect('refusals', hasWarning(view({parseRefusals: 2})), true);
expect('refusal wording',
    warningText(view({parseRefusals: 2})),
    '2 battery packets were refused by the parser');
expect('framing anomaly',
    hasWarning(view({components: {
        left: {status: 'discharging', level: 86, rawLevel: 86, framingAnomaly: true},
    }})),
    true);
expect('framing wording',
    warningText(view({parseRefusals: 1, components: {
        right: {status: 'discharging', level: 83, rawLevel: 83, framingAnomaly: true},
    }})),
    '1 battery packet was refused by the parser; unexpected framing on: right');
expect('no daemon is not a warning',
    hasWarning(view({daemonPresent: false, parseRefusals: 3})), false);

print('\n--- D-Bus mapping ---');

// What recursiveUnpack() hands us for a packet with one readable pod, one
// unreadable case, and nothing at all from the right.
const mapped = componentsFromDbus({
    left: {Status: 'discharging', Level: 86, RawLevel: 86},
    case: {Status: 'disconnected', RawLevel: 0},
});
expect('left level survives', mapped.left.level, 86);
expect('right stays absent', mapped.right, undefined);
expect('unreadable case has NO level key',
    Object.hasOwn(mapped.case, 'level'), false);
expect('raw byte kept anyway', mapped.case.rawLevel, 0);
expect('and it renders as a dash, not 0%',
    subtitle(view({components: mapped})), 'L 86% \u00b7 R \u2014');
expect('framing flag defaults false', mapped.left.framingAnomaly, false);
expect('framing flag read when set',
    componentsFromDbus({left: {Status: 'x', RawLevel: 1, FramingAnomaly: true}})
        .left.framingAnomaly, true);

print('\n--- other earbuds ---');

const AIRPODS = 'AA:BB:CC:DD:EE:FF';
const A2DP = '0000110b-0000-1000-8000-00805f9b34fb';

function dev(over = {}) {
    return Object.assign({
        address: '11:22:33:44:55:66',
        name: 'JBL Tune Beam',
        icon: 'audio-headset',
        connected: true,
        uuids: [A2DP],
    }, over);
}
const airpodsInBluez = dev({address: AIRPODS.toLowerCase(), name: "Scott's AirPods"});

expect('headset is earbuds', isEarbudDevice(dev()), true);
expect('headphones is earbuds', isEarbudDevice(dev({icon: 'audio-headphones'})), true);
expect('disconnected is not', isEarbudDevice(dev({connected: false})), false);
expect('speaker class, no audio uuid', isEarbudDevice(dev({icon: 'audio-card', uuids: []})), false);
expect('wrong icon but A2DP sink counts', isEarbudDevice(dev({icon: 'audio-card'})), true);
expect('HFP only, odd icon',
    isEarbudDevice(dev({icon: 'phone', uuids: ['0000111E-0000-1000-8000-00805F9B34FB']})), true);
expect('mouse is not', isEarbudDevice(dev({icon: 'input-mouse', uuids: []})), false);
expect('no icon, A2DP sink', isEarbudDevice(dev({icon: undefined})), true);
expect('no icon, no audio uuid',
    isEarbudDevice(dev({icon: undefined, uuids: ['00001812-0000-1000-8000-00805f9b34fb']})), false);

expect('only AirPods connected -> none',
    pickOtherDevice([airpodsInBluez], AIRPODS), null);
expect('AirPods match is case-insensitive',
    pickOtherDevice([airpodsInBluez], AIRPODS.toLowerCase()), null);
expect('JBL beside AirPods is picked',
    pickOtherDevice([airpodsInBluez, dev()], AIRPODS)?.name, 'JBL Tune Beam');
expect('daemon absent excludes nothing',
    pickOtherDevice([airpodsInBluez], '')?.name, "Scott's AirPods");
expect('prefers one that reports battery',
    pickOtherDevice([dev({address: '00:00:00:00:00:01', name: 'A'}),
                     dev({address: '00:00:00:00:00:02', name: 'B', percentage: 40})],
                    AIRPODS)?.name, 'B');

expect('subtitle with battery', otherSubtitle(dev({percentage: 70})), '70%');
expect('subtitle without battery', otherSubtitle(dev()), 'Connected');
expect('real 0% is 0%, not "Connected"', otherSubtitle(dev({percentage: 0})), '0%');
expect('header with battery',
    otherHeaderSubtitle(dev({percentage: 70, othersCount: 0})), 'Battery 70%');
expect('header, more than one',
    otherHeaderSubtitle(dev({percentage: 70, othersCount: 1})),
    'Battery 70% · 1 more connected');

print('\n--- other earbuds: Fast Pair per-bud battery ---');

// Shaped like the daemon's FastPair entry after recursiveUnpack(), from the
// real VIBE BUDS reading: L 100, R 90, case 0x7F (no battery in the case).
const fpEntry = {
    Name: 'JBL VIBE BUDS', ChannelOpen: true, HaveBattery: true,
    Status: 'listening on RFCOMM channel 17', ModelId: 'EE59AE',
    Components: {
        left:  {Status: 'discharging', Level: 100, RawLevel: 100, Charging: false},
        right: {Status: 'discharging', Level: 90, RawLevel: 90, Charging: false},
        case:  {Status: 'unknown', RawLevel: 127, Charging: false},
    },
};
const fp = fastPairFromDbus(fpEntry);
expect('fast pair: case has no level', fp.components.case.level, undefined);
const vibe = dev({name: 'JBL VIBE BUDS', percentage: 100, fastPair: fp});
expect('fast pair beats Battery1 on tile', otherSubtitle(vibe), 'L 100% · R 90%');
expect('fast pair header, unknown case hidden',
    otherHeaderSubtitle(Object.assign({othersCount: 0}, vibe)), 'Left 100% · Right 90%');
const charging = fastPairFromDbus(Object.assign({}, fpEntry, {Components: {
    left:  {Status: 'charging', Level: 80, RawLevel: 208, Charging: true},
    right: {Status: 'discharging', Level: 65, RawLevel: 65, Charging: false},
    case:  {Status: 'discharging', Level: 40, RawLevel: 40, Charging: false},
}}));
expect('fast pair header, charging and case',
    otherHeaderSubtitle(Object.assign({othersCount: 0}, dev({fastPair: charging}))),
    'Left 80% charging · Right 65% · Case 40%');
const waiting = fastPairFromDbus(Object.assign({}, fpEntry, {HaveBattery: false, Components: {}}));
expect('fast pair, no reading yet -> Battery1',
    otherSubtitle(dev({percentage: 100, fastPair: waiting})), '100%');
expect('fast pair, no reading, no Battery1',
    otherSubtitle(dev({fastPair: waiting})), 'Connected');
expect('fast pair counts as a reading when picking',
    pickOtherDevice([dev({address: '00:00:00:00:00:01', name: 'A'}),
                     dev({address: '00:00:00:00:00:02', name: 'B', fastPair: fp})],
                    AIRPODS)?.name, 'B');
expect('fastPairFromDbus(undefined)', fastPairFromDbus(undefined), null);

print('\n--- tile model ---');

const jbl = pickOtherDevice([airpodsInBluez, dev({percentage: 70})], AIRPODS);
const m = tileModel(view(), jbl);
expect('other wins the title', m.title, 'JBL Tune Beam');
expect('other wins the subtitle', m.subtitle, '70%');
expect('AirPods moves to the menu', m.detail, 'AirPods: L 86% · R 83%');
expect('other is live', m.checked, true);
expect('shown even without the daemon',
    tileModel(view({daemonPresent: false}), jbl).visible, true);
expect('no daemon, menu says so',
    tileModel(view({daemonPresent: false}), jbl).detail, 'AirPods: airprobed not running');

const a = tileModel(view(), null);
expect('no other -> AirPods title', a.title, 'AirPods');
expect('no other -> AirPods subtitle', a.subtitle, 'L 86% · R 83%');
expect('no other, no daemon -> hidden',
    tileModel(view({daemonPresent: false}), null).visible, false);
expect('no other, refusals -> warning detail',
    tileModel(view({parseRefusals: 1}), null).detail,
    '1 battery packet was refused by the parser');

print('');
if (failures) {
    print(`${failures} FAILED`);
    imports.system.exit(1);
}
print('all checks passed');
