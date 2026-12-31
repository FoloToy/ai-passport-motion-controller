/* Motion Controller · small, retained draw list for a 240 x 320 display.
 * Compose once per UI frame. Repaint only physical bands touched by changed
 * operations. No framebuffer, heap, font cache, timers or blocking I/O here. */
#include "pad_ui.h"
#include "passport_pad_zh.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define RGB(c) (uint16_t)((((c)>>8)&0xf800u)|(((c)>>5)&0x07e0u)|(((c)>>3)&31u))
#define BG     RGB(0x080f1c)
#define INK    RGB(0xf4f8ff)
#define BODY   RGB(0xd5dfee)
#define MUTED  RGB(0x9eb0cb)
#define LINE   RGB(0x263951)
#define PALE   RGB(0x132440)
#define CYAN   RGB(0x66d5ff)
#define MINT   RGB(0x66f5c4)
#define AMBER  RGB(0xffc367)
#define PINK   RGB(0xff8294)
#define ALL    ((1u<<20)-1u)
#ifdef PASSPORT_INTL
#define T(zh,en) (en)
#else
#define T(zh,en) (zh)
#endif

typedef struct {
    uint32_t offset;
    uint16_t cp;
    uint8_t advance;
    int8_t left, top;
    uint8_t width, height;
} glyph_t;
typedef struct { uint16_t start, count; uint8_t px; } face_t;
#include "pad_font.inc"
#include "pad_art.inc"

enum { SMALL, BODY16, MEDIUM, TITLE, LARGE, SCORE };
enum { RECT, GLYPH, HERO, ICON };
/* One bit per pixel. Both icons fit a 12 x 20 cell, MSB on the left. */
static const uint16_t icons[][20]={
    {0x060,0x070,0x078,0x06c,0x866,0xc63,0x666,0x36c,0x1f8,0x0f0,
     0x0f0,0x1f8,0x36c,0x666,0xc63,0x866,0x06c,0x078,0x070,0x060},
    {0x018,0x038,0x070,0x0f0,0x1e0,0x3e0,0x7fe,0x7fe,0x07c,0x078,
     0x0f0,0x0e0,0x1c0,0x180},
};
typedef struct {
    int16_t x, y;
    uint16_t w, h, color, index;
    uint8_t kind, radius;
} op_t;

/* Maximum wire text: 3x18 + 6x14 bytes. Each text cell is clipped before
 * composition. The rest of the list covers controls and the exit overlay. */
static op_t ops[224];
static unsigned used, prev_used, rotation;
static uint32_t dirty;
static uint64_t guard_since;
static bool guard_visible, guard_tracking;
static int guard_id;
static bool first_frame;

static int min_i(int a,int b){return a<b?a:b;}
static int max_i(int a,int b){return a>b?a:b;}
static int clamp(int x,int lo,int hi){return min_i(max_i(x,lo),hi);}

/* Rotation 1 puts the hardware's right edge at the bottom. Lower key on left. */
static void touch(const op_t *op) {
    if (!op->w || !op->h || dirty==ALL) return;
    int a=op->y,b=a+op->h-1;
    switch(rotation){
        case 1:a=320-op->x-op->w; b=319-op->x;break;
        case 2:a=320-op->y-op->h; b=319-op->y;break;
        case 3:a=op->x; b=op->x+op->w-1;break;
    }
    a=clamp(a,0,319)/16; b=clamp(b,0,319)/16;
    dirty|=((1u<<(b-a+1))-1u)<<a;
}
static void push(op_t op) {
    if(used>=sizeof ops/sizeof *ops)return;
    op_t *old=&ops[used];
    if(used>=prev_used||memcmp(old,&op,sizeof op)){
        if(used<prev_used)touch(old);
        *old=op;
        touch(old);
    }
    used++;
}
static void box(int x,int y,int w,int h,uint16_t color,int r){
    push((op_t){x,y,max_i(w,0),max_i(h,0),color,0,RECT,min_i(r,min_i(w,h)/2)});
}
static void illustration(bool linked){
    push((op_t){13,39,214,112,0,(uint16_t)linked,HERO,0});
}

