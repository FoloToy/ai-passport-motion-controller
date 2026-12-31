#include "controller.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    controller_t c={0}; p_pad_view_t v={0};
    controller_sync(&c,&v,10);
    assert(!controller_key(&c,2,true,100).length);
    assert(controller_tick(&c,699)==CTRL_NONE && !c.hint);
    assert(controller_tick(&c,700)==CTRL_NONE && c.hint);
    assert(controller_tick(&c,3100)==CTRL_INSTALL);
    assert(controller_tick(&c,3200)==CTRL_NONE);
    assert(!controller_key(&c,2,false,3300).length);
    v.linked=true; v.generation++;
    controller_sync(&c,&v,4100);
    for(unsigned k=0;k<3;k++) {
        assert(!controller_key(&c,k,true,4200+k*100).length);
        p_pad_packet_t p=controller_key(&c,k,false,4250+k*100);
        assert(p.length==2 && p.bytes[0]==PAD_BUTTON && p.bytes[1]==k);
    }
    controller_key(&c,2,true,5000);
    controller_tick(&c,5800);
    assert(!controller_key(&c,2,false,5801).length && !c.hint);
    controller_key(&c,2,true,6000);
    assert(controller_tick(&c,9000)==CTRL_DISCONNECT);
    v.linked=false; v.generation++;
    controller_sync(&c,&v,9020);
    assert(controller_tick(&c,13000)==CTRL_NONE && c.pressed==0);
    assert(c.paused);
    controller_key(&c,2,false,13100);
    assert(c.paused);
    controller_key(&c,0,true,13110);
    assert(!c.paused && !controller_key(&c,0,false,13150).length);
    controller_t manual={.paused=true};
    controller_key(&manual,2,true,14000);
    assert(controller_tick(&manual,17000)==CTRL_INSTALL && manual.paused);
    // Connecting in the middle of a long press must never change its meaning.
    controller_key(&c,2,true,14000);
    v.linked=true; v.generation++;
    controller_sync(&c,&v,14500);
    assert(!controller_key(&c,2,false,17800).length && controller_tick(&c,17801)==CTRL_NONE);
    v.slot=1; v.mode=PAD_MOTION; v.timed_hz=50; v.generation++;
    controller_sync(&c,&v,18000);
    p_pad_drive_t d={.raw_valid=true,.sampled_at=17999};
    p_pad_packet_t p=controller_sample(&c,&v,&d,18000);
    assert(p.length==20 && p.bytes[15]==50 && p.bytes[16]==(uint8_t)17999);
    assert(!controller_sample(&c,&v,&d,18010).length);
    controller_key(&c,0,true,18012);
    assert(controller_sample(&c,&v,&d,18012).bytes[13]==1);
    assert(controller_sample(&c,&v,&d,18020).length==20);
    assert(controller_sample(&c,&v,&d,18200).bytes[14]==0);
    assert(controller_power(&c,900000)==POWER_ACTIVE);
    v=(p_pad_view_t){.generation=17};
    controller_sync(&c,&v,900001);
    assert(!c.paused); // Loss of radio, not a manual disconnect.
    assert(controller_power(&c,1020001)==POWER_DIM);
    assert(controller_power(&c,1200001)==POWER_DARK);
    assert(controller_power(&c,1500001)==POWER_SLEEP);
    puts("controller: hold guards, reconnect, 50 Hz, key edges, idle power PASS");
}
