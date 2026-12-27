/* Home companions share the same rig and tool state as the seated pilot.
 * The small silhouettes use LCD-space primitives, without a second atlas. */
#ifdef CZ_ZCLAW
#include "mini_skin.h"
#include "home_panel.h"
#include <cz/crypto.h>
#define RGB CZ_RGB
static void bar(cz_shapo_t *g,int x,int y,int w,int h,u16 c)
{
    cz_shapo_fill_rect(g,x,y,w,h,c,255);
}
static void stroke(cz_shapo_t *g,int x,int y,int ex,int ey,int width,u16 c)
{
    cz_shapo_quad(g,x,y,(x+ex)*.5f,(y+ey)*.5f,ex,ey,width,c);
}
static void dot(cz_shapo_t *g,int x,int y,int r,u16 c)
{
    cz_shapo_fill_circle(g,x,y,r,c,255);
}
static void box(cz_shapo_t *g,int x,int y,int w,int h,int r,u16 c)
{
    cz_shapo_fill_round_rect(g,x,y,w,h,r,c,255);
}
static void triangle(cz_shapo_t *g,int x,int y,int radius,int height,int skew,u16 c)
{
    cz_shapo_fill_triangle_f(g,x+skew,y,x-radius,y+height,x+radius,y+height,c,255);
}
/* Fold the two halves of the opera mask about the nose. The soft stroke
 * goes under the one-pixel wire, so the eye slits stay legible on RGB565. */
static void cat_wire(cz_shapo_t *g,int x,int y,int side,const i8 *p,int n,u16 color)
{
    for (int i=2;i<n;i+=2) {
        int a=x+side*p[i-2],b=y+p[i-1],c=x+side*p[i],d=y+p[i+1];
        cz_shapo_line_f(g,a,b-1,c,d-1,color,50);
        cz_shapo_line_f(g,a,b+1,c,d+1,color,50);
        cz_shapo_line(g,a,b,c,d,color);
    }
}

static void cat_mask(cz_shapo_t *g,int x,int y,int sway,int wave,bool closed,bool think,bool worry,bool type,float beat)
{
    const u16 gold=RGB(255,225,126),red=RGB(255,78,42),white=RGB(255,255,220);
    const u16 black=RGB(15,18,32),dim=RGB(103,47,54);
    static const i8 brow[]={2,-4,6,-10,15,-10,18,-13};
    static const i8 cheek[]={2,2,8,4,16,3,21,-2,19,-6};
    static const i8 jaw[]={1,15,8,12,13,13,22,7};
    static const i8 eye[]={5,0,8,-3,12,-3,15,-1};
    static const i8 chin[]={0,5,4,7,9,6};
    box(g,x-25,y-16,51,33,14,black);
    for(int s=-1;s<=1;s+=2){
        int tip=22+(s*wave>1?1:0);
        cz_shapo_fill_triangle_f(g,x+s*7,y-12,x+s*tip,y-21,x+s*25,y,black,255);
        cz_shapo_fill_triangle_f(g,x+s*13,y-14,x+s*(tip-2),y-18,x+s*21,y-9,dim,255);
        cz_shapo_fill_triangle_f(g,x+s*21,y-10,x+s*28,y+4,x+s*16,y+15,black,255);
        cz_shapo_fill_triangle_f(g,x,y+18,x+s*21,y+13,x,y,black,255);
        const i8 edge[]={0,-17,10,-15,tip,-21,24,-5,28,3,25,10,15,16,0,18};
        cat_wire(g,x,y,s,edge,sizeof edge,gold);
        int cx=x+sway;
        int dy=worry?2*s:0;
        cat_wire(g,cx,y+dy,s,brow,sizeof brow,red);
        cat_wire(g,cx,y,s,cheek,sizeof cheek,red);
        cat_wire(g,x,y,s,jaw,sizeof jaw,red);
        cat_wire(g,cx,y,s,chin,sizeof chin,white);
        cz_shapo_line(g,cx+s*3,y-14,cx+s*6,y-11,red);
        cz_shapo_line(g,cx+s*3,y-10,cx,y-5,white);
        cz_shapo_line(g,cx+s*8,y-8,cx+s*15,y-7,gold);
        cz_shapo_line(g,x+s*20,y+12,x+s*(20+sway),y+20,red);
        dot(g,x+s*(20+sway),y+19,1,gold);
        for(int j=-1;j<=(type?0:1);j++)
            cz_shapo_line(g,cx+s*15,y+6+j*2,x+s*35,y+6+j*6,gold);
        if (type) {
            // A single flexible lower whisker taps each end of the prompt.
            float press=s<0?beat:1-beat;
            int tx=277+s*16,ty=104+(int)(6*press+.5f);
            cz_shapo_quad(g,cx+s*15,y+8,x+s*43,y+9,tx,ty,1,gold);
            if (ty==110) bar(g,tx-2,110,5,1,white);
        }
        if(closed)bar(g,cx+s*10-4,y,9,1,gold);
        else if(think || worry){
            dot(g,cx+s*10,y-1,3,gold);
            bar(g,cx+s*10-1,y-3,2,5,black);
        }else cat_wire(g,cx,y,s,eye,sizeof eye,white);
    }
    dot(g,x+sway,y-13,3,red);
    dot(g,x+sway,y-13,2,gold);
    dot(g,x+sway,y-13,1,think?white:black);
    triangle(g,x+sway,y+5,2,-2,0,gold);
}