static uint16_t next_cp(const char **str) {
    const unsigned char *p=(const unsigned char *)*str;
    unsigned c=*p++;
    if(c>=0x80){
        unsigned n=c>=0xc2&&c<0xe0?1:c>=0xe0&&c<0xf0?2:c>=0xf0&&c<0xf5?3:0;
        if(!n){*str=(const char *)p;return '?';}
        c&=(1u<<(6-n))-1u;
        for(unsigned i=0;i<n;i++){
            if((*p&0xc0)!=0x80){*str=(const char *)p;return '?';}
            c=(c<<6)|(*p++&0x3f);
        }
        if(c>65535||(c>=0xd800&&c<=0xdfff))c='?';
    }
    *str=(const char *)p;
    return c<32?' ':c;
}
static const glyph_t *find_glyph(unsigned f,uint16_t cp) {
    const face_t *face=&faces[f];
    if(cp>=32&&cp<127&&f!=SCORE)return &glyphs[face->start+cp-32];
    int lo=face->start,hi=lo+face->count;
    while(lo<hi){
        int mid=(lo+hi)/2;
        if(glyphs[mid].cp==cp)return &glyphs[mid];
        if(glyphs[mid].cp<cp)lo=mid+1;else hi=mid;
    }
    return NULL;
}
static int measure(const char *s,int f) {
    int w=0;
    while(*s){
        const glyph_t *g=find_glyph(f,next_cp(&s));
        if(!g)return INT_MAX;
        w+=g->advance;
    }
    return w;
}
/* Pick a native raster, keeping unknown community text legible at 16px.
 * Clip only at character boundaries and center within the actual cell. */
