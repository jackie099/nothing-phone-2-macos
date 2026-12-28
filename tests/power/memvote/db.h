/* A made-up cmd-db with the layout of the real one: three rails, four BCMs. Units, widths and domains to choose. */
static uint8_t db[0x20000];
static void le(uint8_t *p,unsigned n,uint32_t v) {for(unsigned i=0;i<n;i++)p[i]=(uint8_t)(v>>(8*i));}
struct bcm_facts { uint32_t unit; uint16_t width; uint8_t domain; };
static PongPowerInputs make_db(const struct bcm_facts f[3]) {
    static const uint16_t levels[]={0,0x30,0x38,0x40,0x50,0x60,0x80,0x90,0xc0,0xe0,0x100,0x140,0x180,0x1a0};
    static const char *const names[]={"gfx.lvl","mx.lvl","cx.lvl","SH0","MC0","ACV","CN0"};
    memset(db,0,sizeof db);
    le(db,4,1);le(db+4,4,0x0c0330db);
    for(unsigned i=0;i<2;i++) {uint8_t *r=db+8+16*i;le(r,2,i?5:3);le(r+2,2,i?72:0);le(r+4,2,256);le(r+6,2,i?4:3);}
    for(unsigned i=0;i<7;i++) {
        uint8_t *row=db+144+24*i,*aux=db+400+i*32;
        memcpy(row,names[i],strlen(names[i]));
        le(row+16,4,(i<3?0x30000u:0x50000u)+4*i);le(row+20,2,i<3?sizeof levels:8);le(row+22,2,32*i);
        if(i<3)memcpy(aux,levels,sizeof levels);
        else if(i<6) {le(aux,4,f[i-3].unit);le(aux+4,2,f[i-3].width);aux[6]=f[i-3].domain;}
        else {le(aux,4,1000000);le(aux+4,2,4);aux[6]=9;}
    }
    PongPowerInputs in;
    assert(!PongAdrenoReadPowerInputs(db,sizeof db,0x07030002,&in));
    return in;
}
