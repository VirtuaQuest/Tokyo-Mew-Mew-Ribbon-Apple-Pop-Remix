// Shows the GPU's picture, aspect correct (or stretched), with a choice of filters: through Direct3D 11 on Windows, through
// SDL's renderer (Vulkan or OpenGL) on Linux and the Steam Deck.
#include "video.h"
#include "../hw/gpu.h"
#include "../game/font.h"
#include <SDL3/SDL.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <string>

namespace host::video
{
    namespace
    {
        SDL_Window* g_window;
        Settings g_settings;
#ifdef _WIN32
        HWND g_hwnd;
        ID3D11Device* g_device;
        ID3D11DeviceContext* g_context;
        IDXGISwapChain1* g_swap;
        ID3D11RenderTargetView* g_rtv;
        ID3D11VertexShader* g_vs;
        ID3D11PixelShader* g_ps;
        ID3D11SamplerState* g_pointSampler, *g_linearSampler;
        ID3D11Buffer* g_constants;
        ID3D11Texture2D* g_texture;
        ID3D11ShaderResourceView* g_srv;
        int g_texW, g_texH;
#else
        SDL_Renderer* g_renderer;
        SDL_Texture* g_sdlTexture;
        int g_texW, g_texH;
#endif
        std::vector<uint32_t> g_frame;

        int g_frameW, g_frameH;

        // A short message over the picture (save states, speed), for a couple of seconds.
        std::string g_overlay;
        std::chrono::steady_clock::time_point g_overlayUntil;

        void (*g_drawHook)(uint32_t*, int, int);

        void DrawOverlay()
        {
            if (g_overlay.empty() || std::chrono::steady_clock::now() > g_overlayUntil || g_frameW <= 0 || g_frameH <= 0)
                return;
            // The game's English font, in whole pixels about as big as the game's text.
            int k = std::max(1, g_frameH / 240);
            int textW = game::font::TextWidth(g_overlay.c_str(), int(g_overlay.size()));
            int x0 = 6 * k, y0 = 6 * k, pad = 3 * k;
            int boxW = (textW + 2) * k + pad * 2, boxH = (game::font::HEIGHT + 2) * k + pad * 2;
            for (int y = y0; y < y0 + boxH && y < g_frameH; y++)
                for (int x = x0; x < x0 + boxW && x < g_frameW; x++)
                {
                    uint32_t& p = g_frame[size_t(y) * g_frameW + x];
                    // Darken what is under the box.
                    p = 0xFF000000 | ((p >> 2) & 0x3F3F3F);
                }
            int pen = x0 + pad + k;
            for (char ch : g_overlay)
            {
                const game::font::Glyph& g = game::font::Get(ch);
                for (int r = 0; r < game::font::HEIGHT; r++)
                    for (int c = 0; c < g.width; c++)
                        if (g.rows[r] & (1 << c))
                            for (int dy = 0; dy < k; dy++)
                                for (int dx = 0; dx < k; dx++)
                                {
                                    int x = pen + c * k + dx, y = y0 + pad + k + r * k + dy;
                                    if (x < g_frameW && y < g_frameH)
                                        g_frame[size_t(y) * g_frameW + x] = 0xFFF0E8FF;
                                }
                pen += game::font::Advance(ch) * k;
            }
        }
#ifdef _WIN32
        bool g_tearing;

        struct Constants
        {
            float sourceSize[2];   // Texture size in texels.
            float outputSize[2];   // Viewport size in pixels.
            int filter;
            float scanlines;       // CRT: lines in the picture.
            float pad[2];
        };

