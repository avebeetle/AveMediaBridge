#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "Import/MpegTsAacIntegrity.h"

using Bytes = std::vector<uint8_t>;
using AveMediaBridge::Import::MpegTsAacIntegrity;
constexpr int selected = 0x101;
constexpr int video = 0x100;

static Bytes pes(unsigned bodyBytes) {
    Bytes out{0,0,1,0xc0,uint8_t(bodyBytes>>8),uint8_t(bodyBytes)};
    out.resize(6+bodyBytes,0x33);
    return out;
}

static Bytes packet(int width, int pid, int cc, bool start, const Bytes& data, bool discontinuity=false) {
    Bytes p(size_t(width),0xff);
    const auto b=size_t(width-188);
    p[b]=0x47; p[b+1]=uint8_t((pid>>8)|(start?64:0)); p[b+2]=uint8_t(pid);
    p[b+3]=uint8_t((data.empty()?0x20:data.size()==184?0x10:0x30)|cc);
    if(data.size()<184){
        p[b+4]=uint8_t(183-data.size());
        if(p[b+4])p[b+5]=discontinuity?0x80:0;
    }
    std::copy(data.begin(),data.end(),p.end()-data.size());
    return p;
}

static void append(Bytes& to,const Bytes& from){ to.insert(to.end(),from.begin(),from.end()); }

static void check(bool ok,const char* label){
    if(!ok){std::fprintf(stderr,"FAIL %s\n",label);std::exit(1);}
}

static void run(int width){
    auto pkt=[&](int pid,int cc,bool start,const Bytes& d){return packet(width,pid,cc,start,d);};
    auto base=pkt(video,0,true,pes(20)); append(base,pkt(selected,14,true,pes(27)));
    append(base,pkt(selected,15,true,pes(51))); append(base,pkt(video,5,true,pes(22)));
    auto verify=[&](const Bytes& b,const char* expected,const char* label,int who=selected){
        MpegTsAacIntegrity q;
        q.observe(b.size()-43,b.data()+b.size()-43,43);
        for(size_t i=0;i<b.size();){
            const size_t take=std::min<size_t>(1+i%113,b.size()-i);
            q.observe(i,b.data()+i,take);
            q.observe(i,b.data()+i,take);
            i+=take;
        }
        q.finish(b.size()); q.finish(b.size());
        const char* got=q.incompleteReason(who);
        check(expected?got&&std::strcmp(got,expected)==0:!got,label);
    };
    verify(base,nullptr,"wrap, unrelated video gap");
    auto b=base; append(b,pkt(selected,2,true,pes(30)));
    verify(b,"missing_mpegts_aac_packets","missing selected PES with otherwise complete audio");
    b=base;auto last=pkt(selected,0,true,pes(88)); append(b,last); append(b,last);
    verify(b,nullptr,"legal duplicated transport packet");
    b=base; append(b,packet(width,selected,3,false,{},true)); append(b,pkt(selected,9,true,pes(28)));
    verify(b,nullptr,"clock reset in adaptation-only packet");
    b=base; append(b,packet(width,selected,4,true,pes(28),true));
    verify(b,nullptr,"clock reset in next payload");
    b=base; append(b,last); b.resize(b.size()-1);
    verify(b,"truncated_mpegts_aac_frame","physical partial selected final packet");
    b=base; auto shortPayload=pes(60);shortPayload.resize(27);
    append(b,pkt(selected,0,true,shortPayload));
    verify(b,"truncated_mpegts_aac_frame","aligned EOF with selected PES debt");
    append(b,pkt(selected,1,true,pes(78)));
    verify(b,"missing_mpegts_aac_packets","new PES while old PES incomplete");
    b=base; append(b,pkt(video,6,true,shortPayload));
    verify(b,nullptr,"truncated video independent of audio");
    b=base; append(b,pkt(selected,0,true,Bytes{0,0,1}));
    const auto full=pes(30); append(b,pkt(selected,1,false,Bytes(full.begin()+3,full.end())));
    verify(b,nullptr,"split PES length header");
    b=base;
    const int firstDamagedPid=0x122;
    auto firstDamaged=pkt(firstDamagedPid,1,true,Bytes{1,2,3,4,5});
    firstDamaged[size_t(width-188)+1]|=0x80;
    append(b,firstDamaged);
    append(b,pkt(firstDamagedPid,2,true,pes(27)));
    verify(b,"missing_mpegts_aac_packets","transport error before first recognized AAC PES",firstDamagedPid);
    verify(b,nullptr,"error on another selected PID");
    b=base; append(b,pkt(selected,0,true,shortPayload)); b.push_back(0x03);
    append(b,pkt(selected,1,false,Bytes(39,0x21)));
    verify(b,nullptr,"lost physical sync cannot prove terminal PES debt");
    b=base; append(b,last); b.resize(b.size()-21);
    MpegTsAacIntegrity q; q.observe(0,b.data(),width*2);
    q.observe(width*3,b.data()+width*3,b.size()-width*3);q.finish(b.size());
    check(!q.incompleteReason(selected),"unknown unread range cannot synthesize damage");
}

int main(){run(188); run(192); std::puts("MPEG-TS AAC transport integrity controls passed");}
