// Direct3D 9.
#include "nine.h"

IDirect3D9* direct3D9() {
    static IDirect3D9* made = [] {
        auto create = reinterpret_cast<decltype(&Direct3DCreate9)>(reinterpret_cast<void*>(GetProcAddress(LoadLibraryA("d3d9.dll"), "Direct3DCreate9")));
        return create ? create(D3D_SDK_VERSION) : nullptr;
    }();
    return made;
}

HWND window9() {
    static HWND made = [] {
        WNDCLASSA c = {};
        c.lpfnWndProc = DefWindowProcA;
        c.hInstance = GetModuleHandleA(nullptr);
        c.lpszClassName = "nine";
        RegisterClassA(&c);
        RECT r = {0, 0, LONG(SIDE), LONG(SIDE)};
        AdjustWindowRect(&r, WS_POPUP, FALSE);
        return CreateWindowA("nine", "nine", WS_POPUP | WS_VISIBLE, 0, 0, r.right - r.left, r.bottom - r.top, nullptr, nullptr, c.hInstance, nullptr);
    }();
    MSG m;
    while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
    return made;
}

IDirect3DDevice9* nine(bool depth, D3DMULTISAMPLE_TYPE samples) {
    static IDirect3DDevice9* made = nullptr;
    D3DPRESENT_PARAMETERS p = {};
    p.BackBufferWidth = p.BackBufferHeight = SIDE;
    p.BackBufferFormat = D3DFMT_A8R8G8B8;
    p.BackBufferCount = 1;
    p.MultiSampleType = samples;
    p.SwapEffect = D3DSWAPEFFECT_DISCARD;
    p.hDeviceWindow = window9();
    p.Windowed = TRUE;
    p.EnableAutoDepthStencil = depth;
    p.AutoDepthStencilFormat = D3DFMT_D24S8;
    p.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    HRESULT hr;
    // DXVK remembers too much of what was set before a reset.
    if (made && getenv("GAMEDECK_TEST_ANEW") && *getenv("GAMEDECK_TEST_ANEW")) {
        made->Release();
        made = nullptr;
    }
    if (made) {
        hr = made->Reset(&p);
    } else {
        IDirect3D9* all = direct3D9();
        if (!all) {
            FAIL("no Direct3D 9");
            return nullptr;
        }
        hr = all->CreateDevice(0, D3DDEVTYPE_HAL, p.hDeviceWindow, D3DCREATE_HARDWARE_VERTEXPROCESSING, &p, &made);
    }
    if (FAILED(hr)) {
        FAIL("no device of Direct3D 9: %08lx", static_cast<unsigned long>(hr));
        return nullptr;
    }
    made->Clear(0, nullptr, D3DCLEAR_TARGET | (depth ? D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL : 0), 0xFF000000, 1, 0);
    made->SetRenderState(D3DRS_LIGHTING, FALSE);
    made->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    made->SetRenderState(D3DRS_ZENABLE, FALSE);
    return made;
}

P<IDirect3DVertexShader9> vertex9(IDirect3DDevice9* d, const char* source, const char* target, const char* entry) {
    P<IDirect3DVertexShader9> shader;
    auto code = compile(source, entry, target);
    if (code && FAILED(d->CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), &shader))) FAIL("no vertex shader");
    return shader;
}
P<IDirect3DPixelShader9> pixel9(IDirect3DDevice9* d, const char* source, const char* target, const char* entry) {
    P<IDirect3DPixelShader9> shader;
    auto code = compile(source, entry, target);
    if (code && FAILED(d->CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &shader))) FAIL("no pixel shader");
    return shader;
}
P<IDirect3DVertexDeclaration9> declaration9(IDirect3DDevice9* d, std::vector<D3DVERTEXELEMENT9> elements) {
    elements.push_back(D3DDECL_END());
    P<IDirect3DVertexDeclaration9> made;
    if (FAILED(d->CreateVertexDeclaration(elements.data(), &made))) FAIL("no vertex declaration");
    return made;
}
P<IDirect3DTexture9> texture9(IDirect3DDevice9* d, UINT width, UINT height, D3DFORMAT format, const void* texels, UINT pitch, D3DPOOL pool) {
    P<IDirect3DTexture9> t;
    D3DLOCKED_RECT locked;
    if (FAILED(d->CreateTexture(width, height, 1, 0, format, pool, &t, nullptr)) || FAILED(t->LockRect(0, &locked, nullptr, 0))) {
        FAIL("no texture of format %d", format);
        return t;
    }
    UINT rows = format == D3DFMT_DXT1 || format == D3DFMT_DXT3 || format == D3DFMT_DXT5 ? (height + 3) / 4 : height;
    for (UINT y = 0; y < rows; y++) memcpy(static_cast<uint8_t*>(locked.pBits) + y * locked.Pitch, static_cast<const uint8_t*>(texels) + y * pitch, pitch);
    t->UnlockRect(0);
    return t;
}

Seen seen(IDirect3DDevice9* d, IDirect3DSurface9* given) {
    Seen out;
    P<IDirect3DSurface9> from, memory;
    if (given) {
        given->AddRef();
        *&from = given;
    } else {
        d->GetRenderTarget(0, &from);
    }
    D3DSURFACE_DESC s;
    from->GetDesc(&s);
    if (s.MultiSampleType != D3DMULTISAMPLE_NONE) {
        P<IDirect3DSurface9> single;
        d->CreateRenderTarget(s.Width, s.Height, s.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &single, nullptr);
        if (FAILED(d->StretchRect(from, nullptr, single, nullptr, D3DTEXF_NONE))) FAIL("samples do not become one");
        from = single;
    }
    HRESULT hr = d->CreateOffscreenPlainSurface(s.Width, s.Height, s.Format, D3DPOOL_SYSTEMMEM, &memory, nullptr);
    if (SUCCEEDED(hr)) hr = d->GetRenderTargetData(from, memory);
    D3DLOCKED_RECT locked;
    if (SUCCEEDED(hr)) hr = memory->LockRect(&locked, nullptr, D3DLOCK_READONLY);
    if (FAILED(hr)) {
        FAIL("nothing to see: %08lx", static_cast<unsigned long>(hr));
        return out;
    }
    out.width = s.Width;
    out.height = s.Height;
    for (UINT y = 0; y < s.Height; y++) {
        auto row = reinterpret_cast<const D3DCOLOR*>(static_cast<const uint8_t*>(locked.pBits) + y * locked.Pitch);
        out.texels.insert(out.texels.end(), row, row + s.Width);
    }
    memory->UnlockRect();
    return out;
}

void expect(const char* file, int line, const Seen& s, UINT x, UINT y, D3DCOLOR want, int near) {
    D3DCOLOR is = s.at(x, y);
    for (int part = 0; part < 32; part += 8)
        if (std::abs(int(is >> part & 255) - int(want >> part & 255)) > near) return fail(file, line, "at %u,%u there is %08lx, not %08lx", x, y, is, want);
}

void rectangle(IDirect3DDevice9* d, float left, float top, float right, float bottom, D3DCOLOR color, float z) {
    const Flat corners[] = {{left, top, z, 1, color, 0, 0}, {right, top, z, 1, color, 1, 0}, {left, bottom, z, 1, color, 0, 1}, {right, bottom, z, 1, color, 1, 1}};
    d->SetFVF(FLAT);
    HRESULT hr = d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(Flat));
    if (FAILED(hr)) FAIL("no rectangle: %08lx", static_cast<unsigned long>(hr));
}

void cover(IDirect3DDevice9* d) {
    // Half a pixel to the left and up, so that texels meet pixels.
    float h = 1.f / SIDE;
    const float corners[] = {-1 - h, 1 + h, 0.5f, 0, 0, 1 - h, 1 + h, 0.5f, 1, 0, -1 - h, -1 + h, 0.5f, 0, 1, 1 - h, -1 + h, 0.5f, 1, 1};
    d->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    HRESULT hr = d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, 20);
    if (FAILED(hr)) FAIL("nothing drawn: %08lx", static_cast<unsigned long>(hr));
}

static const char* const plain = R"(
    struct V { float4 p : POSITION; float2 t : TEXCOORD0; };
    V vs(float4 p : POSITION, float2 t : TEXCOORD0) { V v; v.p = p; v.t = t; return v; })";

// ================ What there is ================

TEST(nine_what_there_is) {
    IDirect3D9* all = direct3D9();
    if (!all) return FAIL("no Direct3D 9");
    D3DCAPS9 c;
    OK(all->GetDeviceCaps(0, D3DDEVTYPE_HAL, &c));
    CHECK(c.VertexShaderVersion >= D3DVS_VERSION(3, 0) && c.PixelShaderVersion >= D3DPS_VERSION(3, 0) && c.MaxStreams == 16 && c.NumSimultaneousRTs == 4);
    D3DADAPTER_IDENTIFIER9 id;
    OK(all->GetAdapterIdentifier(0, 0, &id));
    CHECK(id.Description[0]);
    UINT count = all->GetAdapterModeCount(0, D3DFMT_X8R8G8B8);
    CHECK(count > 0);
    D3DDISPLAYMODE mode;
    OK(all->EnumAdapterModes(0, D3DFMT_X8R8G8B8, count - 1, &mode));
    CHECK(mode.Width && mode.Height && FAILED(all->EnumAdapterModes(0, D3DFMT_X8R8G8B8, count, &mode)));
    auto has = [&](DWORD usage, D3DRESOURCETYPE type, D3DFORMAT f) { return SUCCEEDED(all->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, usage, type, f)); };
    CHECK(has(0, D3DRTYPE_TEXTURE, D3DFMT_DXT5) && has(D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, D3DFMT_A16B16G16R16F));
    CHECK(has(D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_TEXTURE, D3DFMT_D24S8) && has(D3DUSAGE_QUERY_SRGBREAD, D3DRTYPE_TEXTURE, D3DFMT_A8R8G8B8));
    CHECK(!has(D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, D3DFMT_DXT1) && !has(0, D3DRTYPE_TEXTURE, D3DFMT_P8) && !has(0, D3DRTYPE_TEXTURE, D3DFORMAT(MAKEFOURCC('?', '?', '?', '?'))));
    CHECK(SUCCEEDED(all->CheckDeviceMultiSampleType(0, D3DDEVTYPE_HAL, D3DFMT_A8R8G8B8, TRUE, D3DMULTISAMPLE_4_SAMPLES, nullptr)));
}