static void head(cz_shapo_t *g,enum cz_sora_skin skin,int x,int y,int wave,int sway,u16 accent)
{
    const u16 cream=RGB(255,244,210), white=RGB(255,253,248);
    if (skin==SKIN_C1) {
        box(g,x-30,y-21,60,41,7,NAVY);
        box(g,x-28,y-19,56,37,6,RGB(156,82,55));
        box(g,x-25,y-16,50,30,5,RGB(44,18,26));
        for (int j=-13;j<13;j+=3) bar(g,x-22,y+j,44,1,RGB(83,36,28));
        bar(g,x+15,y+15,6,2,accent);
    } else if (skin==SKIN_A3) {
        for(int i=-2;i<=2;i++) {
            int dx=i*8;
            int d=(i%2?wave:-wave)+sway;
            u16 color=i%2?ICE:RGB(189,140,255);
            stroke(g,x+dx,y+7,x+dx+d,y+17,4,color);
            stroke(g,x+dx+d,y+17,x+dx-d,y+24-i%2*2,4,color);
        }
        box(g,x-26,y-21,52,35,16,NAVY);
        box(g,x-24,y-19,48,31,15,accent);
        box(g,x-21,y+6,42,7,3,RGB(148,106,220));
        stroke(g,x-15,y-10,x-9,y-14,3,white);
        dot(g,x-5,y-15,1,white);
    } else if (skin==SKIN_C4) {
        for (int i=-1;i<=1;i++) {
            int h=29-(i?10:0)+wave*i;
            triangle(g,x+i*11,y-h,10,h+4,2*sway+i*3,accent);
        }
        dot(g,x,y,19,accent);
        triangle(g,x,y-19,13,22,-sway,RGB(255,193,34));
        dot(g,x,y+2,15,RGB(255,218,66));
        dot(g,x,y+5,12,RGB(255,243,119));
        dot(g,x-19+sway,y-22+wave,1,cream);
        dot(g,x+17,y-27-wave,2,RGB(255,182,53));
    } else {
        for(int s=-1;s<=1;s+=2) {
            int e=x+s*15;
            if (skin==SKIN_A2) {
                triangle(g,e,y-31,11,24,s*6+wave,RGB(74,32,22));
                triangle(g,e,y-24,9,17,s*5+wave,accent);
                triangle(g,e,y-21,5,12,s*4+wave,RGB(255,180,139));
                triangle(g,e,y-17,4,9,s*3+wave,cream);
            } else {
                for(int k=0;k<2;k++){
                    int w=k?8:12;
                    u16 color=k?white:accent;
                    if (s<0) {
                        int tx=x-9+wave;
                        cz_shapo_quad(g,x-13,y-11,x-17,y-22,tx,y-32,w,color);
                        stroke(g,tx,y-32,tx+7,y-26,w-1,color);
                    } else {
                        int tx=x+26+sway;
                        cz_shapo_quad(g,x+9,y-13,x+18,y-32,tx,y-4+wave,w,color);
                        dot(g,tx,y-4+wave,w/2,color);
                    }
                }
            }
        }
        box(g,x-24,y-17,48,35,16,skin==SKIN_A2?NAVY:accent);
        box(g,x-22,y-15,44,31,15,skin==SKIN_A2?accent:white);
        if(skin==SKIN_A2) {
            triangle(g,x,y-22,6,9,5,RGB(89,34,19));
            triangle(g,x,y-20,5,8,4,accent);
            cz_shapo_line(g,x-3,y-16,x+2,y-19,RGB(255,190,99));
            for(int s=-1;s<=1;s+=2) {
                triangle(g,x+s*19,y-4,7,8,s*9,accent);
                triangle(g,x+s*18,y+4,7,7,s*9,cream);
                dot(g,x+s*11,y+7,10,cream);
            }
            dot(g,x,y+9,8,cream);
        }
    }
}

