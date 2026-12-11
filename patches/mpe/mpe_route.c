/* MPE core: zone routing and the channel filter (docs/mpe-design.md).
 *
 * Both of midi_parse_byte's calls of midi_channel_filter (0x08010804,
 * 0x08010864) come here. A message on a channel of a zone in use goes to
 * that zone's part; every other message goes to the stock filter unchanged,
 * so parts with MPE off, and the whole synth with MPE off everywhere, behave
 * as stock. Zone channels are checked first, so the zone wins a channel
 * conflict (the design's rule): a Multi part whose channel lies in a zone,
 * or the Multi global channel, can't be reached there.
 *
 * Zone routing, from the live layout (mpe_live) and the flags:
 *   Single, MPE on      every configured zone plays Part A; none configured:
 *                       the Lower Zone with 15 members
 *   Multi, A and B on   A = Lower, B = Upper. Both zones configured (RPN 6):
 *                       as configured. Otherwise Lower n (the configured
 *                       Lower count, at most 13; 7 if Lower isn't
 *                       configured) and Upper 14 - n
 *   Multi, one part on  that part takes the configured zone (the Lower one
 *                       if both are); none configured: Lower, 15 members
 *
 * In a zone, the master channel works as a normal channel of its part: notes,
 * bend, pressure, CCs, program change go to the firmware's handlers. Member
 * channels play notes (bound to their channel, mpe_voice.c), take RPN, and
 * pass CC 120 and 123-127 (all sound / notes off, mode messages) to the part;
 * bend, pressure and CC 74 are stored per channel for the expression step;
 * everything else on a member channel is dropped.
 *
 * A note-off goes first to the part of an active voice bound to its channel
 * and note, wherever the channel is routed now, so a layout or flag change
 * while notes are held leaves nothing stuck.
 */

#include "mpe.h"

struct mpe_zone mpe_zones[2];
uint8_t mpe_clash;
int16_t mpe_chan_bend[16];
uint8_t mpe_chan_pressure[16];
uint8_t mpe_chan_slide[16];
uint8_t mpe_rx_channel;

static uint32_t route_key;
static uint8_t route_valid;

int mpe_part_on(uint32_t part)
{
    return mpe_patch(part)[MPE_FLAG_OFFSET] == 1;
}

static void set_zone(int kind, uint8_t members, uint8_t part)
{
    struct mpe_zone *z = &mpe_zones[kind];
    if (!members || part == MPE_NONE) {
        z->part = MPE_NONE;
        return;
    }
    if (members > 15u)
        members = 15u;
    z->part = part;
    if (kind == MPE_LOWER) {
        z->master = 0;
        z->first = 1;
        z->last = members;
    } else {
        z->master = 15;
        z->first = (uint8_t)(15u - members);
        z->last = 14;
    }
}

static int in_zone(const struct mpe_zone *z, uint8_t ch)
{
    return z->part != MPE_NONE && (ch == z->master || (ch >= z->first && ch <= z->last));
}

static uint32_t cap_ch(uint8_t ch)
{
    return ch < 16u ? (uint32_t)ch : 16u;
}

void mpe_route_update(void)
{
    uint8_t multi = multi_mode ? 1u : 0u;
    uint8_t a = mpe_part_on(0) ? 1u : 0u;
    uint8_t b = multi ? (mpe_part_on(1) ? 1u : 0u) : 0u;
    uint8_t lower = mpe_live.members[MPE_LOWER];
    uint8_t upper = mpe_live.members[MPE_UPPER];
    uint32_t key = (uint32_t)multi
                 | ((uint32_t)a << 1)
                 | ((uint32_t)b << 2)
                 | ((uint32_t)(lower & 0x0Fu) << 3)
                 | ((uint32_t)(upper & 0x0Fu) << 7)
                 | (cap_ch(midi_part_a_channel) << 11)
                 | (cap_ch(midi_part_b_channel) << 16)
                 | (cap_ch(midi_global_channel) << 21);
    if (route_valid && key == route_key)
        return;
    route_key = key;
    route_valid = 1u;

    uint8_t lower_part = MPE_NONE, upper_part = MPE_NONE;
    if (!multi) {
        if (a) {
            if (!lower && !upper)
                lower = MPE_DEFAULT_MEMBERS;
            lower_part = upper_part = 0;
        }
    } else {
        if (a && b) {
            if (!(lower && upper)) {
                lower = !lower ? 7 : lower > 13 ? 13 : lower;
                upper = (uint8_t)(14 - lower);
            }
            lower_part = 0;
            upper_part = 1;
        } else if (a || b) {
            uint8_t part = b;
            if (lower || !upper) {
                if (!lower)
                    lower = MPE_DEFAULT_MEMBERS;
                lower_part = part;
            } else {
                upper_part = part;
            }
        }
    }
    set_zone(MPE_LOWER, lower, lower_part);
    set_zone(MPE_UPPER, upper, upper_part);

    uint8_t clash = 0;
    if (multi) {
        if (!a && mpe_zone_of(midi_part_a_channel))
            clash |= 1;
        if (!b && mpe_zone_of(midi_part_b_channel))
            clash |= 2;
        if (mpe_zone_of(midi_global_channel))
            clash |= 4;
    }
    if (clash != mpe_clash) {
        mpe_clash = clash;
        mpe_state_rev++;
    }
}