TEST(nine_clears) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    const D3DRECT some[] = {{4, 4, 12, 12}, {60, 60, 90, 90}};
    OK(d->Clear(2, some, D3DCLEAR_TARGET, 0x80FF0000, 1, 0));
    D3DVIEWPORT9 v = {32, 0, 16, 16, 0, 1};
    OK(d->SetViewport(&v));
    OK(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF00FF00, 1, 0));
    v = {0, 0, SIDE, SIDE, 0, 1};
    OK(d->SetViewport(&v));
    RECT cut = {0, 32, 8, 40};
    OK(d->SetScissorRect(&cut));
    OK(d->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE));
    OK(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF0000FF, 1, 0));
    Seen s = seen(d);
    SEE(s, 3, 3, 0xFF000000);
    SEE(s, 4, 4, 0x80FF0000);
    SEE(s, 11, 11, 0x80FF0000);
    SEE(s, 12, 12, 0xFF000000);
    SEE(s, 63, 63, 0x80FF0000);
    SEE(s, 32, 15, 0xFF00FF00);
    SEE(s, 48, 15, 0xFF000000);
    SEE(s, 7, 39, 0xFF0000FF);
    SEE(s, 8, 39, 0xFF000000);
}

// ================ Without shaders ================

TEST(nine_pixels_begin_in_their_middle) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    rectangle(d, 8.25f, 8.25f, 24.25f, 24.25f, 0xFFFF8040);
    Seen s = seen(d);
    SEE(s, 8, 12, 0xFF000000);
    SEE(s, 9, 12, 0xFFFF8040);
    SEE(s, 24, 12, 0xFFFF8040);
    SEE(s, 25, 12, 0xFF000000);
    SEE(s, 12, 8, 0xFF000000);
    SEE(s, 12, 24, 0xFFFF8040);
}

static void identity(D3DMATRIX& m) {
    m = {};
    for (int i = 0; i < 4; i++) m.m[i][i] = 1;
}

TEST(nine_lights) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    struct Vertex {
        float x, y, z, nx, ny, nz;
    };
    const Vertex corners[] = {{-1, 1, 0, 0, 0, -1}, {1, 1, 0, 0, 0, -1}, {-1, -1, 0, 0, 0, -1}, {1, -1, 0, 0, 0, -1}};
    D3DMATRIX world, projection;
    identity(world);
    identity(projection);
    // Twice as large and half as far, with normals that have to be made short again.
    world.m[0][0] = world.m[1][1] = world.m[2][2] = 0.5f;
    world.m[3][2] = 1;
    projection.m[2][2] = 0.1f;
    OK(d->SetTransform(D3DTS_WORLD, &world));
    OK(d->SetTransform(D3DTS_PROJECTION, &projection));
    D3DMATERIAL9 m = {};
    m.Diffuse = {1, 0.5f, 0.25f, 0.5f};
    m.Ambient = {1, 1, 1, 1};
    m.Emissive = {0, 0, 0.25f, 0};
    OK(d->SetMaterial(&m));
    D3DLIGHT9 l = {};
    l.Type = D3DLIGHT_DIRECTIONAL;
    l.Diffuse = {0.5f, 0.5f, 0.5f, 1};
    l.Direction = {0, 0, 3};
    OK(d->SetLight(3, &l));
    OK(d->LightEnable(3, TRUE));
    l = {};
    l.Type = D3DLIGHT_POINT;
    l.Diffuse = {0, 1, 0, 1};
    l.Position = {0, 0, 0};
    l.Range = 100;
    l.Attenuation0 = 2;
    OK(d->SetLight(9, &l));
    OK(d->LightEnable(9, TRUE));
    OK(d->SetRenderState(D3DRS_LIGHTING, TRUE));
    OK(d->SetRenderState(D3DRS_NORMALIZENORMALS, TRUE));
    OK(d->SetRenderState(D3DRS_AMBIENT, 0xFF330000));
    OK(d->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL));
    OK(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(Vertex)));
    Seen s = seen(d);
    SEE(s, 8, 8, 0xFF000000);
    // The second one stands a little aside of this pixel's corner: less than 0.5 of it comes through.
    SEE_NEAR(s, 32, 32, 0x80B27460, 4);
    BOOL on = FALSE;
    OK(d->GetLightEnable(3, &on));
    CHECK(on);
}

TEST(nine_texture_stages) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    const uint32_t red = 0xFFFF0000, half = 0x80808080;
    auto one = texture9(d, 1, 1, D3DFMT_A8R8G8B8, &red, 4), other = texture9(d, 1, 1, D3DFMT_A8R8G8B8, &half, 4);
    OK(d->SetTexture(0, one));
    // The first stage alone multiplies by the colour of the vertices.
    rectangle(d, 0, 0, 16, 16, 0xFF80FFFF);
    OK(d->SetTexture(1, other));
    OK(d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_ADD));
    OK(d->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE));
    OK(d->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT));
    OK(d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1));
    OK(d->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE));
    rectangle(d, 16, 0, 32, 16, 0xFF80FFFF);
    OK(d->SetRenderState(D3DRS_TEXTUREFACTOR, 0x40204060));
    OK(d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_BLENDFACTORALPHA));
    OK(d->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TFACTOR | D3DTA_COMPLEMENT));
    rectangle(d, 32, 0, 48, 16, 0xFFFFFFFF);
    // A stage that wants a texture and has none is where it ends.
    OK(d->SetTexture(1, nullptr));
    rectangle(d, 48, 0, 64, 16, 0xFFFFFFFF);
    OK(d->SetTexture(0, nullptr));
    rectangle(d, 0, 16, 16, 32, 0xFF123456);
    // What the second stage bends by is read in the first.
    OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2));
    OK(d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE | D3DTA_ALPHAREPLICATE));
    rectangle(d, 16, 16, 32, 32, 0x40123456);
    Seen s = seen(d);
    SEE(s, 8, 8, 0xFF800000);
    SEE(s, 24, 8, 0x80FF8080);
    // 0x80 * 0.25 + (0xFF - factor) * 0.75
    SEE(s, 40, 8, 0x80C7AF97);
    SEE(s, 56, 8, 0xFFFF0000);
    SEE(s, 8, 24, 0xFF123456);
    SEE_NEAR(s, 24, 24, 0xFF404040, 200);
    SEE(s, 24, 24, (s.at(24, 24) & 0xFF000000) | 0x404040);
}

TEST(nine_coordinates_are_made) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    const uint32_t texels[] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF};
    auto t = texture9(d, 2, 2, D3DFMT_A8R8G8B8, texels, 8);
    OK(d->SetTexture(0, t));
    OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    D3DMATRIX m;
    identity(m);
    // Turned upside down by way of the third row, which moves pairs of numbers.
    m.m[1][1] = -1;
    m.m[2][1] = 1;
    OK(d->SetTransform(D3DTS_TEXTURE0, &m));
    OK(d->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2));
    cover(d);
    Seen s = seen(d);
    SEE(s, 16, 16, texels[2]);
    SEE(s, 48, 16, texels[3]);
    SEE(s, 16, 48, texels[0]);
    // From where vertices are in front of the eye: -1 to 1.
    identity(m);
    m.m[0][0] = 0.5f;
    m.m[1][1] = -0.5f;
    m.m[3][0] = m.m[3][1] = 0.5f;
    OK(d->SetTransform(D3DTS_TEXTURE0, &m));
    OK(d->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, D3DTSS_TCI_CAMERASPACEPOSITION));
    cover(d);
    s = seen(d);
    SEE(s, 16, 16, texels[0]);
    SEE(s, 48, 16, texels[1]);
    SEE(s, 48, 48, texels[3]);
}

static DWORD bits(float f) {
    DWORD v;
    memcpy(&v, &f, 4);
    return v;
}

TEST(nine_fog) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    OK(d->SetRenderState(D3DRS_FOGENABLE, TRUE));
    OK(d->SetRenderState(D3DRS_FOGCOLOR, 0x000000FF));
    OK(d->SetRenderState(D3DRS_FOGVERTEXMODE, D3DFOG_LINEAR));
    OK(d->SetRenderState(D3DRS_FOGSTART, bits(0)));
    OK(d->SetRenderState(D3DRS_FOGEND, bits(2)));
    const float corners[] = {0, 1, 0.5f, 1, 1, 0.5f, 0, 0, 0.5f, 1, 0, 0.5f};
    OK(d->SetFVF(D3DFVF_XYZ));
    OK(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, 12));
    SEE(seen(d), 48, 16, 0xFFBFBFFF);
}

TEST(nine_table_fog) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    OK(d->SetRenderState(D3DRS_FOGENABLE, TRUE));
    OK(d->SetRenderState(D3DRS_FOGCOLOR, 0x000000FF));
    OK(d->SetRenderState(D3DRS_FOGTABLEMODE, D3DFOG_LINEAR));
    OK(d->SetRenderState(D3DRS_FOGSTART, bits(0.125f)));
    OK(d->SetRenderState(D3DRS_FOGEND, bits(0.625f)));
    rectangle(d, 0, 0, 16, 16, 0xFFFF0000, 0.25f);
    SEE(seen(d), 8, 8, 0xFFBF0040);
}

// ================ With shaders ================

