#!/bin/sh
# Regression test (2026-12-28, log 48fn65): Froyo SurfaceFlinger with debug.sf.hw=0 asks eglChooseConfig for
# EGL_CONFIG_CAVEAT = EGL_SLOW_CONFIG; the open bridge's solo configs must still answer it (it used to return 0 configs).
# Pulls the config table and chooser out of ../../guest.c, so it tests the shipped code.   sh run-config-caveat.sh
set -eu
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
python3 - "$T/chk.c" <<'PY'
import sys
s=open('../../guest.c').read()
a=s.index("struct cfg { uint8_t r, g, b, a, depth, stencil; uint8_t visual; };")
b=s.index("static EGLDisplay solo_eglGetDisplay")
hdr='#include <stdint.h>\n#include <stdio.h>\ntypedef void *EGLDisplay, *EGLConfig; typedef int32_t EGLint; typedef unsigned int EGLBoolean;\n#define EGL_NONE 0x3038\nstatic __thread EGLint t_err;\nstatic int host_es2(void) { return 0; }\n'
main='''
int main(void){
  EGLConfig out[16]; EGLint n=0, v, bad=0;
  EGLint slow[]={0x3033,4, 0x3027,0x3050, EGL_NONE}, none[]={0x3033,4, EGL_NONE}, nc[]={0x3027,0x3051, EGL_NONE};
  EGLint *t[]={slow,none,nc};
  for(int k=0;k<3;k++){
    int r565=0;
    if(!solo_eglChooseConfig(0,t[k],out,16,&n)||n!=9) bad++;
    for(int i=0;i<n;i++){ solo_eglGetConfigAttrib(0,out[i],0x302E,&v); if(v==4) r565++; }
    if(r565!=3) bad++;
  }
  puts(bad?"FAIL":"ok"); return bad?1:0; }
'''
open(sys.argv[1],'w').write(hdr+s[a:b]+main)
PY
${CC:-gcc} -O0 -Wno-unused-function -o "$T/chk" "$T/chk.c" && "$T/chk"
