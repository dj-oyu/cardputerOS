/* avatar_rabbit on Home. Four rig slots: shirt, head, right hand, left hand.
 * The folded ears are back-painted before the face. Only the spectacles
 * slide relative to the eyes during the little A12 gesture. */
static void mini_rabbit(cz_shapo_t *g,cz_shapo_rig_t **rig,u64 t,bool think,bool type,
                    bool nod,bool worry,bool sleep)
{
    const u16 ink=RGB(8,37,189),blue=RGB(158,211,255),red=RGB(241,66,49);
    int step=nod?360:960;
    float f=(float)(t%step)/step;
    if ((t/step)&1) f=1-f;
    f=f*f*(3-2*f);
    int tick=t%5280;
    float lift=think?CZ_CLAMP(CZ_MIN(tick,1920-tick),0,600)/600.f:0;
    lift=lift*lift*(3-2*lift);
    int push=think?CZ_CLAMP(CZ_MIN(tick-600,1800-tick),0,300)/100:0;
    float tilt=worry?.17f:think?-.16f:-.05f;
    // Let the hands type on a faster beat without shaking the head.
    int tap=type?(int)(t/80%6):0;
    int right=type?12-2*CZ_MIN(tap,6-tap):12;
    int left=type?18-right:12;
    float r[4][12]={
        {-1,276,108,0,278,108,0},
        {0,0,-24,tilt-.04f,0,nod?-20:-22,tilt+.04f},
        {0,-15,right,0,-14,right,0},
        {0,15,left,0,14,left,0}
    };
    if (!cz_shapo_rig_pose(rig,&r[0][0],4,f)) return;
    int bx=r[0][7],x=r[1][7],y=r[1][8],roll=(int)(r[1][10]*13);
    int flap=(int)(4*f)-2;
    // Dark shirt, two separate folded collar points and a pen in the pocket.
    box(g,bx-13,104,27,17,6,ink);
    box(g,bx-11,110,23,12,2,ink);
    box(g,bx-4,96,9,13,3,ink);
    bar(g,bx-2,98,5,8,CZ_WHITE);
    // The neck turns inside the shirt. Both leaves meet at the same
    // button. Only the outer fold follows the raised sleeve.
    float shoulder=109.f-1.5f*lift;
    triangle(g,bx,113,3,-5,0,CZ_WHITE);
    for(int s=-1;s<=1;s+=2) {
        float outer=s<0?shoulder-4.f:105.f;
        float tip=112.f+(outer-105.f)*.4f;
        cz_shapo_fill_triangle_f(g,bx,107,bx+s*4,104,bx+s*9,outer,CZ_WHITE,255);
        cz_shapo_fill_triangle_f(g,bx,107,bx+s*9,outer,bx+s*6,tip,CZ_WHITE,255);
        bar(g,bx,115+s*2,1,1,CZ_WHITE);
    }
    bar(g,bx+7,109,2,5,red);
    cz_shapo_draw_round_rect(g,bx+3,113,8,6,2,blue);
    // Far ear turns back at the tip. Near ear hangs down outside the cheek.
    for(int pass=0;pass<2;pass++) {
        int w=pass?8:11;
        u16 inner=pass?blue:ink,outer=pass?CZ_WHITE:ink;
        int l=y-28-roll/2,rh=y-25+roll;
        cz_shapo_quad(g,x-15,y-8,x-18,l+5,x-10,l,w,inner);
        dot(g,x-10,l,w/2,outer);
        stroke(g,x-10,l,x-5+flap/2,l+4,w,outer);
        dot(g,x-5+flap/2,l+4,w/2,outer);
        cz_shapo_line(g,x-9,l-2,x-10,l+3,ink);
        stroke(g,x+8,y-11,x+12,rh,w,inner);
        dot(g,x+12,rh,w/2,outer);
        cz_shapo_quad(g,x+12,rh,x+23,rh+3,x+26+flap,y-5+flap,w,outer);
        dot(g,x+26+flap,y-5+flap,w/2,outer);
    }
    // Half widths of the cheek contour, sampled at one LCD row per step.
    static const i8 widths[]={6,10,13,15,17,18,19,20,21,22,22,23,23,24,24,24,24,
                             24,24,24,24,23,23,22,21,20,19,17,15,13,10,6};
    for(int j=0;j<32;j++) {
        int w=widths[j],h=y-16+j;
        int inside=CZ_MIN(widths[CZ_MAX(j-1,0)],widths[CZ_MIN(j+1,31)])-1;
        bar(g,x-w,h,2*w+1,1,ink);
        if(j && j<31) bar(g,x-inside,h,2*inside+1,1,CZ_WHITE);
    }
    bool closed=sleep || t%3520>3330;
    int lens=y-1-push;
    // Both rims catch the same upper-left light. Clip the glint with the
    // lens fill below so it never thickens the one-pixel frame.
    float glint=3.95f-r[1][10]*.6f+push*.085f;
    cz_shapo_line(g,x-22,lens-2*roll,x+22,lens+2*roll,ink);
    for(int s=-1;s<=1;s+=2) {
        int ex=x+s*9,ey=y-1+s*roll;
        dot(g,ex,lens+s*roll,9,ink);
        cz_shapo_ring_sector(g,ex,lens+s*roll,9,2,glint-.48f,glint+.48f,RGB(124,137,158),255);
        cz_shapo_ring_sector(g,ex,lens+s*roll,9,2,glint-.17f,glint+.17f,RGB(202,210,218),255);
        dot(g,ex,lens+s*roll,8,CZ_WHITE);
        if(closed)bar(g,ex-3,ey,7,1,ink);
        else if(nod)cz_shapo_quad(g,ex-3,ey+1,ex,ey-4,ex+3,ey+1,2,ink);
        else dot(g,ex+(think?1:type?-2:0),ey+(type?3:think?-1:0),2,ink);
        if(worry)cz_shapo_line(g,ex-2*s,ey-11,ex+2*s,ey-9,ink);
    }
    triangle(g,x,y+5,2,-3,0,red);
    if(nod)cz_shapo_quad(g,x-3,y+8,x,y+12,x+3,y+8,1,ink);
    else box(g,x-1,y+7,3,sleep?1:4,1,ink);
    // Elbows stay outboard as the right fingertips meet the lens rim.
    for(int i=2;i<=3;i++) {
        int s=i==2?-1:1,px=r[i][7],py=r[i][8];
        if(i==2){
            px+=(int)((x-20-px)*lift);
            py+=(int)((lens-roll+3-py)*lift);
        }
        int elbow=bx+s*(17+(i==2?(int)(lift*8):0));
        float sy=s<0?shoulder:109.f;
        cz_shapo_quad(g,bx+s*10,sy,bx+s*14,sy+2,elbow,115,8,ink);
        stroke(g,elbow,115,px,py,8,ink);
        dot(g,px,py,5,ink);
        stroke(g,elbow,115,px,py,5,CZ_WHITE);
        dot(g,px,py,4,CZ_WHITE);
        if(i==2 && lift>.85f) {
            dot(g,px+2,py-3,3,ink);
            dot(g,px+2,py-3,2,CZ_WHITE);
        } else {
            bar(g,px-2,py+2,1,2,ink);
            bar(g,px+1,py+2,1,2,ink);
        }
    }
}