TEST(nine_shader_numbers) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    // Constants of all three kinds, by a computed number, and one the shader brings along.
    auto vs = vertex9(d, R"(
        float4 rows[8] : register(c4); float which : register(c12); int count : register(i1); bool more : register(b2);
        struct V { float4 p : POSITION; float4 c : COLOR0; };
        V vs(float4 p : POSITION, float2 t : TEXCOORD0) {
            V v; v.p = p; v.c = 0;
            for (int i = 0; i < count; i++) v.c += rows[i + which];
            if (more) v.c.b += 0.5;
            return v;
        })");
    auto ps = pixel9(d, "float4 add : register(c7); bool swap : register(b0); float4 ps(float4 c : COLOR0) : COLOR { c += add; if (swap) c = c.grba; return c; }");
    if (!vs || !ps) return;
    float rows[8][4] = {};
    for (int i = 0; i < 8; i++) rows[i][0] = i * 0.05f, rows[i][3] = 0.25f;
    const float which[] = {2, 0, 0, 0};
    const int count[] = {3, 0, 1, 0};
    const BOOL yes[] = {TRUE, TRUE};
    const float add[] = {0, 0.25f, 0, 0};
    OK(d->SetVertexShader(vs));
    OK(d->SetPixelShader(ps));
    OK(d->SetVertexShaderConstantF(4, rows[0], 8));
    OK(d->SetVertexShaderConstantF(12, which, 1));
    OK(d->SetVertexShaderConstantI(1, count, 1));
    OK(d->SetVertexShaderConstantB(1, yes, 2));
    OK(d->SetPixelShaderConstantF(7, add, 1));
    cover(d);
    Seen s = seen(d);
    // (2 + 3 + 4) / 20
    SEE(s, 32, 32, 0xBF734080);
    OK(d->SetPixelShaderConstantB(0, yes, 1));
    cover(d);
    s = seen(d);
    SEE(s, 32, 32, 0xBF407380);
    float back[4];
    OK(d->GetVertexShaderConstantF(9, back, 1));
    CHECK(back[0] == rows[5][0]);
    CHECK(FAILED(d->SetVertexShaderConstantF(8190, rows[0], 3)));
}

TEST(nine_older_shaders) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    const uint32_t texels[] = {0xFF204060, 0xFF204060, 0xFF204060, 0xFF204060};
    auto t = texture9(d, 2, 2, D3DFMT_A8R8G8B8, texels, 8);
    OK(d->SetTexture(0, t));
    // vs_1_1: mov oPos, v0; mov oT0, v1; mov oD0, c0
    const DWORD vsCode[] = {0xFFFE0101, 0x0000001F, 0x80000000, 0x900F0000, 0x0000001F, 0x80000005, 0x900F0001, 0x00000001, 0xC00F0000, 0x90E40000,
                            0x00000001, 0xE00F0000, 0x90E40001, 0x00000001, 0xD00F0000, 0xA0E40000, 0x0000FFFF};
    // ps_1_1: tex t0; add_x2 r0.rgb, t0, v0 + mov r0.a, v0.a
    const DWORD psCode[] = {0xFFFF0101, 0x00000042, 0xB00F0000, 0x00000002, 0x81070000, 0xB0E40000, 0x90E40000, 0x40000001, 0x80080000, 0x90FF0000, 0x0000FFFF};
    P<IDirect3DVertexShader9> vs;
    P<IDirect3DPixelShader9> ps;
    OK(d->CreateVertexShader(vsCode, &vs));
    OK(d->CreatePixelShader(psCode, &ps));
    const float color[] = {0.125f, 0, 0.0625f, 0.5f};
    OK(d->SetVertexShader(vs));
    OK(d->SetPixelShader(ps));
    OK(d->SetVertexShaderConstantF(0, color, 1));
    cover(d);
    Seen s = seen(d);
    SEE_NEAR(s, 32, 32, 0x808080E0, 3);
    auto two = pixel9(d, "sampler2D s; float4 ps(float2 t : TEXCOORD0, float4 c : COLOR0) : COLOR { return tex2D(s, t) * 2 + c; }", "ps_2_0");
    OK(d->SetPixelShader(two));
    cover(d);
    s = seen(d);
    SEE_NEAR(s, 32, 32, 0xFF6080D0, 3);
    UINT size = 0;
    OK(ps->GetFunction(nullptr, &size));
    std::vector<DWORD> code(size / 4);
    OK(ps->GetFunction(code.data(), &size));
    CHECK(size == sizeof psCode && !memcmp(code.data(), psCode, size));
}

TEST(nine_fixed_meets_shaders) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    const uint32_t texel = 0xFF808080;
    auto t = texture9(d, 1, 1, D3DFMT_A8R8G8B8, &texel, 4);
    // Vertices from a shader and pixels without one, and the other way round.
    auto vs = vertex9(d, "struct V { float4 p : POSITION; float4 c : COLOR0; float2 t : TEXCOORD0; }; V vs(float4 p : POSITION, float2 t : TEXCOORD0) { V v; v.p = p; v.c = float4(1, 0.5, 0, 1); v.t = t; return v; }", "vs_2_0");
    auto ps = pixel9(d, "float4 ps(float4 c : COLOR0, float2 t : TEXCOORD0) : COLOR { return float4(t, c.b, 1); }", "ps_3_0");
    OK(d->SetTexture(0, t));
    OK(d->SetVertexShader(vs));
    cover(d);
    Seen s = seen(d);
    SEE(s, 32, 32, 0xFF804000);
    OK(d->SetVertexShader(nullptr));
    OK(d->SetPixelShader(ps));
    rectangle(d, 0, 0, SIDE, SIDE, 0xFF0000FF);
    s = seen(d);
    SEE_NEAR(s, 32, 48, 0xFF80C0FF, 4);
}

TEST(nine_many_numbers) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    auto vs = vertex9(d, R"(
        float4 place : register(c0); float4 color : register(c200);
        struct V { float4 p : POSITION; float4 c : COLOR0; };
        V vs(float4 p : POSITION) { V v; v.p = float4(p.xy * place.zw + place.xy, 0.5, 1); v.c = color; return v; })");
    auto ps = pixel9(d, "float4 add : register(c3); float4 ps(float4 c : COLOR0) : COLOR { return c + add; }");
    const float corners[] = {0, 0, 1, 0, 0, 1, 1, 1};
    P<IDirect3DVertexBuffer9> vertices;
    OK(d->CreateVertexBuffer(sizeof corners, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &vertices, nullptr));
    void* to;
    OK(vertices->Lock(0, 0, &to, 0));
    memcpy(to, corners, sizeof corners);
    OK(vertices->Unlock());
    auto layout = declaration9(d, {{0, 0, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_POSITION, 0}});
    OK(d->SetVertexDeclaration(layout));
    OK(d->SetStreamSource(0, vertices, 0, 8));
    OK(d->SetVertexShader(vs));
    OK(d->SetPixelShader(ps));
    // More than fits into the memory for them at once, so that it is begun again on the way.
    float h = 1.f / SIDE;
    for (UINT i = 0; i < SIDE * SIDE; i++) {
        UINT x = i % SIDE, y = i / SIDE;
        const float place[] = {-1 + x * 2 * h - h, 1 - y * 2 * h + h, 2 * h, -2 * h}, color[] = {x / 255.f, 0, 0, 1};
        OK(d->SetVertexShaderConstantF(0, place, 1));
        OK(d->SetVertexShaderConstantF(200, color, 1));
        if (!x) {
            const float add[] = {0, y / 255.f, 0, 0};
            OK(d->SetPixelShaderConstantF(3, add, 1));
        }
        OK(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2));
    }
    Seen s = seen(d);
    for (UINT i = 0; i < SIDE * SIDE; i += 37) expect(__FILE__, __LINE__, s, i % SIDE, i / SIDE, 0xFF000000 | (i % SIDE) << 16 | (i / SIDE) << 8, 1);
}

// ================ Tests and blending ================

TEST(nine_alpha) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    OK(d->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE));
    OK(d->SetRenderState(D3DRS_ALPHAREF, 0x80));
    const struct {
        D3DCMPFUNC func;
        bool passes[3];
    } kinds[] = {{D3DCMP_LESS, {true, false, false}}, {D3DCMP_EQUAL, {false, true, false}}, {D3DCMP_GREATEREQUAL, {false, true, true}}, {D3DCMP_NEVER, {}}};
    const DWORD alphas[] = {0x7F, 0x80, 0x81};
    for (int k = 0; k < 4; k++) {
        OK(d->SetRenderState(D3DRS_ALPHAFUNC, kinds[k].func));
        for (int a = 0; a < 3; a++) rectangle(d, a * 8.f, k * 8.f, a * 8 + 8.f, k * 8 + 8.f, alphas[a] << 24 | 0xFFFFFF);
    }
    Seen s = seen(d);
    for (int k = 0; k < 4; k++)
        for (int a = 0; a < 3; a++) SEE(s, UINT(a) * 8 + 4, UINT(k) * 8 + 4, kinds[k].passes[a] ? alphas[a] << 24 | 0xFFFFFF : 0xFF000000);
}

