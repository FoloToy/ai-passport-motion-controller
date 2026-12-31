#include "controller.h"

enum { BOTTOM=2, HINT_MS=600, HOLD_MS=3000 };
void controller_cancel(controller_t *c) {
    c->pressed=0;
    c->hint=false;
    c->held_since=0;
}

void controller_sync(controller_t *c,const p_pad_view_t *v,uint64_t now) {
    // A physical hold belongs only to the session where the press began.
    if (c->linked!=v->linked || c->generation!=v->generation) {
        controller_cancel(c);
        c->generation=v->generation;
        c->linked=v->linked;
        c->active_at=now;
        c->next_frame=0;
    }
    c->menu=!v->slot || v->mode==PAD_COURT;
    if (v->linked) c->active_at=now;
}

p_pad_packet_t controller_key(controller_t *c,unsigned key,bool down,uint64_t now) {
    if (key>2) return (p_pad_packet_t){0};
    c->active_at=now;
    if (down && !c->linked && key==0) c->paused=false;
    uint8_t bit=1u<<key;
    if (down) {
        if (key==BOTTOM && !(c->pressed & bit)) c->held_since=now;
        c->pressed|=bit;
    } else if (c->pressed & bit) {
        c->pressed &= ~bit;
        bool cancel=key==BOTTOM && now-c->held_since>=HINT_MS;
        if (key==BOTTOM) { c->hint=false; c->held_since=0; }
        if (!cancel && c->linked && c->menu)
            return (p_pad_packet_t){{PAD_BUTTON,key},2};
    }
    return (p_pad_packet_t){0};
}

ctrl_action_t controller_tick(controller_t *c,uint64_t now) {
    if (c->pressed & (1u<<BOTTOM)) {
        uint64_t age=now-c->held_since;
        c->hint=age>=HINT_MS;
        if (age>=HOLD_MS) {
            controller_cancel(c);
            c->active_at=now;
            // Motion Zone automatically retries for a minute after a lost link.
            // A deliberate disconnect should stay disconnected until the top key.
            if (c->linked) { c->paused=true; return CTRL_DISCONNECT; }
            return CTRL_INSTALL;
        }
    }
    return CTRL_NONE;
}

ctrl_power_t controller_power(const controller_t *c,uint64_t now) {
    if (c->linked || c->pressed) return POWER_ACTIVE;
    uint64_t idle=now-c->active_at;
    return idle>=600000?POWER_SLEEP:idle>=300000?POWER_DARK:idle>=120000?POWER_DIM:POWER_ACTIVE;
}

p_pad_packet_t controller_sample(controller_t *c,const p_pad_view_t *v,const p_pad_drive_t *d,uint64_t now) {
    if (!v->linked || !v->slot || v->mode==PAD_COURT ||
        (now<c->next_frame && c->pressed==c->last_sent)) return (p_pad_packet_t){0};
    p_pad_packet_t p=v->mode==PAD_MOTION?p_pad_motion_packet(d,c->pressed,(uint32_t)now)
                                        :p_pad_drive_packet(d,v->mode,c->pressed,(uint32_t)now);
    if (v->mode==PAD_MOTION && v->timed_hz) {
        p.bytes[15]=v->timed_hz;
        for (unsigned i=0;i<4;i++) p.bytes[16+i]=(uint8_t)(d->sampled_at>>(8*i));
        p.length=PAD_TIMED_BYTES;
    }
    // Key edges must not shift the sensor clock. Never replay missed samples.
    uint64_t period=v->timed_hz==50?20:40;
    if (!c->next_frame || now>=c->next_frame+period/2) c->next_frame=now+period;
    else if (now>=c->next_frame) c->next_frame+=period;
    c->last_sent=c->pressed;
    return p;
}
