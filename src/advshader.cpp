#include "pch.h"
#include "advshader.h"
#include "gamepatches.h"
#include "log.h"
#include <d3d11.h>
#include <d3dcommon.h>
#include <cstring>
#include <cmath>

// How the game finds a material's shader (PDUWP.exe, read 2026-12-06; details in docs/ADVANCED_SHADER.md):
// - 0x140299680 registers a shader: { char* name, ?, object*, int kind } -> a registry of 256 entries at 0x140577b60
//   (encoded name, object, kind). It calls the object's vtable[0] (its init) once.
// - At map load, 0x140293bf0 looks up each material's encoded shader name in that registry. A name that isn't there
//   leaves no object, and the first draw crashes (0x14029501c).
// - An object of the game's LBTS class (alsh_ShaderLBTS, vtable 0x14048f6f8) is 16 bytes: vtable, +8 the pixel shader's
//   handle, +0xC the vertex shader's handle. Its init makes the handles from two "program pointers" with
//   0x14001bcd0 (vertex shader + input layout, from the LBTS vertex declaration at [0x1402ddcb8]) and 0x14001bf80
//   (pixel shader). Its draw code binds whatever those handles say.
// - Both turn a program pointer into shader bytes with 0x1400041e0, which searches the .cso table at 0x1403d7610
//   (0x30-byte records: program, file name, ?, loaded, bytes, size, created shader).
// LBTSADV is a second object of the LBTS class whose init makes the handles from two program pointers of pdnet's own;
// the lookup hook below answers those two with pdnet's compiled shaders.
namespace pdnet::advshader
{
    namespace
    {
        constexpr const char kName[] = "LBTSADV"; // the material shader name (the add-on writes "lbtsadv")
        constexpr uint64_t kRegister = 0x140299680, kFind = 0x140299600, kLookup = 0x1400041e0, kMaterialsLoad = 0x140293bf0;
        constexpr uint64_t kLbtsVtable = 0x14048f6f8, kLbtsInit = 0x14029d580, kMakeVs = 0x14001bcd0, kMakePs = 0x14001bf80;
        constexpr uint64_t kLbtsDecl = 0x1402ddcb8; // holds the pointer to LBTS's vertex declaration
        constexpr uint64_t kLbtsDraw = 0x1402a63b0;  // the class's draw (vtable[4])
        constexpr uint64_t kDevice = 0x1404baff0;    // the game's ID3D11Device*
        constexpr size_t kVtableSize = 9;           // alsh_ShaderLBTS's vtable entries

        uint8_t* At(uint64_t ghidra) { return reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + (ghidra - 0x140000000ull); }

        // One record of the game's .cso table, as 0x1400041e0 returns it.
        struct Program
        {
            const void* program;  // +0x00 the program pointer it is found by
            const char* file;     // +0x08 the .cso file name (not read when bytes is set)
            uint32_t unknown;     // +0x10
            uint8_t loadTried;    // +0x14 set: don't load the file
            uint8_t pad[3];
            const void* bytes;    // +0x18 DXBC
            int32_t size;         // +0x20
            int32_t pad2;
            void* shader;         // +0x28 the D3D shader the game made from it (the game fills this in)
        };
        static_assert(sizeof(Program) == 0x30, "the game's .cso record is 0x30 bytes");

        // The game's shader object: vtable, pixel shader handle, vertex shader handle.
        struct ShaderObject
        {
            void** vtable;
            uint32_t ps;
            uint32_t vs;
        };
        // The game's registration record (as in its lists at 0x14048f220).
        struct Registration
        {
            const char* name;
            uint64_t flags;
            ShaderObject* object;
            uint64_t kind;
        };

        uint8_t g_vsMark = 1, g_psMark = 2; // their addresses are LBTSADV's two program pointers (not const: never merged)
        Program g_vs{ &g_vsMark, "LBTSADV_vs (pdnet)", 0, 1 };
        Program g_ps{ &g_psMark, "LBTSADV_ps (pdnet)", 0, 1 };
        ID3DBlob* g_vsBlob = nullptr;
        ID3DBlob* g_psBlob = nullptr;
        void* g_vtable[kVtableSize + 1];  // [0] the class's type info, then the vtable
        ShaderObject g_object{};
        Registration g_registration{ kName, 0x10304f, &g_object, 9 }; // flags and kind as LBTS's