TEST(nine_blending) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    P<IDirect3DTexture9> solid;
    P<IDirect3DSurface9> into, before;
    OK(d->GetRenderTarget(0, &before));
    OK(d->CreateTexture(SIDE, SIDE, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &solid, nullptr));
    OK(solid->GetSurfaceLevel(0, &into));
    OK(d->SetDepthStencilSurface(nullptr));
    for (int round = 0; round < 2; round++) {
        OK(d->SetRenderTarget(0, round ? into : before));
        OK(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0x80404040, 1, 0));
        OK(d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE));
        OK(d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA));
        OK(d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA));
        rectangle(d, 0, 0, 16, 16, 0x80FF0000);
        // Where a picture keeps no transparency, all of it is solid.
        OK(d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_DESTALPHA));
        OK(d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ZERO));
        rectangle(d, 16, 0, 32, 16, 0xFFFFFFFF);
        OK(d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_BLENDFACTOR));
        OK(d->SetRenderState(D3DRS_BLENDFACTOR, 0xFF00FF80));
        OK(d->SetRenderState(D3DRS_COLORWRITEENABLE, 7));
        rectangle(d, 32, 0, 48, 16, 0x00FFFFFF);
        OK(d->SetRenderState(D3DRS_COLORWRITEENABLE, 15));
        OK(d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_REVSUBTRACT));
        OK(d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE));
        OK(d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE));
        rectangle(d, 48, 0, 64, 16, 0xFF202020);
        OK(d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD));
        Seen s = seen(d);
        auto see = [&](UINT x, D3DCOLOR want) { SEE(s, x, 8, round ? (s.at(x, 8) & 0xFF000000) | (want & 0xFFFFFF) : want); };
        see(8, 0x80A02020);
        see(24, round ? 0xFFFFFFFF : 0x80808080);
        see(40, 0x8000FF80);
        see(56, 0x00202020);
    }
}

TEST(nine_depth_and_stencil) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    OK(d->SetRenderState(D3DRS_ZENABLE, TRUE));
    rectangle(d, 0, 0, 32, 32, 0xFFFF0000, 0.5f);
    rectangle(d, 16, 0, 48, 32, 0xFF00FF00, 0.75f);
    OK(d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE));
    rectangle(d, 0, 0, 8, 8, 0xFF0000FF, 0.25f);
    rectangle(d, 0, 0, 8, 4, 0xFFFFFFFF, 0.4f);
    // A bias a tenth of all the depth there is.
    const float bias = -0.3f;
    DWORD bits;
    memcpy(&bits, &bias, 4);
    OK(d->SetRenderState(D3DRS_DEPTHBIAS, bits));
    rectangle(d, 0, 24, 8, 32, 0xFFFFFF00, 0.75f);
    OK(d->SetRenderState(D3DRS_DEPTHBIAS, 0));
    // Fronts count up and backs count down.
    OK(d->SetRenderState(D3DRS_ZENABLE, FALSE));
    OK(d->SetRenderState(D3DRS_STENCILENABLE, TRUE));
    OK(d->SetRenderState(D3DRS_TWOSIDEDSTENCILMODE, TRUE));
    OK(d->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_INCR));
    OK(d->SetRenderState(D3DRS_CCW_STENCILPASS, D3DSTENCILOP_DECR));
    OK(d->SetRenderState(D3DRS_COLORWRITEENABLE, 0));
    rectangle(d, 0, 40, 32, 64, 0);
    rectangle(d, 64, 40, 32, 64, 0);
    OK(d->SetRenderState(D3DRS_COLORWRITEENABLE, 15));
    OK(d->SetRenderState(D3DRS_TWOSIDEDSTENCILMODE, FALSE));
    OK(d->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP));
    OK(d->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL));
    OK(d->SetRenderState(D3DRS_STENCILREF, 1));
    rectangle(d, 0, 40, 64, 64, 0xFF111111);
    OK(d->SetRenderState(D3DRS_STENCILREF, 255));
    rectangle(d, 0, 40, 64, 64, 0xFF222222);
    Seen s = seen(d);
    SEE(s, 24, 16, 0xFFFF0000);
    SEE(s, 40, 16, 0xFF00FF00);
    SEE(s, 4, 6, 0xFF0000FF);
    SEE(s, 4, 2, 0xFFFFFFFF);
    SEE(s, 4, 28, 0xFFFFFF00);
    SEE(s, 16, 50, 0xFF111111);
    SEE(s, 48, 50, 0xFF222222);
    SEE(s, 32, 36, 0xFF000000);
}

// Depth of which the game has said that nobody needs it for longer than one picture.
TEST(nine_depth_for_one_picture) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    P<IDirect3DSurface9> passing, other;
    OK(d->CreateDepthStencilSurface(SIDE, SIDE, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &passing, nullptr));
    OK(d->CreateDepthStencilSurface(SIDE, SIDE, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE, &other, nullptr));
    OK(d->SetRenderState(D3DRS_ZENABLE, TRUE));
    for (int i = 0; i < 3; i++) {
        OK(d->SetDepthStencilSurface(passing));
        OK(d->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, 1, 0));
        rectangle(d, 0, 0, 32, 32, 0xFFFF0000, 0.25f);
        // Something else comes in between, and the depth is still there afterwards.
        OK(d->SetDepthStencilSurface(other));
        OK(d->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1, 0));
        rectangle(d, 32, 0, 64, 32, 0xFF00FF00, 0.75f);
        OK(d->SetDepthStencilSurface(passing));
        rectangle(d, 0, 0, 64, 64, 0xFF0000FF, 0.5f);
        if (i == 2) break;
        OK(d->Present(nullptr, nullptr, nullptr, nullptr));
        window9();
    }
    Seen s = seen(d);
    SEE(s, 16, 16, 0xFFFF0000);
    SEE(s, 48, 16, 0xFF0000FF);
    SEE(s, 16, 48, 0xFF0000FF);
}

// ================ Vertices ================

TEST(nine_indices_and_fans) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    auto corner = [](float x, float y, D3DCOLOR c) { return Flat{x, y, 0.5f, 1, c, 0, 0}; };
    std::vector<Flat> all = {corner(0, 0, 0xFFFFFFFF), corner(0, 0, 0xFFFF0000), corner(16, 0, 0xFFFF0000), corner(16, 16, 0xFFFF0000), corner(0, 16, 0xFFFF0000)};
    P<IDirect3DVertexBuffer9> vertices;
    P<IDirect3DIndexBuffer9> indices;
    OK(d->CreateVertexBuffer(1024, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, FLAT, D3DPOOL_DEFAULT, &vertices, nullptr));
    OK(d->CreateIndexBuffer(64, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &indices, nullptr));
    void* to;
    OK(vertices->Lock(0, 0, &to, D3DLOCK_DISCARD));
    memcpy(to, all.data(), all.size() * sizeof(Flat));
    OK(vertices->Unlock());
    const uint16_t order[] = {9, 9, 1, 2, 3, 1, 3, 4};
    OK(indices->Lock(0, 0, &to, 0));
    memcpy(to, order, sizeof order);
    OK(indices->Unlock());
    OK(d->SetFVF(FLAT));
    OK(d->SetStreamSource(0, vertices, sizeof(Flat), sizeof(Flat)));
    OK(d->SetIndices(indices));
    OK(d->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, -1, 1, 4, 2, 2));
    // The rest of the buffer is written while the chip may be drawing with its beginning.
    OK(vertices->Lock(512, 4 * sizeof(Flat), &to, D3DLOCK_NOOVERWRITE));
    const Flat fan[] = {corner(16, 0, 0xFF00FF00), corner(32, 0, 0xFF00FF00), corner(32, 16, 0xFF00FF00), corner(16, 16, 0xFF00FF00)};
    memcpy(to, fan, sizeof fan);
    OK(vertices->Unlock());
    OK(d->SetStreamSource(0, vertices, 512, sizeof(Flat)));
    OK(d->DrawPrimitive(D3DPT_TRIANGLEFAN, 0, 2));
    // And the beginning anew.
    OK(vertices->Lock(0, 0, &to, D3DLOCK_DISCARD));
    for (auto& v : all) v.x += 32, v.color = 0xFF0000FF;
    memcpy(to, all.data(), all.size() * sizeof(Flat));
    OK(vertices->Unlock());
    OK(d->SetStreamSource(0, vertices, 0, sizeof(Flat)));
    OK(d->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 1, 4, 2, 2));
    const Flat own[] = {corner(48, 0, 0xFFFFFF00), corner(64, 0, 0xFFFFFF00), corner(48, 16, 0xFFFFFF00), corner(64, 16, 0xFFFFFF00)};
    const uint32_t wide[] = {0, 1, 2, 2, 1, 3};
    OK(d->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, 4, 2, wide, D3DFMT_INDEX32, own, sizeof(Flat)));
    P<IDirect3DIndexBuffer9> now;
    OK(d->GetIndices(&now));
    CHECK(!now);
    Seen s = seen(d);
    for (UINT y : {2u, 13u})
        for (UINT x : {2u, 13u}) {
            SEE(s, x, y, 0xFFFF0000);
            SEE(s, 16 + x, y, 0xFF00FF00);
            SEE(s, 32 + x, y, 0xFF0000FF);
            SEE(s, 48 + x, y, 0xFFFFFF00);
        }
    SEE(s, 8, 20, 0xFF000000);
}

