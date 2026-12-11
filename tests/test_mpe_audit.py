"""Regression tests for the audit-v2 firmware fixes (patches/mpe).

Covers protocol, voice-allocation, concurrency, and expression edge cases
identified and fixed on refactor/audit-v2:
  * AUD-01: RPN 0 on member ch 16 (Lower-15) and member ch 1 (Upper-15)
  * AUD-03: Poly2 duplicate note numbers across distinct MPE channels
  * AUD-04: Mono held-note stack release after MPE/zone change, and Multi
            cross-part note-off delivery after an MCM shift
  * AUD-05: Unison reduction during early channel reuse (no orphaned voices)
  * AUD-06: NRPN clears stale RPN MSB/LSB so partial RPN can't resurrect MCM
  * AUD-10: Single <-> Multi switch invalidates FPGA envelope idle cache
  * AUD-17: Master-channel note-on initializes held master pressure cleanly
"""

import pytest

from mpe_expr_sim import AFTERTOUCH, at_sent, member_offset, osc, shifted
from mpe_sim import LOWER, MODE, RELEASE_MS, UNISON, UPPER, mpe_summit


@pytest.fixture
def m(tmp_path_factory):
    return mpe_summit(tmp_path_factory).reset()


def test_rpn0_on_member_ch16_in_lower15_and_ch1_in_upper15(m):
    """AUD-01: In a 15-member zone, ch 16 (Lower) and ch 1 (Upper) are member
    channels, not masters — RPN 0 on them must set note_range, not master_range."""
    m.zone_setting(1, 15)  # Lower-15: master 1, members 2-16
    m.flag()
    m.rpn(16, 0, 0, 24)
    assert m.live()["note_range"][LOWER] == 24
    assert m.live()["master_range"][LOWER] == 2

    m.zone_setting(2, 15)  # Upper-15: master 16, members 1-15
    m.rpn(1, 0, 0, 36)
    assert m.live()["note_range"][UPPER] == 36
    assert m.live()["master_range"][UPPER] == 2


def test_poly2_duplicate_note_on_different_channels_does_not_steal(m):
    """AUD-03: In Poly2 (Mode 4), two MPE channels playing the same MIDI note
    number must allocate separate voices rather than stealing each other."""
    m.flag()
    m.s.set_patch_byte(MODE, 4)  # Poly2
    m.s.tick(2)
    m.s.bend(4096, channel=2)
    m.s.tick(5)
    m.on(60, 2)
    m.on(60, 3)
    assert len(m.s.active_voices()) == 2
    (v2,), (v3,) = m.bound(2), m.bound(3)
    assert v2 != v3
    m.s.tick(40)
    assert osc(m.s, v2) == shifted(osc(m.s, v3), member_offset(4096))
    m.off(60, 2)
    assert m.s.active_voices() == [v3]
    m.off(60, 3)
    m.s.tick(RELEASE_MS)
    assert m.s.active_voices() == []


def test_mono_held_note_releases_cleanly_after_mpe_switched_off(m):
    """AUD-04: In Mono mode, holding notes on two channels and switching MPE
    off before releasing the hidden earlier note must not leave it stuck."""
    m.flag()
    m.s.set_patch_byte(MODE, 0)  # Mono
    m.s.tick(2)
    m.s.note_on(60, channel=2)
    m.s.tick(5)
    m.s.note_on(64, channel=3)  # voice moves to 64; 60 stays in mono held list
    m.s.tick(5)
    m.flag(False)
    m.s.note_off(60, channel=2)  # must reach Part A and clear mono held list
    m.s.tick(5)
    m.s.note_off(64, channel=3)  # must not fall back to a stuck 60
    m.s.tick(RELEASE_MS)
    assert m.s.active_voices() == []


def test_multi_cross_part_mcm_shift_releases_both_parts(m):
    """AUD-04: When an MCM shifts a channel from Part A to Part B while Part A
    holds a note and Part B then plays the same note on that channel, note-off
    must release both parts."""
    s = m.s
    s.set_mode("multi")
    s.set_channels(global_=16, part_a=11, part_b=12)
    m.flag(True, part=0)
    m.flag(True, part=1)
    # Default two-part split: Lower 7 (ch 2-8 -> Part A), Upper 7 (ch 9-15 -> Part B).
    s.note_on(60, channel=8)
    s.tick(5)
    assert any(v < 8 for v in s.active_voices())
    # Shift channel 8 from Part A's Lower Zone into Part B's Upper Zone.
    m.mcm(1, 6)   # Lower: ch 2-7
    m.mcm(16, 8)  # Upper: ch 8-15
    s.note_on(60, channel=8)
    s.tick(5)
    assert len(s.active_voices()) == 2
    assert any(v < 8 for v in s.active_voices()) and any(v >= 8 for v in s.active_voices())
    s.note_off(60, channel=8)
    s.tick(RELEASE_MS)
    assert s.active_voices() == []


