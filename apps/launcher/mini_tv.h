/* Miniature CRT receiver. Reuse the launcher sky surface for every channel. */
static void tv_span(u16 *row,int x,int width,u16 color)
{
    for (int i=CZ_MAX(x,0);i<CZ_MIN(x+width,SKY_W);i++) row[i]=color;
}

static int tv_abs(int n){return n<0?-n:n;}
/* The picture is 188 x 72. In idle mode the balloon covers the centre
 * left, leaving room for a masthead above and 26 lines of action below. */
static void tv_text(u16 *row,int x,int y,const char *text,int count,int scale,u16 color)
{
    static const u16 font[]={
        0x7b6f,0x2c97,0x73e7,0x73cf,0x5bc9,0x79cf,0x79ef,0x7249,0x7bef,0x7bcf,
        0x2bed,0x6bae,0x7927,0x6b6e,0x79a7,0x79a4,0x796f,0x5bed,0x7497,
        0x126f,0x5bad,0x4927,0x5fed,0x5ffd,0x7b6f,0x7be4,0x7b7b,0x7bad,
        0x79cf,0x7492,0x5b6f,0x5b6a,0x5bfd,0x5aad,0x5a92,0x72a7
    };
    if (y<0 || y>=5*scale) return;
    int shift=12-3*(y/scale);
    for (;count>0 && *text;count--,text++,x+=4*scale) {
        int ch=*text;
        if (ch==' ') continue;
        int bits=ch=='"'?0x5a00:font[ch<='9'?ch-'0':10+ch-'A'];
        for (int j=0;j<3;j++) if ((bits>>shift)&(4>>j))
            tv_span(row,x+j*scale,scale,color);
    }
}

static void tv_disc(u16 *row,int x,int dy,int radius,u16 color)
{
    if (dy < -radius || dy>radius) return;
    int w=radius;
    while (w*w+dy*dy>radius*radius) w--;
    tv_span(row,x-w,2*w+1,color);
}

static const u16 tv_white=CZ_RGB(255,246,212),tv_ink=CZ_RGB(24,16,39);
static const u16 tv_gold=CZ_RGB(255,189,56),tv_red=CZ_RGB(227,48,64);

static void tv_studio(u16 *row,int y,unsigned t)
{
    tv_span(row,0,SKY_W,CZ_RGB(20,131,140));
    for (int x=3;x<SKY_W;x+=12)
        tv_disc(row,x,y-10-swell(t+x)/4,3,x%24==3?tv_gold:CZ_RGB(255,135,134));
    if (y>=2 && y<16) tv_span(row,39,64,tv_red);
    tv_text(row,44,y-4,"NOON TV",7,2,tv_white);
    if (y<36) return;
    for (int i=0;i<2;i++) {
        int x=35+i*34;
        bool talk=((t/9)%2)==(unsigned)i;
        int d=y-53-(talk?swell(t*3)/11:0);
        tv_disc(row,x,y-70,13,i?CZ_RGB(255,122,67):CZ_RGB(34,63,139));
        tv_disc(row,x,d,10,tv_ink);
        tv_disc(row,x,d,8,CZ_RGB(255,191,152));
        tv_disc(row,x-3,d+7,5,tv_ink);
        tv_disc(row,x+4,d+8,4,tv_ink);
        tv_disc(row,x-3,d,1,tv_ink);
        tv_disc(row,x+3,d,1,tv_ink);
        if (talk && t%3) tv_disc(row,x,d-4,2,tv_red);
        else if (d==4) tv_span(row,x-2,5,tv_red);
        int mic=x+(i?-10:10);
        if (y>=60) tv_span(row,mic,1,tv_ink);
        tv_disc(row,mic,y-(talk?58:63),3,tv_ink);
        if (y==63 || y==64) tv_span(row,x-2,5,tv_white);
    }
    if (y>=66) tv_span(row,0,SKY_W,y<68?tv_white:CZ_RGB(182,84,46));
}

static void tv_news(u16 *row,int y,unsigned t)
{
    tv_span(row,0,SKY_W,CZ_RGB(15,45,115));
    if (y%6==0) tv_span(row,0,SKY_W,CZ_RGB(26,80,143));
    if (y>=3 && y<16) tv_span(row,36,25,tv_red);
    tv_text(row,41,y-7,"LIVE",4,1,tv_white);
    tv_text(row,64,y-5,"NEWS",4,2,tv_white);
    int dy=y-20;
    if (dy>=-18 && dy<=18) {
        for (int dx=-18;dx<=18;dx++) {
            int d=dx*dx+dy*dy;
            if (d>324) continue;
            int u=(dx+32+(int)t)%32;
            bool land=tv_abs(u-8)+tv_abs(dy+6)<9 || tv_abs(u-13)*2+tv_abs(dy-5)<9 ||
                tv_abs(u-27)+tv_abs(dy+9)<7;
            row[112+dx]=d>275?tv_white:land?CZ_RGB(105,209,171):
                (dy%6==0 || u%8==0)?CZ_RGB(90,165,222):CZ_RGB(26,91,178);
        }
    }
    if (y<46) return;
    tv_span(row,0,SKY_W,y<61?tv_white:tv_ink);
    if (y<61) tv_span(row,0,31,tv_red);
    tv_text(row,5,y-49,"24H",3,2,tv_white);
    tv_text(row,35,y-49,"CZ NEWS",7,2,tv_ink);
    tv_text(row,4-(int)(t*2%80),y-64," SUN  26   MON  25   SUN  26   MON  25   SUN  26   MON  25",60,1,tv_gold);
}