// Buffers of every kind and size, written again and again between what is drawn with them, a part at a time,
// without being given to the device anew.
TEST(nine_vertices_change_in_between) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    const struct {
        DWORD usage;
        D3DPOOL pool;
        UINT size;
    } kinds[] = {
        {0, D3DPOOL_MANAGED, 1024},
        {D3DUSAGE_WRITEONLY, D3DPOOL_DEFAULT, 1024},
        {0, D3DPOOL_MANAGED, 2 << 20},
        {D3DUSAGE_DYNAMIC, D3DPOOL_DEFAULT, 1024},
        {D3DUSAGE_DYNAMIC, D3DPOOL_DEFAULT, 1 << 20},
    };
    constexpr UINT SHAPE = 4 * sizeof(Flat);
    float top = 0;
    auto shape = [&](void* to, float left, D3DCOLOR color) {
        const Flat corners[] = {{left, top, 0.5f, 1, color, 0, 0}, {left + 8, top, 0.5f, 1, color, 0, 0}, {left, top + 8, 0.5f, 1, color, 0, 0}, {left + 8, top + 8, 0.5f, 1, color, 0, 0}};
        memcpy(to, corners, sizeof corners);
    };
    OK(d->SetFVF(FLAT));
    for (auto& k : kinds) {
        P<IDirect3DVertexBuffer9> b;
        OK(d->CreateVertexBuffer(k.size, k.usage, FLAT, k.pool, &b, nullptr));
        uint8_t *to = nullptr, *more = nullptr;
        // Behind the middle, so that large ones are not read from their beginning alone.
        const UINT at = k.size / 2 / sizeof(Flat), bytes = at * sizeof(Flat);
        OK(b->Lock(0, 0, reinterpret_cast<void**>(&to), 0));
        shape(to + bytes, 0, 0xFFFF0000);
        shape(to + bytes + SHAPE, 8, 0xFF00FF00);
        OK(b->Unlock());
        OK(d->SetStreamSource(0, b, 0, sizeof(Flat)));
        OK(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, at, 2));
        // The first shape becomes another, while the second is still to be drawn as it was.
        OK(b->Lock(bytes, SHAPE, reinterpret_cast<void**>(&to), 0));
        shape(to, 16, 0xFF0000FF);
        OK(b->Unlock());
        OK(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, at, 2));
        OK(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, at + 4, 2));
        // Two parts at once.
        OK(b->Lock(bytes, SHAPE, reinterpret_cast<void**>(&to), 0));
        OK(b->Lock(bytes + SHAPE, SHAPE, reinterpret_cast<void**>(&more), 0));
        shape(to, 24, 0xFFFFFF00);
        OK(b->Unlock());
        shape(more, 32, 0xFF00FFFF);
        OK(b->Unlock());
        OK(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, at, 2));
        OK(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, at + 4, 2));
        // What is there can be read, and reading changes nothing.
        OK(b->Lock(bytes, 2 * SHAPE, reinterpret_cast<void**>(&to), D3DLOCK_READONLY));
        CHECK(reinterpret_cast<const Flat*>(to)[1].x == 32 && reinterpret_cast<const Flat*>(to)[1].color == 0xFFFFFF00);
        CHECK(reinterpret_cast<const Flat*>(to)[7].x == 40 && reinterpret_cast<const Flat*>(to)[7].color == 0xFF00FFFF);
        OK(b->Unlock());
        if (k.usage & D3DUSAGE_DYNAMIC) {
            // Staying out of the way of what is drawn, and then all anew.
            OK(b->Lock(0, SHAPE, reinterpret_cast<void**>(&to), D3DLOCK_NOOVERWRITE));
            shape(to, 40, 0xFFFF00FF);
            OK(b->Unlock());
            OK(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2));
            OK(b->Lock(0, 0, reinterpret_cast<void**>(&to), D3DLOCK_DISCARD));
            shape(to, 48, 0xFFFFFFFF);
            OK(b->Unlock());
            OK(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2));
            OK(b->Lock(SHAPE, SHAPE, reinterpret_cast<void**>(&to), D3DLOCK_NOOVERWRITE));
            shape(to, 56, 0xFF808080);
            OK(b->Unlock());
            OK(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 4, 2));
        }
        top += 8;
    }
    Seen s = seen(d);
    const D3DCOLOR want[] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00, 0xFF00FFFF, 0xFFFF00FF, 0xFFFFFFFF, 0xFF808080};
    for (UINT y = 0; y < std::size(kinds); y++)
        for (UINT x = 0; x < 8; x++) SEE(s, x * 8 + 4, y * 8 + 4, x < 5 || (kinds[y].usage & D3DUSAGE_DYNAMIC) ? want[x] : 0xFF000000);
}

TEST(nine_instances) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    auto vs = vertex9(d, R"(
        struct V { float4 p : POSITION; float4 c : COLOR0; };
        V vs(float2 p : POSITION, float2 at : TEXCOORD1, float4 c : COLOR0) { V v; v.p = float4(p * 0.5 + at / 32767, 0.5, 1); v.c = c; return v; })");
    auto ps = pixel9(d, "float4 ps(float4 c : COLOR0) : COLOR { return c; }");
    struct Each {
        int16_t x, y;
        D3DCOLOR color;
    };
    const float corners[] = {0, 0, 1, 0, 0, 1, 1, 1};
    const Each each[] = {{-32767, 0, 0xFFFF0000}, {0, 0, 0xFF00FF00}, {-32767, -32767, 0xFF0000FF}};
    const uint16_t order[] = {0, 1, 2, 2, 1, 3};
    P<IDirect3DVertexBuffer9> shape, places;
    P<IDirect3DIndexBuffer9> indices;
    void* to;
    OK(d->CreateVertexBuffer(sizeof corners, 0, 0, D3DPOOL_MANAGED, &shape, nullptr));
    OK(shape->Lock(0, 0, &to, 0));
    memcpy(to, corners, sizeof corners);
    OK(shape->Unlock());
    OK(d->CreateVertexBuffer(sizeof each, 0, 0, D3DPOOL_MANAGED, &places, nullptr));
    OK(places->Lock(0, 0, &to, 0));
    memcpy(to, each, sizeof each);
    OK(places->Unlock());
    OK(d->CreateIndexBuffer(sizeof order, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &indices, nullptr));
    OK(indices->Lock(0, 0, &to, 0));
    memcpy(to, order, sizeof order);
    OK(indices->Unlock());
    auto layout = declaration9(d, {{0, 0, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_POSITION, 0},
                                   {1, 0, D3DDECLTYPE_SHORT2, 0, D3DDECLUSAGE_TEXCOORD, 1},
                                   {1, 4, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0}});
    OK(d->SetVertexDeclaration(layout));
    OK(d->SetVertexShader(vs));
    OK(d->SetPixelShader(ps));
    OK(d->SetStreamSource(0, shape, 0, 8));
    OK(d->SetStreamSource(1, places, 0, sizeof(Each)));
    OK(d->SetIndices(indices));
    OK(d->SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | 3));
    OK(d->SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1));
    OK(d->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2));
    Seen s = seen(d);
    SEE(s, 8, 24, 0xFFFF0000);
    SEE(s, 40, 24, 0xFF00FF00);
    SEE(s, 8, 56, 0xFF0000FF);
    SEE(s, 8, 8, 0xFF000000);
    SEE(s, 40, 56, 0xFF000000);
}

TEST(nine_planes) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    // Only what lies to the right of the middle.
    const float plane[] = {1, 0, 0, 0};
    OK(d->SetClipPlane(0, plane));
    OK(d->SetRenderState(D3DRS_CLIPPLANEENABLE, 1));
    OK(d->SetRenderState(D3DRS_TEXTUREFACTOR, 0xFF336699));
    OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    OK(d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR));
    cover(d);
    Seen s = seen(d);
    SEE(s, 48, 10, 0xFF336699);
    SEE(s, 28, 10, 0xFF000000);
}

TEST(nine_points) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    const uint32_t texels[] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF};
    auto t = texture9(d, 2, 2, D3DFMT_A8R8G8B8, texels, 8);
    OK(d->SetTexture(0, t));
    OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    OK(d->SetRenderState(D3DRS_POINTSPRITEENABLE, TRUE));
    const float size = 16;
    DWORD bits;
    memcpy(&bits, &size, 4);
    OK(d->SetRenderState(D3DRS_POINTSIZE, bits));
    const Flat point = {16, 32, 0.5f, 1, 0xFFFFFFFF, 0, 0};
    OK(d->SetFVF(FLAT));
    OK(d->DrawPrimitiveUP(D3DPT_POINTLIST, 1, &point, sizeof point));
    Seen s = seen(d);
    SEE(s, 12, 28, texels[0]);
    SEE(s, 20, 28, texels[1]);
    SEE(s, 12, 36, texels[2]);
    SEE(s, 20, 36, texels[3]);
    SEE(s, 16, 44, 0xFF000000);
}

// ================ Textures ================

TEST(nine_formats) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    const struct {
        D3DFORMAT format;
        uint8_t texel[16];
        UINT bytes, side;
        D3DCOLOR want;
    } kinds[] = {
        {D3DFMT_X8R8G8B8, {0x30, 0x20, 0x10, 0x00}, 4, 1, 0xFF102030},
        {D3DFMT_A8B8G8R8, {0x10, 0x20, 0x30, 0x40}, 4, 1, 0x40102030},
        {D3DFMT_R5G6B5, {0x1F, 0xF8}, 2, 1, 0xFFFF00FF},
        {D3DFMT_X1R5G5B5, {0xE0, 0x03}, 2, 1, 0xFF00FF00},
        {D3DFMT_A1R5G5B5, {0x1F, 0x00}, 2, 1, 0x000000FF},
        {D3DFMT_A4R4G4B4, {0x34, 0x12}, 2, 1, 0x11223344},
        {D3DFMT_A8, {0x55}, 1, 1, 0x55000000},
        {D3DFMT_L8, {0x66}, 1, 1, 0xFF666666},
        {D3DFMT_A8L8, {0x66, 0x33}, 2, 1, 0x33666666},
        {D3DFMT_G16R16, {0, 0x40, 0, 0x80}, 4, 1, 0xFF4080FF},
        {D3DFMT_A2R10G10B10, {0xFF, 0x03, 0x00, 0xC0}, 4, 1, 0xFF0000FF},
        {D3DFMT_A2B10G10R10, {0xFF, 0x03, 0x00, 0xC0}, 4, 1, 0xFFFF0000},
        {D3DFMT_R16F, {0x00, 0x38}, 2, 1, 0xFF80FFFF},
        {D3DFMT_A16B16G16R16F, {0x00, 0x38, 0x00, 0x34, 0, 0, 0x00, 0x3C}, 8, 1, 0xFF804000},
        {D3DFMT_DXT1, {0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0}, 8, 4, 0xFFFF0000},
        {D3DFMT_DXT3, {0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0xE0, 0x07, 0xE0, 0x07, 0, 0, 0, 0}, 16, 4, 0x8800FF00},
        {D3DFMT_DXT5, {0x40, 0x40, 0, 0, 0, 0, 0, 0, 0x1F, 0x00, 0x1F, 0x00, 0, 0, 0, 0}, 16, 4, 0x400000FF},
    };
    OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    UINT n = 0;
    for (auto& k : kinds) {
        auto t = texture9(d, k.side, k.side, k.format, k.texel, k.bytes);
        OK(d->SetTexture(0, t));
        rectangle(d, n % 8 * 8.f, n / 8 * 8.f, n % 8 * 8 + 8.f, n / 8 * 8 + 8.f, 0xFFFFFFFF);
        n++;
    }
    Seen s = seen(d);
    n = 0;
    for (auto& k : kinds) {
        int before = failures;
        SEE(s, n % 8 * 8 + 4, n / 8 * 8 + 4, k.want);
        if (failures != before) printf("    that was format %d\n", k.format);
        n++;
    }
}

