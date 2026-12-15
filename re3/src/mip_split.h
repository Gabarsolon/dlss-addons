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

// Material maps whose native samples take the bias in place, in any shader.
// BaseMetalMap stays native: biasing it dimmed reflective surfaces (a bicycle's
// white frame, a truck front) at Ultra Performance. Decals (graffiti) use
// BaseMap / tBaseAlpha / BaseAlphaMap.
inline bool colour_map(const char *name) {
    if (!name) return false;
    const std::string n(name);
    for (const char *allowed : {"BaseColorMap", "AlbedoMap", "DiffuseMap", "BaseMap", "tBaseAlpha", "BaseAlphaMap"})
        if (n.find(allowed)!=std::string::npos) return true;
    return false;
}

// Texture channels that take the bias while the rest of the sample stays native.
// Brick and similar surfaces take their detail from NormalRoughnessMap (colour
// alone left them unchanged), but biasing the whole map dulled the sheen of wet
// asphalt and bin bags. Only its normal (red, green) is biased. BaseMetalMap
// stays fully native: biasing only its red/green/blue still took the truck's
// reflections away.
// BaseMetalMap: colour in red/green/blue, metalness in alpha. It stays native:
// biasing it took the truck's reflections away, and a wall/non-metal-only colour
// bias did not sharpen the alley graffiti (a decal that no bias changes). The
// metal path below is kept for a later experiment; metal_map reads are not split.
inline bool metal_map(const char *name) {
    return name && std::string(name).find("BaseMetalMap")!=std::string::npos;
}

// One shader (29b645bd) draws road, pavement and brick walls alike, and their
// roughness overlaps (brick 0.3-0.5), so neither shader nor roughness tells them
// apart. Surface orientation does: sharper normals broke up the reflections on
// floors, while walls need them. World material shaders start by normalising the
// interpolated world normal (dp3 r, vN.xyz, vN.xyz; RE Engine is Y-up), and the
// biased normal is blended in by weight = saturate(|vN.y| * gate_scale +
// gate_offset): full on walls (|up| < 0.3), none on floors (|up| > 0.6). Shaders
// without that start take the full normal bias.
inline float gate_scale=-3.333f, gate_offset=2.0f;
inline int gate_component=1;
// Dev: write the gate weight into the normal channels, to see which surfaces pass.
inline bool gate_debug=false;

inline unsigned normal_channels(const char *name) {
    if (!name) return 0;
    const std::string n(name);
    if (n.find("NormalRoughnessMap")!=std::string::npos) return 3u;
    return 0u;
}