        using LookupFn = Program*(__fastcall*)(const void* program);
        using MaterialsLoadFn = void(__fastcall*)(void* materials, uint32_t make);
        using FindFn = void*(__fastcall*)(const char* name);
        using RegisterFn = void(__fastcall*)(Registration* registration);
        using InitFn = void(__fastcall*)(ShaderObject* self);
        using MakeVsFn = void(__fastcall*)(void* declaration, const void* program, uint32_t* handle, uint32_t unused);
        using MakePsFn = void(__fastcall*)(const void* program, uint32_t* handle);
        using DrawFn = void(__fastcall*)(void*, void*, void*, void*);
        volatile long g_sunLogged = 0;   // 1 once the sun this map draws with is logged
        // pdnet's own constant buffer for LBTSADV draws, bound to VS and PS slot b4 around each draw (AdvancedDraw):
        // the stage's sun (its light object: +0x00 colour, +0x20 world direction), then the material's settings.
        // - Not the game's registers for the sun (VS c4 cDL_VEC, PS c3 cDL_COL): the LBTS class never writes them,
        //   and other draws (characters, in their own space) leave theirs there, so the light jumped with the draw
        //   order (tests 2026-12-15).
        // - Slot 4: the game binds VS slots 0-1 (0x14001e928: its constants plus a second buffer, 0x1405b0300) and
        //   PS slots 0-2 during a draw's commit; slot 1 was overwritten mid-frame on blended surfaces.
        constexpr UINT kSunSlot = 4;
        struct SunConstants
        {
            float dir[4];
            float colour[4];
            float scroll[4];   // xy: diffuse offset, zw: normal map offset (UV, wrapped to 0-1)
            float emission[4]; // xy: emission offset, z: distortion strength (UV), w: flags (kFlag*)
        };
        // A material's settings: eight s16 at material record +0x3C (the game's "shader parameters", unused by the
        // LBTS class; found at +0x3C of the runtime material in the 2026-12-15 test, but looked up by the mark, see
        // SettingsOffset). [0..5]: (x, y) scroll speeds of diffuse, normal map, emission in 1/1000 UV a second;
        // [6]: distortion strength in 1/1000 UV; [7]: 0xAD00 | flags (the high byte marks a record written by the
        // add-on). The emission texture is material slot 3, which needs a role nibble at +0x16 (else the game
        // doesn't load it).
        constexpr int kFlagEmission = 4;   // 1: the normal map distorts the diffuse, 2: the emission (read by the shader)
        constexpr uint16_t kSettingsMark = 0xAD00;
        constexpr uint64_t kBindTexture = 0x14001e4b0;   // (stage, game texture): the game's own texture binder
        using BindTextureFn = void(__fastcall*)(int stage, void* texture);
        LARGE_INTEGER g_clockStart{}, g_clockFreq{};
        SunConstants g_sun{}, g_sunUploaded{};
        bool g_haveSun = false;
        ID3D11DeviceContext* g_ctx = nullptr;
        ID3D11Buffer* g_sunBuffer = nullptr;
        LookupFn g_lookup = nullptr;
        MaterialsLoadFn g_materialsLoad = nullptr;

