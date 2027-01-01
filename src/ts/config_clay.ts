// SPDX-License-Identifier: GPL-3.0-only
// Copyright (c) 2026 Tuomas Airaksinen

// Clay config for the Countdown timer app. The single `timerList` custom
// component (messageKey 'TimerList') is a Clay-only key (NOT in package.json
// messageKeys) — index.ts serializes it to the real CString key 'TimerConfig'
// on save, exactly as TimeStyle maps WidgetList -> SettingWidgetList.
// `KeyboardOptions` and `AutoReturnOptions` (checkboxgroups) are the same
// trick, for a different reason: autoHandleEvents is off, so we build the
// AppMessage dict ourselves instead of letting Clay's own
// `prepareSettingsForAppMessage` split an array-syntax messageKey into
// consecutive int keys — a raw array value assigned to one key on a
// manually-built dict is sent as a single array-typed AppMessage tuple, not
// split, so it must NOT be declared as an array-syntax key in package.json.
// index.ts decomposes each boolean array into two real scalar keys instead:
// KeyboardOnNewTimer / KeyboardOnMainTouch, AutoReturnStart / AutoReturnStop, and
// DefaultVibrationEnabled / DefaultSoundEnabled.
const config = [
  {
    type: 'section',
    items: [
      { type: 'heading', defaultValue: 'Saved timers' },
      { type: 'text', defaultValue:
        'Add & label saved timers below.<br><br>' +
        'Saved timers are not deleted after they finish, and can be reused.<br><br>' +
        'Can be configured also on the watch.'
      },
      { type: 'timerList', messageKey: 'TimerList', defaultValue: [{ name: '', seconds: 0 }] },
    ],
  },
  {
    type: 'section',
    items: [
      { type: 'heading', defaultValue: 'New timer defaults' },
      { type: 'text', defaultValue:
        'Defaults for newly created timers. Can be changed per timer from the watch\'s timer edit menu.'
      },
      // radiogroup values MUST be strings (Clay gotcha); index.ts parseInts on save.
      { type: 'radiogroup', messageKey: 'DefaultFinishAction', label: 'After finished action',
        defaultValue: '1', options: [
          { label: 'Save timer', value: '0' },
          { label: 'Delete timer', value: '1' },
        ] },
      { type: 'checkboxgroup', messageKey: 'NewTimerSoundOptions',
        label: 'Alarm signal',
        defaultValue: [true, true],
        options: ['Vibration', 'Sound'] },
    ],
  },
  {
    type: 'section',
    items: [
      { type: 'heading', defaultValue: 'Alarm signal' },
      // select values MUST be strings (Clay); index.ts parseInts on save.
      { type: 'select', messageKey: 'VibePattern', label: 'Vibration pattern',
        defaultValue: '0', options: [
          { label: 'Double', value: '0' },
          { label: 'Short', value: '1' },
          { label: 'Long', value: '2' },
        ] },
      { type: 'slider', messageKey: 'AudioVolume', label: 'Beep volume (0 to disable)',
        defaultValue: 0, min: 0, max: 100, step: 5 },
    ],
  },
  {
    type: 'section',
    items: [
      { type: 'heading', defaultValue: 'Display' },
      // radiogroup values MUST be strings (Clay gotcha); index.ts parseInts on save.
      { type: 'radiogroup', messageKey: 'SortOrder', label: 'Sort timers on watch by',
        defaultValue: '0', options: [
          { label: 'Most recently used', value: '0' },
          { label: 'Shortest remaining first', value: '1' },
          { label: 'Longest remaining first', value: '2' },
        ] },
      { type: 'toggle', messageKey: 'RunningFirst',
        label: 'Show running timers at the top', defaultValue: true },
      { type: 'checkboxgroup', messageKey: 'KeyboardOptions',
        label: 'Show label keyboard',
        description: 'Prompt for label after picking duration for a new timer',
        defaultValue: [true, false],
        options: ['"+ New timer"', 'Main view touch dial'] },
    ],
  },
  {
    type: 'section',
    items: [
      { type: 'heading', defaultValue: 'App behavior' },
      { type: 'toggle', messageKey: 'LaunchSync',
        label: 'Launch-sync timer starts',
        description: 'When on, starting a timer subtracts the elapsed time since app launch from the timer.',
        defaultValue: false },
      { type: 'toggle', messageKey: 'RunOnCreate',
        label: 'Run timer when created',
        description: 'When off, a newly created timer starts out stopped instead of running immediately.',
        defaultValue: true },
      { type: 'checkboxgroup', messageKey: 'AutoReturnOptions',
        label: 'Return to watchface',
        description: 'When on, the app closes back to the watchface after you start or stop a ' +
          'timer from the app itself. Dismissing the full-screen alarm always returns to ' +
          'whatever you had open before it fired instead.',
        defaultValue: [true, true],
        options: ['After starting a timer', 'After stopping a timer'] },
      // select values MUST be strings (Clay); index.ts parseInts on save.
      { type: 'select', messageKey: 'IdleExitSec',
        label: 'Return to watchface when idle',
        description: 'Close back to the watchface after this many seconds with no button press in the timer list or detail view. Off disables it.',
        defaultValue: '15', options: [
          { label: 'Off', value: '0' },
          { label: '10 seconds', value: '10' },
          { label: '15 seconds', value: '15' },
          { label: '30 seconds', value: '30' },
          { label: '60 seconds', value: '60' },
        ] },
      { type: 'toggle', messageKey: 'OvertimeStayOpen',
        label: 'Stay open during overtime',
        description: 'When on, the app does not return to the watchface when idle while any timer is in overtime.',
        defaultValue: true },
      { type: 'select', messageKey: 'BatterySaverSec',
        label: 'Battery saver',
        description: 'Hides seconds & updates the screen only about once a minute when the watch has not been used for this long. Any button press or touch brings the seconds back, & a countdown\'s last minute always shows them. Alarms are not affected.',
        defaultValue: '30',
        options: [
          { label: 'Off', value: '0' },
          { label: 'After 30 seconds', value: '30' },
          { label: 'After 1 minute', value: '60' },
          { label: 'After 5 minutes', value: '300' },
        ] },
    ],
  },
  { type: 'submit', defaultValue: 'Save' },
];

export = config;
