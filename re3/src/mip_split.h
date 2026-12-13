#pragma once
#include "mip_policy.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace mip {
// Standard MD5 compression with DXBC retail container padding. Padding is
// documented in Microsoft's HLSL validator hashing specification, Appendix 1.
// https://microsoft.github.io/hlsl-specs/proposals/infra/inf-0004-validator-hashing/
inline bool rehash(std::vector<uint32_t> &container) {
    if (container.size() < 8 || container[0] != 0x43425844 || container[6] != container.size() * 4) return false;
    static const auto constants = [] {
        std::array<uint32_t, 64> k{};
        for (unsigned i = 0; i < 64; ++i) k[i] = uint32_t(std::fabs(std::sin(double(i + 1))) * 4294967296.0);
        return k;
    }();
    constexpr unsigned shifts[4][4] = {{7,12,17,22},{5,9,14,20},{4,11,16,23},{6,10,15,21}};
    uint32_t state[] = {0x67452301,0xefcdab89,0x98badcfe,0x10325476};
    auto block = [&](const uint32_t *words) {
        auto a=state[0], b=state[1], c=state[2], d=state[3];
        for (unsigned i=0; i<64; ++i) {
            uint32_t f, j;
            if (i<16) f=(b&c)|(~b&d), j=i;
            else if (i<32) f=(d&b)|(~d&c), j=(5*i+1)%16;
            else if (i<48) f=b^c^d, j=(3*i+5)%16;
            else f=c^(b|~d), j=(7*i)%16;
            const auto next=b+std::rotl(a+f+constants[i]+words[j], int(shifts[i/16][i%4]));
            a=d; d=c; c=b; b=next;
        }
        state[0]+=a; state[1]+=b; state[2]+=c; state[3]+=d;
    };
    const auto *data=reinterpret_cast<const uint8_t *>(container.data())+20;
    const auto length=uint32_t(container.size()*4-20), whole=length/64, remainder=length%64;
    for (unsigned i=0; i<whole; ++i) {
        std::array<uint32_t,16> words{}; std::memcpy(words.data(),data+i*64,64); block(words.data());
    }
    std::array<uint32_t,16> tail{};
    auto *bytes=reinterpret_cast<uint8_t *>(tail.data());
    if (remainder>=56) {
        std::memcpy(bytes,data+whole*64,remainder); bytes[remainder]=0x80;
        block(tail.data()); tail.fill(0);
    } else {
        std::memcpy(bytes+4,data+whole*64,remainder); bytes[4+remainder]=0x80;
    }
    tail[0]=length<<3; tail[15]=(length<<1)|1; block(tail.data());
    std::memcpy(container.data()+1,state,16); return true;
}

struct Split {
    std::vector<uint32_t> bytes;
    Plan plan;
    std::array<int,16> source;
    Split() { source.fill(-1); }
};

inline unsigned detail_channels(const char *name) {
    if (!name) return 0;
    // RE Engine's packed normal/roughness maps deliberately retain native LOD.
    const std::string n(name);
    for (const char *protected_name : {"Normal", "Roughness", "Specular", "BRDF", "Reflection", "Height"})
        if (n.find(protected_name)!=std::string::npos) return 0;
    // On metals the base colour itself controls the reflection. Preserve it too.
    if (n.find("BaseMetalMap")!=std::string::npos) return 0;
    if (n.find("AlphaTranslucentOcclusionSSSMap")!=std::string::npos) return 1;
    for (const char *allowed : {"AlphaMap", "OpacityMap"})
        if (n.find(allowed)!=std::string::npos) return 15;
    for (const char *allowed : {"BaseColorMap", "AlbedoMap", "DiffuseMap"})
        if (n.find(allowed)!=std::string::npos) return 8;
    return 0;
}

struct Operand { unsigned type=~0u, index=~0u, index_word=~0u; };
inline bool operand(const std::vector<uint32_t> &words, size_t &at, size_t end, Operand &value, unsigned depth=0, std::vector<unsigned> *temps=nullptr) {
    if (at>=end || depth>8) return false;
    const auto token=words[at++]; value.type=(token>>12)&255;
    if (token>>31) {
        uint32_t extension;
        do { if (at>=end) return false; extension=words[at++]; } while (extension>>31);
    }
    if (value.type==4 || value.type==5) {
        const auto components=token&3;
        if (components!=1 && components!=2) return false;
        at+=(components==1?1:4)*(value.type==5?2:1); return at<=end;
    }
    const unsigned dimensions=(token>>20)&3;
    for (unsigned i=0;i<dimensions;++i) {
        const unsigned representation=(token>>(22+3*i))&7;
        if (representation==0 || representation==1 || representation==3 || representation==4) {
            if (at>=end) return false;
            if (i==0 && dimensions==1 && representation==0) value.index=words[at], value.index_word=unsigned(at);
            at+=(representation==1 || representation==4)?2:1;
        }
        if (representation==2 || representation==3 || representation==4) {
            Operand relative; if (!operand(words,at,end,relative,depth+1,temps)) return false;
        } else if (representation>1) return false;
        if (at>end) return false;
    }
    if (temps && value.type==0) {
        if (value.index_word==~0u) return false;
        temps->push_back(value.index_word);
    }
    return true;
}

