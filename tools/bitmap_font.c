/* macOS-only host generator, never linked into the MCU image.
 * clang -O2 -framework CoreGraphics -framework CoreText -framework CoreFoundation */
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define W 96
static unsigned char plane[W*W];
static CGContextRef ctx;
static int draw(CTFontRef face, uint32_t cp, int size) {
    CGGlyph glyphs[2]={0};
    UniChar uc[2]={cp,0};
    int count=1;
    if(cp>0xffff) {
        uc[0]=0xd800 + ((cp-0x10000)>>10);
        uc[1]=0xdc00 + (cp&1023); count=2;
    }
    CTFontGetGlyphsForCharacters(face,uc,glyphs,count);
    memset(plane,0,sizeof plane);
    CGPoint pt={8, W-8-(int)(size*0.88+0.5)};
    CTFontDrawGlyphs(face,glyphs,&pt,1,ctx);
    CGContextFlush(ctx);
    CGSize advance;
    CTFontGetAdvancesForGlyphs(face,kCTFontOrientationHorizontal,glyphs,&advance,1);
    for(int i=0;i<W*W;i++)plane[i]=(plane[i]*3+127)/255;
    return glyphs[0]?(int)(advance.width+0.5):0;
}
int main(int argc,char **argv) {
    if(argc!=2)return 1;
    CGDataProviderRef data=CGDataProviderCreateWithFilename(argv[1]);
    if(!data)return 2;
    CGFontRef font=CGFontCreateWithDataProvider(data);
    if(!font)return 3;
    CGColorSpaceRef cs=CGColorSpaceCreateDeviceGray();
    ctx=CGBitmapContextCreate(plane,W,W,8,W,cs,kCGImageAlphaNone);
    if(!ctx)return 4;
    CGContextSetGrayFillColor(ctx,1,1);
    CGContextSetShouldAntialias(ctx,true);
    CGContextSetShouldSmoothFonts(ctx,false);
    unsigned cp; int px,prev=0; CTFontRef face=NULL;
    uint8_t missing[W*W];
    while(scanf("%d %x",&px,&cp)==2){
        if(px!=prev){
            if(face)CFRelease(face);
            face=CTFontCreateWithGraphicsFont(font,px,NULL,NULL);
            if(!face)return 5;
            if(draw(face,0x10ffff,px)!=0)return 6;
            memcpy(missing,plane,sizeof missing);
            prev=px;
        }
        int adv=draw(face,cp,px),x0=W,y0=W,x1=0,y1=0;
        if(!adv||!memcmp(missing,plane,sizeof plane)){
            fprintf(stderr,"Missing or .notdef glyph U+%04X at %dpx\n",cp,px);
            return 7;
        }
        for(int y=0;y<W;y++)for(int x=0;x<W;x++)if(plane[y*W+x]){
            if(x<x0)x0=x;
            if(y<y0)y0=y;
            if(x+1>x1)x1=x+1;
            if(y+1>y1)y1=y+1;
        }
        if(x0>=x1||y0>=y1) {
            if(cp!=32){fprintf(stderr,"Blank glyph U+%04X at %dpx\n",cp,px);return 8;}
            x0=x1=y0=y1=8;
        }
        if(x0==0||y0==0||x1>=W||y1>=W)return 9;
        printf("%u %u %d %d %d %d %d ",px,cp,adv,x0-8,y0-8,x1-x0,y1-y0);
        for(int y=y0;y<y1;y++)for(int x=x0;x<x1;x++)putchar('0'+plane[y*W+x]);
        putchar('\n');
    }
    return 0;
}
