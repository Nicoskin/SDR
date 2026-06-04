// Проверка потокового RdsDecoder против записи: кормим окнами ~1.6 с.
// g++ -std=c++17 -O2 -I include -I lib tests/rds_lib_test.cpp lib/rds/rds.cpp -o /tmp/rlt && /tmp/rlt fm_capture.iq
#include "rds/rds.h"
#include <complex>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
using cf = std::complex<float>;
int main(int argc, char** argv) {
    std::string p = argc > 1 ? argv[1] : "fm_capture.iq";
    std::string mp = p.substr(0, p.find_last_of('.')) + ".txt";
    double fs = 2400000; { FILE* f = std::fopen(mp.c_str(), "r"); if (f) { char l[128]; while (fgets(l,sizeof l,f)) { double v; if (sscanf(l,"fs=%lf",&v)==1) fs=v; } fclose(f);} }
    FILE* f = std::fopen(p.c_str(), "rb"); if(!f){printf("no file\n");return 1;}
    std::fseek(f,0,SEEK_END); long b=std::ftell(f); std::fseek(f,0,SEEK_SET);
    size_t ns=b/4; std::vector<int16_t> raw(2*ns); fread(raw.data(),2,raw.size(),f); fclose(f);
    // decimate ×D1 to ~240k (box-ish: reuse simple FIR via running — use crude decimate by averaging not ideal; do proper: just pick D1 and a moving average)
    int D1 = (int)std::lround(fs/240000.0); if(D1<1)D1=1; double fsm=fs/D1;
    // simple lowpass decimation (moving average length D1) — грубо, но для проверки хватает
    std::vector<cf> base; base.reserve(ns/D1+1);
    for(size_t i=0;i+D1<=ns;i+=D1){ cf a(0,0); for(int k=0;k<D1;k++) a+=cf(raw[2*(i+k)]/32768.f,raw[2*(i+k)+1]/32768.f); base.push_back(a/(float)D1);}
    std::vector<float> mpx(base.size()); cf prev(0,0);
    for(size_t i=0;i<base.size();++i){ cf d=base[i]*std::conj(prev); prev=base[i]; mpx[i]=std::atan2(d.imag(),d.real())/(float)M_PI; }
    sdr::RdsDecoder rds;
    size_t win=(size_t)(fsm*1.6);
    for(size_t off=0; off+win<=mpx.size(); off+=win){
        std::vector<float> w(mpx.begin()+off, mpx.begin()+off+win);
        rds.decodeWindow(w, fsm);
    }
    printf("fsMpx=%.0f  locked=%d groups=%d PI=0x%04X\nPS=\"%s\"\nRT=\"%s\"\n",
           fsm, rds.locked(), rds.groups(), rds.pi(), rds.ps().c_str(), rds.rt().c_str());
    return 0;
}
