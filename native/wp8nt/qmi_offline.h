/* Local offline modem. QMI DMS message layout reference
 * https://github.com/linux-mobile-broadband/libqmi/blob/main/data/qmi-service-dms.json
 * No host modem, radio, subscriber identity or firmware forwarding. */
typedef struct { U addr,capacity,length; B data[128]; } QmiReply;
static B offline_routes[128];
static U offline_route_bytes;
static U qmi_reply(U service,const B *p,U len,B *out,U *reports) {
    if (len<7 || p[0]!=0 || u16(p+5)!=len-7) return 0;
    U msg=u16(p+3),n=14;
    memset(out,0,128);
    out[0]=2; memcpy(out+1,p+1,4);
    out[7]=2; out[8]=4; /* result TLV */
    if (service==2 && msg==0x20 && len==7) {
        /* No radio interfaces, zero rates, no SIM support. */
        out[n++]=1; out[n++]=11; out[n++]=0;
        n+=8; out[n++]=0; out[n++]=1; out[n++]=0;
    } else if (((service==2 || service==5) && msg==1) || (service==3 && msg==3)) {
        U mask=0;
        for (U off=7;off<len;) {
            if (len-off<3) return 0;
            U tag=p[off],size=u16(p+off+1);
            if (size>len-off-3) return 0;
            if (size && tag>=16 && tag<48 && p[off+3]) mask|=1u<<(tag-16);
            off+=3+size;
        }
        *reports=mask;
    } else if (service==3 && msg==0x34 && len==7) {
        /* No emergency session or preferred radio technology. */
        B prefs[]={0x10,1,0,0, 0x11,2,0,0,0};
        memcpy(out+n,prefs,sizeof prefs); n+=sizeof prefs;
    } else if (service==5 && msg==0x32 && len>=12 && len-7<=sizeof offline_routes) {
        if (p[7]!=1 || u16(p+8)>len-10 || u16(p+8)<2) return 0;
        offline_route_bytes=len-7;
        memcpy(offline_routes,p+7,offline_route_bytes);
    } else if (service==5 && msg==0x33 && len==7 && offline_route_bytes && offline_route_bytes<=114) {
        memcpy(out+n,offline_routes,offline_route_bytes); n+=offline_route_bytes;
    } else if (service==0xb && msg==0x3a && len==14 && p[7]==0x10 && u16(p+8)==4) {
        /* This offline profile has no optional UIM configuration. */
    } else if (service==2 && msg==0x2d && len==7) {
        out[n++]=1; out[n++]=1; out[n++]=0; out[n++]=3; /* Offline */
    } else {
        out[10]=1; out[12]=0x5e; /* Not supported */
    }
    out[5]=n-7;
    return n;
}