// Wet floors (road, pavement) mirror lights through their normals: sharper
// normals broke up those reflections, so wet-floor shaders keep native normals.
// RainRipples alone is not enough: rain-wettable brick walls bind it too and need
// the sharper normals.
inline bool wet_surface(const char *name) {
    return name && std::string(name).find("WetFloor")!=std::string::npos;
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
    std::bitset<128> eligible, colour;
    std::array<unsigned,128> channels{}, normal{};
    std::bitset<128> metal;
    bool wet=false;
    for (UINT i=0;i<desc.BoundResources;++i) {
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        if (SUCCEEDED(reflection->GetResourceBindingDesc(i,&binding)) && binding.Type==D3D_SIT_TEXTURE &&
            binding.Dimension==D3D_SRV_DIMENSION_TEXTURE2D && binding.BindCount==1 && binding.BindPoint<128) {
            if (detail_channels(binding.Name)) { eligible.set(binding.BindPoint); channels[binding.BindPoint]=detail_channels(binding.Name); }
            if (colour_map(binding.Name)) colour.set(binding.BindPoint);
            normal[binding.BindPoint]=normal_channels(binding.Name);
            if (metal_map(binding.Name)) metal.set(binding.BindPoint);
        }
        if (SUCCEEDED(reflection->GetResourceBindingDesc(i,&binding)) && wet_surface(binding.Name)) wet=true;
    }
    if (wet) normal.fill(0);
    reflection->Release();
    if (eligible.none() && colour.none() && std::none_of(normal.begin(),normal.end(),[](unsigned c){return c!=0;})) return result;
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
    std::vector<Read> reads, colour_reads;
    // A sample whose normal channels take a biased second sample: part is the
    // destination mask of those channels, dst the destination operand's offset.
    // metal: BaseMetalMap colour, weighted by its alpha component (dst component metal_c).
    struct Partial { Read read; unsigned part, dst; bool metal; int metal_c; };
    std::vector<Partial> partial_reads;
    size_t insert_at=0;
    size_t temps_at=0; unsigned temp_count=0;
    size_t last_discard=0;
    // Input register of the interpolated surface normal, when the shader starts by normalising it.
    int normal_input=-1; bool first_instruction=true;
    for (size_t at=2;at<program.size();) {
        const auto opcode=program[at]&0x7ff;
        size_t length=(program[at]>>24)&127;
        if (opcode==53) { if (at+1>=program.size()) return {}; length=program[at+1]; }
        if (!length || at+length>program.size()) return {};
        if (opcode==13) last_discard=at;
        if (first_instruction && opcode<88 && opcode!=53) {
            first_instruction=false;
            // dp3 rA.x, vN.xyzx, vN.xyzx: plain tokens, 2 words per operand.
            if (opcode==16 && length==7 && !(program[at]>>31) && ((program[at+3]>>12)&255)==1 && ((program[at+5]>>12)&255)==1 &&
                !(program[at+3]>>31) && !(program[at+5]>>31) && program[at+4]==program[at+6] && ((program[at+3]>>20)&3)==1 && ((program[at+3]>>22)&7)==0)
                normal_input=int(program[at+4]);
        }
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
            const auto dst_end=pos;
            if (!operand(program,pos,at+length,uv)) return {};
            const auto texture_at=pos;
            if (!operand(program,pos,at+length,t) || !operand(program,pos,at+length,s)) return {};
            if (t.type==7 && t.index<128 && colour[t.index] && s.type==6 && s.index<16 && s.index_word!=~0u)
                colour_reads.push_back({s.index,t.index,s.index_word,unsigned(at)});
            // Normal channels: only a plain temp destination with a write mask.
            const auto dst_token=program[dst_at], resource_token=program[texture_at];
            if (t.type==7 && t.index<128 && normal[t.index] && s.type==6 && s.index<16 && s.index_word!=~0u &&
                dst.type==0 && dst_end-dst_at==2 && !(dst_token>>31) && (dst_token&3)==2 && ((dst_token>>2)&3)==0 &&
                (resource_token&3)==2 && (((resource_token>>2)&3)==1 || ((resource_token>>2)&3)==2)) {
                const auto mask=(dst_token>>4)&15, selection=(resource_token>>2)&3;
                unsigned part=0; int metal_c=-1;
                for (unsigned c=0;c<4;++c) {
                    const auto channel=(resource_token>>(selection==1?4+2*c:4))&3;
                    if ((mask&(1u<<c)) && (normal[t.index]&(1u<<channel))) part|=1u<<c;
                    else if ((mask&(1u<<c)) && channel==3 && metal_c<0) metal_c=int(c);
                }
                const Read read{s.index,t.index,s.index_word,unsigned(at)};
                if (metal[t.index]) { if (part && metal_c>=0) partial_reads.push_back({read,part,unsigned(dst_at-at),true,metal_c}); }
                else if (part==mask) colour_reads.push_back(read);
                else if (part) partial_reads.push_back({read,part,unsigned(dst_at-at),false,-1});
            }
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
    std::erase_if(reads,[&](const Read &r){return !last_discard || r.at>=last_discard;});
    const bool alpha=!reads.empty();
    if (!temps_at) partial_reads.clear();
    std::erase_if(partial_reads,[&](const Partial &p){return p.metal && (normal_input<0 || gate_component<0);});
    if ((!alpha && colour_reads.empty() && partial_reads.empty()) || !insert_at || (alpha && (!temps_at || temp_count>2048))) return {};
    // The biased second sample of a partial read lands in one temp past the shader's own (and the alpha copies');
    // the orientation weight in the one after.
    const unsigned spare=alpha?temp_count*2:temp_count, weight=spare+1;
    std::array<int,16> fork; fork.fill(-1);
    std::vector<uint32_t> added;
    result.plan.valid=true; result.plan.blocked.set();
    std::vector<Read> all_reads(reads);
    all_reads.insert(all_reads.end(),colour_reads.begin(),colour_reads.end());
    for (const auto &partial:partial_reads) all_reads.push_back(partial.read);
    for (const auto &read:all_reads) {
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
        const Partial *partial=nullptr;
        for (const auto &candidate:partial_reads) if (candidate.read.at==at) partial=&candidate;
        if (partial) {
            // Biased copy into the spare temp, before the native sample can overwrite its own coordinates.
            const size_t copy_at=rewritten.size();
            rewritten.insert(rewritten.end(),program.begin()+at,program.begin()+at+length);
            rewritten[copy_at+partial->dst]=0x00100002u|(partial->part<<4);
            rewritten[copy_at+partial->dst+1]=spare;
            rewritten[copy_at+(partial->read.index-at)]=unsigned(fork[partial->read.sampler]);
        }
        const size_t original_at=rewritten.size();
        rewritten.insert(rewritten.end(),program.begin()+at,program.begin()+at+length);
        if (at+1==temps_at) {
            const unsigned temps=(alpha?temp_count*2:temp_count)+(partial_reads.empty()?0u:2u);
            if (temps!=temp_count) rewritten[original_at+1]=temps;
        }
        if (partial) {
            const auto dst_token=program[at+partial->dst], dst_index=program[at+partial->dst+1];
            const auto part_dst=(dst_token&~0xF0u)|(partial->part<<4);
            if (gate_component>=0 && normal_input>=0) {
                uint32_t scale, offset; std::memcpy(&scale,&gate_scale,4); std::memcpy(&offset,&gate_offset,4);
                rewritten.insert(rewritten.end(),{
                    // add spare.part, spare, -dst
                    0x08000000u,0x00100002u|(partial->part<<4),spare,0x00100e46u,spare,0x80100e46u,0x00000041u,dst_index,
                    // mad_sat weight.x, |vN.c|, scale, offset
                    0x0a002032u,0x00100012u,weight,0x8010100au|(unsigned(gate_component)<<4),0x00000081u,unsigned(normal_input),0x00004001u,scale,0x00004001u,offset});
                if (partial->metal) {
                    const float metal_scale=-4.0f, metal_offset=2.0f; uint32_t ms, mo;
                    std::memcpy(&ms,&metal_scale,4); std::memcpy(&mo,&metal_offset,4);
                    rewritten.insert(rewritten.end(),{
                        // mad_sat weight.y, dst.<metalness>, -4, 2
                        0x09002032u,0x00100022u,weight,0x0010000au|(unsigned(partial->metal_c)<<4),dst_index,0x00004001u,ms,0x00004001u,mo,
                        // mul weight.x, weight.x, weight.y
                        0x07000038u,0x00100012u,weight,0x0010000au,weight,0x0010001au,weight});
                }
                rewritten.insert(rewritten.end(),{
                    // mad dst.part, spare, weight.xxxx, dst
                    0x09000032u,part_dst,dst_index,0x00100e46u,spare,0x00100006u,weight,0x00100e46u,dst_index});
                if (gate_debug) rewritten.insert(rewritten.end(),{0x05000036u,part_dst,dst_index,0x00100006u,weight});
            } else {
                // mov dst.part, spare: the normal channels come from the biased sample.
                rewritten.insert(rewritten.end(),{0x05000036u,part_dst,dst_index,0x00100e46u,spare});
            }
        }
        // Colour samples take the biased fork in place: native colour gets the bias.
        for (const auto &read:colour_reads)
            if (read.at==at) rewritten[original_at+(read.index-at)]=unsigned(fork[read.sampler]);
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
