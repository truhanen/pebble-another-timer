// SPDX-License-Identifier: GPL-3.0-only
#include "timer_calc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
  Timer t[MAX_TIMERS];

  // --- tc_parse_config ---
  int n = tc_parse_config("Egg\x1f""300\x1e""Tea\x1f""120", t, MAX_TIMERS);
  assert(n == 2);
  assert(strcmp(t[0].name, "Egg") == 0 && t[0].duration == 300);
  assert(t[0].state == TS_IDLE && t[0].remaining == 300);
  assert(strcmp(t[1].name, "Tea") == 0 && t[1].duration == 120);
  assert(tc_parse_config("", t, MAX_TIMERS) == 0);
  // skip zero/invalid durations; cap at MAX_TIMERS
  assert(tc_parse_config("a\x1f""0\x1e""b\x1f""60", t, MAX_TIMERS) == 1);
  assert(strcmp(t[0].name, "b") == 0);
  // custom is false because tc_parse_config zeroes the struct (it doesn't set custom explicitly)
  assert(t[0].custom == false);
  // legacy 2-field records (no id) parse as id 0; a 3rd field is the id
  assert(t[0].id == 0);
  int n2 = tc_parse_config("Egg\x1f""300\x1f""42", t, MAX_TIMERS);
  assert(n2 == 1 && t[0].id == 42);

  // --- tc_format_remaining ---
  char b[16];
  tc_format_remaining(b, sizeof(b), 0);     assert(strcmp(b, "0:00") == 0);
  tc_format_remaining(b, sizeof(b), 65);    assert(strcmp(b, "1:05") == 0);
  tc_format_remaining(b, sizeof(b), 599);   assert(strcmp(b, "9:59") == 0);
  tc_format_remaining(b, sizeof(b), 3600);  assert(strcmp(b, "1:00:00") == 0);
  tc_format_remaining(b, sizeof(b), 3725);  assert(strcmp(b, "1:02:05") == 0);
  tc_format_remaining(b, sizeof(b), -65);   assert(strcmp(b, "-1:05") == 0);  // overtime

  // --- tc_format_fixed (always HH:MM:SS, leading zeros) ---
  tc_format_fixed(b, sizeof(b), 0);     assert(strcmp(b, "00:00:00") == 0);
  tc_format_fixed(b, sizeof(b), 5);     assert(strcmp(b, "00:00:05") == 0);
  tc_format_fixed(b, sizeof(b), 65);    assert(strcmp(b, "00:01:05") == 0);
  tc_format_fixed(b, sizeof(b), 3725);  assert(strcmp(b, "01:02:05") == 0);
  tc_format_fixed(b, sizeof(b), -10);   assert(strcmp(b, "-00:00:10") == 0);

  // --- transitions + remaining_now ---
  Timer x; memset(&x, 0, sizeof(x)); x.duration = 300; x.remaining = 300; x.state = TS_IDLE;
  tc_start(&x, 1000);
  assert(x.state == TS_RUNNING && x.end_time == 1300 && x.last_used == 1000);
  assert(tc_remaining_now(&x, 1000) == 300);
  assert(tc_remaining_now(&x, 1290) == 10);
  assert(tc_remaining_now(&x, 1400) == -100);   // overtime: negative, not clamped at 0
  char ob[16]; tc_format_remaining(ob, sizeof(ob), tc_remaining_now(&x, 1400));
  assert(strcmp(ob, "-1:40") == 0);   // overtime counts up past zero, not stuck at 0:00
  tc_pause(&x, 1290);
  assert(x.state == TS_PAUSED && x.remaining == 10 && x.last_used == 1290);
  tc_start(&x, 2000);
  assert(x.end_time == 2010);                 // resumes from remaining
  tc_reset(&x, 2500);
  assert(x.state == TS_IDLE && x.remaining == 300 && x.last_used == 2500);

  // pause mid-overtime: remaining is preserved negative, not clamped to 0 -
  // and resuming continues from that same overtime offset instead of
  // restarting from the full duration.
  Timer po; memset(&po, 0, sizeof(po)); po.duration = 300; po.remaining = 300; po.state = TS_IDLE;
  tc_start(&po, 1000);                        // RUNNING, end_time = 1300
  assert(tc_remaining_now(&po, 1330) == -30);  // 30s into overtime
  tc_pause(&po, 1330);
  assert(po.state == TS_PAUSED && po.remaining == -30 && po.last_used == 1330);
  tc_start(&po, 2000);
  assert(po.state == TS_RUNNING && po.end_time == 1970);  // 2000 + (-30): resumes still 30s overtime
  assert(tc_is_overtime(&po, 2000) == true);

  // --- tc_extend: run for N more secs from now, regardless of prior state ---
  // (overtime: RUNNING with end_time already passed, alarm_pending/notified set)
  Timer ex; memset(&ex, 0, sizeof(ex)); ex.duration = 300; ex.state = TS_RUNNING; ex.end_time = 100;
  ex.alarm_pending = true; ex.alarm_notified = true;
  tc_extend(&ex, 60, 5000);
  assert(ex.state == TS_RUNNING && ex.end_time == 5060 && ex.last_used == 5000);
  assert(ex.alarm_pending == false && ex.alarm_notified == false); // extending ends the episode

  // --- expiry: no more TS_DONE - the timer stays RUNNING ("overtime"). The
  // one-shot "just crossed zero" guard is alarm_notified (NOT alarm_pending):
  // a perpetually-overtime timer keeps end_time <= now forever, so a "Run
  // overtime" dismissal (which only clears alarm_pending, see below) must not
  // let it re-fire on the very next sweep. ---
  Timer y; memset(&y, 0, sizeof(y)); y.duration = 60; y.state = TS_RUNNING; y.end_time = 100;
  assert(tc_check_expiry(&y, 50) == false);
  assert(tc_check_expiry(&y, 100) == true && y.state == TS_RUNNING);
  assert(y.alarm_pending == true && y.alarm_notified == true);
  assert(tc_is_overtime(&y, 100) == true);
  assert(tc_check_expiry(&y, 200) == false); // already alarm_notified, not re-fired
  assert(tc_is_overtime(&y, 200) == true);   // still overtime even though not re-fired
  // "Run overtime" dismissal: clears alarm_pending only, leaving alarm_notified
  // set - tc_check_expiry must still not re-fire afterwards.
  y.alarm_pending = false;
  assert(tc_check_expiry(&y, 300) == false);
  assert(tc_is_overtime(&y, 300) == true);

  // --- soonest_end ---
  Timer s[3]; memset(s, 0, sizeof(s));
  s[0].state = TS_RUNNING; s[0].end_time = 500;
  s[1].state = TS_PAUSED;  s[1].end_time = 0;
  s[2].state = TS_RUNNING; s[2].end_time = 300;
  int64_t soon;
  assert(tc_soonest_end(s, 3, 100, &soon) == true && soon == 300);
  Timer none[1]; memset(none, 0, sizeof(none)); none[0].state = TS_IDLE;
  assert(tc_soonest_end(none, 1, 100, &soon) == false);
  // overtime (end_time already passed) is excluded - nothing upcoming to wake
  // up for, and it must not become the "soonest" and trap a wakeup at +1s
  // forever while it sits unhandled.
  Timer ov[2]; memset(ov, 0, sizeof(ov));
  ov[0].state = TS_RUNNING; ov[0].end_time = 50;   // overtime at now=100
  ov[1].state = TS_RUNNING; ov[1].end_time = 400;  // still counting down
  assert(tc_soonest_end(ov, 2, 100, &soon) == true && soon == 400);
  Timer allov[1]; memset(allov, 0, sizeof(allov));
  allov[0].state = TS_RUNNING; allov[0].end_time = 50;
  assert(tc_soonest_end(allov, 1, 100, &soon) == false);   // only an overtime timer -> nothing to arm

  // --- display_order: SORT_MRU (most-recently-used first, ties by index) ---
  Timer d[3]; memset(d, 0, sizeof(d));
  d[0].last_used = 10; d[1].last_used = 0; d[2].last_used = 30;
  int order[3];
  tc_display_order(d, 3, SORT_MRU, 0, order, false);
  assert(order[0] == 2 && order[1] == 0 && order[2] == 1);

  // --- display_order: SORT_SHORTEST / SORT_LONGEST by remaining-at-now ---
  Timer e[3]; memset(e, 0, sizeof(e));
  e[0].state = TS_RUNNING; e[0].end_time = 1300;  // 300s left at now=1000
  e[1].state = TS_PAUSED;  e[1].remaining = 50;   // 50s
  e[2].state = TS_IDLE;    e[2].remaining = 120;  // 120s
  tc_display_order(e, 3, SORT_SHORTEST, 1000, order, false);
  assert(order[0] == 1 && order[1] == 2 && order[2] == 0);  // 50, 120, 300
  tc_display_order(e, 3, SORT_LONGEST, 1000, order, false);
  assert(order[0] == 0 && order[1] == 2 && order[2] == 1);  // 300, 120, 50

  // --- display_order: running_first floats RUNNING above non-running ---
  Timer rf[4]; memset(rf, 0, sizeof(rf));
  rf[0].state = TS_IDLE;    rf[0].last_used = 100;                         // non-running
  rf[1].state = TS_RUNNING; rf[1].end_time = 5000; rf[1].last_used = 10;   // running
  rf[2].state = TS_PAUSED;  rf[2].last_used = 200;                         // non-running
  rf[3].state = TS_RUNNING; rf[3].end_time = 6000; rf[3].last_used = 50;   // running
  int rford[4];
  // ON, MRU: running group first by last_used desc (3,1), then non-running (2,0)
  tc_display_order(rf, 4, SORT_MRU, 0, rford, true);
  assert(rford[0] == 3 && rford[1] == 1 && rford[2] == 2 && rford[3] == 0);
  // OFF: pure MRU desc -> 2(200), 0(100), 3(50), 1(10)
  tc_display_order(rf, 4, SORT_MRU, 0, rford, false);
  assert(rford[0] == 2 && rford[1] == 0 && rford[2] == 3 && rford[3] == 1);

  // --- reconcile: id match keeps RUNNING state; unmatched id is new ---
  Timer cur[1]; memset(cur, 0, sizeof(cur));
  cur[0].id = 1; strcpy(cur[0].name, "Egg"); cur[0].duration = 300; cur[0].state = TS_RUNNING;
  cur[0].end_time = 9999; cur[0].last_used = 42;
  Timer cfg[2]; memset(cfg, 0, sizeof(cfg));
  cfg[0].id = 1; strcpy(cfg[0].name, "Egg"); cfg[0].duration = 300; cfg[0].state = TS_IDLE; cfg[0].remaining = 300;
  cfg[1].id = 2; strcpy(cfg[1].name, "New"); cfg[1].duration = 60; cfg[1].state = TS_IDLE; cfg[1].remaining = 60;
  Timer outr[MAX_TIMERS]; int srci[MAX_TIMERS];
  int rn = tc_reconcile(cur, 1, cfg, 2, outr, srci);
  assert(rn == 2);
  assert(outr[0].state == TS_RUNNING && outr[0].end_time == 9999 && outr[0].last_used == 42);
  assert(srci[0] == 0);
  assert(outr[1].state == TS_IDLE && outr[1].duration == 60 && strcmp(outr[1].name, "New") == 0);
  assert(srci[1] == -1);

  // --- reconcile: same id, changed name+duration (a phone-side edit-in-place) keeps
  // the running state instead of being treated as delete+new (the bug this fixes) ---
  Timer cure[1]; memset(cure, 0, sizeof(cure));
  cure[0].id = 5; strcpy(cure[0].name, "Egg"); cure[0].duration = 300; cure[0].state = TS_RUNNING;
  cure[0].end_time = 8888; cure[0].last_used = 7;
  Timer cfge[1]; memset(cfge, 0, sizeof(cfge));
  cfge[0].id = 5; strcpy(cfge[0].name, "Eggs Renamed"); cfge[0].duration = 600;
  cfge[0].state = TS_IDLE; cfge[0].remaining = 600;
  Timer outre[MAX_TIMERS]; int srcie[MAX_TIMERS];
  int rne = tc_reconcile(cure, 1, cfge, 1, outre, srcie);
  assert(rne == 1);
  assert(outre[0].state == TS_RUNNING && outre[0].end_time == 8888);
  assert(strcmp(outre[0].name, "Eggs Renamed") == 0 && outre[0].duration == 600);
  assert(srcie[0] == 0);

  // --- reconcile: reordering (same ids, different slots) - state follows id, not slot ---
  Timer curo[2]; memset(curo, 0, sizeof(curo));
  curo[0].id = 10; strcpy(curo[0].name, "A"); curo[0].duration = 60; curo[0].state = TS_IDLE; curo[0].remaining = 60;
  curo[1].id = 20; strcpy(curo[1].name, "B"); curo[1].duration = 120; curo[1].state = TS_RUNNING; curo[1].end_time = 5555;
  Timer cfgo[2]; memset(cfgo, 0, sizeof(cfgo));
  cfgo[0].id = 20; strcpy(cfgo[0].name, "B"); cfgo[0].duration = 120; cfgo[0].remaining = 120;  // B moved to slot 0
  cfgo[1].id = 10; strcpy(cfgo[1].name, "A"); cfgo[1].duration = 60; cfgo[1].remaining = 60;
  Timer outro[MAX_TIMERS]; int srcio[MAX_TIMERS];
  int rno = tc_reconcile(curo, 2, cfgo, 2, outro, srcio);
  assert(rno == 2);
  assert(outro[0].id == 20 && outro[0].state == TS_RUNNING && outro[0].end_time == 5555 && srcio[0] == 1);
  assert(outro[1].id == 10 && outro[1].state == TS_IDLE && srcio[1] == 0);

  // a trailing custom row (id absent from cfg) is preserved, appended after config
  Timer cur2[2]; memset(cur2, 0, sizeof(cur2));
  cur2[0].id = 1; strcpy(cur2[0].name, "Egg"); cur2[0].duration = 300; cur2[0].state = TS_IDLE; cur2[0].remaining = 300;
  cur2[1].id = 30; cur2[1].duration = 600; cur2[1].state = TS_RUNNING; cur2[1].end_time = 7777; cur2[1].custom = true;
  Timer cfg2[1]; memset(cfg2, 0, sizeof(cfg2));
  cfg2[0].id = 1; strcpy(cfg2[0].name, "Egg"); cfg2[0].duration = 300; cfg2[0].state = TS_IDLE; cfg2[0].remaining = 300;
  Timer outr2[MAX_TIMERS]; int src2[MAX_TIMERS];
  int rn2 = tc_reconcile(cur2, 2, cfg2, 1, outr2, src2);
  assert(rn2 == 2);
  assert(outr2[1].state == TS_RUNNING && outr2[1].end_time == 7777 && outr2[1].custom == true);
  assert(src2[1] == 1);

  // a trailing NON-custom row (id not in cfg) is still dropped (true deletion, classic behavior)
  Timer cur3[2]; memset(cur3, 0, sizeof(cur3));
  cur3[0].id = 1; strcpy(cur3[0].name, "Egg"); cur3[0].duration = 300;
  cur3[1].id = 30; cur3[1].duration = 600; cur3[1].state = TS_RUNNING; cur3[1].custom = false;
  Timer outr3[MAX_TIMERS]; int src3[MAX_TIMERS];
  int rn3 = tc_reconcile(cur3, 2, cfg2, 1, outr3, src3);
  assert(rn3 == 1);

  // once the config grows to include the custom row's id, the flag clears (absorbed)
  Timer cfg4[2]; memset(cfg4, 0, sizeof(cfg4));
  cfg4[0].id = 1; strcpy(cfg4[0].name, "Egg"); cfg4[0].duration = 300; cfg4[0].remaining = 300;
  cfg4[1].id = 30; cfg4[1].duration = 600; cfg4[1].remaining = 600;
  Timer outr4[MAX_TIMERS]; int src4[MAX_TIMERS];
  int rn4 = tc_reconcile(cur2, 2, cfg4, 2, outr4, src4);
  assert(rn4 == 2);
  assert(outr4[1].state == TS_RUNNING && outr4[1].end_time == 7777 && outr4[1].custom == false);

  // --- tc_add: running extends end_time; paused grows remaining; stamps last_used ---
  Timer a; memset(&a, 0, sizeof(a)); a.duration = 300;
  tc_start(&a, 1000);                 // RUNNING, end_time = 1300
  tc_add(&a, 300, 1100);             // +5 min while running
  assert(a.state == TS_RUNNING && a.end_time == 1600 && a.last_used == 1100);
  assert(tc_remaining_now(&a, 1100) == 500);

  Timer p; memset(&p, 0, sizeof(p)); p.duration = 600; p.state = TS_PAUSED; p.remaining = 120;
  tc_add(&p, 60, 2000);             // +1 min while paused
  assert(p.state == TS_PAUSED && p.remaining == 180 && p.last_used == 2000);

  // idle: no-op (state and timing unchanged)
  Timer id; memset(&id, 0, sizeof(id)); id.duration = 90; id.state = TS_IDLE; id.remaining = 90;
  tc_add(&id, 600, 3000);
  assert(id.state == TS_IDLE && id.remaining == 90 && id.last_used == 0);
  // overtime (RUNNING, end_time already passed): +/- is now live, same as any
  // other RUNNING timer - this is what makes the overtime detail menu's +1/-1
  // rows actually do something (the old DONE state made them a silent no-op).
  Timer dn; memset(&dn, 0, sizeof(dn)); dn.state = TS_RUNNING; dn.end_time = 100; dn.alarm_pending = true;
  tc_add(&dn, 600, 3000);
  assert(dn.state == TS_RUNNING && dn.end_time == 700 && dn.last_used == 3000);

  // tc_add: leaving overtime (RUNNING) re-arms the one-shot alarm guard, so a
  // later crossing back through zero alarms again instead of being silently
  // swallowed by the guard from the earlier overtime episode.
  Timer re; memset(&re, 0, sizeof(re)); re.duration = 60; re.state = TS_RUNNING; re.end_time = 100;
  re.alarm_pending = true; re.alarm_notified = true;
  tc_add(&re, 1000, 500);              // 100 - overtime at now=500 -> 1100, back in the future
  assert(re.end_time == 1100 && re.alarm_pending == false && re.alarm_notified == false);
  assert(tc_check_expiry(&re, 1100) == true);   // crossing zero again fires a fresh alarm

  // tc_add: staying in overtime (RUNNING) must NOT clear the guard mid-episode
  Timer re2; memset(&re2, 0, sizeof(re2)); re2.state = TS_RUNNING; re2.end_time = 100;
  re2.alarm_pending = true; re2.alarm_notified = true;
  tc_add(&re2, 50, 500);                // 100 -> 150, still <= now=500: still overtime
  assert(re2.end_time == 150 && re2.alarm_pending == true && re2.alarm_notified == true);

  // tc_add: leaving overtime (PAUSED) re-arms the guard for the next resume
  Timer rp; memset(&rp, 0, sizeof(rp)); rp.state = TS_PAUSED; rp.remaining = -30;
  rp.alarm_pending = true; rp.alarm_notified = true;
  tc_add(&rp, 60, 700);                 // -30 -> 30: no longer overtime
  assert(rp.remaining == 30 && rp.alarm_pending == false && rp.alarm_notified == false);

  // tc_add: staying in overtime (PAUSED) must NOT clear the guard
  Timer rp2; memset(&rp2, 0, sizeof(rp2)); rp2.state = TS_PAUSED; rp2.remaining = -30;
  rp2.alarm_pending = true; rp2.alarm_notified = true;
  tc_add(&rp2, 10, 700);                // -30 -> -20: still overtime
  assert(rp2.remaining == -20 && rp2.alarm_pending == true && rp2.alarm_notified == true);

  // --- tc_start: non-running timers start from `remaining` (one-off adjust) ---
  // idle, remaining bumped above duration -> starts from remaining
  Timer si; memset(&si, 0, sizeof(si)); si.duration = 300; si.state = TS_IDLE; si.remaining = 420;
  tc_start(&si, 1000);
  assert(si.state == TS_RUNNING && si.end_time == 1420);
  // idle, remaining == duration (normal) -> unchanged behavior
  Timer sn; memset(&sn, 0, sizeof(sn)); sn.duration = 300; sn.state = TS_IDLE; sn.remaining = 300;
  tc_start(&sn, 1000);
  assert(sn.end_time == 1300);
  // RUNNING restarts from duration (regardless of `remaining`, which is stale
  // while running) - this is exactly what restarting an overtime timer does,
  // since overtime is just RUNNING with end_time in the past.
  Timer sr; memset(&sr, 0, sizeof(sr)); sr.duration = 300; sr.state = TS_RUNNING; sr.end_time = 9999;
  tc_start(&sr, 1000);
  assert(sr.end_time == 1300);
  // overtime specifically: end_time already passed, alarm_pending set -> restart
  // uses full duration and clears alarm_pending
  Timer sd; memset(&sd, 0, sizeof(sd)); sd.duration = 90; sd.state = TS_RUNNING; sd.end_time = 500;
  sd.alarm_pending = true;
  assert(tc_is_overtime(&sd, 1000) == true);
  tc_start(&sd, 1000);
  assert(sd.end_time == 1090 && sd.alarm_pending == false);

  // --- tc_detail_actions: ordered list per state ---
  // RUNNING is RUNNING regardless of overtime - same Stop/Pause/+/- menu
  // whether or not end_time has passed, and no Delete either way.
  DetailAction acts[7]; int an;
  an = tc_detail_actions(TS_RUNNING, acts);
  assert(an == 5 && acts[0] == DACT_STOP && acts[1] == DACT_PAUSE &&
         acts[2] == DACT_PLUS && acts[3] == DACT_MINUS && acts[4] == DACT_RESTART);
  an = tc_detail_actions(TS_PAUSED, acts);
  assert(an == 5 && acts[0] == DACT_STOP && acts[1] == DACT_START &&
         acts[2] == DACT_PLUS && acts[3] == DACT_MINUS && acts[4] == DACT_RESTART);
  an = tc_detail_actions(TS_IDLE, acts);
  assert(an == 4 && acts[0] == DACT_START && acts[1] == DACT_PLUS &&
         acts[2] == DACT_MINUS && acts[3] == DACT_RESTART);

  // --- stopwatch (0-length timer) and overtime hundredths ---
  {
    char b[24];
    Timer sw = { .duration = 0, .state = TS_IDLE };
    assert(tc_is_stopwatch(&sw));
    tc_extend(&sw, 0, 1000);
    sw.frac_ms = 400;                                   // started at 1000.400
    assert(tc_is_overtime(&sw, 1000));
    assert(!tc_check_expiry(&sw, 1000) && !sw.alarm_pending);   // never alarms
    assert(!tc_check_expiry(&sw, 5000) && !sw.alarm_pending);
    assert(tc_overtime_ms(&sw, 1000, 400) == 0);
    assert(tc_overtime_ms(&sw, 1000, 100) == 0);        // never negative
    assert(tc_overtime_ms(&sw, 1072, 740) == 72340);
    // pause keeps the fraction, resume continues from it
    tc_pause_ms(&sw, 1072, 740);
    assert(sw.state == TS_PAUSED && sw.remaining == -72 && sw.frac_ms == 340);
    assert(tc_overtime_ms(&sw, 9999, 999) == 72340);
    tc_resume_overtime(&sw, 2000, 100);
    assert(sw.state == TS_RUNNING && tc_overtime_ms(&sw, 2000, 100) == 72340);
    assert(tc_overtime_ms(&sw, 2001, 0) == 73240);
    // pausing within the first second
    tc_extend(&sw, 0, 3000); sw.frac_ms = 900;
    tc_pause_ms(&sw, 3001, 100);
    assert(sw.remaining == 0 && sw.frac_ms == 200);
    tc_resume_overtime(&sw, 4000, 0);
    assert(tc_overtime_ms(&sw, 4000, 0) == 200);
    tc_reset(&sw, 5000);
    assert(sw.state == TS_IDLE && sw.frac_ms == 0);

    // a countdown still alarms, and its overtime counts from the alarm second
    Timer cd = { .duration = 60, .remaining = 60, .state = TS_IDLE };
    tc_start(&cd, 100);
    assert(tc_check_expiry(&cd, 160) && cd.alarm_pending);
    assert(tc_overtime_ms(&cd, 160, 250) == 250);
    // pausing before zero is unchanged
    tc_start(&cd, 100);
    tc_pause_ms(&cd, 130, 777);
    assert(cd.remaining == 30 && cd.frac_ms == 0);
    // leaving overtime drops the fraction
    tc_extend(&cd, 60, 100);
    tc_pause_ms(&cd, 165, 300);
    assert(cd.remaining == -5 && cd.frac_ms == 300);
    tc_add(&cd, 60, 170);
    assert(cd.remaining == 55 && cd.frac_ms == 0);

    tc_format_overtime_cs(b, sizeof(b), 0);        assert(strcmp(b, "-00:00.00") == 0);
    tc_format_overtime_cs(b, sizeof(b), 72349);    assert(strcmp(b, "-01:12.34") == 0);
    tc_format_overtime_cs(b, sizeof(b), 3599999);  assert(strcmp(b, "-59:59.99") == 0);
  }

  // --- tc_saver_tick_ms (battery saver tick) ---
  {
    Timer t = { .duration = 600, .state = TS_IDLE };
    assert(tc_saver_tick_ms(&t, 1000, 0) == 60000);
    tc_extend(&t, 600, 1000);                                    // ends at 1600
    assert(tc_saver_tick_ms(&t, 1000, 0) == 1000);         // 10:00 -> 9:59
    assert(tc_saver_tick_ms(&t, 1001, 0) == 59000);        // elapsed 0:01 -> 1:00
    assert(tc_saver_tick_ms(&t, 1001, 400) == 58600);
    assert(tc_saver_tick_ms(&t, 1060, 0) == 1000);         // 9:00 -> 8:59
    assert(tc_saver_tick_ms(&t, 1590, 250) == 750);        // final minute: every second
    assert(!tc_in_final_minute(&t, 1540) && tc_in_final_minute(&t, 1541));
    assert(tc_in_final_minute(&t, 1599) && !tc_in_final_minute(&t, 1600));
    Timer u = { .duration = 90, .state = TS_IDLE };
    tc_extend(&u, 90, 1000);                                     // ends at 1090
    assert(tc_saver_tick_ms(&u, 1030, 0) == 1000);         // 1:00 -> 0:59, seconds return
    assert(tc_saver_tick_ms(&u, 1090, 0) == 30000);        // overtime: elapsed 1:30 -> 2:00
    assert(tc_saver_tick_ms(&u, 1125, 0) == 25000);        // overtime 0:35 -> 1:00
    tc_extend(&u, 130, 1000);                                    // "+": elapsed is negative
    assert(tc_saver_tick_ms(&u, 1000, 0) == 11000);
    // every shown minute changes within the returned time, never before it
    for (int64_t ms = 0; ms < 200000; ms += 130) {
      tc_extend(&u, 90, 1000);
      int64_t a = 1000000 + ms, b = a + tc_saver_tick_ms(&u, a / 1000, a % 1000);
      assert(b > a && b - a <= 60000);
      int64_t c = b - 1;
      if (c / 1000 < u.end_time) {
        assert((u.end_time - a / 1000) / 60 == (u.end_time - c / 1000) / 60);
        assert((a / 1000 - 1000) / 60 == (c / 1000 - 1000) / 60);
      }
    }
  }

  printf("All timer_calc tests passed\n");
  return 0;
}
