// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 Tuomas Airaksinen

// The watch is a watchapp (not an always-running watchface), so the AppMessage
// sent on `webviewclosed` only lands if the app happened to be open at Save
// time. To make config delivery reliable, the watch asks for its config on
// launch (an inbound AppMessage) and the phone replies with the values it
// persisted on the last Save. This module builds that reply.

// Build the dict to re-send to the watch from persisted values, or null when
// nothing was ever saved on this phone — in that case we stay silent so we do
// NOT clobber whatever the watch already has persisted. `get` reads a stored
// string by key (e.g. window.localStorage.getItem), returning null if absent.
// Returns a Record (not a fixed shape) so it's directly assignable to
// Pebble.sendAppMessage's parameter type.
export function resendDict(get: (k: string) => string | null): Record<string, any> | null {
  const tc = get('timer_config');
  if (tc === null) { return null; }
  const rf = get('running_first');
  const ie = get('idle_exit');
  const oso = get('overtime_stay_open');
  const bs = parseInt(get('battery_saver') || '', 10);
  const ls = get('launch_sync');
  const dfa = get('default_finish_action');
  const roc = get('run_on_create');
  const kbnew = get('keyboard_on_new_timer');
  const kbtouch = get('keyboard_on_main_touch');
  const ars = get('auto_return_start');
  const aro = get('auto_return_stop');
  const vp = get('vibe_pattern');
  const av = get('audio_volume');
  const dve = get('default_vibration_enabled');
  const dse = get('default_sound_enabled');
  return {
    TimerConfig: tc,
    SortOrder: parseInt(get('sort_order') || '0', 10) || 0,
    AutoReturnStart: ars === null ? 1 : (parseInt(ars, 10) ? 1 : 0),
    AutoReturnStop: aro === null ? 1 : (parseInt(aro, 10) ? 1 : 0),
    RunningFirst: rf === null ? 1 : (parseInt(rf, 10) ? 1 : 0),
    IdleExitSec: ie === null ? 15 : (parseInt(ie, 10) || 0),
    OvertimeStayOpen: oso === null ? 1 : (parseInt(oso, 10) ? 1 : 0),
    BatterySaverSec: isNaN(bs) ? 30 : bs,
    LaunchSync: ls === null ? 0 : (parseInt(ls, 10) ? 1 : 0),
    DefaultFinishAction: dfa === null ? 1 : (parseInt(dfa, 10) ? 1 : 0),
    RunOnCreate: roc === null ? 1 : (parseInt(roc, 10) ? 1 : 0),
    KeyboardOnNewTimer: kbnew === null ? 1 : (parseInt(kbnew, 10) ? 1 : 0),
    KeyboardOnMainTouch: kbtouch === null ? 0 : (parseInt(kbtouch, 10) ? 1 : 0),
    VibePattern: vp === null ? 0 : (parseInt(vp, 10) || 0),
    AudioVolume: av === null ? 0 : (parseInt(av, 10) || 0),
    DefaultVibrationEnabled: dve === null ? 1 : (parseInt(dve, 10) ? 1 : 0),
    DefaultSoundEnabled: dse === null ? 1 : (parseInt(dse, 10) ? 1 : 0),
  };
}