static void label(int x,int cy,int width,const char *s,int face,uint16_t color,int align){
    int f=face,w=measure(s,f);
    while(f>SMALL && w>width){
        f--;w=measure(s,f);
        if(f==BODY16&&w!=INT_MAX&&w>width&&measure(s,SMALL)==INT_MAX)break;
    }
    if(w==INT_MAX){f=BODY16;w=measure(s,f);}
    int pen=x+max_i(0,width-w)*align/2;
    while(*s){
        const glyph_t *g=find_glyph(f,next_cp(&s));
        if(!g)g=find_glyph(BODY16,'?');
        if(pen+g->advance>x+width)break;
        if(g->width&&g->height)
            push((op_t){pen+g->left,cy-faces[f].px/2+g->top,g->width,g->height,color,
                        (uint16_t)(g-glyphs),GLYPH,0});
        pen+=g->advance;
    }
}
static void center(int cy,const char *s,int f,uint16_t color){
    label(10,cy,220,s,f,color,1);
}
static void battery(const pad_ui_state_t *m) {
    int value=clamp(m->battery,0,100);
    uint16_t color=m->charging?MINT:value<16&&m->battery>=0?AMBER:BODY;
    char level[12];
    if(m->battery>=0)snprintf(level,sizeof level,"%d%%",value);
    else snprintf(level,sizeof level,"--");
    if(m->charging)push((op_t){176-measure(level,SMALL),17,12,14,MINT,1,ICON,0});
    label(140,24,53,level,SMALL,color,2);
    box(198,19,19,11,color,3);box(199,20,17,9,BG,2);
    box(218,22,2,5,color,1);box(201,22,(13*value+50)/100,5,color,1);
}
static void heading(const pad_ui_state_t *m) {
    label(19,24,126,T("体感手柄","Motion Pad"),MEDIUM,INK,0);
    battery(m);
}
static void footer(bool linked){
    box(20,275,200,1,LINE,0);
    center(294,linked?T("长按下键 3 秒 · 断开连接","Hold bottom 3s to disconnect"):
                       T("长按下键 3 秒 · 无线安装","Hold bottom 3s for installer"),SMALL,MUTED);
}
static void home(const pad_ui_state_t *m) {
    const p_pad_view_t *v=&m->pad;
    bool linked=v->linked;
    uint16_t accent=linked?MINT:CYAN;
    heading(m);
    illustration(linked);
    if(!m->installing && !m->install_error && m->standard_hw){
        center(168,T("仅 Motion 版可用","Motion Only"),TITLE,AMBER);
        box(19,190,202,68,AMBER,11);
        box(20,191,200,66,BG,10);
        label(26,211,188,T("未检测到体感传感器","No motion sensor"),BODY16,INK,1);
        label(26,237,188,T("请通过无线安装切换固件","Use installer to switch"),BODY16,BODY,1);
        footer(false);
        return;
    }
    const char *name=v->name[0]?v->name:"Passport";
    const char *status=linked?T("已连接网页","Browser connected"):T("等待网页蓝牙连接","Waiting for browser");
    const char *a=linked?T("上键 / 中键切换游戏","Top / middle to browse"):T("在网页点击「连接手柄」","Click Connect controller");
    const char *b=linked?T("下键进入游戏","Bottom to play"):T("选择上方的蓝牙名称","Select this Bluetooth name");
    if(m->installing){
        status=T("正在进入无线安装","Opening installer");
        a=T("请稍候","Please wait"); b="";
    }else if(m->install_error){
        status=T("无法进入无线安装","Installer unavailable");
        a=T("请重新开机后再试","Restart the device");
        b=T("或用数据线安装","or install over USB");accent=AMBER;
    }else if(!linked&&m->paused){
        status=T("已断开网页","Disconnected");
        a=T("蓝牙已暂停","Bluetooth paused");
        b=T("按上键恢复蓝牙","Press top to resume");accent=AMBER;
    }else if(m->sensor==P_SENSOR_MISSING){
        status=T("未检测到体感传感器","No motion sensor");
        a=T("请确认使用体感版","Use a Motion device");
        b=T("重启后再试","Restart and try again");accent=AMBER;
    }else if(v->failed){
        status=T("蓝牙连接异常","Bluetooth error");
        a=T("正在重试","Retrying");b="";accent=AMBER;
    }else if(!linked&&(!v->advertising||m->sensor==P_SENSOR_STARTING)){
        status=T("正在准备手柄","Starting controller");
        a=T("正在启动蓝牙和体感","Starting Bluetooth");
        b=T("请稍候","Please wait");
    }
    center(163,status,TITLE,accent);
    box(19,185,202,36,linked?RGB(0x103433):PALE,11);
    int name_width=min_i(measure(name,TITLE),166);
    int start=120-(name_width+20)/2;
    push((op_t){start,193,12,20,linked?MINT:CYAN,0,ICON,0});
    label(start+20,202,name_width,name,TITLE,INK,1);
    center(238,a,BODY16,BODY);
    center(260,b,BODY16,BODY);
    if(!m->installing)footer(linked);
}
static void hold(const pad_ui_state_t *m,uint64_t now,int w,int h){
    uint64_t elapsed=now>=m->pad_hold_since?now-m->pad_hold_since:0;
    bool linked=m->pad.linked||m->pad.slot;
    if(h==320){heading(m);illustration(linked);footer(linked);}
    else label(10,39,w-20,T("体感手柄","Motion Pad"),MEDIUM,MUTED,1);
    int x=w/2-108,y=h==320?160:h/2-50;
    box(x,y,216,100,linked?AMBER:CYAN,14);
    box(x+2,y+2,212,96,BG,12);
    label(x+6,y+25,204,linked?T("继续按住断开连接","Hold to disconnect"):T("继续按住进入安装","Hold for installer"),MEDIUM,INK,1);
    label(x+6,y+51,204,T("松开取消","Release to cancel"),SMALL,MUTED,1);
    box(x+18,y+72,180,8,LINE,4);
    int progress=elapsed>=3000?180:elapsed<=600?1:(int)((elapsed-600)*180/2400);
    box(x+18,y+72,progress,8,linked?AMBER:CYAN,4);
}
static void translate(const char *source,char out[64]){
#ifdef PASSPORT_INTL
    snprintf(out,64,"%s",source);
#else
    p_pad_zh_text(source,out,64);
#endif
}
static void plain_game(const pad_ui_state_t *m) {
    heading(m);
    const p_pad_view_t *v=&m->pad;
    char s[64],value[64],hint[64];
    if(v->has_screen){
        translate(v->screen.line[0],s);
        translate(v->screen.line[1],value);
        translate(v->screen.line[2],hint);
    }else{
        snprintf(s,sizeof s,T("玩家 %u","Player %u"),v->slot);
        snprintf(value,sizeof value,"%s",v->mode==PAD_COURT?T("挥拍","Racket"):
                 v->mode==PAD_MOTION?T("体感","Motion"):T("驾驶","Driving"));
        snprintf(hint,sizeof hint,"%s",v->mode==PAD_COURT?T("挥拍击球","Swing to hit"):
                 v->mode==PAD_MOTION?T("已连接网页","Browser connected"):T("左右倾斜转向","Tilt to steer"));
    }
    center(85,s,MEDIUM,BODY);
    box(12,110,216,86,PALE,16);
    label(19,151,202,value,SCORE,CYAN,1);
    center(226,m->sensor==P_SENSOR_MISSING?T("未检测到体感传感器","No motion sensor"):
           v->mode==PAD_COURT&&!m->pad_calibrated?T("请平放手柄","Place pad flat"):hint,MEDIUM,INK);
    footer(true);
}
/* 0..7 are web values. Axis widgets use the board reading directly, keeping
 * motion feedback live even when a game has no changing scoreboard. */