def test_unison_reduction_during_channel_reuse_releases_surplus_voices(m):
    """AUD-05: Reducing Unison while a channel holds a stack and reusing that
    channel early must release the surplus voices instead of orphaning them."""
    m.flag()
    m.s.set_patch_byte(UNISON, 3)  # 4 voices per note
    m.s.tick(2)
    m.on(60, 2)
    assert len(m.bound(2)) == 4
    m.s.set_patch_byte(UNISON, 0)  # 1 voice per note
    m.s.tick(2)
    # Retrigger the same note number on channel 2 without a prior note-off.
    m.on(60, 2)
    assert len(m.bound(2)) == 1
    assert len(m.s.active_voices()) == 1
    # Also verify retriggering a different note after reducing unison.
    m.off(60, 2)
    m.s.tick(RELEASE_MS)
    m.s.set_patch_byte(UNISON, 2)  # 3 voices
    m.s.tick(2)
    m.on(62, 3)
    assert len(m.bound(3)) == 3
    m.s.set_patch_byte(UNISON, 0)  # 1 voice
    m.s.tick(2)
    m.on(67, 3)
    assert len(m.bound(3)) == 1 and m.s.voice_note(m.bound(3)[0]) == 67
    assert len(m.s.active_voices()) == 1
    m.all_off()


def test_nrpn_clears_stale_rpn_number(m):
    """AUD-06: Selecting an NRPN must clear rpn_msb/rpn_lsb so a subsequent
    half-RPN CC cannot resurrect an earlier RPN 6 (MCM)."""
    m.flag()
    s = m.s
    s.set_cc_nrpn_receive(True)
    m.mcm(1, 5)
    assert m.live()["members"] == (5, 0)
    s.nrpn(0, 3, 1, channel=1)  # NRPN 0:3 (Unison = 1)
    s.tick(5)
    assert s.patch_byte(UNISON) == 1
    # Send only CC 101 = 0 (without CC 100 = 6) then CC 6 = 12: must NOT trigger MCM.
    s.cc(101, 0, channel=1)
    s.cc(6, 12, channel=1)
    s.tick(5)
    assert m.live()["members"] == (5, 0)


def test_single_to_multi_rotation_invalidates_env_cache(m):
    """AUD-10: Switching Single -> Multi must invalidate idle_at_read/env_stale
    so Part B's voices (8-15) rotate cleanly instead of reading stale indices."""
    s = m.s
    s.release_ms = 40
    m.flag()
    # Populate idle_at_read across voices 0-15 in Single mode.
    for i in range(4):
        s.note_on(60 + i, channel=2)
        s.tick(10)
        s.note_off(60 + i, channel=2)
        s.tick(60)
    # Switch to Multi mode with Part B MPE on.
    s.set_mode("multi")
    s.set_channels(global_=16, part_a=11, part_b=12)
    m.zone_setting(1, 5)
    m.flag(False, part=0)
    m.flag(True, part=1)
    picked = []
    for n in (60, 62, 64, 65):
        t = s.time_ms
        s.note_on(n, channel=2)
        s.tick(10)
        starts = [e.voice for e in s.fpga_events(param=0x3F, since_ms=t) if e.value & 3 == 0]
        assert len(starts) == 1 and starts[0] >= 8
        picked.append(starts[0])
        s.note_off(n, channel=2)
        s.tick(60)
    assert len(set(picked)) > 1, f"Part B voices failed to rotate after Single->Multi: {picked}"


def test_master_channel_note_starts_with_held_master_pressure(m):
    """AUD-17: A note played on the master channel while master pressure is
    held must start immediately at that pressure even on a cleared voice."""
    s = m.s
    m.zone_setting(1, 5)  # Lower: master 1, members 2-6
    m.flag()
    s.set_channels(global_=10)
    # Play and release an unbound note so voice_clear_at zeroes its AT slot.
    s.note_on(60, channel=10)
    s.tick(10)
    s.note_off(60, channel=10)
    s.tick(60)
    # Hold master pressure, then play a note on master channel 1.
    s.channel_pressure(100, channel=1)
    s.tick(5)
    t = s.time_ms
    m.on(64, 1)
    (v,) = m.bound(1)
    first = [e.value for e in s.fpga_events(voice=v, param=AFTERTOUCH) if e.time_ms >= t][0]
    assert first == at_sent(100 << 8)
    m.all_off()
