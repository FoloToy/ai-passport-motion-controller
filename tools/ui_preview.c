/* Render the same physical 16-line RGB565 bands as the display driver.
 * cc -O2 -std=c11 -Imain tools/ui_preview.c main/pad_ui.c main/passport_pad_zh.c -o preview
 * ./preview path/to/empty-dir  (add -DPASSPORT_INTL=1 to build English) */
#include "pad_ui.h"
#include <stdio.h>
#include <assert.h>
#include <string.h>

static uint16_t frame[320][240], check[320][240], saved[320][240], band[240*16+2];
static pad_ui_state_t m;
static const char *dir;
static int frames;
static void draw(const char *tag, uint64_t now) {
    pad_ui_render(&m,now);
    unsigned mask=pad_ui_dirty_bands();
    if(!frames)assert(mask==0xfffff);
    assert(mask<=0xfffff);
    band[0]=0x4567;band[240*16+1]=0x5678;
    for(int b=0;b<20;b++)if(mask&(1u<<b)){
        pad_ui_draw_strip(band+1,16*b,16);
        assert(band[0]==0x4567&&band[240*16+1]==0x5678);
        memcpy(frame[b*16],band+1,240*16*2);
    }
    pad_ui_draw_strip(&check[0][0],0,320);
    assert(!memcmp(frame,check,sizeof frame));
    pad_ui_render(&m,now);assert(pad_ui_dirty_bands()==0);
    frames++;
    if(!tag||!dir)return;
    unsigned r=m.pad.slot&&m.pad.layout.count?m.pad.layout.rotation:0;
    int w=r&1?320:240,h=r&1?240:320;
    char path[2048];snprintf(path,sizeof path,"%s/%s.rgb",dir,tag);
    FILE *fp=fopen(path,"wb");assert(fp);
    for(int y=0;y<h;y++)for(int x=0;x<w;x++){
        uint16_t v=r==1?frame[319-x][y]:r==2?frame[319-y][239-x]:r==3?frame[x][239-y]:frame[y][x];
        unsigned char rgb[]={(v>>11)*255/31,((v>>5)&63)*255/63,(v&31)*255/31};
        assert(fwrite(rgb,1,3,fp)==3);
    }
    fclose(fp);
}
int main(int argc,char **argv){
    dir=argc>1?argv[1]:NULL;
    pad_ui_init();m.battery=-1;
    draw("startup",0);
    m.sensor=P_SENSOR_READY;m.pad.advertising=true;m.battery=84;
    strcpy(m.pad.name,"Passport-A7F2");
    draw("waiting",1000);
    m.pad_exit_hint=true;m.pad_hold_since=1200;
    draw("install-hold",2900);
    m.pad_exit_hint=false;m.installing=true;draw("install",4300);
    m.installing=false;m.install_error=true;draw("error",5000);
    m.install_error=false;m.standard_hw=true;draw("standard",5250);
    memcpy(saved,frame,sizeof saved);
    m.pad_exit_hint=true;m.pad_hold_since=5300;draw(NULL,5400);
    assert(memcmp(frame,saved,sizeof frame)); /* Installer hold still works on non-Motion hw. */
    m.pad_exit_hint=false;m.standard_hw=false;m.sensor=P_SENSOR_MISSING;draw("sensor",5500);
    m.sensor=P_SENSOR_READY;m.pad.failed=true;draw("radio",6000);
    m.pad.failed=false;m.pad.linked=true;m.battery=100;m.charging=true;draw("linked",7000);
    memcpy(saved,frame,sizeof saved);
    m.paused=true;draw(NULL,7050);
    assert(!memcmp(frame,saved,sizeof frame)); /* Disconnect still pending. */
    m.pad_exit_hint=true;m.pad_hold_since=7100;draw("exit-hold",9200);
    m.pad_exit_hint=false;m.pad.linked=false;m.pad.advertising=false;
    draw("paused",10100);
    memcpy(saved,frame,sizeof saved);
    m.pad_exit_hint=true;m.pad_hold_since=10200;draw(NULL,10800);
    assert(memcmp(frame,saved,sizeof frame)); /* Installer hold takes priority. */
    m.pad_exit_hint=false;draw(NULL,10850);
    assert(!memcmp(frame,saved,sizeof frame)); /* Cancelling stays paused. */
    m.paused=false;m.pad.advertising=true;draw(NULL,10880);
    assert(memcmp(frame,saved,sizeof frame)); /* Resume returns to waiting. */
    m.pad.linked=true;m.pad.slot=1;m.pad.mode=PAD_COURT;draw("court",10900);
    m.pad_calibrated=true;m.pad.has_screen=true;
    strcpy(m.pad.screen.line[0],"P1 SWING TEST");
    strcpy(m.pad.screen.line[1],"15 : 08");
    strcpy(m.pad.screen.line[2],"SWING NOW");
    draw("score",11000);
    m.pad.mode=PAD_RACE_AXES;
    strcpy(m.pad.screen.line[0],"P1 / BAY RUN");
    strcpy(m.pad.screen.line[1],"113 KM/H");
    strcpy(m.pad.screen.line[2],"LAP 2/3");
    m.pad.layout=(pad_layout_t){.count=5,.rotation=1,.revision=1,.widget={
        {PAD_W_BAR,PAD_SRC_ROLL,45,"STEER"},{PAD_W_METER,0,100,"GAS"},
        {PAD_W_NUMBER,1,0,"POS"},{PAD_W_KEYS,0,0,"ITEM|R >|< L"},
        {PAD_W_GUARD,PAD_SRC_PITCH,60,"KEYS DOWN!"}}};
    m.pad_axes_valid=true;m.pad_roll=-26;m.pad.values[0]=68;m.pad.values[1]=3;
    static const char *tags[]={"widgets-0","widgets-1","widgets-2","widgets-3"};
    for(int r=0;r<4;r++){
        m.pad.layout.rotation=r;
        m.pressed=2;
        draw(tags[r],12000+1000*r);
        for(int i=0;i<20;i++){
            m.pad_roll=i*4-38;
            m.pad.values[0]=i*5;
            m.pressed=i%8;
            draw(NULL,12020+1000*r+i*30);
        }
        m.pad_exit_hint=true;m.pad_hold_since=12000+1000*r;
        draw(NULL,12600+1000*r);draw(NULL,12999+1000*r);
        m.pad_exit_hint=false;
    }
    m.pad.layout.rotation=1;m.pad_pitch=-90;draw(NULL,16100);
    draw("guard-1",16500);
    m.pad_pitch=0;draw(NULL,17000);draw(NULL,17400);
    m.pad_exit_hint=true;m.pad_hold_since=17450;draw("held-1",18500);
    m.pad_exit_hint=false;
    for(int i=0;i<6;i++){
        m.pad.layout.widget[i]=(pad_widget_t){PAD_W_TEXT,0,1,"PRESS TO START"};
    }
    m.pad.layout.count=6;draw("six-1",18600);
    strcpy(m.pad.screen.line[1],"\xff\xff\xff\xe8\x80");
    draw(NULL,18700);
    memset(&m.pad,0,sizeof m.pad);m.battery=15;
    draw(NULL,19000);
    printf("UI: %d frames with dirty/full equivalence, unchanged-frame skip, 4 rotations and guards passed.\n",frames);
    return 0;
}
