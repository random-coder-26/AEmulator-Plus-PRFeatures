/* \Device\KsecDD configuration requests (ioctl 0x390402). Only BCryptResolveProviders so far.
 * 32-bit request, words: magic, function, context, interface, function name, provider name, mode,
 * flags. Strings are byte offsets into the request, -1 for none. The reply is CRYPT_PROVIDER_REFS of
 * bcrypt.h with offsets for pointers, which bcrypt turns back into addresses. */
#define KSEC_MAGIC 0x1a2b3c4du
#define KSEC_RESOLVE 0x20000u
static const struct { U interface; const char *name; } ksec_algorithms[] = {
    {1,"AES"},{1,"3DES"},{1,"3DES_112"},{1,"DES"},{1,"DESX"},{1,"RC2"},{1,"RC4"},
    {2,"SHA1"},{2,"SHA256"},{2,"SHA384"},{2,"SHA512"},{2,"MD5"},{2,"MD4"},{2,"MD2"},{2,"AES-CMAC"},{2,"AES-GMAC"},
    {3,"RSA"},{4,"DH"},{4,"ECDH_P256"},{4,"ECDH_P384"},{4,"ECDH_P521"},
    {5,"RSA_SIGN"},{5,"DSA"},{5,"ECDSA_P256"},{5,"ECDSA_P384"},{5,"ECDSA_P521"},
    {6,"RNG"},
    {7,"PBKDF2"},{7,"SP800_108_CTR_HMAC"},{7,"SP800_56A_CONCAT"},{7,"CAPI_KDF"},{7,"TLS1_1_KDF"},{7,"TLS1_2_KDF"},{7,"HKDF"},
    {0x10001,"KEY_STORAGE"},{0x10002,"SSL"},
};
/* Request string at offset off, compared without case against ascii. */
static int ksec_is(const uint8_t *in,U len,U off,const char *ascii) {
    for (;off+2<=len && off+2>off;off+=2,ascii++) {
        U c=u16(in+off);
        if (c>='a' && c<='z') c-=32;
        U w=(uint8_t)*ascii;
        if (w>='a' && w<='z') w-=32;
        if (c!=w) return 0;
        if (!c) return 1;
    }
    return 0;
}
static void ksec_put(uint8_t *reply,U at,U value) { memcpy(reply+at,&value,4); }
static U ksec_text(uint8_t *reply,U *used,const char *s) {
    U at=*used;
    do { reply[(*used)++]=*s; reply[(*used)++]=0; } while (*s++);
    *used=(*used+3)&~3u;
    return at;
}
/* Returns the NTSTATUS; *done is the IO_STATUS_BLOCK information. out has outlen writable bytes. */
static U ksec_resolve(const uint8_t *in,U len,uint8_t *out,U outlen,U *done) {
    U context,interface,name,provider,mode;
    if (len<0x20) return 0xc000000d;
    memcpy(&context,in+8,4); memcpy(&interface,in+12,4); memcpy(&name,in+16,4);
    memcpy(&provider,in+20,4); memcpy(&mode,in+24,4);
    (void)context;
    // No name is served only for the default random generator (interface 6); other listings are not.
    if (mode==2) return 0xc00000bb; // mode 2: kernel-only provider
    U found=0;
    for (U k=0;k<sizeof ksec_algorithms/sizeof *ksec_algorithms && !found;k++)
        if ((!interface || interface==ksec_algorithms[k].interface) && (name==~0u || ksec_is(in,len,name,ksec_algorithms[k].name))) found=k+1;
    if (!found) return 0xc0000225;
    U iface=ksec_algorithms[found-1].interface;
    const char *pname=iface==0x10001?"Microsoft Software Key Storage Provider":iface==0x10002?"Microsoft SSL Protocol Provider":"Microsoft Primitive Provider";
    const char *pimg=iface==0x10001?"ncryptprov.dll":iface==0x10002?"ncryptsslp.dll":"bcryptprimitives.dll";
    if (provider!=~0u && !ksec_is(in,len,provider,pname)) return 0xc0000225;
    uint8_t reply[512]={0};
    const U refs=0,list=8,ref=12,image=40;
    U used=48;
    ksec_put(reply,refs,1); ksec_put(reply,refs+4,list); ksec_put(reply,list,ref);
    ksec_put(reply,ref,iface);
    ksec_put(reply,ref+4,ksec_text(reply,&used,ksec_algorithms[found-1].name));
    ksec_put(reply,ref+8,ksec_text(reply,&used,pname));
    ksec_put(reply,ref+16,~0u); // no properties
    ksec_put(reply,ref+20,image); ksec_put(reply,ref+24,~0u); // user image only
    ksec_put(reply,image,ksec_text(reply,&used,pimg));
    if (outlen<8) return 0xc0000023;
    if (outlen<used) { ksec_put(out,0,0xc0000023); ksec_put(out,4,used); *done=8; return 0x80000005; }
    memcpy(out,reply,used); *done=used;
    return 0;
}