// Compact counterpart of C1.js. Integrate the neck even during a blink.
static int glass_motion(u64 t,int *spacing,int *gaze)
{
    static u64 last,next;
    static float phase,speed=1,waist,velocity,look;
    static int aim;
    if(!t || t<last || t-last>800) {
        phase=waist=velocity=look=0;
        speed=1;
        next=0;
    } else if(t>last) {
        if(t>=next) {
            u32 sample=cz_random_u32();
            next=t+1150+sample%1550;
            speed=.86f+(sample>>12)%29*.01f;
            aim=(int)((sample>>20)%3)-1;
        }
        int steps=(int)(t-last+32)/33;
        float dt=(float)(t-last)*.001f/steps;
        for(int i=0;i<steps;i++) {
            phase+=dt*speed/4.8f;
            if(phase>=1)phase-=1;
            float u=phase<.5f?2*phase:2-2*phase;
            float pull=u*u*(3-2*u);
            velocity+=dt*(26*(pull-waist)-8*velocity);
            waist+=dt*velocity;
            look+=dt*4*(aim-look);
        }
    }
    last=t;
    *gaze=look>.5f?1:look<-.5f?-1:0;
    *spacing=6+(int)(.5f+8*(phase<.5f?phase:1-phase));
    return CZ_CLAMP(6-(int)(.5f+5*waist),1,6);
}

static void face(cz_shapo_t *g,enum cz_sora_skin skin,float r[4][12],u64 t,
                 int sway,u16 accent,bool closed,bool think,bool nod,bool worry)
{
    const bool dark=skin==SKIN_C1;
    u16 ink=dark?accent:NAVY;
    int cx=r[1][7],cy=r[1][8];
    int spacing=6,gaze=0;
    int neck=skin==SKIN_C1?glass_motion(t,&spacing,&gaze):0;
    if(skin==SKIN_C1 && !closed && !nod) {
        const u16 glass=RGB(255,238,192);
        dot(g,cx-spacing,cy-2,8,glass);
        dot(g,cx-spacing-2,cy-1,7,glass);
        dot(g,cx+spacing,cy-2,6,glass);
        dot(g,cx+spacing+2,cy-1,5,glass);
        for(int i=-spacing;i<=spacing;i++) {
            int h=neck+((i<0?8:6)-neck)*i*i/(spacing*spacing);
            bar(g,cx+i,cy-2-h,1,2*h+1,glass);
        }
    }
    if (skin==SKIN_B3) {
        ink=accent;
        bar(g,cx-4,cy-4,9,2,ink);
    }
    for(int s=-1;s<=1;s+=2) {
        int ex=cx+s*9,ey=cy-2+(int)(s*9*r[1][10]);
        if(skin==SKIN_B3){
            dot(g,ex,ey,9,accent);dot(g,ex,ey,7,CZ_WHITE);
        }
        if(closed)bar(g,ex-3,ey,7,2,ink);
        else if(nod) {
            stroke(g,ex-3,ey,ex,ey-3,2,ink);
            stroke(g,ex,ey-3,ex+3,ey,2,ink);
        } else if(skin==SKIN_A2) {
            stroke(g,ex-4*s,ey+1,ex+4*s,ey-1,4,CZ_WHITE);
            box(g,ex-3,ey-2,6,5,2,RGB(16,8,14));
            cz_shapo_line(g,ex-5*s,ey,ex+s,ey-2,RGB(16,8,14));
            cz_shapo_line(g,ex,ey-1,ex+6*s,ey-3,RGB(16,8,14));
            cz_shapo_line(g,ex,ey+2,ex+4*s,ey+1,RGB(16,8,14));
            cz_shapo_line(g,ex+4*s,ey+1,ex+6*s,ey-1,RGB(16,8,14));
            bar(g,ex+sway,ey,1,1,CZ_WHITE);
        } else if(skin==SKIN_A3) {
            box(g,ex-3,ey-4,7,9,3,RGB(50,17,92));
            bar(g,ex-2,ey+1,5,2,RGB(154,79,233));
            cz_shapo_line(g,ex-2*s,ey-4,ex+4*s,ey-2,RGB(50,17,92));
            bar(g,ex-1,ey-2,2,2,CZ_WHITE);
            bar(g,ex+sway,ey+2,1,1,ICE);
        } else if(skin==SKIN_B3) {
            box(g,ex+sway-2,ey-4,5,6,2,accent);
        } else if(skin==SKIN_C1) {
            ex=cx+s*(spacing-1)+gaze;
            ey=cy-2;
            int radius=s<0?4:3;
            int half=radius-(spacing-5)/2;
            box(g,ex-radius,ey-half,2*radius+1,2*half+1,half>1?2:1,RGB(38,12,10));
            bar(g,ex-1,ey-half/2,1,1,CZ_WHITE);
        } else {
            box(g,ex-2,ey-3,5,7,2,ink);
            dot(g,ex-1,ey-2,1,CZ_WHITE);
        }
        if(worry)stroke(g,ex-3*s,ey-7,ex+3*s,ey-5,2,ink);
        if(!dark && skin!=SKIN_B3)bar(g,ex-3,ey+5,6,2,RGB(255,136,137));
    }
    if(skin==SKIN_B3){
        dot(g,cx,cy+2,2,RGB(255,80,82));
        dot(g,cx,cy+9,2,ink);
    } else if(think)dot(g,cx,cy+5,2,ink);
    else {
        int dip=worry?-2:2;
        cz_shapo_line(g,cx-3,cy+5,cx,cy+5+dip,ink);
        cz_shapo_line(g,cx,cy+5+dip,cx+3,cy+5,ink);
    }
}