        const char* SHADER = R"(
cbuffer C : register(b0)
{
    float2 sourceSize;
    float2 outputSize;
    int filter;
    float lines;
    float2 pad;
};
Texture2D tex : register(t0);
SamplerState pointS : register(s0);
SamplerState linearS : register(s1);

struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

V vs(uint id : SV_VertexID)
{
    V o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.uv = p;
    o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float4 ps(V i) : SV_Target
{
    float2 uv = i.uv;
    if (filter == 2) // Pixels: nearest.
        return float4(tex.Sample(pointS, uv).rgb, 1);
    if (filter == 1) // Smooth: bilinear.
        return float4(tex.Sample(linearS, uv).rgb, 1);
    // Sharp bilinear: nearest inside texels, a one pixel blend at their edges.
    float2 texel = uv * sourceSize;
    float2 scale = max(floor(outputSize / sourceSize), 1.0);
    float2 base = floor(texel - 0.5) + 0.5;
    float2 f = texel - base;
    float2 region = 0.5 - 0.5 / scale;
    float2 c = clamp((f - region) / (1.0 - 2.0 * region), 0.0, 1.0);
    float2 suv = (base + c) / sourceSize;
    float3 color = tex.Sample(linearS, suv).rgb;
    if (filter == 3) // CRT: scanlines and a slight mask.
    {
        float y = uv.y * lines;
        float d = abs(frac(y) - 0.5) * 2.0;
        float beam = lerp(1.0, 0.55, pow(d, 2.0));
        float3 bright = color * beam * 1.25;
        float m = fmod(floor(i.pos.x), 3.0);
        float3 mask = float3(m == 0 ? 1.0 : 0.85, m == 1 ? 1.0 : 0.85, m == 2 ? 1.0 : 0.85);
        color = saturate(bright * mask);
    }
    return float4(color, 1);
}
)";

        bool Compile(const char* entry, const char* target, ID3DBlob** out)
        {
            ID3DBlob* errors = nullptr;
            HRESULT hr = D3DCompile(SHADER, strlen(SHADER), "present", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &errors);
            if (FAILED(hr))
            {
                if (errors)
                {
                    fprintf(stderr, "[video] shader: %s\n", static_cast<const char*>(errors->GetBufferPointer()));
                    errors->Release();
                }
                return false;
            }
            if (errors)
                errors->Release();
            return true;
        }

        void CreateTarget()
        {
            if (g_rtv)
            {
                g_rtv->Release();
                g_rtv = nullptr;
            }
            ID3D11Texture2D* back = nullptr;
            if (SUCCEEDED(g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back))))
            {
                g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
                back->Release();
            }
        }

        void EnsureTexture(int w, int h)
        {
            if (g_texture && w == g_texW && h == g_texH)
                return;
            if (g_srv)
                g_srv->Release();
            if (g_texture)
                g_texture->Release();
            g_srv = nullptr;
            g_texture = nullptr;
            D3D11_TEXTURE2D_DESC d{};
            d.Width = UINT(w);
            d.Height = UINT(h);
            d.MipLevels = 1;
            d.ArraySize = 1;
            d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.SampleDesc.Count = 1;
            d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(g_device->CreateTexture2D(&d, nullptr, &g_texture)))
                return;
            g_device->CreateShaderResourceView(g_texture, nullptr, &g_srv);
            g_texW = w;
            g_texH = h;
        }