        // ---------------------------------------------------------------- the shaders
        // The Advanced Shader. Inputs as LBTS's vertex declaration: position, normal, UV0, tangent, binormal, UV1.
        // Textures: t0 diffuse (UV0), t1 normal map (UV0), t2 light map (UV1) as the LBTS class binds them (material
        // slots 0, 2, 1); t3 emission (UV0, material slot 3, bound by pdnet). Light map: RGB = baked lamp and bounce
        // light without the direct sun, A = sun shadow (1 lit, 0 shadowed). Per pixel, in the game's gamma space like
        // its own shaders:
        //   UVs: each texture scrolls by its own offset; the normal map's xy x strength bends the diffuse and / or
        //        emission UVs (distortion)
        //   colour = diffuse x (ambient + light map + sun colour x max(N.L, 0) x shadow)
        //          + sun highlight (Specular Color, normal map alpha as shine mask, x shadow)
        //          + point-light highlights (the stage's two point lights, as the Xbox's lbts: min(2 (N.L)^8, 1))
        //          + emission
        //   alpha = diffuse alpha (see-through / glow blending is the material's own +0x0C / +0x15 setting)
        // The sun and the material settings come from pdnet's buffer b4 (AdvancedDraw).
        const char kHlsl[] = R"HLSL(
cbuffer VertexShaderConstantBuffer : register(b0) { float4 vc[24]; };
// vc[0].w: 0.5, vc[7]/vc[9]: point lights 0/1 (xyz position, w strength),
// vc[12].z: UV scale, vc[14].w: eye term, vc[15]: eye position, vc[20..23]: projection rows.

cbuffer AdvancedSun : register(b4)   // pdnet's own (advshader.cpp, BindSun / SetMaterial)
{
    float4 sunDir;      // the sun's world direction (light travels along it)
    float4 sunColour;
    float4 scrollDN;    // xy: diffuse UV offset, zw: normal map UV offset
    float4 emissionSet; // xy: emission UV offset, z: distortion strength, w: flags (1 distort diffuse, 2 distort
                        // emission, 4 emission texture bound to t3)
};

cbuffer PixelShaderConstantBuffer : register(b0)
{
    float4 c0;          // z, w: alpha test scale
    float4 cAMBIENT;
    float4 cSPECULAR;   // rgb: the material's highlight colour
    float4 unused3;
    float4 unused4;
    float4 cP0_COLp;
    float4 cP1_COLp;
    float4 unused7[9];
    float4 misc_constant; // x: alpha test threshold
    float4 blend_colour;
    float4 unused18[5];
    int4 alphakill;
};

Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
Texture2D tex2 : register(t2);
Texture2D tex3 : register(t3); // emission (material slot 3, bound by pdnet)
SamplerState samp0 : register(s0);
SamplerState samp1 : register(s1);
SamplerState samp2 : register(s2);

struct VsIn
{
    float4 pos : POSITION0;
    float3 nrm : NORMAL0;
    float2 uv0 : TEXCOORD0;
    float3 tan : TANGENT0;
    float3 bin : BINORMAL0;
    float2 uv1 : TEXCOORD1;
};
struct VsOut
{
    float4 pos : SV_Position;
    float4 t0 : TEXCOORD0;  // x: depth w, yz: UV0
    float4 t1 : TEXCOORD1;  // xy: UV0, zw: UV1
    float4 t3 : TEXCOORD2;  // point light 0: xyz direction (tangent space), w: falloff
    float4 t4 : TEXCOORD3;  // point light 1
    float3 sun : TEXCOORD4; // toward the sun (tangent space)
    float3 eye : TEXCOORD5; // toward the eye (tangent space)
};
struct PsOut
{
    float4 colour : SV_Target0;
    float4 blend : SV_Target1;
};

float3 ToTangent(VsIn i, float3 v) { return float3(dot(v, i.tan), dot(v, i.bin), dot(v, i.nrm)); }

float4 PointLight(VsIn i, float4 light)
{
    float3 d = light.xyz - i.pos.xyz;
    float dd = max(dot(d, d), 1e-6);
    return float4(ToTangent(i, d * rsqrt(dd)), light.w / dd);
}

VsOut VsMain(VsIn i)
{
    VsOut o;
    float w = dot(i.pos, vc[23]);
    o.pos = float4(dot(i.pos, vc[20]), dot(i.pos, vc[21]), dot(i.pos, vc[22]), w);
    float2 uv = i.uv0 * vc[12].z;
    o.t0 = float4(w, uv, 0);
    o.t1 = float4(uv, i.uv1 * vc[12].z);
    o.t3 = PointLight(i, vc[7]);
    o.t4 = PointLight(i, vc[9]);
    o.sun = ToTangent(i, -sunDir.xyz);
    o.eye = ToTangent(i, vc[15].xyz - i.pos.xyz);
    return o;
}

float3 SafeNormalize(float3 v) { float l = dot(v, v); return l > 1e-12 ? v * rsqrt(l) : float3(0, 0, 0); }

PsOut PsMain(VsOut i)
{
    uint flags = (uint)emissionSet.w;
    float2 uv = i.t0.yz;
    float4 n = tex1.Sample(samp1, uv + scrollDN.zw);
    if (alphakill.y != 0 && n.w == 0) discard;
    float2 distortion = (n.xy - 0.5) * 2 * emissionSet.z;
    float4 d = tex0.Sample(samp0, uv + scrollDN.xy + ((flags & 1) ? distortion : float2(0, 0)));
    if (alphakill.x != 0 && d.w == 0) discard;
    float4 l = tex2.Sample(samp2, i.t1.zw);
    float a = d.w;
    if (a <= misc_constant.x) discard;   // the material's alpha test (0: only fully clear pixels)

    float3 N = SafeNormalize((n.xyz - 0.5) * 2);
    float3 S = SafeNormalize(i.sun);
    float3 E = SafeNormalize(i.eye);
    float shadow = l.w;

    float3 sun = sunColour.rgb * saturate(dot(N, S)) * shadow;
    float3 colour = d.rgb * (cAMBIENT.rgb + l.rgb + sun);

    float3 H = SafeNormalize(S + E);
    float3 highlight = cSPECULAR.rgb * sunColour.rgb * pow(saturate(dot(N, H)), 20) * n.w * shadow;
    float h0 = min(2 * pow(saturate(dot(N, SafeNormalize(i.t3.xyz))), 8), 1) * saturate(i.t3.w);
    float h1 = min(2 * pow(saturate(dot(N, SafeNormalize(i.t4.xyz))), 8), 1) * saturate(i.t4.w);
    highlight += cSPECULAR.rgb * (h0 * cP0_COLp.rgb + h1 * cP1_COLp.rgb);

    float3 emission = float3(0, 0, 0);
    if (flags & 4)
        emission = tex3.Sample(samp0, uv + emissionSet.xy + ((flags & 2) ? distortion : float2(0, 0))).rgb;

    PsOut o;
    o.colour = float4(saturate(colour + highlight + emission), a);
    o.blend = blend_colour;
    return o;
}
)HLSL";