TEST(nine_levels_and_parts) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    P<IDirect3DTexture9> t, memory;
    OK(d->CreateTexture(16, 16, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, nullptr));
    CHECK(t->GetLevelCount() == 5);
    const D3DCOLOR colors[] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00, 0xFFFFFFFF};
    D3DLOCKED_RECT locked;
    auto fill = [&](IDirect3DTexture9* texture, UINT level, const RECT* part, D3DCOLOR color) {
        D3DSURFACE_DESC s;
        texture->GetLevelDesc(level, &s);
        UINT w = part ? UINT(part->right - part->left) : s.Width, h = part ? UINT(part->bottom - part->top) : s.Height;
        if (FAILED(texture->LockRect(level, &locked, part, 0))) return FAIL("level %u cannot be locked", level);
        for (UINT y = 0; y < h; y++) std::fill_n(reinterpret_cast<D3DCOLOR*>(static_cast<uint8_t*>(locked.pBits) + y * locked.Pitch), w, color);
        texture->UnlockRect(level);
    };
    for (UINT i = 0; i < 5; i++) fill(t, i, nullptr, colors[i]);
    OK(d->SetTexture(0, t));
    OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    OK(d->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_POINT));
    rectangle(d, 0, 0, 16, 16, 0);
    rectangle(d, 16, 0, 24, 8, 0);
    OK(d->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 2));
    rectangle(d, 32, 0, 48, 16, 0);
    OK(d->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0));
    OK(d->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE));
    rectangle(d, 48, 0, 56, 8, 0);
    t->SetLOD(3);
    rectangle(d, 48, 16, 64, 32, 0);
    t->SetLOD(0);
    // A part of what is already in use.
    RECT part = {8, 8, 16, 16};
    fill(t, 0, &part, 0xFF808080);
    rectangle(d, 0, 16, 16, 32, 0);
    // And by way of the game's memory, changed parts alone.
    P<IDirect3DTexture9> there;
    OK(d->CreateTexture(16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &memory, nullptr));
    OK(d->CreateTexture(16, 16, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &there, nullptr));
    fill(memory, 0, nullptr, 0xFF123456);
    OK(d->UpdateTexture(memory, there));
    fill(memory, 0, &part, 0xFF654321);
    OK(d->UpdateTexture(memory, there));
    OK(d->SetTexture(0, there));
    rectangle(d, 16, 16, 32, 32, 0);
    Seen s = seen(d);
    SEE(s, 8, 8, colors[0]);
    SEE(s, 20, 4, colors[1]);
    SEE(s, 40, 8, colors[2]);
    SEE(s, 52, 4, colors[0]);
    SEE(s, 56, 24, colors[3]);
    SEE(s, 4, 20, colors[0]);
    SEE(s, 12, 28, 0xFF808080);
    SEE(s, 20, 20, 0xFF123456);
    SEE(s, 28, 28, 0xFF654321);
    // What was written can be read again.
    OK(t->LockRect(0, &locked, nullptr, D3DLOCK_READONLY));
    CHECK(static_cast<D3DCOLOR*>(locked.pBits)[0] == colors[0]);
    CHECK(reinterpret_cast<D3DCOLOR*>(static_cast<uint8_t*>(locked.pBits) + 12 * locked.Pitch)[12] == 0xFF808080);
    OK(t->UnlockRect(0));
}

// Textures that stay where they are while others are written into them.
TEST(nine_textures_change_in_place) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    auto fill = [](IDirect3DTexture9* t, D3DCOLOR color) {
        D3DLOCKED_RECT locked;
        OK(t->LockRect(0, &locked, nullptr, 0));
        *static_cast<D3DCOLOR*>(locked.pBits) = color;
        OK(t->UnlockRect(0));
    };
    P<IDirect3DTexture9> one, two, memory;
    OK(d->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &one, nullptr));
    OK(d->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &two, nullptr));
    OK(d->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &memory, nullptr));
    fill(one, 0xFF400000);
    fill(memory, 0xFF004000);
    OK(d->UpdateTexture(memory, two));
    // One of them twice, and only the sum of all three is seen.
    auto ps = pixel9(d, "sampler a : register(s0); sampler b : register(s3); sampler c : register(s5);\n"
                        "float4 ps(float2 t : TEXCOORD0) : COLOR { return tex2D(a, t) + tex2D(b, t) + tex2D(c, t); }", "ps_2_0");
    OK(d->SetPixelShader(ps));
    OK(d->SetTexture(0, one));
    OK(d->SetTexture(3, two));
    OK(d->SetTexture(5, one));
    rectangle(d, 0, 0, 16, 16, 0);
    fill(one, 0xFF000020);
    rectangle(d, 16, 0, 32, 16, 0);
    fill(memory, 0xFF800000);
    OK(d->UpdateTexture(memory, two));
    rectangle(d, 32, 0, 48, 16, 0);
    // Written while another shader looks at one place alone.
    auto alone = pixel9(d, "sampler b : register(s3); float4 ps(float2 t : TEXCOORD0) : COLOR { return tex2D(b, t); }", "ps_2_0");
    OK(d->SetPixelShader(alone));
    fill(one, 0xFF000040);
    rectangle(d, 48, 0, 64, 16, 0);
    OK(d->SetPixelShader(ps));
    rectangle(d, 0, 16, 16, 32, 0);
    Seen s = seen(d);
    SEE(s, 8, 8, 0xFF804000);
    SEE(s, 24, 8, 0xFF004040);
    SEE(s, 40, 8, 0xFF800040);
    SEE(s, 56, 8, 0xFF800000);
    SEE(s, 8, 24, 0xFF800080);
}

TEST(nine_cubes_and_volumes) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    P<IDirect3DCubeTexture9> cube;
    P<IDirect3DVolumeTexture9> volume;
    OK(d->CreateCubeTexture(2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &cube, nullptr));
    for (UINT f = 0; f < 6; f++) {
        D3DLOCKED_RECT r;
        OK(cube->LockRect(D3DCUBEMAP_FACES(f), 0, &r, nullptr, 0));
        for (UINT y = 0; y < 2; y++) std::fill_n(reinterpret_cast<D3DCOLOR*>(static_cast<uint8_t*>(r.pBits) + y * r.Pitch), 2, 0xFF000000 | (f + 1) * 0x202020);
        OK(cube->UnlockRect(D3DCUBEMAP_FACES(f), 0));
    }
    OK(d->CreateVolumeTexture(1, 1, 2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &volume, nullptr));
    D3DLOCKED_BOX b;
    OK(volume->LockBox(0, &b, nullptr, 0));
    *static_cast<D3DCOLOR*>(b.pBits) = 0xFFFF0000;
    *reinterpret_cast<D3DCOLOR*>(static_cast<uint8_t*>(b.pBits) + b.SlicePitch) = 0xFF0000FF;
    OK(volume->UnlockBox(0));
    auto vs = vertex9(d, plain);
    auto ps = pixel9(d, R"(
        samplerCUBE c : register(s1); sampler3D v : register(s2); sampler2D none : register(s5);
        float4 ps(float2 t : TEXCOORD0) : COLOR {
            if (t.y > 0.75) return tex2D(none, t);
            if (t.y > 0.5) return tex3D(v, float3(0, 0, t.x));
            return texCUBE(c, t.x < 0.5 ? float3(0, 0, -1) : float3(0, 1, 0));
        })");
    OK(d->SetTexture(1, cube));
    OK(d->SetTexture(2, volume));
    OK(d->SetVertexShader(vs));
    OK(d->SetPixelShader(ps));
    cover(d);
    Seen s = seen(d);
    SEE(s, 8, 8, 0xFFC0C0C0);
    SEE(s, 48, 8, 0xFF606060);
    SEE(s, 8, 40, 0xFFFF0000);
    SEE(s, 56, 40, 0xFF0000FF);
    SEE(s, 32, 60, 0xFF000000);
}