#endif

        // Copies the displayed part of VRAM into g_frame.
        void Grab()
        {
            psx::gpu::Display d = psx::gpu::GetDisplay();
            int w = std::max(d.width, 1), h = std::max(d.height, 1);
            if (!d.enabled)
            {
                g_frameW = w;
                g_frameH = h;
                g_frame.assign(size_t(w) * h, 0xFF000000);
                return;
            }
            if (d.is24)
            {
                // 24 bit pictures (the movies) come from the native VRAM, 3 bytes a pixel.
                g_frameW = w;
                g_frameH = h;
                g_frame.resize(size_t(w) * h);
                for (int y = 0; y < h; y++)
                {
                    int vy = (d.y + y) & 511;
                    const uint16_t* row = d.vram16 + vy * 1024;
                    for (int x = 0; x < w; x++)
                    {
                        int byte = x * 3;
                        auto b = [&](int i) -> uint32_t {
                            int hw = (d.x + i / 2) & 1023;
                            uint16_t v = row[hw];
                            return (i & 1) ? (v >> 8) : (v & 0xFF);
                        };
                        uint32_t r = b(byte), g = b(byte + 1), bl = b(byte + 2);
                        g_frame[size_t(y) * w + x] = r | g << 8 | bl << 16 | 0xFF000000;
                    }
                }
                return;
            }
            int s = d.scale;
            g_frameW = w * s;
            g_frameH = h * s;
            g_frame.resize(size_t(g_frameW) * g_frameH);
            int stride = 1024 * s;
            for (int y = 0; y < g_frameH; y++)
            {
                int vy = (d.y * s + y) % (512 * s);
                const uint32_t* src = d.vram + size_t(vy) * stride;
                uint32_t* dst = &g_frame[size_t(y) * g_frameW];
                int vx = d.x * s;
                for (int x = 0; x < g_frameW; x++)
                    dst[x] = src[(vx + x) % stride] | 0xFF000000;
            }
        }

        // Where the picture goes in a window ww x wh pixels.
        struct Place
        {
            float x, y, w, h;
        };
        Place Layout(int ww, int wh)
        {
            psx::gpu::Display d = psx::gpu::GetDisplay();
            double aspect = 4.0 / 3.0;
            if (g_settings.aspect == Aspect::Widescreen)
                aspect = 16.0 / 9.0;
            float vx = 0, vy = 0, vw = float(ww), vh = float(wh);
            if (g_settings.aspect != Aspect::Stretch)
            {
                if (double(ww) / wh > aspect)
                {
                    vw = float(wh * aspect);
                    vx = (ww - vw) / 2;
                }
                else
                {
                    vh = float(ww / aspect);
                    vy = (wh - vh) / 2;
                }
                if (g_settings.integerScale)
                {
                    int nativeH = std::max(d.height, 1);
                    int k = std::max(1, int(vh / nativeH));
                    float nh = float(k * nativeH), nw = float(nh * aspect);
                    if (nw <= ww)
                    {
                        vx = (ww - nw) / 2;
                        vy = (wh - nh) / 2;
                        vw = nw;
                        vh = nh;
                    }
                }
            }
            return { vx, vy, vw, vh };
        }
    }