const struct mpe_zone *mpe_zone_of(uint8_t ch)
{
    for (int k = 0; k < 2; k++)
        if (in_zone(&mpe_zones[k], ch))
            return &mpe_zones[k];
    return 0;
}

/* Bitmask of parts (bit 0 = A, bit 1 = B) with an active voice bound to ch
 * playing note. */
static uint8_t bound_parts(uint8_t ch, uint8_t note)
{
    uint8_t mask = 0;
    for (uint32_t v = 0; v < 16; v++)
        if (voice_channel[v] == ch && voice_note[v] == note && fw_voice_active(v))
            mask |= (uint8_t)(1u << (multi_mode && v >= 8 ? 1u : 0u));
    return mask;
}

/* Clear any stale MPE note_channel mapping when a non-zone note-on arrives
 * (so arpeggiated non-zone notes never inherit an earlier MPE channel). */
static void clear_nonzone_note_channel(uint8_t ch, uint8_t note)
{
    if (!multi_mode) {
        if (ch == midi_global_channel)
            mpe_note_channel_set(0, note, MPE_NONE);
        return;
    }
    if (ch == midi_part_a_channel || ch == midi_global_channel)
        mpe_note_channel_set(0, note, MPE_NONE);
    if (ch == midi_part_b_channel || ch == midi_global_channel)
        mpe_note_channel_set(1, note, MPE_NONE);
}

/* Calls the handler for part, as the stock filter does (it sets edit_part
 * only in Multi, and puts it back afterwards), with mpe_rx_channel set. */
static void deliver(uint32_t part, uint8_t ch, uint32_t src, midi_handler_fn *handler, const uint8_t *msg)
{
    uint8_t saved = edit_part;
    if (multi_mode)
        edit_part = (uint8_t)part;
    midi_current_part = (uint8_t)part;
    mpe_rx_channel = ch;
    handler(msg + 1, src, 0, 0);
    mpe_rx_channel = MPE_NONE;
    if (multi_mode)
        edit_part = saved;
}

/* Replaces midi_channel_filter (src, handler, msg) at both call sites. */
void mpe_channel_filter(uint32_t src, midi_handler_fn *handler, const uint8_t *msg)
{
    uint8_t status = msg[0];
    if (status >= 0xF0) {
        midi_channel_filter(src, handler, msg);
        return;
    }
    uint8_t ch = status & 0x0Fu, type = status & 0xF0u;
    mpe_route_update();
    const struct mpe_zone *z = mpe_zone_of(ch);

    if (type == 0xB0u && mpe_rpn_cc(ch, msg[1], msg[2], z))
        return;
    if (type == 0x80u || (type == 0x90u && (msg[2] & 0x7Fu) == 0u)) {
        uint8_t note = msg[1] & 0x7Fu;
        uint8_t parts_mask = bound_parts(ch, note);
        if (!z)
            parts_mask |= mpe_mono_note_parts(ch, note);
        if (parts_mask) {
            if (z)
                parts_mask |= (uint8_t)(1u << z->part);
            for (uint32_t p = 0; p < 2; p++)
                if (parts_mask & (1u << p)) {
                    mpe_note_channel_clear((uint8_t)p, note, ch);
                    deliver(p, ch, src, handler, msg);
                }
            return;
        }
    }
    if (!z) {
        if (type == 0x90u && (msg[2] & 0x7Fu) != 0u)
            clear_nonzone_note_channel(ch, msg[1] & 0x7Fu);
        midi_channel_filter(src, handler, msg);
        return;
    }
    if (ch != z->master) {
        switch (type) {
        case 0x80u:
        case 0x90u:
            break;
        case 0xB0u: {
            uint8_t ctrl = msg[1] & 0x7Fu;
            if (ctrl == 120u || ctrl >= 123u)
                break;
            if (ctrl == 74u)
                mpe_chan_slide[ch] = msg[2] & 0x7Fu;
            return;
        }
        case 0xD0u:
            mpe_chan_pressure[ch] = msg[1] & 0x7Fu;
            return;
        case 0xE0u:
            mpe_chan_bend[ch] = (int16_t)((((int32_t)(msg[2] & 0x7Fu) << 7) | (int32_t)(msg[1] & 0x7Fu)) - 8192);
            return;
        default:
            return;
        }
    }
    if (type == 0x90u && (msg[2] & 0x7Fu) != 0u)
        mpe_note_channel_set(z->part, msg[1] & 0x7Fu, ch);
    else if (type == 0x80u || (type == 0x90u && (msg[2] & 0x7Fu) == 0u))
        mpe_note_channel_clear(z->part, msg[1] & 0x7Fu, ch);
    else if (type == 0xB0u) {
        uint8_t ctrl = msg[1] & 0x7Fu;
        if (ctrl == 120u || ctrl >= 123u)
            mpe_mono_clear_part(z->part);
    }
    deliver(z->part, ch, src, handler, msg);
}