inline Split split_material_reads(const void *data, size_t size) {
    Split result;
    if (!data || size<32 || size%4) return result;
    std::vector<uint32_t> container(size/4); std::memcpy(container.data(),data,size);
    if (container[0]!=0x43425844 || container[6]!=size || container[7]>64 || 8+container[7]>container.size()) return result;
    ID3D11ShaderReflection *reflection=nullptr;
    if (FAILED(D3DReflect(data,size,__uuidof(ID3D11ShaderReflection),reinterpret_cast<void **>(&reflection)))) return result;
    D3D11_SHADER_DESC desc{};
    reflection->GetDesc(&desc);
    std::bitset<128> eligible;
    std::array<unsigned,128> channels{};
    for (UINT i=0;i<desc.BoundResources;++i) {
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        if (SUCCEEDED(reflection->GetResourceBindingDesc(i,&binding)) && binding.Type==D3D_SIT_TEXTURE &&
            binding.Dimension==D3D_SRV_DIMENSION_TEXTURE2D && binding.BindCount==1 && binding.BindPoint<128 && detail_channels(binding.Name)) {
            eligible.set(binding.BindPoint); channels[binding.BindPoint]=detail_channels(binding.Name);
        }
    }
    reflection->Release();
    if (eligible.none()) return result;
    size_t shader_chunk=~size_t(0);
    std::vector<uint32_t> program;
    for (unsigned i=0;i<container[7];++i) {
        const auto offset=container[8+i];
        if (offset%4 || offset/4+2>container.size()) return {};
        const size_t at=offset/4;
        if (container[at+1]%4 || at+2+container[at+1]/4>container.size()) return {};
        if (container[at]==0x58454853 || container[at]==0x52444853) {
            if (shader_chunk!=~size_t(0)) return {};
            shader_chunk=i; program.assign(container.begin()+at+2,container.begin()+at+2+container[at+1]/4);
        }
    }
    if (program.size()<2 || program[1]!=program.size() || program[0]>>16) return {};
    std::array<std::vector<uint32_t>,16> declarations;
    struct Read { unsigned sampler,texture,index,at; };
    std::vector<Read> reads;
    size_t insert_at=0;
    size_t temps_at=0; unsigned temp_count=0;
    size_t last_discard=0;
    for (size_t at=2;at<program.size();) {
        const auto opcode=program[at]&0x7ff;
        size_t length=(program[at]>>24)&127;
        if (opcode==53) { if (at+1>=program.size()) return {}; length=program[at+1]; }
        if (!length || at+length>program.size()) return {};
        if (opcode==13) last_discard=at;
        if (opcode==4 || opcode==5 || opcode==120) return {}; // subroutine flow needs separate analysis
        if (opcode==104 && length==2) temps_at=at+1, temp_count=program[at+1]; // dcl_temps
        if (opcode==90) { // dcl_sampler
            size_t pos=at+1; Operand s;
            if (length!=3 || !operand(program,pos,at+length,s) || s.type!=6 || s.index>=16) return {};
            declarations[s.index].assign(program.begin()+at,program.begin()+at+length); insert_at=at+length;
        }
        if (opcode==69 || opcode==74) { // sample / sample_b
            size_t pos=at+1;
            if (program[at]>>31) { uint32_t ext; do { if (pos>=at+length) return {}; ext=program[pos++]; } while(ext>>31); }
            Operand dst,uv,t,s;
            const auto dst_at=pos;
            if (!operand(program,pos,at+length,dst)) return {};
            if (!operand(program,pos,at+length,uv)) return {};
            const auto texture_at=pos;
            if (!operand(program,pos,at+length,t) || !operand(program,pos,at+length,s)) return {};
            if (t.type==7 && t.index<128 && eligible[t.index] && s.type==6 && s.index<16 && s.index_word!=~0u &&
                dst.type==0 && dst.index_word!=~0u && (program[dst_at]&15)==2) {
                const auto mask=(program[dst_at]>>4)&15;
                const auto resource_token=program[texture_at], selection=(resource_token>>2)&3;
                if ((resource_token&3)!=2 || (selection!=1 && selection!=2)) return {};
                unsigned detail=0;
                for (unsigned c=0;c<4;++c) {
                    const auto channel=(resource_token>>(selection==1?4+2*c:4))&3;
                    if ((mask&(1u<<c)) && (channels[t.index]&(1u<<channel))) detail|=1u<<c;
                }
                if (detail) reads.push_back({s.index,t.index,s.index_word,unsigned(at)});
            }
        }
        at+=length;
    }
    std::erase_if(reads,[&](const Read &r){return r.at>=last_discard;});
    if (reads.empty() || !last_discard || !insert_at || !temps_at || temp_count>2048) return {};
    std::array<int,16> fork; fork.fill(-1);
    std::vector<uint32_t> added;
    result.plan.valid=true; result.plan.blocked.set();
    for (const auto &read:reads) {
        if (declarations[read.sampler].empty()) return {};
        if (fork[read.sampler]<0) {
            int free=15;
            while (free>=0 && (!declarations[free].empty() || result.source[free]>=0)) --free;
            if (free<0) return {};
            fork[read.sampler]=free; result.source[free]=int(read.sampler);
            auto declaration=declarations[read.sampler]; declaration[2]=unsigned(free);
            added.insert(added.end(),declaration.begin(),declaration.end());
        }
        const unsigned destination=unsigned(fork[read.sampler]);
        result.plan.blocked.reset(destination); result.plan.textures[destination].set(read.texture);
    }
    std::vector<uint32_t> rewritten(program.begin(),program.begin()+2);
    size_t next=0;
    for (size_t at=2;at<program.size();) {
        const auto opcode=program[at]&0x7ff;
        size_t length=(program[at]>>24)&127;
        if (opcode==53) length=program[at+1];
        const bool compute=(opcode<88 && opcode!=2 && opcode!=3 && opcode!=6 && opcode!=7 && opcode!=8 && opcode!=9 &&
            opcode!=10 && opcode!=13 && opcode!=18 && opcode!=19 && opcode!=20 && opcode!=21 && opcode!=22 && opcode!=23 &&
            opcode!=31 && opcode!=44 && opcode!=48 && opcode!=53 && opcode!=62 && opcode!=63 && opcode!=76) ||
            (opcode>=107 && opcode<=111) || (opcode>=121 && opcode<=141) || (opcode>=203 && opcode<=205);
        // RE3's chain-link fence branches on alpha, then performs an unconditional
        // discard. Redirect only a branch whose complete body is that discard.
        bool clip_branch=false;
        if (opcode==31 && at+length<program.size()) {
            const size_t body=at+length;
            const size_t body_length=(program[body]>>24)&127;
            const size_t close=body+body_length;
            clip_branch=(program[body]&0x7ff)==13 && body_length && close<program.size() &&
                (program[close]&0x7ff)==21;
        }
        // Unknown SM5 operations can write values used by discard. Preserve the
        // shader rather than creating an incomplete duplicate calculation.
        if (at<=last_discard && opcode>=112 && !compute && !(opcode>=143 && opcode<=162)) return {};
        if (at<=last_discard && (compute || opcode==13 || clip_branch)) {
            size_t pos=at+1;
            if (program[at]>>31) { uint32_t ext; do { if(pos>=at+length)return {}; ext=program[pos++]; } while(ext>>31); }
            std::vector<unsigned> temp_indices;
            bool destination=false, first=true, first_null=false;
            unsigned operand_index=0;
            while(pos<at+length) {
                Operand op;
                if (!operand(program,pos,at+length,op,0,&temp_indices)) return {};
                if (first) destination=op.type==0, first_null=op.type==13;
                if (operand_index==1 && first_null && op.type==0) destination=true;
                first=false;
                ++operand_index;
            }
            if (opcode==13 || clip_branch || destination) {
                auto shadow=std::vector<uint32_t>(program.begin()+at,program.begin()+at+length);
                for (unsigned index:temp_indices) {
                    if (program[index]>=temp_count) return {};
                    shadow[index-at]+=temp_count;
                }
                if (next<reads.size() && reads[next].at==at) {
                    const auto &read=reads[next++]; shadow[read.index-at]=unsigned(fork[read.sampler]);
                }
                // This copy supplies discard only. Native registers continue to
                // feed all colour, normal, roughness and lighting outputs.
                rewritten.insert(rewritten.end(),shadow.begin(),shadow.end());
                if (opcode==13 || clip_branch) { at+=length; continue; }
            }
        }
        const size_t original_at=rewritten.size();
        rewritten.insert(rewritten.end(),program.begin()+at,program.begin()+at+length);
        if (at+1==temps_at) rewritten[original_at+1]=temp_count*2;
        if (at+length==insert_at) rewritten.insert(rewritten.end(),added.begin(),added.end());
        at+=length;
    }
    if (next!=reads.size()) return {};
    program=std::move(rewritten); program[1]=unsigned(program.size());
    result.bytes.assign(container.begin(),container.begin()+8+container[7]);
    for (unsigned i=0;i<container[7];++i) {
        const size_t old=container[8+i]/4;
        result.bytes[8+i]=unsigned(result.bytes.size()*4);
        if (i==shader_chunk) {
            result.bytes.push_back(container[old]); result.bytes.push_back(unsigned(program.size()*4));
            result.bytes.insert(result.bytes.end(),program.begin(),program.end());
        } else result.bytes.insert(result.bytes.end(),container.begin()+old,container.begin()+old+2+container[old+1]/4);
    }
    result.bytes[6]=unsigned(result.bytes.size()*4);
    if (!rehash(result.bytes)) return {};
    return result;
}
}