#ifdef _WIN32
    bool Init(SDL_Window* window, const Settings& settings)
    {
        g_window = window;
        g_settings = settings;
        g_hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
        if (!g_hwnd)
            return false;
        D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &g_device, nullptr, &g_context);
        if (FAILED(hr))
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &g_device, nullptr, &g_context);
        if (FAILED(hr))
            return false;

        IDXGIDevice* dxgiDevice = nullptr;
        IDXGIAdapter* adapter = nullptr;
        IDXGIFactory2* factory = nullptr;
        g_device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice));
        dxgiDevice->GetAdapter(&adapter);
        adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory));
        IDXGIFactory5* factory5 = nullptr;
        if (SUCCEEDED(factory->QueryInterface(__uuidof(IDXGIFactory5), reinterpret_cast<void**>(&factory5))))
        {
            BOOL allow = FALSE;
            factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow));
            g_tearing = allow != FALSE;
            factory5->Release();
        }
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sd.Flags = g_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
        hr = factory->CreateSwapChainForHwnd(g_device, g_hwnd, &sd, nullptr, nullptr, &g_swap);
        factory->MakeWindowAssociation(g_hwnd, DXGI_MWA_NO_ALT_ENTER);
        factory->Release();
        adapter->Release();
        dxgiDevice->Release();
        if (FAILED(hr))
            return false;
        CreateTarget();

        ID3DBlob* vsBlob = nullptr;
        ID3DBlob* psBlob = nullptr;
        if (!Compile("vs", "vs_4_0", &vsBlob) || !Compile("ps", "ps_4_0", &psBlob))
            return false;
        g_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &g_vs);
        g_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &g_ps);
        vsBlob->Release();
        psBlob->Release();

        D3D11_SAMPLER_DESC smp{};
        smp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        smp.MaxLOD = D3D11_FLOAT32_MAX;
        g_device->CreateSamplerState(&smp, &g_pointSampler);
        smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        g_device->CreateSamplerState(&smp, &g_linearSampler);

        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = sizeof(Constants);
        cb.Usage = D3D11_USAGE_DEFAULT;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        g_device->CreateBuffer(&cb, nullptr, &g_constants);
        return true;
    }

    void Shutdown()
    {
        auto rel = [](auto*& p) {
            if (p)
            {
                p->Release();
                p = nullptr;
            }
        };
        rel(g_srv);
        rel(g_texture);
        rel(g_constants);
        rel(g_linearSampler);
        rel(g_pointSampler);
        rel(g_ps);
        rel(g_vs);
        rel(g_rtv);
        rel(g_swap);
        rel(g_context);
        rel(g_device);
    }

    void Resize()
    {
        if (!g_swap)
            return;
        if (g_rtv)
        {
            g_rtv->Release();
            g_rtv = nullptr;
        }
        g_context->OMSetRenderTargets(0, nullptr, nullptr);
        g_swap->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, g_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
        CreateTarget();
    }

    void Present()
    {
        Grab();
        if (g_drawHook && g_frameW > 0 && g_frameH > 0)
            g_drawHook(g_frame.data(), g_frameW, g_frameH);
        DrawOverlay();
        if (!g_device)
            return;
        EnsureTexture(g_frameW, g_frameH);
        if (g_texture)
            g_context->UpdateSubresource(g_texture, 0, nullptr, g_frame.data(), UINT(g_frameW * 4), 0);

        int ww = 0, wh = 0;
        SDL_GetWindowSizeInPixels(g_window, &ww, &wh);
        if (ww <= 0 || wh <= 0)
            return;
        // Keep the swap chain the size of the window (it can be made before the window settles on its size).
        DXGI_SWAP_CHAIN_DESC1 desc{};
        if (SUCCEEDED(g_swap->GetDesc1(&desc)) && (int(desc.Width) != ww || int(desc.Height) != wh))
            Resize();
        if (!g_rtv)
            return;

        // Where the picture goes in the window.
        psx::gpu::Display d = psx::gpu::GetDisplay();
        Place place = Layout(ww, wh);
        float vx = place.x, vy = place.y, vw = place.w, vh = place.h;

        float black[4] = { 0, 0, 0, 1 };
        g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_context->ClearRenderTargetView(g_rtv, black);
        D3D11_VIEWPORT vp{ vx, vy, vw, vh, 0, 1 };
        g_context->RSSetViewports(1, &vp);
        Constants c{};
        c.sourceSize[0] = float(g_frameW);
        c.sourceSize[1] = float(g_frameH);
        c.outputSize[0] = vw;
        c.outputSize[1] = vh;
        int filters[4] = { 0, 1, 2, 3 };
        c.filter = filters[int(g_settings.filter)];
        c.scanlines = float(std::max(d.height, 1));
        if (d.interlaced)
            c.scanlines /= 2;
        g_context->UpdateSubresource(g_constants, 0, nullptr, &c, 0, 0);
        g_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        g_context->IASetInputLayout(nullptr);
        g_context->VSSetShader(g_vs, nullptr, 0);
        g_context->PSSetShader(g_ps, nullptr, 0);
        g_context->PSSetConstantBuffers(0, 1, &g_constants);
        g_context->PSSetShaderResources(0, 1, &g_srv);
        ID3D11SamplerState* samplers[2] = { g_pointSampler, g_linearSampler };
        g_context->PSSetSamplers(0, 2, samplers);
        g_context->Draw(3, 0);
        UINT flags = (!g_settings.vsync && g_tearing && !g_settings.fullscreen) ? DXGI_PRESENT_ALLOW_TEARING : 0;
        g_swap->Present(g_settings.vsync ? 1 : 0, flags);
    }

