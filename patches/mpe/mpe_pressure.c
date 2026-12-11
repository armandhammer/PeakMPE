/* MPE step 2: pressure (docs/mpe-design.md).
 *
 * Aftertouch is per voice in stock already: each voice has an AftTouch slot
 * (voice_state+0xE4+2v, value << 8) that mod_update smooths and sends as
 * 0x61, one voice per call, round-robin (each voice every 8 ms).
 * chan_at_store (0x080159B8) writes the part's channel pressure into the
 * slot of every voice of the part, and into parts[p]+7.
 *
 * The master channel's pressure takes that stock path unchanged, so it
 * reaches every voice of the zone. A member channel's pressure (the core
 * stores it in mpe_chan_pressure) goes to the voices bound to that channel:
 * every tick, before mod_update, their slot becomes the larger of the
 * member's and the master's pressure. So the master never overwrites what a
 * member drives, and a member never pushes a voice below the master.
 *
 * A slot this module wrote goes back to the master's value as soon as its
 * voice stops being a member voice (a keybed note takes it, MPE goes off),
 * so no pressure is left behind. At note-on a bound voice's smoother jumps
 * to its slot and its 0x61 is written at once, as voice_alloc writes the
 * oscillator pitch, instead of easing in from the previous note's pressure
 * over the next 8-30 ms.
 */

#include "mpe_expr.h"

#define AFTERTOUCH 0x61

static uint16_t owned;        /* voices whose slot holds a member value */
static uint16_t at_pending;   /* note-on voices awaiting fpga_queue drain refresh */
static uint32_t at_out[16];   /* QUEUE_SENT watermark once prior queued 0x61 drained */

static void write_smooth(uint32_t v, int32_t smooth)
{
    uint32_t x = ((uint32_t)smooth >> 12) & 0xFFFFu;
    fpga_voice_write((uint8_t)v, AFTERTOUCH, (int32_t)((x * x >> 15) & 0xFFFFu));
}

void mpe_pressure_voice(uint32_t v, uint32_t part, int role, uint8_t ch, int note_on)
{
    uint16_t bit = (uint16_t)(1u << v);
    uint8_t master = parts[part & 1u][FW_PART_CHAN_AT_OFFSET];
    if (role == MPE_ROLE_MEMBER) {
        uint8_t p = mpe_chan_pressure[ch];
        *fw_voice_at_slot(v) = (uint16_t)((uint32_t)(p > master ? p : master) << 8);
        owned |= bit;
    } else {
        if ((owned & bit) || (role == MPE_ROLE_MASTER && note_on)) {
            *fw_voice_at_slot(v) = (uint16_t)((uint32_t)master << 8);
            owned &= (uint16_t)~bit;
        }
        if (role == MPE_ROLE_STOCK)
            at_pending &= (uint16_t)~bit;
    }
    if (note_on && role != MPE_ROLE_STOCK) {
        /* mod_update's maths (0x080143A0-0x080143F4) at a settled smoother */
        uint32_t slot = *fw_voice_at_slot(v);
        int32_t smooth = (int32_t)((slot >> 4) << 16);
        *fw_voice_at_smooth(v) = smooth;
        write_smooth(v, smooth);
        /* If fpga_queue is non-empty, a stale queued 0x61 for voice v could
         * drain after our direct write; refresh once those entries drain. */
        uint32_t primask = fw_irq_save();
        uint32_t depth = fw_fpga_queue_depth();
        uint32_t sent = fw_fpga_queue_sent();
        fw_irq_restore(primask);
        if (depth != 0u) {
            at_out[v] = sent + depth;
            at_pending |= bit;
        } else {
            at_pending &= (uint16_t)~bit;
        }
    }
}

void mpe_pressure_tick(uint32_t queue_sent)
{
    uint16_t mask = at_pending;
    while (mask) {
        uint32_t v = (uint32_t)__builtin_ctz(mask);
        uint16_t bit = (uint16_t)(1u << v);
        mask &= (uint16_t)~bit;
        if ((int32_t)(queue_sent - at_out[v]) >= 0) {
            at_pending &= (uint16_t)~bit;
            write_smooth(v, *fw_voice_at_smooth(v));
        }
    }
}