static int source_value(const pad_ui_state_t *m,unsigned src,bool *known){
    *known=true;
    if(src<PAD_VALUE_SLOTS)return m->pad.values[src];
    float f=src==PAD_SRC_ROLL?m->pad_roll:m->pad_pitch;
    if(!m->pad_axes_valid||!(f>=-360&&f<=360)){*known=false;return 0;}
    return (int)(f<0?f-0.5f:f+0.5f);
}
static void keys(const pad_ui_state_t *m,const pad_widget_t *entry,int w,int h){
    char legend[64];translate(entry->label,legend);
    char *part[3]={legend,"",""};
    for(unsigned k=1;k<3;k++){
        char *split=strchr(part[k-1],'|');
        if(!split)break;
        *split=0;part[k]=split+1;
    }
    for(unsigned k=0;k<3;k++){
        int i=(rotation==1||rotation==2)?(int)k:2-(int)k;
        int x,y,cw,ch;
        if(rotation&1u){
            cw=94;ch=34;x=13+i*100;y=rotation==1?h-42:8;
        }else{
            cw=61;ch=54;x=rotation==0?w-69:8;y=h/2-87+i*60;
        }
        bool pressed=(m->pressed&(4u>>k))!=0;
        box(x,y,cw,ch,pressed?CYAN:PALE,8);
        label(x+2,y+ch/2-1,cw-4,part[k],MEDIUM,pressed?BG:INK,1);
    }
}
static void widgets(const pad_ui_state_t *m,uint64_t now,int w,int h){
    const p_pad_view_t *v=&m->pad;
    const pad_layout_t *l=&v->layout;
    int k=-1,g=-1,rows=0;
    for(int i=0;i<l->count;i++){
        unsigned type=l->widget[i].type;
        if(type==PAD_W_KEYS)k=i;
        else if(type==PAD_W_GUARD)g=i;
        else rows++;
    }
    int strip=k<0?0:(rotation&1u)?46:70;
    int x=13+(rotation==2?strip:0),right=w-13-(rotation==0?strip:0);
    int top=10+(rotation==3?strip:0),end=h-10-(rotation==1?strip:0);
    int width=right-x;
    int line_height=(end-top<(int)(rows*21+82))?20:26;
    char line[64];
    snprintf(line,sizeof line,T("玩家 %u","Player %u"),v->slot);
    for(int i=0;i<(v->has_screen?3:1);i++){
        if(v->has_screen)translate(v->screen.line[i],line);
        int f=line_height<24?BODY16:(i==1?TITLE:MEDIUM);
        label(x,top+line_height/2-1,width,line,f,i==0?CYAN:i==1?INK:MUTED,0);
        top+=line_height;
    }
    int rh=rows?min_i(44,(end-top)/rows):0;
    for(int i=0;i<l->count;i++){
        const pad_widget_t *wd=&l->widget[i];
        if(wd->type==PAD_W_KEYS||wd->type==PAD_W_GUARD)continue;
        int cy=top+rh/2-1;
        int f=rh>=23?MEDIUM:rh>=18?BODY16:SMALL;
        top+=rh;
        translate(wd->label,line);
        if(wd->type==PAD_W_TEXT){
            label(x,cy,width,line,f,wd->range?INK:MUTED,0);continue;
        }
        bool known;
        int value=source_value(m,wd->src,&known);
        int caption=min_i(width/2,96),bar=x+caption+5,bw=right-bar;
        label(x,cy,caption,line,f,MUTED,0);
        if(wd->type==PAD_W_NUMBER){
            char number[14];
            if(known)snprintf(number,sizeof number,"%d",value);
            else snprintf(number,sizeof number,"--");
            label(bar,cy,bw,number,rh>=26?TITLE:f,INK,2);
        }else{
            int limit=wd->range?wd->range:100;
            int center_x=bar+bw/2;
            box(bar,cy-4,bw,9,LINE,4);
            if(wd->type==PAD_W_BAR){
                int n=clamp(value,-limit,limit)*(bw/2)/limit;
                box(center_x+min_i(0,n),cy-4,n<0?-n:n,9,CYAN,3);
                box(center_x-1,cy-6,2,13,INK,1);
            }else{
                box(bar,cy-4,clamp(value,0,limit)*bw/limit,9,MINT,4);
            }
        }
    }
    if(k>=0)keys(m,&l->widget[k],w,h);
    int id=g<0?-1:(int)l->revision*8+g;
    if(guard_id!=id){guard_visible=false;guard_tracking=false;guard_id=id;}
    if(g>=0){
        const pad_widget_t *wd=&l->widget[g];
        bool known;
        int val=source_value(m,wd->src,&known),limit=wd->range?wd->range:60;
        bool bad=known&&(val>limit||val< -limit);
        if(bad==guard_visible)guard_tracking=false;
        else if(!guard_tracking){guard_since=now;guard_tracking=true;}
        else if(now-guard_since>=(bad?300u:200u)){guard_visible=bad;guard_tracking=false;}
        if(guard_visible){
            translate(wd->label,line);
            box(x,h/2-29,width,58,AMBER,10);
            label(x+5,h/2-1,width-10,line,MEDIUM,BG,1);
        }
    }
}
void pad_ui_init(void){
    first_frame=true;
    rotation=0;used=prev_used=dirty=0;
    guard_visible=guard_tracking=false;guard_id=-1;
}
void pad_ui_render(const pad_ui_state_t *m,uint64_t now){
    bool game=m->pad.slot&&!m->installing&&!m->install_error;
    bool widget=game&&m->pad.layout.count&&m->pad.layout.count<=PAD_WIDGET_MAX;
    unsigned r=widget?m->pad.layout.rotation&3u:0u;
    dirty=first_frame||r!=rotation?ALL:0;
    first_frame=false;
    rotation=r;used=0;
    int w=r&1u?320:240,h=r&1u?240:320;
    if(m->pad_exit_hint&&!m->installing)hold(m,now,w,h);
    else if(widget)widgets(m,now,w,h);
    else{
        guard_id=-1;
        if(game)plain_game(m);else home(m);
    }
    for(unsigned i=used;i<prev_used;i++)touch(&ops[i]);
    prev_used=used;
}
uint32_t pad_ui_dirty_bands(void){return dirty;}
static uint16_t blend(uint16_t fg,uint16_t bg,unsigned opacity){
    if(opacity==3)return fg;
    /* 2-bit AA. Packed red/blue and green channels, integer weights 1..2. */
    unsigned rb=((fg&0xf81fu)*opacity+(bg&0xf81fu)*(3u-opacity));
    unsigned g=((fg&0x07e0u)*opacity+(bg&0x07e0u)*(3u-opacity));
    return (uint16_t)((((rb&0x3f800u)/3u)&0xf800u)|((rb&0x7fu)/3u)|((g/3u)&0x07e0u));
}
void pad_ui_draw_strip(uint16_t *buf,int y,int h){
    if(!buf||y<0||y>=320||h<1||h>320-y)return;
    for(int i=0;i<240*h;i++)buf[i]=BG;
    int x0=0,x1=240,y0=y,y1=y+h;
    int stride_x=1,stride_y=240,base=-y*240;
    switch(rotation){
      case 1:
        x0=320-y-h;x1=320-y;y0=0;y1=240;
        stride_x=-240;stride_y=1;base+=319*240;break;
      case 2:
        y0=320-y-h;y1=320-y;stride_x=-1;stride_y=-240;base+=240*320-1;break;
      case 3:
        x0=y;x1=y+h;y0=0;y1=240;
        stride_x=240;stride_y=-1;base+=239;break;
    }
    for(unsigned i=0;i<used;i++){
        const op_t *op=&ops[i];
        int sy=max_i(0,y0-op->y),ey=min_i(op->h,y1-op->y);
        int sx=max_i(0,x0-op->x),ex=min_i(op->w,x1-op->x);
        if(sy>=ey||sx>=ex)continue;
        int offset=base+(op->y+sy)*stride_y+op->x*stride_x;
        for(int j=sy;j<ey;j++,offset+=stride_y){
            int pos=offset+sx*stride_x;
            if(op->kind==HERO){
                const uint16_t *row=op->index?hero_linked[j]:hero_waiting[j];
                if(stride_x==1)memcpy(buf+pos,row+sx,(size_t)(ex-sx)*2);
                else for(int x=sx;x<ex;x++,pos+=stride_x)buf[pos]=row[x];
            }else if(op->kind==ICON){
                unsigned bits=icons[op->index][j];
                for(int x=sx;x<ex;x++,pos+=stride_x)if(bits&(0x800u>>x))buf[pos]=op->color;
            }else if(op->kind==GLYPH){
                int p=j*op->w+sx;
                const uint8_t *data=bitmap+glyphs[op->index].offset;
                for(int x=sx;x<ex;x++,pos+=stride_x,p++){
                    unsigned a=(data[p>>2]>>((p&3)*2))&3;
                    if(a)buf[pos]=blend(op->color,buf[pos],a);
                }
            }else{
                int r=op->radius,dy=r-min_i(j+1,op->h-j),inset=0;
                if(dy>0){
                    while(inset<r&&(r-inset)*(r-inset)+dy*dy>r*r)inset++;
                }
                int left=max_i(sx,inset),right=min_i(ex,op->w-inset);
                pos=offset+left*stride_x;
                for(int x=left;x<right;x++,pos+=stride_x)buf[pos]=op->color;
            }
        }
    }
}