TEST(nine_drawn_textures) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    P<IDirect3DSurface9> screen, into, level, plainSurface;
    P<IDirect3DTexture9> t;
    OK(d->GetRenderTarget(0, &screen));
    OK(d->CreateTexture(32, 32, 0, D3DUSAGE_RENDERTARGET | D3DUSAGE_AUTOGENMIPMAP, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, nullptr));
    OK(t->GetSurfaceLevel(0, &into));
    OK(d->SetDepthStencilSurface(nullptr));
    OK(d->SetRenderTarget(0, into));
    D3DVIEWPORT9 v;
    OK(d->GetViewport(&v));
    CHECK(v.Width == 32 && v.Height == 32);
    OK(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFFFF0000, 1, 0));
    rectangle(d, 0, 0, 16, 32, 0xFF0000FF);
    OK(d->SetRenderTarget(0, screen));
    OK(d->SetTexture(0, t));
    OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    rectangle(d, 0, 0, 32, 32, 0);
    // So small that only the last level, which nobody drew, is right.
    OK(d->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_POINT));
    OK(d->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 5));
    rectangle(d, 32, 0, 64, 32, 0);
    OK(d->SetTexture(0, nullptr));
    // Into another size, and a part of it.
    RECT from = {8, 0, 24, 32}, to = {0, 32, 32, 64}, fill = {40, 40, 48, 48};
    OK(d->StretchRect(into, &from, screen, &to, D3DTEXF_POINT));
    OK(d->ColorFill(screen, &fill, 0xFF00FF00));
    Seen s = seen(d);
    SEE(s, 8, 8, 0xFF0000FF);
    SEE(s, 24, 8, 0xFFFF0000);
    SEE_NEAR(s, 48, 16, 0xFF800080, 4);
    SEE(s, 8, 48, 0xFF0000FF);
    SEE(s, 24, 48, 0xFFFF0000);
    SEE(s, 40, 40, 0xFF00FF00);
    SEE(s, 48, 48, 0xFF000000);
    // Texels from the game's memory onto a part of it.
    OK(d->CreateOffscreenPlainSurface(4, 4, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &plainSurface, nullptr));
    D3DLOCKED_RECT locked;
    OK(plainSurface->LockRect(&locked, nullptr, 0));
    for (UINT y = 0; y < 4; y++) std::fill_n(reinterpret_cast<D3DCOLOR*>(static_cast<uint8_t*>(locked.pBits) + y * locked.Pitch), 4, 0xFFABCDEF);
    OK(plainSurface->UnlockRect());
    POINT at = {10, 10};
    OK(d->UpdateSurface(plainSurface, nullptr, into, &at));
    s = seen(d, into);
    SEE(s, 10, 10, 0xFFABCDEF);
    SEE(s, 13, 13, 0xFFABCDEF);
    SEE(s, 14, 14, 0xFF0000FF);
}

TEST(nine_several_targets) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    P<IDirect3DTexture9> t[2];
    P<IDirect3DSurface9> s[2];
    for (int i = 0; i < 2; i++) {
        OK(d->CreateTexture(SIDE, SIDE, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t[i], nullptr));
        OK(t[i]->GetSurfaceLevel(0, &s[i]));
        OK(d->SetRenderTarget(DWORD(i), s[i]));
    }
    OK(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF000000, 1, 0));
    auto vs = vertex9(d, plain);
    auto ps = pixel9(d, "struct O { float4 a : COLOR0; float4 b : COLOR1; }; O ps(float2 t : TEXCOORD0) { O o; o.a = float4(1, 0, 0, 1); o.b = float4(0, 1, 0, 1); return o; }");
    OK(d->SetVertexShader(vs));
    OK(d->SetPixelShader(ps));
    OK(d->SetRenderState(D3DRS_COLORWRITEENABLE1, D3DCOLORWRITEENABLE_GREEN));
    cover(d);
    SEE(seen(d, s[0]), 32, 32, 0xFFFF0000);
    SEE(seen(d, s[1]), 32, 32, 0xFF00FF00);
    // Read in the very next draw, into what was read before.
    P<IDirect3DSurface9> none;
    OK(d->SetRenderTarget(1, nullptr));
    CHECK(d->GetRenderTarget(1, &none) == D3DERR_NOTFOUND);
    auto copy = pixel9(d, "sampler2D s; float4 ps(float2 t : TEXCOORD0) : COLOR { return tex2D(s, t) + float4(0, 0, 0.5, 0); }");
    OK(d->SetPixelShader(copy));
    for (int i = 0; i < 4; i++) {
        OK(d->SetRenderTarget(0, s[i & 1]));
        OK(d->SetTexture(0, t[(i + 1) & 1]));
        cover(d);
    }
    SEE(seen(d, s[1]), 32, 32, 0xFF00FFFF);
}

TEST(nine_depth_as_texture) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    const D3DFORMAT kinds[] = {D3DFMT_D24S8, D3DFORMAT(MAKEFOURCC('I', 'N', 'T', 'Z'))};
    for (auto kind : kinds) {
        OK(d->SetVertexShader(nullptr));
        OK(d->SetPixelShader(nullptr));
        OK(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF000000, 1, 0));
        P<IDirect3DTexture9> t;
        P<IDirect3DSurface9> depth, before;
        OK(d->CreateTexture(SIDE, SIDE, 1, D3DUSAGE_DEPTHSTENCIL, kind, D3DPOOL_DEFAULT, &t, nullptr));
        OK(t->GetSurfaceLevel(0, &depth));
        OK(d->GetDepthStencilSurface(&before));
        OK(d->SetDepthStencilSurface(depth));
        OK(d->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1, 0));
        OK(d->SetRenderState(D3DRS_ZENABLE, TRUE));
        rectangle(d, 0, 0, 32, 64, 0xFF000000, 0.25f);
        OK(d->SetDepthStencilSurface(before));
        OK(d->SetRenderState(D3DRS_ZENABLE, FALSE));
        auto vs = vertex9(d, plain);
        // One format compares with the third number, the other gives the depth itself.
        auto ps = pixel9(d, "sampler2D s; float4 ps(float2 t : TEXCOORD0) : COLOR { return float4(tex2Dproj(s, float4(t, 0.5, 1)).rrr, 1); }");
        OK(d->SetVertexShader(vs));
        OK(d->SetPixelShader(ps));
        OK(d->SetTexture(0, t));
        cover(d);
        OK(d->SetTexture(0, nullptr));
        Seen s = seen(d);
        bool compares = kind == D3DFMT_D24S8;
        SEE(s, 16, 32, compares ? 0xFF000000 : 0xFF404040);
        SEE(s, 48, 32, 0xFFFFFFFF);
    }
}

TEST(nine_srgb) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    const uint32_t texel = 0xFF808080;
    auto t = texture9(d, 1, 1, D3DFMT_A8R8G8B8, &texel, 4);
    OK(d->SetTexture(0, t));
    OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    OK(d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, TRUE));
    rectangle(d, 0, 0, 32, 32, 0);
    OK(d->SetRenderState(D3DRS_SRGBWRITEENABLE, TRUE));
    rectangle(d, 32, 0, 64, 32, 0);
    OK(d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE));
    rectangle(d, 0, 32, 32, 64, 0);
    OK(d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE));
    rectangle(d, 32, 32, 64, 64, 0);
    Seen s = seen(d);
    SEE(s, 16, 16, 0xFF373737);
    SEE(s, 48, 16, 0xFF808080);
    SEE(s, 16, 48, 0xFFBCBCBC);
    SEE(s, 48, 48, 0xFF808080);
}

// ================ The rest ================

TEST(nine_samples) {
    IDirect3DDevice9* d = nine(true, D3DMULTISAMPLE_4_SAMPLES);
    if (!d) return;
    // Its edge goes through the middle of a pixel.
    rectangle(d, 0, 0, 32, 64, 0xFFFFFFFF);
    Seen s = seen(d);
    SEE(s, 16, 16, 0xFFFFFFFF);
    SEE(s, 40, 16, 0xFF000000);
    int edge = int(s.at(32, 16) & 255);
    if (edge < 60 || edge > 200) FAIL("the edge is %d", edge);
}

TEST(nine_state_blocks) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    P<IDirect3DStateBlock9> all, some;
    const uint32_t texel = 0xFF00FF00;
    auto t = texture9(d, 1, 1, D3DFMT_A8R8G8B8, &texel, 4);
    OK(d->CreateStateBlock(D3DSBT_ALL, &all));
    OK(d->BeginStateBlock());
    OK(d->SetTexture(0, t));
    OK(d->SetRenderState(D3DRS_ALPHAREF, 77));
    OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    OK(d->EndStateBlock(&some));
    DWORD value = 0;
    OK(d->GetRenderState(D3DRS_ALPHAREF, &value));
    CHECK(value == 0);
    rectangle(d, 0, 0, 16, 16, 0xFFFF0000);
    OK(some->Apply());
    OK(d->GetRenderState(D3DRS_ALPHAREF, &value));
    CHECK(value == 77);
    rectangle(d, 16, 0, 32, 16, 0xFFFF0000);
    OK(all->Apply());
    OK(d->GetRenderState(D3DRS_ALPHAREF, &value));
    CHECK(value == 0);
    rectangle(d, 32, 0, 48, 16, 0xFFFF0000);
    // What it holds is brought up to date.
    OK(d->SetRenderState(D3DRS_ALPHAREF, 5));
    OK(some->Capture());
    OK(d->SetRenderState(D3DRS_ALPHAREF, 6));
    OK(some->Apply());
    OK(d->GetRenderState(D3DRS_ALPHAREF, &value));
    CHECK(value == 5);
    Seen s = seen(d);
    SEE(s, 8, 8, 0xFFFF0000);
    SEE(s, 24, 8, 0xFF00FF00);
    SEE(s, 40, 8, 0xFFFF0000);
}

TEST(nine_state_blocks_keep_lights) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    auto light = [](float red) {
        D3DLIGHT9 l = {};
        l.Type = D3DLIGHT_POINT;
        l.Diffuse.r = red;
        return l;
    };
    // In no order at all.
    for (DWORD i : {7u, 2u, 1000u}) {
        const D3DLIGHT9 l = light(float(i));
        OK(d->SetLight(i, &l));
    }
    OK(d->LightEnable(1000, TRUE));
    P<IDirect3DStateBlock9> all, some;
    OK(d->CreateStateBlock(D3DSBT_ALL, &all));
    const D3DLIGHT9 dark = light(0);
    OK(d->BeginStateBlock());
    OK(d->SetLight(2, &dark));
    OK(d->LightEnable(5, TRUE));
    OK(d->EndStateBlock(&some));
    OK(some->Apply());
    D3DLIGHT9 now;
    BOOL on = FALSE;
    OK(d->GetLight(2, &now));
    CHECK(now.Diffuse.r == 0);
    OK(d->GetLight(5, &now));
    CHECK(now.Type == D3DLIGHT_DIRECTIONAL && now.Diffuse.r == 1);
    OK(d->GetLightEnable(5, &on));
    CHECK(on);
    OK(d->LightEnable(1000, FALSE));
    OK(all->Apply());
    OK(d->GetLight(2, &now));
    CHECK(now.Diffuse.r == 2);
    OK(d->GetLight(7, &now));
    CHECK(now.Diffuse.r == 7);
    OK(d->GetLightEnable(1000, &on));
    CHECK(on);
}