static void tv_basic(u16 *row,int y,unsigned t)
{
    const u16 mint=CZ_RGB(99,255,189);
    tv_span(row,0,SKY_W,CZ_RGB(19,20,56));
    if (y>=2 && y<16) tv_span(row,36,82,CZ_RGB(66,69,173));
    tv_text(row,42,y-4,"BASIC 101",9,2,tv_white);
    if (y<46) return;
    tv_span(row,72,1,tv_white);
    int n=(int)t*2;
    tv_text(row,5,y-47,"10 PRINT \"HELLO\"",CZ_MIN(n,16),1,mint);
    tv_text(row,5,y-55,"20 GOTO 10",CZ_MIN(n-16,10),1,tv_gold);
    tv_text(row,5,y-63,"RUN",n-26,1,tv_white);
    if (n<30) {
        int line=n<16?0:n<26?1:2;
        int col=n-(line==0?0:line==1?16:26);
        if (y>=47+8*line && y<53+8*line) tv_span(row,5+4*col,3,tv_white);
    } else {
        for (int j=0;j<3 && j<=(int)t-15;j++)
            tv_text(row,80,y-47-8*j,"HELLO",5,1,(t+j)%3?mint:tv_white);
    }
}

static u16 tv_snow(int x,int y,unsigned t)
{
    int drift=(y+72-(int)(t*3%72))%72;
    unsigned v=(unsigned)(x+188*y)*2654435769u+t*2246822519u;
    v=(v^(v>>16))*0x85ebca6bu;
    int n=18+(int)(v>>25);
    if(drift<8)n=n/2+8*drift;
    if(drift==8)n+=60;
    return CZ_RGB(n*4/5,n*9/10,n+9);
}
// Channel OSD stays locked to the glass during signal loss.
static void tv_number(u16 *row,int y,unsigned channel)
{
    static const char *const numbers[]={"10","07","14"};
    if (y<2 || y>=16) return;
    tv_span(row,9,22,CZ_RGB(9,24,24));
    tv_text(row,13,y-4,numbers[channel],2,2,CZ_RGB(155,255,163));
}

static void tv_frame(const cz_shapo_surface_t *dst,unsigned tick,bool initial)
{
    // Each channel has 36 picture ticks, one tear and three ticks of snow.
    enum { HOLD=36, SLOT=40, CHANNELS=3 };
    static unsigned start;
    if (initial) {
        start=tick;
        for (int y=0;y<SKY_H;y++) if (y<SKY_TOP || y>=SKY_BOTTOM)
            tv_span(cz_shapo_row(dst,y),0,SKY_W,CZ_RGB(12,12,25));
    }
    unsigned t=tick-start,phase=t%SLOT,channel=t/SLOT%CHANNELS;
    bool snow=phase>HOLD;
    for (int y=SKY_TOP;y<SKY_BOTTOM;y++) {
        u16 *row=cz_shapo_row(dst,y);
        int b=y-SKY_TOP,dy=b-36;
        if (!snow) {
            if (channel==0) tv_basic(row,b,tick?phase:18);
            else if (channel==1) tv_studio(row,b,phase);
            else tv_news(row,b,phase);
        }
        int shift=phase==HOLD?swell(b/3+t):phase==0 && t?swell(b/4+t)/3:0;
        int fade=236-(y%3==0?55:0);
        if ((b+72-(int)(t*2%72))%72<7) fade-=25;
        // Traverse towards the source pixels, so the glass effect works in place.
        for (int j=0;j<SKY_W;j++) {
            int x=shift<0?SKY_W-1-j:j,u=x+shift,a=x-94;
            int v=a*a/72+dy*dy/12;
            u16 c=snow || u<0 || u>=SKY_W?tv_snow(x,b,t):row[u];
            row[x]=cz_color_blend(c,CZ_RGB(9,8,20),v>187?30:fade-v/2);
        }
        if (snow || phase<9) tv_number(row,b,(channel+snow)%CHANNELS);
    }
}