        using CompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);

        ID3DBlob* Compile(CompileFn compile, const char* entry, const char* target)
        {
            ID3DBlob* code = nullptr;
            ID3DBlob* errors = nullptr;
            HRESULT hr = compile(kHlsl, sizeof(kHlsl) - 1, "advshader.hlsl", nullptr, nullptr, entry, target, 1u << 15 /* OPTIMIZATION_LEVEL3 */, 0, &code, &errors);
            if (errors)
            {
                std::string text(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
                Log(L"advshader: %S compiler messages: %S", entry, text.c_str());
                errors->Release();
            }
            if (FAILED(hr))
            {
                Log(L"advshader: %S failed to compile (0x%08x)", entry, static_cast<unsigned>(hr));
                if (code) code->Release();
                return nullptr;
            }
            return code;
        }

        // True when both shaders are compiled. Once: the result is kept.
        bool Compiled()
        {
            static int state = 0; // 0 not tried, 1 ok, 2 failed
            if (state) return state == 1;
            state = 2;
            HMODULE dll = LoadLibraryW(L"d3dcompiler_47.dll");
            auto compile = dll ? reinterpret_cast<CompileFn>(GetProcAddress(dll, "D3DCompile")) : nullptr;
            if (!compile)
            {
                Log(L"advshader: d3dcompiler_47.dll / D3DCompile not available (error %lu) - LBTSADV draws as lbts", GetLastError());
                return false;
            }
            g_vsBlob = Compile(compile, "VsMain", "vs_4_0");
            g_psBlob = Compile(compile, "PsMain", "ps_4_0");
            if (!g_vsBlob || !g_psBlob)
            {
                Log(L"advshader: LBTSADV draws as lbts (no own shaders)");
                return false;
            }
            g_vs.bytes = g_vsBlob->GetBufferPointer();
            g_vs.size = static_cast<int32_t>(g_vsBlob->GetBufferSize());
            g_ps.bytes = g_psBlob->GetBufferPointer();
            g_ps.size = static_cast<int32_t>(g_psBlob->GetBufferSize());
            Log(L"advshader: own shaders compiled (vertex %d bytes, pixel %d bytes)", g_vs.size, g_ps.size);
            state = 1;
            return true;
        }

        // ---------------------------------------------------------------- the hooks

        // 0x1400041e0: program pointer -> .cso record. pdnet's two program pointers get pdnet's records.
        Program* __fastcall HookedLookup(const void* program)
        {
            if (program == &g_vsMark) return &g_vs;
            if (program == &g_psMark) return &g_ps;
            return g_lookup(program);
        }

        // LBTSADV's init (vtable[0]): its handles from pdnet's programs, or LBTS's if they didn't compile.
        void __fastcall AdvancedInit(ShaderObject* self)
        {
            if (!Compiled())
            {
                reinterpret_cast<InitFn>(At(kLbtsInit))(self);
                return;
            }
            void* declaration = *reinterpret_cast<void**>(At(kLbtsDecl));
            uint32_t vs = 0, ps = 0;
            reinterpret_cast<MakeVsFn>(At(kMakeVs))(declaration, &g_vsMark, &vs, 0);
            reinterpret_cast<MakePsFn>(At(kMakePs))(&g_psMark, &ps);
            self->vs = vs;
            self->ps = ps;
            Log(L"advshader: LBTSADV shader handles: vertex 0x%x, pixel 0x%x (game's D3D shaders: vertex %p, pixel %p)",
                vs, ps, g_vs.shader, g_ps.shader);
        }

        // Seconds since pdnet's first LBTSADV draw (the scroll clock).
        double Seconds()
        {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            if (!g_clockFreq.QuadPart)
            {
                QueryPerformanceFrequency(&g_clockFreq);
                g_clockStart = now;
            }
            return double(now.QuadPart - g_clockStart.QuadPart) / double(g_clockFreq.QuadPart);
        }

        float Wrap(double speed, double seconds)
        {
            double v = speed * seconds;
            return float(v - floor(v));
        }

        // The material being drawn: LBTSADV's material setup (vtable[7], 0x14029d750) gets the draw item, whose +0x10 is
        // the runtime material (its +0x28: the texture pointer array, slots 0-3).
        uint8_t* volatile g_material = nullptr;

        // Where in a runtime material the add-on's eight settings words start: found once per material by the mark
        // word (0xAD00 | flags, the eighth word) in its first 0x80 bytes. -1: none (not written by the add-on).
        struct KnownMaterial { uint8_t* mat; int at; };
        KnownMaterial g_known[64];
        int g_knownCount = 0, g_materialLogs = 0;

        int SettingsOffset(uint8_t* mat)
        {
            for (int k = 0; k < g_knownCount; ++k)
                if (g_known[k].mat == mat) return g_known[k].at;
            int at = -1;
            for (int off = 14; off + 2 <= 0x80; off += 2)
            {
                uint16_t w = *reinterpret_cast<uint16_t*>(mat + off);
                if ((w & 0xFF00) == kSettingsMark && (w & 0xF8) == 0) { at = off - 14; break; }
            }
            if (g_materialLogs < 8)
            {
                ++g_materialLogs;
                if (at >= 0)
                {
                    auto s = reinterpret_cast<const int16_t*>(mat + at);
                    Log(L"advshader: material %p: settings at +0x%x: scroll %d %d / %d %d / %d %d, distortion %d, flags %d",
                        mat, at, s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7] & 0xFF);
                }
                else Log(L"advshader: material %p: no settings (plain LBTSADV)", mat);
            }
            if (g_knownCount < 64) g_known[g_knownCount++] = { mat, at };
            return at;
        }

        // This draw's material settings into g_sun, and its emission texture (slot 3) bound to t3. Inside SetSun's
        // __try. Materials without the add-on's mark: no scrolling, no distortion, no emission.
        void SetMaterial()
        {
            memset(g_sun.scroll, 0, sizeof(g_sun.scroll));
            memset(g_sun.emission, 0, sizeof(g_sun.emission));
            uint8_t* mat = g_material;
            if (!mat) return;
            int at = SettingsOffset(mat);
            if (at < 0) return;
            auto s = reinterpret_cast<const int16_t*>(mat + at);
            int flags = static_cast<uint16_t>(s[7]) & 0xFF;
            double t = Seconds();
            g_sun.scroll[0] = Wrap(s[0] / 1000.0, t);
            g_sun.scroll[1] = Wrap(s[1] / 1000.0, t);
            g_sun.scroll[2] = Wrap(s[2] / 1000.0, t);
            g_sun.scroll[3] = Wrap(s[3] / 1000.0, t);
            g_sun.emission[0] = Wrap(s[4] / 1000.0, t);
            g_sun.emission[1] = Wrap(s[5] / 1000.0, t);
            g_sun.emission[2] = s[6] / 1000.0f;
            if (flags & kFlagEmission)
            {
                auto textures = *reinterpret_cast<void***>(mat + 0x28);
                void* emission = textures ? textures[3] : nullptr;
                if (emission) reinterpret_cast<BindTextureFn>(At(kBindTexture))(3, emission);
                else flags &= ~kFlagEmission;
            }
            g_sun.emission[3] = float(flags);
        }

        // The stage's sun: the game's light list (vtable[2] of the light classes, 0x1402a7a00, fills a draw's lights
        // from these globals: +0 0x14057f3d0, +8 0x14057f3d8 (the sun), ...; a light counts when its +0x68 is set).
        // The draw item's own lights (+0x28, then +0x8) are the fallback.
        constexpr uint64_t kStageSun = 0x14057f3d8;

        void SetSun(void* item)
        {
            __try
            {
                auto sun = *reinterpret_cast<uint8_t**>(At(kStageSun));
                if (!sun || !*reinterpret_cast<int*>(sun + 0x68))
                {
                    auto lights = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(item) + 0x28);
                    sun = lights ? *reinterpret_cast<uint8_t**>(lights + 0x8) : nullptr;
                }
                if (!sun) return;
                float dir[4];
                memcpy(dir, sun + 0x20, sizeof(dir));
                dir[3] = 0;
                memcpy(g_sun.dir, dir, sizeof(dir));
                memcpy(g_sun.colour, sun, sizeof(g_sun.colour));
                g_sun.colour[3] = 1;
                g_haveSun = true;
                SetMaterial();
                if (InterlockedExchange(&g_sunLogged, 1) == 0)
                {
                    Log(L"advshader: the sun this map draws with: direction %g %g %g, colour %g %g %g", dir[0], dir[1], dir[2],
                        g_sun.colour[0], g_sun.colour[1], g_sun.colour[2]);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (InterlockedExchange(&g_sunLogged, 1) == 0) Log(L"advshader: couldn't read the sun or material of an LBTSADV draw");
            }
        }

        // LBTSADV's material setup (vtable[7]): note the material, then the game's LBTS setup.
        constexpr uint64_t kLbtsMaterial = 0x14029d750;
        using MaterialFn = void(__fastcall*)(void*, void*);
        void NoteMaterial(void* item)
        {
            __try { g_material = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(item) + 0x10); }
            __except (EXCEPTION_EXECUTE_HANDLER) { g_material = nullptr; }
        }

        void __fastcall AdvancedMaterial(void* self, void* item)
        {
            if (item) NoteMaterial(item);
            reinterpret_cast<MaterialFn>(At(kLbtsMaterial))(self, item);
        }

        // Binds pdnet's sun buffer to VS and PS slot b4 (uploading it when the sun changed); old: the game's buffers
        // there, put back after the draw.
        bool BindSun(ID3D11Buffer*& oldVs, ID3D11Buffer*& oldPs)
        {
            if (!g_ctx)
            {
                auto device = *reinterpret_cast<ID3D11Device**>(At(kDevice));
                if (!device) return false;
                D3D11_BUFFER_DESC desc{};
                desc.ByteWidth = sizeof(SunConstants);
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                if (FAILED(device->CreateBuffer(&desc, nullptr, &g_sunBuffer))) return false;
                device->GetImmediateContext(&g_ctx);
                memset(&g_sunUploaded, 0xff, sizeof(g_sunUploaded));
            }
            if (memcmp(&g_sun, &g_sunUploaded, sizeof(g_sun)) != 0)
            {
                g_ctx->UpdateSubresource(g_sunBuffer, 0, nullptr, &g_sun, 0, 0);
                g_sunUploaded = g_sun;
            }
            g_ctx->VSGetConstantBuffers(kSunSlot, 1, &oldVs);
            g_ctx->PSGetConstantBuffers(kSunSlot, 1, &oldPs);
            g_ctx->VSSetConstantBuffers(kSunSlot, 1, &g_sunBuffer);
            g_ctx->PSSetConstantBuffers(kSunSlot, 1, &g_sunBuffer);
            return true;
        }

        // LBTSADV's draw (vtable[4]): the sun and material settings into pdnet's buffer, bound to b4 for the game's
        // LBTS draw, then the slot as it was.
        void __fastcall AdvancedDraw(void* a, void* b, void* c, void* d)
        {
            if (b) SetSun(b);
            ID3D11Buffer* oldVs = nullptr;
            ID3D11Buffer* oldPs = nullptr;
            bool bound = g_haveSun && BindSun(oldVs, oldPs);
            reinterpret_cast<DrawFn>(At(kLbtsDraw))(a, b, c, d);
            if (bound)
            {
                g_ctx->VSSetConstantBuffers(kSunSlot, 1, &oldVs);   // the slot as the game had it
                g_ctx->PSSetConstantBuffers(kSunSlot, 1, &oldPs);
                if (oldVs) oldVs->Release();
                if (oldPs) oldPs->Release();
            }
        }

        // Before the game resolves a map's material shader names: LBTSADV is in its registry.
        void EnsureRegistered()
        {
            if (reinterpret_cast<FindFn>(At(kFind))(kName)) return;
            if (!g_vtable[1])
            {
                auto lbts = reinterpret_cast<void**>(At(kLbtsVtable));
                memcpy(g_vtable, lbts - 1, sizeof(g_vtable));
                g_vtable[1] = reinterpret_cast<void*>(&AdvancedInit);
                g_vtable[1 + 4] = reinterpret_cast<void*>(&AdvancedDraw);
                g_vtable[1 + 7] = reinterpret_cast<void*>(&AdvancedMaterial);
                g_object.vtable = g_vtable + 1;
            }
            reinterpret_cast<RegisterFn>(At(kRegister))(&g_registration);
            Log(L"advshader: %S %s", kName, reinterpret_cast<FindFn>(At(kFind))(kName) ? L"registered" : L"NOT registered (registry full?)");
        }

        // 0x140293bf0: a map's material table, before the game looks up their shader names.
        void __fastcall HookedMaterialsLoad(void* materials, uint32_t make)
        {
            if (make)
            {
                EnsureRegistered();
                InterlockedExchange(&g_sunLogged, 0);
                g_knownCount = 0;
                g_materialLogs = 0;
                g_material = nullptr;
            }
            g_materialsLoad(materials, make);
        }
    }

    void Install()
    {
        // sub rsp,28h / mov rdx,rcx / test rcx,rcx (the following je runs in place)
        const std::vector<uint8_t> lookupStart = { 0x48, 0x83, 0xec, 0x28, 0x48, 0x8b, 0xd1, 0x48, 0x85, 0xc9 };
        // push rbp / push r12 / push r14 / push r15 / sub rsp,28h
        const std::vector<uint8_t> loadStart = { 0x40, 0x55, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x28 };
        g_lookup = reinterpret_cast<LookupFn>(gamepatches::InlineHookAt(kLookup, lookupStart, reinterpret_cast<void*>(&HookedLookup), L"advshader program lookup"));
        if (!g_lookup)
        {
            Log(L"advshader: not installed (lookup hook failed) - maps with LBTSADV will crash");
            return;
        }
        g_materialsLoad = reinterpret_cast<MaterialsLoadFn>(gamepatches::InlineHookAt(kMaterialsLoad, loadStart, reinterpret_cast<void*>(&HookedMaterialsLoad), L"advshader material load"));
        Log(L"advshader: %s", g_materialsLoad ? L"installed (LBTSADV)" : L"NOT installed (material load hook failed)");
    }
}