TEST(nine_counts) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    P<IDirect3DQuery9> count, event;
    OK(d->CreateQuery(D3DQUERYTYPE_OCCLUSION, &count));
    OK(d->CreateQuery(D3DQUERYTYPE_EVENT, &event));
    CHECK(count->GetDataSize() == 4 && d->CreateQuery(D3DQUERYTYPE_OCCLUSION, nullptr) == D3D_OK);
    OK(count->Issue(D3DISSUE_BEGIN));
    rectangle(d, 0, 0, 16, 16, 0xFFFFFFFF);
    OK(count->Issue(D3DISSUE_END));
    OK(event->Issue(D3DISSUE_END));
    DWORD drawn = 0;
    BOOL done = FALSE;
    HRESULT hr = S_FALSE;
    for (int i = 0; i < 2000 && hr == S_FALSE; i++) {
        hr = count->GetData(&drawn, sizeof drawn, D3DGETDATA_FLUSH);
        Sleep(1);
    }
    if (hr != S_OK || drawn != 256) FAIL("counted %08lx %lu", static_cast<unsigned long>(hr), drawn);
    hr = S_FALSE;
    for (int i = 0; i < 2000 && hr == S_FALSE; i++) hr = event->GetData(&done, sizeof done, D3DGETDATA_FLUSH);
    CHECK(hr == S_OK && done);
}

TEST(nine_shown) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    for (int i = 0; i < 6; i++) {
        OK(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF306090, 1, 0));
        OK(d->BeginScene());
        rectangle(d, 0, 0, 32, 32, 0xFFFFFFFF);
        OK(d->EndScene());
        OK(d->Present(nullptr, nullptr, nullptr, nullptr));
        window9();
    }
    CHECK(d->TestCooperativeLevel() == D3D_OK);
    // The picture has one more life with another size, and what outlives it is still there.
    const uint32_t texel = 0xFF00FF00;
    auto t = texture9(d, 1, 1, D3DFMT_A8R8G8B8, &texel, 4);
    P<IDirect3DSwapChain9> chain;
    OK(d->GetSwapChain(0, &chain));
    D3DPRESENT_PARAMETERS p;
    OK(chain->GetPresentParameters(&p));
    CHECK(p.BackBufferWidth == SIDE);
    p.BackBufferWidth = 100;
    p.BackBufferHeight = 50;
    chain = P<IDirect3DSwapChain9>();
    OK(d->Reset(&p));
    OK(d->SetTexture(0, t));
    OK(d->SetRenderState(D3DRS_ZENABLE, FALSE));
    rectangle(d, 0, 0, 100, 50, 0xFFFFFFFF);
    Seen s = seen(d);
    CHECK(s.width == 100 && s.height == 50);
    SEE(s, 90, 40, 0xFF00FF00);
    OK(d->Present(nullptr, nullptr, nullptr, nullptr));
}

TEST(nine_forgets_at_reset) {
    IDirect3DDevice9* d = nine();
    if (!d) return;
    auto ps = pixel9(d, "float4 ps() : COLOR { return 1; }");
    OK(d->SetPixelShader(ps));
    OK(d->SetRenderState(D3DRS_ALPHAREF, 9));
    d = nine();
    if (!d) return;
    P<IDirect3DPixelShader9> now;
    DWORD value = 1;
    OK(d->GetPixelShader(&now));
    OK(d->GetRenderState(D3DRS_ALPHAREF, &value));
    CHECK(!now && !value);
}

// ================ Smaller than was asked for ================

// The same as shown_smaller, for what is told in other ways here: where a pixel is, copies, and points.
TEST(shown_smaller_by_nine) {
    IDirect3D9* all = direct3D9();
    if (!all) return FAIL("no Direct3D 9");
    HWND window = CreateWindowA("static", "smaller", WS_POPUP | WS_VISIBLE, 0, 0, 320, 200, nullptr, nullptr, GetModuleHandleA(nullptr), nullptr);
    D3DPRESENT_PARAMETERS p = {};
    p.BackBufferWidth = 320;
    p.BackBufferHeight = 200;
    p.BackBufferFormat = D3DFMT_A8R8G8B8;
    p.BackBufferCount = 1;
    p.SwapEffect = D3DSWAPEFFECT_DISCARD;
    p.hDeviceWindow = window;
    p.Windowed = TRUE;
    p.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    P<IDirect3DDevice9> d;
    SetEnvironmentVariableA("GAMEDECK_TEST_LEVEL", "2");
    const HRESULT hr = all->CreateDevice(0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &p, &d);
    SetEnvironmentVariableA("GAMEDECK_TEST_LEVEL", nullptr);
    if (FAILED(hr)) return FAIL("no device of Direct3D 9: %08lx", static_cast<unsigned long>(hr));
    P<IDirect3DTexture9> scene, copy;
    P<IDirect3DSurface9> sceneIn, copyIn, screen;
    OK(d->CreateTexture(320, 200, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &scene, nullptr));
    OK(d->CreateTexture(320, 200, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &copy, nullptr));
    OK(scene->GetSurfaceLevel(0, &sceneIn));
    OK(copy->GetSurfaceLevel(0, &copyIn));
    OK(d->GetRenderTarget(0, &screen));
    auto vs = vertex9(d, "float4 vs(float4 p : POSITION) : POSITION { return p; }");
    auto where = pixel9(d, R"(float4 ps(float2 p : VPOS) : COLOR {
        if (p.x >= 20 && p.x < 60 && p.y >= 140) return frac((floor(p.x) + floor(p.y)) / 2) > 0.25 ? float4(1, 1, 1, 1) : float4(0, 0, 0, 1);
        return p.x < 160 ? float4(1, 0, 0, 1) : float4(0, 1, 0, 1); })");
    OK(d->SetRenderState(D3DRS_LIGHTING, FALSE));
    OK(d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
    OK(d->SetRenderState(D3DRS_ZENABLE, FALSE));
    OK(d->SetRenderState(D3DRS_POINTSIZE, 0x41000000));  // eight pixels
    OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
    bool points = false;
    auto frame = [&] {
        OK(d->SetRenderTarget(0, sceneIn));
        OK(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF000000, 1, 0));
        const float w = 1.f / 320, h = 1.f / 200, corners[] = {-1 - w, 1 + h, 0.5f, 1 - w, 1 + h, 0.5f, -1 - w, -1 + h, 0.5f, 1 - w, -1 + h, 0.5f};
        OK(d->SetFVF(D3DFVF_XYZ));
        OK(d->SetVertexShader(vs));
        OK(d->SetPixelShader(where));
        OK(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, 12));
        OK(d->SetVertexShader(nullptr));
        OK(d->SetPixelShader(nullptr));
        OK(d->SetTexture(0, nullptr));
        OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2));
        rectangle(d, 200, 40, 260, 80, 0xFF0000FF);
        if (points) {
            const Flat point = {100, 100, 0.5f, 1, 0xFFFFFFFF, 0, 0};
            OK(d->DrawPrimitiveUP(D3DPT_POINTLIST, 1, &point, sizeof point));
        }
        OK(d->StretchRect(sceneIn, nullptr, copyIn, nullptr, D3DTEXF_NONE));
        OK(d->SetRenderTarget(0, screen));
        OK(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF000000, 1, 0));
        OK(d->SetTexture(0, copy));
        OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
        rectangle(d, -0.5f, -0.5f, 319.5f, 199.5f, 0);
        OK(d->SetTexture(0, nullptr));
        OK(d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2));
        rectangle(d, 299.5f, 19.5f, 309.5f, 29.5f, 0xFFFFFFFF);
    };
    // True when the corner has every pixel that was drawn there.
    auto right = [&](IDirect3DSurface9* surface) -> bool {
        const Seen s = seen(d, surface);
        SEE(s, 80, 60, 0xFFFF0000);
        SEE(s, 180, 60, 0xFF00FF00);
        SEE(s, 230, 60, 0xFF0000FF);
        SEE(s, 270, 60, 0xFF00FF00);
        for (UINT x = 30; x < 50; x++)
            if (((s.at(x, 170) & 255) > 128) != (x & 1)) return false;
        return true;
    };
    auto until = [&](bool sharp) -> bool {
        for (ULONGLONG end = GetTickCount64() + 10000; GetTickCount64() < end;) {
            for (int i = 0; i < 40; i++) {
                frame();
                CHECK(SUCCEEDED(d->Present(nullptr, nullptr, nullptr, nullptr)));
                Sleep(4);
            }
            frame();
            if (right(sceneIn) == sharp) return true;
        }
        return false;
    };
    frame();
    CHECK(right(sceneIn));
    CHECK(until(false));
    right(copyIn);
    right(screen);
    SEE(seen(d, screen), 300, 20, 0xFFFFFFFF);
    SEE(seen(d, screen), 298, 20, 0xFF00FF00);
    // A point is as many pixels large as was said.
    points = true;
    CHECK(until(true));
    const Seen s = seen(d, sceneIn);
    SEE(s, 97, 97, 0xFFFFFFFF);
    SEE(s, 103, 103, 0xFFFFFFFF);
    SEE(s, 94, 100, 0xFFFF0000);
    SEE(s, 106, 100, 0xFFFF0000);
    scene = {};
    copy = {};
    sceneIn = {};
    copyIn = {};
    screen = {};
    d = {};
    DestroyWindow(window);
}