#else
    bool Init(SDL_Window* window, const Settings& settings)
    {
        g_window = window;
        g_settings = settings;
        g_renderer = SDL_CreateRenderer(window, nullptr);
        if (!g_renderer)
            return false;
        SDL_SetRenderVSync(g_renderer, settings.vsync ? 1 : 0);
        fprintf(stderr, "[video] SDL renderer: %s\n", SDL_GetRendererName(g_renderer));
        return true;
    }

    void Shutdown()
    {
        if (g_sdlTexture)
            SDL_DestroyTexture(g_sdlTexture);
        g_sdlTexture = nullptr;
        if (g_renderer)
            SDL_DestroyRenderer(g_renderer);
        g_renderer = nullptr;
    }

    void Resize() {}

    void Present()
    {
        Grab();
        if (g_drawHook && g_frameW > 0 && g_frameH > 0)
            g_drawHook(g_frame.data(), g_frameW, g_frameH);
        DrawOverlay();
        if (!g_renderer || g_frameW <= 0 || g_frameH <= 0)
            return;
        if (!g_sdlTexture || g_texW != g_frameW || g_texH != g_frameH)
        {
            if (g_sdlTexture)
                SDL_DestroyTexture(g_sdlTexture);
            // The frame's bytes are R, G, B, A: ABGR8888 as a 32 bit value.
            g_sdlTexture = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, g_frameW, g_frameH);
            g_texW = g_frameW;
            g_texH = g_frameH;
            if (!g_sdlTexture)
                return;
            // Sharp (and CRT): whole pixels with smooth edges; Smooth: bilinear; Pixels: nearest.
            SDL_ScaleMode mode = g_settings.filter == Filter::Smooth ? SDL_SCALEMODE_LINEAR
                : g_settings.filter == Filter::Pixels                ? SDL_SCALEMODE_NEAREST
                                                                     : SDL_SCALEMODE_PIXELART;
            if (!SDL_SetTextureScaleMode(g_sdlTexture, mode))
                SDL_SetTextureScaleMode(g_sdlTexture, SDL_SCALEMODE_LINEAR);
        }
        SDL_UpdateTexture(g_sdlTexture, nullptr, g_frame.data(), g_frameW * 4);
        int ww = 0, wh = 0;
        SDL_GetCurrentRenderOutputSize(g_renderer, &ww, &wh);
        if (ww <= 0 || wh <= 0)
            return;
        Place place = Layout(ww, wh);
        SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 255);
        SDL_RenderClear(g_renderer);
        SDL_FRect dst{ place.x, place.y, place.w, place.h };
        SDL_RenderTexture(g_renderer, g_sdlTexture, nullptr, &dst);
        if (g_settings.filter == Filter::Crt)
        {
            // Scanlines: the lower part of each of the picture's lines a little darker.
            psx::gpu::Display d = psx::gpu::GetDisplay();
            int lines = std::max(d.height, 1) / (d.interlaced ? 2 : 1);
            float step = place.h / float(lines);
            if (step >= 2.0f)
            {
                SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 90);
                std::vector<SDL_FRect> bands(static_cast<size_t>(lines));
                for (int i = 0; i < lines; i++)
                    bands[size_t(i)] = { place.x, place.y + step * (float(i) + 0.6f), place.w, step * 0.4f };
                SDL_RenderFillRects(g_renderer, bands.data(), lines);
            }
        }
        SDL_RenderPresent(g_renderer);
    }
#endif

    void Capture(std::vector<uint8_t>& rgba, int& width, int& height)
    {
        Grab();
        if (g_drawHook && g_frameW > 0 && g_frameH > 0)
            g_drawHook(g_frame.data(), g_frameW, g_frameH);
        width = g_frameW;
        height = g_frameH;
        rgba.resize(g_frame.size() * 4);
        memcpy(rgba.data(), g_frame.data(), rgba.size());
    }

    void SetDrawHook(void (*hook)(uint32_t* pixels, int w, int h)) { g_drawHook = hook; }

    void SetOverlayText(const char* text)
    {
        g_overlay = text ? text : "";
        g_overlayUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    }
}