void mini_skin_draw(cz_shapo_rig_t **rig,enum cz_sora_skin skin,u64 t,
                    bool think,bool type,bool nod,bool worry,bool sleep)
{
    cz_shapo_t *g=cz_shapo_screen();
    if (!g) return;
    static const u16 colors[SKIN_COUNT]={0,RGB(255,97,26),RGB(208,171,255),
        RGB(41,76,242),RGB(255,171,86),RGB(255,106,23),RGB(86,255,205)};
    const u16 accent=colors[skin];
    /* A body, face and two hands. Alternate the two keys every half cycle. */
    int step=type?(skin==SKIN_D3?160:150):nod?310:640;
    float f=(float)(t%step)/step;
    if ((t/step)&1) f=1-f;
    int base=skin==SKIN_D3?(type?88:91):skin==SKIN_A3?94:skin==SKIN_B3?105:101;
    float a=think?.23f:worry?-.16f:0;
    float r[4][12]={
        {-1,276,base-1,a-.04f,278,base+(nod?5:2),a+.04f},
        {0,-1,0,0,1,1,0},
        {0,-12,17,0,-13,type?21:18,0},
        {0,12,type?21:18,0,13,17,0}
    };
    if (!cz_shapo_rig_pose(rig,&r[0][0],4,f)) return;
    int x=r[0][7],y=r[0][8],wave=(int)(6*f)-3,sway=(int)(4*f)-2;
    // Smooth the silhouette, keeping one-pixel highlights sharp.
    bool aa=cz_shapo_set_antialias(g,true);
    bool closed=sleep || t%3470>3290;
    if (skin==SKIN_D3)
        cat_mask(g,x,y,sway,wave,closed,think,worry,type,f);
    else head(g,skin,x,y,wave,sway,accent);
    cz_shapo_set_antialias(g,aa);
    if (skin!=SKIN_D3) face(g,skin,r,t,sway,accent,closed,think,nod,worry);
    if (type) {
        box(g,256,111,42,18,3,NAVY);
        box(g,258,113,38,13,2,RGB(36,57,99));
        cz_shapo_text(g,269,115,">_",CZ_SHAPO_FONT_SMALL,ICE,NULL);
    }
    if (skin==SKIN_D3) return;
    if (skin==SKIN_A2 || skin==SKIN_B3 || type)
        for(int i=2;i<=3;i++){
            int py=type?(int)r[i][8]:121;
            if(skin==SKIN_A2&&!type) {
                int px=(int)r[i][7];
                if(i==3&&!think&&!nod&&!worry&&!sleep&&t>350&&t<2350) {
                    int u=(int)t-350;
                    int lift=CZ_MIN(400,CZ_MIN(u,2000-u));
                    int bend=CZ_CLAMP(u-400,0,1200)%600;
                    int curl=CZ_MIN(bend,600-bend);
                    int elbow=px+lift/80;
                    px=elbow-curl/60;
                    py-=lift/29-curl/64;
                    stroke(g,elbow,120,px,py,11,NAVY);
                    stroke(g,elbow,120,px,py,9,accent);
                    stroke(g,elbow-1,119,px-1,py,6,RGB(255,225,195));
                }
                int h=py<115?5:3;
                box(g,px-6,py-h,13,2*h+2,h,NAVY);
                box(g,px-5,py-h+1,11,2*h,h-1,CZ_WHITE);
                bar(g,px-2,py+h-2,1,3,RGB(185,105,71));
                bar(g,px+2,py+h-2,1,3,RGB(185,105,71));
                continue;
            }
            dot(g,r[i][7],py,5,NAVY);dot(g,r[i][7],py,4,CZ_WHITE);
            if(skin==SKIN_A2) {
                bar(g,(int)r[i][7]-2,py+1,1,3,RGB(185,105,71));
                bar(g,(int)r[i][7]+1,py+1,1,3,RGB(185,105,71));
            }
        }
}
#endif
