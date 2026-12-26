// Windows, screens and what a game asks before it begins.
#include "check.h"

static HWND makeWindow(int width, int height) {
    WNDCLASSA c = {};
    c.lpfnWndProc = DefWindowProcA;
    c.hInstance = GetModuleHandleA(nullptr);
    c.lpszClassName = "test";
    RegisterClassA(&c);
    RECT r = {0, 0, width, height};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND w = CreateWindowA("test", "test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, r.right - r.left, r.bottom - r.top, nullptr, nullptr, c.hInstance, nullptr);
    MSG m;
    while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
    return w;
}

static HRESULT makeChain(DXGI_SWAP_CHAIN_DESC& d, IDXGISwapChain** out) {
    P<IDXGIDevice> dxgi;
    P<IDXGIAdapter> adapter;
    P<IDXGIFactory> factory;
    HRESULT hr = device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi));
    if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->GetParent(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&factory));
    return SUCCEEDED(hr) ? factory->CreateSwapChain(device, &d, out) : hr;
}
static DXGI_SWAP_CHAIN_DESC plainChain(HWND window, UINT width, UINT height) {
    DXGI_SWAP_CHAIN_DESC d = {};
    d.BufferDesc.Width = width;
    d.BufferDesc.Height = height;
    d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 1;
    d.OutputWindow = window;
    d.Windowed = TRUE;
    return d;
}

TEST(adapters_and_screens) {
    P<IDXGIDevice> dxgi;
    P<IDXGIAdapter> adapter;
    P<IDXGIFactory1> factory;
    P<IDXGIOutput> output;
    OK(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi)));
    OK(dxgi->GetAdapter(&adapter));
    OK(adapter->GetParent(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)));
    DXGI_ADAPTER_DESC d;
    OK(adapter->GetDesc(&d));
    printf("  %ls, %04x:%04x, %llu MB\n", d.Description, d.VendorId, d.DeviceId, static_cast<unsigned long long>(d.DedicatedVideoMemory >> 20));
    CHECK(d.DedicatedVideoMemory);
    OK(adapter->EnumOutputs(0, &output));
    UINT count = 0;
    OK(output->GetDisplayModeList(DXGI_FORMAT_R8G8B8A8_UNORM, 0, &count, nullptr));
    CHECK(count > 0);
    std::vector<DXGI_MODE_DESC> modes(count);
    OK(output->GetDisplayModeList(DXGI_FORMAT_R8G8B8A8_UNORM, 0, &count, modes.data()));
    DXGI_MODE_DESC want = modes[0], found;
    OK(output->FindClosestMatchingMode(&want, &found, nullptr));
    CHECK(found.Width == want.Width && found.Height == want.Height);
    P<IDXGIAdapter1> none;
    CHECK(factory->EnumAdapters1(9, &none) == DXGI_ERROR_NOT_FOUND);
}

TEST(formats) {
    UINT s = 0;
    OK(device->CheckFormatSupport(DXGI_FORMAT_R8G8B8A8_UNORM, &s));
    UINT needed = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_BLENDABLE | D3D11_FORMAT_SUPPORT_DISPLAY;
    CHECK((s & needed) == needed);
    OK(device->CheckFormatSupport(DXGI_FORMAT_D24_UNORM_S8_UINT, &s));
    CHECK(s & D3D11_FORMAT_SUPPORT_DEPTH_STENCIL);
    OK(device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, 4, &s));
    CHECK(s >= 1);
}

static void present(DXGI_SWAP_EFFECT effect, UINT buffers, DXGI_FORMAT format, UINT samples) {
    HWND window = makeWindow(320, 200);
    DXGI_SWAP_CHAIN_DESC d = {};
    d.BufferDesc.Format = format;
    d.SampleDesc.Count = samples;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = buffers;
    d.OutputWindow = window;
    d.Windowed = TRUE;
    d.SwapEffect = effect;
    P<IDXGISwapChain> chain;
    OK(makeChain(d, &chain));
    for (int round = 0; round < 2; round++) {
        P<ID3D11Texture2D> back;
        P<ID3D11RenderTargetView> view;
        OK(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)));
        D3D11_TEXTURE2D_DESC td;
        back->GetDesc(&td);
        CHECK(td.Width == (round ? 200u : 320u) && td.Height == (round ? 100u : 200u));
        OK(device->CreateRenderTargetView(back, nullptr, &view));
        for (int i = 0; i < 6; i++) {
            float color[] = {i / 6.f, 1, 0, 1};
            context->ClearRenderTargetView(view, color);
            OK(chain->Present(i % 2, 0));
        }
        if (samples == 1) {
            float color[] = {1, 1, 1, 1};
            context->ClearRenderTargetView(view, color);
            PIXEL(look(back), 9, 9, 255, 255, 255, 255);
        }
        view = {};
        back = {};
        if (!round) {
            SetWindowPos(window, nullptr, 0, 0, 240, 160, SWP_NOMOVE | SWP_NOZORDER);
            OK(chain->ResizeBuffers(0, 200, 100, DXGI_FORMAT_UNKNOWN, 0));
        }
    }
    OK(chain->SetFullscreenState(TRUE, nullptr));
    OK(chain->Present(0, 0));
    BOOL whole = FALSE;
    OK(chain->GetFullscreenState(&whole, nullptr));
    CHECK(whole);
    OK(chain->SetFullscreenState(FALSE, nullptr));
    chain = {};
    DestroyWindow(window);
}

TEST(shown_the_old_way) { present(DXGI_SWAP_EFFECT_DISCARD, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 1); }
TEST(shown_the_new_way) { present(DXGI_SWAP_EFFECT_FLIP_DISCARD, 2, DXGI_FORMAT_B8G8R8A8_UNORM, 1); }
TEST(shown_brighter) { present(DXGI_SWAP_EFFECT_DISCARD, 1, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 1); }
TEST(shown_from_samples) { present(DXGI_SWAP_EFFECT_DISCARD, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 4); }

// A game that is quicker than the chip: it is held back, but the chip never waits for it.
static void inTime(bool shown) {
    HWND window = makeWindow(320, 200);
    DXGI_SWAP_CHAIN_DESC d = plainChain(window, 320, 200);
    P<IDXGISwapChain> chain;
    OK(makeChain(d, &chain));
    if (!shown) DestroyWindow(window);
    auto work = computeShader(R"(
        RWStructuredBuffer<uint> o : register(u0);
        [numthreads(64, 1, 1)] void cs(uint3 id : SV_DispatchThreadID) {
            uint x = id.x + 1;
            for (uint i = 0; i < 700; i++) x = x * 1664525 + (x >> 7) + i;
            o[id.x] = x;
        })");
    std::vector<uint32_t> zeros(65536);
    auto out = buffer(zeros, D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED);
    P<ID3D11UnorderedAccessView> view;
    OK(device->CreateUnorderedAccessView(out, nullptr, &view));
    ID3D11UnorderedAccessView* views[] = {view};
    LARGE_INTEGER second, from, to;
    QueryPerformanceFrequency(&second);
    D3D11_QUERY_DESC q = {D3D11_QUERY_EVENT, 0};
    P<ID3D11Query> drawn[2];
    for (auto& query : drawn) OK(device->CreateQuery(&q, &query));
    double times[6] = {}, behind = 1000;
    for (double& time : times) {
        QueryPerformanceCounter(&from);
        for (int i = 0; i < 40; i++) {
            context->CSSetShader(work, nullptr, 0);
            context->CSSetUnorderedAccessViews(0, 1, views, nullptr);
            context->Dispatch(1024, 1, 1);
            context->End(drawn[i % 2]);
            OK(chain->Present(0, 0));
        }
        QueryPerformanceCounter(&to);
        time = double(to.QuadPart - from.QuadPart) * 1000 / double(second.QuadPart) / 40;
        // The game would now begin the next frame: the one before the last should be all but drawn.
        while (context->GetData(drawn[0], nullptr, 0, 0) == S_FALSE) Sleep(0);
        QueryPerformanceCounter(&from);
        const double early = double(from.QuadPart - to.QuadPart) * 1000 / double(second.QuadPart);
        printf("info: a frame took %.1f ms, the next began %.1f ms early\n", time, early);
        // How far to hold back is found out only in the first round. And whatever else runs on this
        // machine makes frames late, after which less is held back for a while: the best round counts.
        if (&time != times) behind = std::min(behind, early / time);
    }
    CHECK(times[5] < times[0] * 1.4 + 3);
    if (!shown) CHECK(behind < 0.7);
    context->ClearState();
    chain = {};
    if (shown) DestroyWindow(window);
}

TEST(shown_in_time) {
    inTime(true);
    // With its window gone nothing is shown, and only the chip is waited for.
    inTime(false);
}

// What the library writes down about this program, as the app reads it.
// How long to wait for them: the storage they are written to may be busy for seconds.
static constexpr ULONGLONG FIGURES = 30000;
static std::string figures() {
    std::string text;
    const char* folder = getenv("GAMEDECK_PACE");
    FILE* file = folder ? fopen((std::string(folder) + "\\" + std::to_string(GetCurrentProcessId())).c_str(), "rb") : nullptr;
    if (!file) return text;
    char part[1024];
    while (size_t read = fread(part, 1, sizeof part, file)) text.append(part, read);
    fclose(file);
    return text;
}
static double figure(const std::string& text, const char* name) {
    size_t at = text.find(" " + std::string(name) + " ");
    return at == std::string::npos ? -1 : atof(text.c_str() + at + strlen(name) + 2);
}

// The figures of a game: each pass of a frame with its time, and no frame is as long as the time
// for which the whole game was stopped.
TEST(shown_and_measured) {
    if (!getenv("GAMEDECK_PACE")) return void(printf("info: nobody reads the figures here\n"));
    HWND window = makeWindow(320, 200);
    DXGI_SWAP_CHAIN_DESC d = plainChain(window, 320, 200);
    P<IDXGISwapChain> chain;
    OK(makeChain(d, &chain));
    P<ID3D11Texture2D> back;
    P<ID3D11RenderTargetView> view;
    OK(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)));
    OK(device->CreateRenderTargetView(back, nullptr, &view));
    auto vs = vertexShader("float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 2 ? 3 : -1, i == 1 ? 3 : -1, 0, 1); }");
    auto ps = pixelShader("float4 ps() : SV_Target { return float4(0, 1, 0, 1); }");
    auto frame = [&] {
        ID3D11RenderTargetView* views[] = {view};
        float black[4] = {};
        D3D11_VIEWPORT v = {0, 0, 320, 200, 0, 1};
        context->ClearRenderTargetView(view, black);
        context->OMSetRenderTargets(1, views, nullptr);
        context->RSSetViewports(1, &v);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs, nullptr, 0);
        context->PSSetShader(ps, nullptr, 0);
        for (int i = 0; i < 7; i++) context->Draw(3, 0);
        CHECK(SUCCEEDED(chain->Present(0, 0)));
        Sleep(5);
    };
    // Once it is plain that every frame begins with a clear, all of it is drawn into the screen's own picture.
    std::string text;
    const char* pass = "8-cleared-shown:none:7:";
    // And the draws of it one by one, a little later.
    std::string draws;
    for (ULONGLONG until = GetTickCount64() + FIGURES; GetTickCount64() < until && (text.find(pass) == std::string::npos || draws.empty());) {
        for (int i = 0; i < 40; i++) frame();
        const std::string now = figures();
        if (now.find(pass) != std::string::npos) text = now;
        if (const size_t at = now.find(" dearest "); at != std::string::npos) draws = now.substr(at + 9);
    }
    printf("info: the dearest draws: %s\n", draws.c_str());
    int nth = 0, corners = 0, pixels = 0, instructions = -1, looks = -1;
    CHECK(sscanf(draws.c_str(), "320x200:7,%d:%d:%d:%d:%d:over:none:0x0:", &nth, &corners, &pixels, &instructions, &looks) == 5);
    CHECK(nth == 1);
    CHECK(corners == 3);
    CHECK(pixels >= 64000 && pixels < 80000);
    CHECK(instructions == 0 && looks == 0);
    printf("info: %s\n", text.c_str());
    CHECK(text.find(" sampled outside:") != std::string::npos);
    CHECK(text.find(",320x200:") != std::string::npos);
    CHECK(text.find(pass) != std::string::npos);
    CHECK(figure(text, "drawn") > 0);

    // Another program stops this one for a while, as Android does with a game out of sight.
    char self[MAX_PATH];
    GetModuleFileNameA(nullptr, self, sizeof self);
    SetEnvironmentVariableA("GAMEDECK_TEST_STOP", std::to_string(GetCurrentProcessId()).c_str());
    STARTUPINFOA start = {};
    start.cb = sizeof start;
    PROCESS_INFORMATION other = {};
    const bool started = CreateProcessA(self, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &other);
    SetEnvironmentVariableA("GAMEDECK_TEST_STOP", nullptr);
    CHECK(started);
    if (!started) return;
    ULONGLONG last = GetTickCount64(), longest = 0;
    for (ULONGLONG until = last + 20000; last < until && longest < 1200;) {
        frame();
        const ULONGLONG now = GetTickCount64();
        longest = std::max(longest, now - last);
        last = now;
    }
    // The figures of the time in which it happened.
    const std::string before = figures();
    for (int i = 0; i < 600 && figures() == before; i++) frame();
    text = figures();
    printf("info: stopped for %llu ms: %s\ninfo: then %s\n", static_cast<unsigned long long>(longest), before.c_str(), text.c_str());
    CHECK(longest >= 1200);
    // The chip's speed is measured too, but where many programs share a processor not every try is of use.
    for (ULONGLONG end = GetTickCount64() + 10000; GetTickCount64() < end && figure(text, "speed") <= 0; text = figures()) frame();
    printf("info: the chip runs at %.0f of 100\n", figure(text, "speed"));
    CHECK(figure(text, "speed") > 0 && figure(text, "speed") <= 100);
    for (auto& t : {before, text}) CHECK(figure(t, "longest") >= 0 && figure(t, "longest") < 1.2e6);
    CloseHandle(other.hThread);
    CloseHandle(other.hProcess);
    context->ClearState();
    chain = {};
    DestroyWindow(window);
}

// A game that asks in each frame about something it ended in the one before: that is on its way, so the
// frame stays in one piece. Only what was ended just now has to be sent off for an answer to come.
TEST(shown_while_asking) {
    HWND window = makeWindow(320, 200);
    DXGI_SWAP_CHAIN_DESC d = plainChain(window, 320, 200);
    P<IDXGISwapChain> chain;
    OK(makeChain(d, &chain));
    P<ID3D11Texture2D> back;
    P<ID3D11RenderTargetView> view;
    OK(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)));
    OK(device->CreateRenderTargetView(back, nullptr, &view));
    D3D11_QUERY_DESC q = {D3D11_QUERY_EVENT, 0};
    P<ID3D11Query> ended[4], now;
    for (auto& query : ended) OK(device->CreateQuery(&q, &query));
    OK(device->CreateQuery(&q, &now));
    auto vs = vertexShader("float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0.5, 1); }");
    auto ps = pixelShader("float4 ps() : SV_Target { return float4(0, 1, 0, 1); }");
    auto draw = [&] {
        ID3D11RenderTargetView* views[] = {view};
        D3D11_VIEWPORT all = {0, 0, 320, 200, 0, 1};
        context->OMSetRenderTargets(1, views, nullptr);
        context->RSSetViewports(1, &all);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs, nullptr, 0);
        context->PSSetShader(ps, nullptr, 0);
        context->Draw(3, 0);
    };
    uint32_t frames = 0, answers = 0;
    auto frame = [&] {
        draw();
        if (frames) CHECK(context->GetData(ended[(frames - 1) % 4], nullptr, 0, 0) != DXGI_ERROR_INVALID_CALL);
        // Ended in this very frame: whoever only looks has nothing cut in two either.
        context->End(now);
        context->GetData(now, nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        draw();
        context->End(ended[frames % 4]);
        CHECK(SUCCEEDED(chain->Present(0, 0)));
        frames++;
        answers += frames >= 4 && context->GetData(ended[frames % 4], nullptr, 0, 0) == S_OK;
    };
    if (getenv("GAMEDECK_PACE")) {
        std::string text = figures();
        // The first figures may be of what was drawn before, and even those may be on their way to the storage yet.
        for (int part = 0; part < 3; part++) {
            const std::string before = text;
            for (ULONGLONG until = GetTickCount64() + FIGURES; GetTickCount64() < until && ((text = figures()).empty() || text == before);) frame();
        }
        printf("info: %s\n", text.c_str());
        CHECK(figure(text, "frames") > 0 && figure(text, "questions") == 0 && figure(text, "wished") == 0);
    } else {
        for (int i = 0; i < 40; i++) frame();
    }
    CHECK(answers > 0);
    // And without another frame both ways of asking come to an end.
    for (UINT flags : {0u, UINT(D3D11_ASYNC_GETDATA_DONOTFLUSH)}) {
        draw();
        context->End(now);
        HRESULT hr = S_FALSE;
        for (ULONGLONG until = GetTickCount64() + 10000; GetTickCount64() < until && (hr = context->GetData(now, nullptr, 0, flags)) == S_FALSE;) Sleep(0);
        CHECK(hr == S_OK);
    }
    context->ClearState();
    chain = {};
    DestroyWindow(window);
}

// A frame as games make them: samples whose mean is all that is looked at, depth beside it, constants
// that change in the middle of a pass, and depth on the screen that has no part in anything.
TEST(shown_in_few_passes) {
    HWND window = makeWindow(320, 200);
    DXGI_SWAP_CHAIN_DESC d = plainChain(window, 320, 200);
    P<IDXGISwapChain> chain;
    OK(makeChain(d, &chain));
    P<ID3D11Texture2D> back, deep, small;
    P<ID3D11RenderTargetView> view;
    P<ID3D11DepthStencilView> depth, smallDepth;
    OK(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)));
    OK(device->CreateRenderTargetView(back, nullptr, &view));
    D3D11_TEXTURE2D_DESC z = {320, 200, 1, 1, DXGI_FORMAT_D24_UNORM_S8_UINT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
    OK(device->CreateTexture2D(&z, nullptr, &deep));
    OK(device->CreateDepthStencilView(deep, nullptr, &depth));
    z.Width = z.Height = 64;
    z.SampleDesc.Count = 4;
    OK(device->CreateTexture2D(&z, nullptr, &small));
    OK(device->CreateDepthStencilView(small, nullptr, &smallDepth));
    auto many = target(64, 64, DXGI_FORMAT_R8G8B8A8_UNORM, 4), mean = target(64, 64);
    D3D11_DEPTH_STENCIL_DESC off = {};
    P<ID3D11DepthStencilState> flat;
    OK(device->CreateDepthStencilState(&off, &flat));
    auto vs = vertexShader("float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0.5, 1); }");
    auto plain = pixelShader("cbuffer C : register(b0) { float4 c; } float4 ps() : SV_Target { return c; }");
    auto both = pixelShader("cbuffer C : register(b0) { float4 c; } Texture2D t : register(t0); float4 ps(float4 p : SV_Position) : SV_Target { return t.Load(int3(9, 9, 0)) + c; }");
    const float green[4] = {0, 1, 0, 1}, blue[4] = {0, 0, 1, 0}, black[4] = {};
    auto a = buffer(green, 16, D3D11_BIND_CONSTANT_BUFFER), b = buffer(blue, 16, D3D11_BIND_CONSTANT_BUFFER);
    auto put = [&](ID3D11Buffer* c) { context->PSSetConstantBuffers(0, 1, &c); };
    auto frame = [&] {
        context->VSSetShader(vs, nullptr, 0);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        clear(many, 1, 0, 0, 1);
        context->ClearDepthStencilView(smallDepth, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0);
        context->OMSetDepthStencilState(nullptr, 0);
        drawInto(many, smallDepth);
        context->PSSetShader(plain, nullptr, 0);
        context->UpdateSubresource(a, 0, nullptr, green, 0, 0);
        put(a);
        context->Draw(3, 0);
        ID3D11RenderTargetView* views[] = {view};
        context->ClearRenderTargetView(view, black);
        context->OMSetRenderTargets(1, views, depth);
        context->OMSetDepthStencilState(flat, 0);
        context->ResolveSubresource(mean.texture, 0, many.texture, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        D3D11_VIEWPORT whole = {0, 0, 320, 200, 0, 1};
        context->RSSetViewports(1, &whole);
        context->PSSetShader(both, nullptr, 0);
        ID3D11ShaderResourceView* reads[] = {mean.read};
        context->PSSetShaderResources(0, 1, reads);
        put(b);
        context->Draw(3, 0);
        // The chip has already drawn with this one, but not in this pass.
        const float red[4] = {1, 0, 0, 0};
        context->UpdateSubresource(a, 0, nullptr, red, 0, 0);
        put(a);
        D3D11_VIEWPORT half = {0, 0, 160, 200, 0, 1};
        context->RSSetViewports(1, &half);
        context->Draw(3, 0);
        reads[0] = nullptr;
        context->PSSetShaderResources(0, 1, reads);
    };
    auto right = [&](const Picture& p) {
        PIXEL(p, 10, 10, 255, 255, 0, 255);
        PIXEL(p, 300, 10, 0, 255, 255, 255);
    };
    frame();
    right(look(back));
    std::string text;
    const char *first = "64x64x4:rgba8-cleared-dropped:", *deepToo = "s8-cleared-dropped!:1:", *second = "8-cleared-shown:none:2:";
    const bool read = getenv("GAMEDECK_PACE");
    ULONGLONG until = GetTickCount64() + FIGURES;
    for (int i = 0; i < 160 || (read && GetTickCount64() < until && text.find(second) == std::string::npos); i++) {
        frame();
        CHECK(SUCCEEDED(chain->Present(0, 0)));
        if (i > 160) Sleep(5);
        if (i % 40 == 39 && read) text = figures();
    }
    if (read) {
        printf("info: %s\n", text.c_str());
        // Neither the samples nor their depth leave the chip, and the screen is drawn in one go.
        CHECK(text.find(first) != std::string::npos);
        CHECK(text.find(deepToo) != std::string::npos);
        CHECK(text.find(second) != std::string::npos);
    }
    frame();
    right(look(back));

    // A game that all of a sudden does look at what a frame left behind gets it from the next one on. The
    // first of these still belongs to the frame above.
    for (int i = 0; i < 5; i++) {
        drawInto(many, smallDepth);
        context->OMSetDepthStencilState(nullptr, 0);
        context->PSSetShader(plain, nullptr, 0);
        if (i == 2) {
            clear(many, 0, 0, 0, 1);
            context->ClearDepthStencilView(smallDepth, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.25f, 0);
        }
        // What is there now lies in front of this.
        if (i != 2) context->Draw(3, 0);
        CHECK(SUCCEEDED(chain->Present(0, 0)));
    }
    context->ResolveSubresource(mean.texture, 0, many.texture, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    PIXEL(look(mean.texture), 30, 30, 0, 0, 0, 255);
    context->ClearState();
    chain = {};
    DestroyWindow(window);
}

// A chip that cannot keep up gets less to do: what a game draws as large as the screen and looks at later
// is drawn smaller. The game must not notice, and what it draws onto the screen itself stays as it is.
// A device of its own is told to do so at once.
struct Smaller {
    explicit Smaller(const char* level) {
        SetEnvironmentVariableA("GAMEDECK_TEST_LEVEL", level);
        const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &own, nullptr, &ownContext);
        SetEnvironmentVariableA("GAMEDECK_TEST_LEVEL", nullptr);
        if (FAILED(hr)) FAIL("no device: %08lx", static_cast<unsigned long>(hr));
        device = own;
        context = ownContext;
        window = makeWindow(320, 200);
        DXGI_SWAP_CHAIN_DESC d = plainChain(window, 320, 200);
        if (FAILED(makeChain(d, &chain)) || FAILED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back.texture))) ||
            FAILED(device->CreateRenderTargetView(back.texture, nullptr, &back.view)))
            FAIL("no picture to draw into");
        vs = vertexShader("float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0.5, 1); }");
        behind = vertexShader("float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0.75, 1); }");
        // Where it is on the screen is all these know. Every other pixel of a corner is white.
        scene = pixelShader(R"(float4 ps(float4 p : SV_Position) : SV_Target {
            int2 i = p.xy;
            if (i.x >= 20 && i.x < 60 && i.y >= 140) return (i.x + i.y) & 1 ? float4(1, 1, 1, 1) : float4(0, 0, 0, 1);
            return p.x < 160 ? float4(1, 0, 0, 1) : float4(0, 1, 0, 1); })");
        paint = pixelShader("cbuffer C : register(b0) { float4 c; } float4 ps() : SV_Target { return c; }");
        color = buffer(nullptr, 16, D3D11_BIND_CONSTANT_BUFFER);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs, nullptr, 0);
        D3D11_RASTERIZER_DESC r = {D3D11_FILL_SOLID, D3D11_CULL_NONE};
        r.DepthClipEnable = r.ScissorEnable = TRUE;
        if (FAILED(device->CreateRasterizerState(&r, &cut))) FAIL("no scissors");
    }
    ~Smaller() {
        context->ClearState();
        context->Flush();
        chain = {};
        DestroyWindow(window);
        device = before;
        context = contextBefore;
    }
    void draw(ID3D11PixelShader* ps, std::vector<ID3D11ShaderResourceView*> reads = {}) {
        context->PSSetShader(ps, nullptr, 0);
        context->PSSetShaderResources(0, UINT(reads.size()), reads.data());
        context->Draw(3, 0);
        std::fill(reads.begin(), reads.end(), nullptr);
        context->PSSetShaderResources(0, UINT(reads.size()), reads.data());
    }
    void part(float r, float g, float b, D3D11_RECT where) {
        const float c[4] = {r, g, b, 1};
        context->UpdateSubresource(color, 0, nullptr, c, 0, 0);
        ID3D11Buffer* b0 = color;
        context->PSSetConstantBuffers(0, 1, &b0);
        context->RSSetState(cut);
        context->RSSetScissorRects(1, &where);
        draw(paint);
        context->RSSetState(nullptr);
    }
    // Whether the corner has every pixel the game drew there.
    static bool sharp(const Picture& p) {
        for (UINT x = 30; x < 50; x++)
            if (((p.at<uint32_t>(x, 170) & 255) > 128) != (x & 1)) return false;
        return true;
    }

    ID3D11Device* const before = device;
    ID3D11DeviceContext* const contextBefore = context;
    P<ID3D11Device> own;
    P<ID3D11DeviceContext> ownContext;
    HWND window;
    P<IDXGISwapChain> chain;
    Target back;
    P<ID3D11VertexShader> vs, behind;
    P<ID3D11PixelShader> scene, paint;
    P<ID3D11Buffer> color;
    P<ID3D11RasterizerState> cut;
};
static P<ID3D11Texture2D> depthOf(UINT samples, ID3D11DepthStencilView** view, ID3D11ShaderResourceView** read = nullptr) {
    D3D11_TEXTURE2D_DESC z = {320, 200, 1, 1, DXGI_FORMAT_R24G8_TYPELESS, {samples, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    P<ID3D11Texture2D> t;
    D3D11_DEPTH_STENCIL_VIEW_DESC d = {DXGI_FORMAT_D24_UNORM_S8_UINT, samples > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D};
    D3D11_SHADER_RESOURCE_VIEW_DESC s = {};
    s.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    s.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    s.Texture2D.MipLevels = 1;
    if (FAILED(device->CreateTexture2D(&z, nullptr, &t)) || FAILED(device->CreateDepthStencilView(t, &d, view)) || (read && FAILED(device->CreateShaderResourceView(t, &s, read))))
        FAIL("no depth");
    return t;
}

TEST(shown_smaller) {
    Smaller s("4");
    auto world = target(320, 200), grabbed = target(320, 200), after = target(320, 200, DXGI_FORMAT_R16G16B16A16_FLOAT), half = target(160, 100);
    P<ID3D11DepthStencilView> depth;
    P<ID3D11ShaderResourceView> depthRead;
    auto deep = depthOf(1, &depth, &depthRead);
    D3D11_DEPTH_STENCIL_DESC on = {TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS_EQUAL}, off = {};
    P<ID3D11DepthStencilState> tested, flat;
    OK(device->CreateDepthStencilState(&on, &tested));
    OK(device->CreateDepthStencilState(&off, &flat));
    P<ID3D11SamplerState> smooth;
    D3D11_SAMPLER_DESC how = {D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP};
    how.MaxLOD = 100;
    OK(device->CreateSamplerState(&how, &smooth));
    auto halved = pixelShader(R"(Texture2D t : register(t0); Texture2D<float> z : register(t1); float4 ps(float4 p : SV_Position) : SV_Target {
        uint w, h;
        t.GetDimensions(w, h);
        float4 c = t.Load(int3(p.xy, 0));
        if (w != 320 || h != 200 || abs(z.Load(int3(p.xy, 0)) - 0.5) > 0.01) return float4(1, 0, 1, 1);
        return float4(c.rgb * 0.5, 1); })");
    auto everyOther = pixelShader("Texture2D t : register(t0); float4 ps(float4 p : SV_Position) : SV_Target { return t.Load(int3(p.xy * 2, 0)); }");
    auto shown = pixelShader(R"(Texture2D t : register(t0); SamplerState s : register(s0); float4 ps(float4 p : SV_Position) : SV_Target {
        int2 i = p.xy;
        if (i.x >= 20 && i.x < 60 && i.y >= 140) return (i.x + i.y) & 1 ? float4(1, 1, 1, 1) : float4(0, 0, 0, 1);
        return t.Sample(s, p.xy / float2(320, 200)); })");
    P<ID3D11Query> seen;
    D3D11_QUERY_DESC count = {D3D11_QUERY_OCCLUSION, 0};
    OK(device->CreateQuery(&count, &seen));
    P<ID3D11DeviceContext1> more;
    OK(context->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&more)));
    ID3D11SamplerState* samplers[] = {smooth};
    context->PSSetSamplers(0, 1, samplers);
    bool meddles = false;
    auto frame = [&] {
        clear(world, 0, 0, 0, 1);
        context->ClearDepthStencilView(depth, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0);
        drawInto(world, depth);
        context->OMSetDepthStencilState(tested, 0);
        context->Begin(seen);
        s.draw(s.scene);
        context->End(seen);
        s.part(0, 0, 1, {200, 40, 260, 80});
        // Hidden by what is there.
        context->VSSetShader(s.behind, nullptr, 0);
        s.part(1, 1, 0, {0, 0, 320, 200});
        context->VSSetShader(s.vs, nullptr, 0);
        const float white[4] = {1, 1, 1, 1};
        const D3D11_RECT box = {100, 100, 140, 130};
        more->ClearView(world.view, white, &box, 1);
        if (meddles) {
            const std::vector<uint32_t> cyan(16, 0xFFFFFF00);
            const D3D11_BOX where = {8, 8, 0, 12, 12, 1};
            context->UpdateSubresource(world.texture, 0, &where, cyan.data(), 16, 0);
            s.part(1, 1, 1, {300, 180, 310, 190});
        }
        context->CopyResource(grabbed.texture, world.texture);
        context->OMSetDepthStencilState(flat, 0);
        drawInto(after);
        s.draw(halved, {grabbed.read, depthRead});
        drawInto(half);
        s.draw(everyOther, {after.read});
        clear(s.back, 0, 0, 0, 1);
        drawInto(s.back);
        s.draw(shown, {after.read});
        s.part(0, 0, 1, {300, 20, 310, 30});
    };
    auto right = [&] {
        for (auto& t : {world, grabbed}) {
            auto p = look(t.texture);
            PIXEL(p, 80, 60, 255, 0, 0, 255);
            PIXEL(p, 180, 60, 0, 255, 0, 255);
            PIXEL(p, 230, 60, 0, 0, 255, 255);
            PIXEL(p, 270, 60, 0, 255, 0, 255);
            PIXEL(p, 120, 115, 255, 255, 255, 255);
            PIXEL(p, 90, 115, 255, 0, 0, 255);
        }
        PIXEL(look(half.texture), 40, 30, 128, 0, 0, 255, 1);
        PIXEL(look(half.texture), 115, 30, 0, 0, 128, 255, 1);
        auto p = look(s.back.texture);
        PIXEL(p, 80, 60, 128, 0, 0, 255, 1);
        PIXEL(p, 180, 60, 0, 128, 0, 255, 1);
        PIXEL(p, 230, 60, 0, 0, 128, 255, 1);
        PIXEL(p, 120, 115, 128, 128, 128, 255, 1);
        PIXEL(p, 305, 25, 0, 0, 255, 255);
        CHECK(Smaller::sharp(p));
        UINT64 pixels = 0;
        while (context->GetData(seen, &pixels, sizeof pixels, 0) == S_FALSE) Sleep(1);
        CHECK(pixels > 60000 && pixels < 68000);
    };
    frame();
    right();
    CHECK(Smaller::sharp(look(world.texture)));
    // It begins once all of this has been drawn for a while.
    auto until = [&](bool sharp) {
        for (ULONGLONG end = GetTickCount64() + 10000; GetTickCount64() < end;) {
            for (int i = 0; i < 20; i++) {
                frame();
                CHECK(SUCCEEDED(s.chain->Present(0, 0)));
                Sleep(4);
            }
            frame();
            if (Smaller::sharp(look(world.texture)) == sharp) return true;
        }
        return false;
    };
    CHECK(until(false));
    right();
    frame();
    right();
    // Now the game changes some of it by itself, each time. That is no good in another size.
    meddles = true;
    frame();
    PIXEL(look(world.texture), 10, 10, 0, 255, 255, 255);
    CHECK(until(true));
    right();
    PIXEL(look(world.texture), 10, 10, 0, 255, 255, 255);
}

// What a game draws over its finished scene, as text is, stays as sharp as it was drawn, however small the
// scene is: pixel for pixel what it is without any of this, and in every single frame. The frame is made as
// games make them: a scene, its glow laid over it, a picture a little smaller than the screen, two more
// effects, text, some of which looks whether anything is in front of it, and at last all of it on the screen.
TEST(shown_text_sharp) {
    Picture large;
    for (const char* level : {"0", "1", "2"}) {
        Smaller s(level);
        auto world = target(320, 200), other = target(320, 200), grabbed = target(320, 200), middle = target(314, 196), glow = target(80, 50), glow2 = target(80, 50);
        P<ID3D11DepthStencilView> depth;
        auto deep = depthOf(1, &depth);
        D3D11_DEPTH_STENCIL_DESC on = {TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS_EQUAL}, asks = {TRUE, D3D11_DEPTH_WRITE_MASK_ZERO, D3D11_COMPARISON_LESS_EQUAL}, off = {};
        P<ID3D11DepthStencilState> tested, asked, flat;
        OK(device->CreateDepthStencilState(&on, &tested));
        OK(device->CreateDepthStencilState(&asks, &asked));
        OK(device->CreateDepthStencilState(&off, &flat));
        P<ID3D11SamplerState> smooth;
        D3D11_SAMPLER_DESC how = {D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP};
        how.MaxLOD = 100;
        OK(device->CreateSamplerState(&how, &smooth));
        P<ID3D11BlendState> added;
        D3D11_BLEND_DESC add = {};
        add.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 15};
        OK(device->CreateBlendState(&add, &added));
        auto wide = vertexShader(R"(void vs(uint i : SV_VertexID, out float4 p : SV_Position, out float2 at : TEXCOORD) {
            at = float2(i == 1 ? 2 : 0, i == 2 ? 2 : 0);
            p = float4(at.x * 2 - 1, 1 - at.y * 2, 0, 1); })");
        auto copied = pixelShader("Texture2D t : register(t0); SamplerState s : register(s0); float4 ps(float4 p : SV_Position, float2 at : TEXCOORD) : SV_Target { return t.Sample(s, at); }");
        auto dimmed = pixelShader("Texture2D t : register(t0); SamplerState s : register(s0); float4 ps(float4 p : SV_Position, float2 at : TEXCOORD) : SV_Target { return t.Sample(s, at) * 0.1; }");
        auto lines = pixelShader("float4 ps(float4 p : SV_Position) : SV_Target { int2 i = p.xy; return (i.x + i.y) & 1 ? float4(1, 1, 1, 1) : float4(0, 0, 0, 1); }");
        ID3D11SamplerState* samplers[] = {smooth};
        context->PSSetSamplers(0, 1, samplers);
        auto effect = [&](const Target& to, const Target& from, ID3D11PixelShader* ps) {
            drawInto(to);
            context->VSSetShader(wide, nullptr, 0);
            s.draw(ps, {from.read});
            context->VSSetShader(s.vs, nullptr, 0);
        };
        bool text = true, asking = true;
        auto frame = [&] {
            context->OMSetDepthStencilState(tested, 0);
            clear(world, 0, 0, 0, 1);
            context->ClearDepthStencilView(depth, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0);
            drawInto(world, depth);
            s.draw(s.scene);
            for (LONG i = 0; i < 12; i++) s.part(0, 0, 1, {200 + i * 8, 40, 204 + i * 8, 80});
            context->CopyResource(grabbed.texture, world.texture);
            effect(glow, world, dimmed);
            effect(glow2, glow, copied);
            context->OMSetBlendState(added, nullptr, ~0u);
            effect(world, glow2, copied);
            context->OMSetBlendState(nullptr, nullptr, ~0u);
            effect(middle, world, copied);
            // With a narrow border around it.
            drawInto(other);
            const D3D11_VIEWPORT within = {3, 2, 314, 196, 0, 1};
            context->RSSetViewports(1, &within);
            context->VSSetShader(wide, nullptr, 0);
            s.draw(copied, {middle.read});
            context->VSSetShader(s.vs, nullptr, 0);
            effect(world, other, copied);
            if (text) {
                // Depth is there but has no part in it at first.
                drawInto(world, depth);
                context->OMSetDepthStencilState(flat, 0);
                const D3D11_RECT box = {20, 140, 60, 190};
                context->RSSetState(s.cut);
                context->RSSetScissorRects(1, &box);
                s.draw(lines);
                context->RSSetState(nullptr);
                for (LONG i = 0; i < 4; i++) s.part(1, 1, 1, {200 + i * 3, 150, 201 + i * 3, 190});
                if (asking) {
                    context->OMSetDepthStencilState(asked, 0);
                    s.part(1, 0, 1, {240, 150, 241, 190});
                    context->VSSetShader(s.behind, nullptr, 0);
                    s.part(1, 1, 1, {100, 150, 120, 170});
                    context->VSSetShader(s.vs, nullptr, 0);
                }
            }
            context->OMSetDepthStencilState(flat, 0);
            effect(s.back, world, copied);
        };
        int wrong = 0, frames = 0;
        auto show = [&] {
            const Picture p = look(s.back.texture);
            if (!large.width) large = p;
            if (text && asking) {
                int others = 0;
                auto same = [&](UINT left, UINT top, UINT right, UINT bottom) {
                    for (UINT y = top; y < bottom; y++)
                        for (UINT x = left; x < right; x++)
                            for (UINT c = 0; c < 4; c++) others += std::abs(int(p.at<uint8_t>(x * 4 + c, y) - large.at<uint8_t>(x * 4 + c, y))) > 1;
                };
                same(20, 140, 60, 190);
                same(196, 148, 250, 192);
                same(100, 150, 120, 170);
                if (others && !wrong++) printf("info: at level %s in frame %d %d numbers are others\n", level, frames, others);
            }
            CHECK(SUCCEEDED(s.chain->Present(0, 0)));
            frames++;
            Sleep(3);
        };
        bool small = false;
        for (ULONGLONG end = GetTickCount64() + (*level == '0' ? 100 : 10000); GetTickCount64() < end && !small;) {
            frame();
            show();
            frame();
            small = !Smaller::sharp(look(grabbed.texture));
            show();
        }
        CHECK(small == (*level != '0'));
        // Text that was gone is sharp again at once.
        for (int i = 0; i < 60; i++) {
            text = i < 20 || i >= 40;
            frame();
            show();
        }
        PIXEL(look(grabbed.texture), 80, 60, 255, 0, 0, 255);
        PIXEL(look(grabbed.texture), 180, 60, 0, 255, 0, 255);
        CHECK(wrong == 0);
        if (*level != '2' || !getenv("GAMEDECK_PACE")) continue;
        // None of this has to be made large on the way: the texture unit does it where it is looked at.
        asking = false;
        bool without = false;
        std::string told;
        for (ULONGLONG end = GetTickCount64() + 10000; GetTickCount64() < end && !without;) {
            for (int i = 0; i < 20; i++) frame(), show();
            told = figures();
            without = told.find(",230x144:") != std::string::npos && told.find(":larger:") == std::string::npos;
        }
        printf("info: %s\n", told.c_str());
        CHECK(without);
    }
}
// The last effect before the text is dear: it is drawn small, what it made is made large, and the text is sharp.
static void sharpAfterDear(bool haze) {
    Smaller s("2");
    auto world = target(320, 200), done = target(320, 200), grabbed = target(320, 200);
    P<ID3D11SamplerState> smooth;
    D3D11_SAMPLER_DESC how = {D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP};
    how.MaxLOD = 100;
    OK(device->CreateSamplerState(&how, &smooth));
    auto wide = vertexShader(R"(void vs(uint i : SV_VertexID, out float4 p : SV_Position, out float2 at : TEXCOORD) {
        at = float2(i == 1 ? 2 : 0, i == 2 ? 2 : 0);
        p = float4(at.x * 2 - 1, 1 - at.y * 2, 0, 1); })");
    // It draws fine lines of its own, by which its size is seen.
    auto dear = pixelShader(R"(Texture2D t : register(t0); SamplerState s : register(s0);
        float4 ps(float4 p : SV_Position, float2 at : TEXCOORD) : SV_Target {
            float4 all = 0;
            [unroll] for (int k = 0; k < 8; k++) all += t.Sample(s, at + float2(k - 3.5, 0) / 3200);
            int2 i = p.xy;
            if (i.x >= 20 && i.x < 60 && i.y >= 140) return (i.x + i.y) & 1 ? float4(1, 1, 1, 1) : float4(0, 0, 0, 1);
            return all / 8; })");
    auto copied = pixelShader("Texture2D t : register(t0); SamplerState s : register(s0); float4 ps(float4 p : SV_Position, float2 at : TEXCOORD) : SV_Target { return t.Sample(s, at); }");
    ID3D11SamplerState* samplers[] = {smooth};
    context->PSSetSamplers(0, 1, samplers);
    D3D11_BLEND_DESC lay = {};
    lay.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, 15};
    P<ID3D11BlendState> laid;
    OK(device->CreateBlendState(&lay, &laid));
    auto half = pixelShader("Texture2D t : register(t0); SamplerState s : register(s0); float4 ps(float4 p : SV_Position, float2 at : TEXCOORD) : SV_Target { return float4(t.Sample(s, at).rgb, 1) * 0.5; }");
    int wrong = 0;
    bool small = false;
    auto frame = [&] {
        clear(world, 0, 0, 0, 1);
        drawInto(world);
        s.draw(s.scene);
        for (LONG i = 0; i < 30; i++) s.part(0, 0, 1, {200 + i * 3, 40, 202 + i * 3, 80});
        if (haze) {
            // It lies over the scene, made of a copy of that, and a leaf is before it.
            context->CopyResource(grabbed.texture, world.texture);
            for (LONG i = 0; i < 30; i++) s.part(0, 1, 1, {200 + i * 3, 90, 202 + i * 3, 120});
            context->VSSetShader(wide, nullptr, 0);
            context->OMSetBlendState(laid, nullptr, ~0u);
            s.draw(half, {grabbed.read});
            context->OMSetBlendState(nullptr, nullptr, ~0u);
            context->VSSetShader(s.vs, nullptr, 0);
            s.part(1, 1, 0, {250, 60, 260, 70});
        }
        drawInto(done);
        context->VSSetShader(wide, nullptr, 0);
        s.draw(dear, {world.read});
        context->VSSetShader(s.vs, nullptr, 0);
        for (LONG i = 0; i < 6; i++) s.part(1, 1, 1, {200 + i * 3, 150, 201 + i * 3, 190});
        drawInto(s.back);
        context->VSSetShader(wide, nullptr, 0);
        s.draw(copied, {done.read});
        context->VSSetShader(s.vs, nullptr, 0);
        const Picture p = look(s.back.texture);
        small = !Smaller::sharp(p);
        for (UINT x = 200; x < 218; x++) wrong += ((p.at<uint32_t>(x, 170) & 0xff0000) == 0xff0000) != (x % 3 == 2);
        CHECK(SUCCEEDED(s.chain->Present(0, 0)));
        Sleep(3);
    };
    for (ULONGLONG end = GetTickCount64() + 10000; GetTickCount64() < end && !small;) frame();
    CHECK(small);
    for (int i = 0; i < 60; i++) {
        frame();
        CHECK(small);
    }
    if (wrong) printf("info: %d times it was not as drawn\n", wrong);
    CHECK(wrong == 0);
}
TEST(shown_text_sharp_after_dear) { sharpAfterDear(false); }
// The scene goes on behind a copy of it that haze looks at, and that is no reason for all of it to be large.
TEST(shown_text_sharp_after_haze) { sharpAfterDear(true); }
// A game that looks at its scene pixel by pixel asks for the nearest. When the scene is smaller that would make
// blocks of it, so it has to be made large smoothly all the same.
TEST(shown_smooth_from_nearest) {
    Smaller s("4");
    auto world = target(320, 200);
    P<ID3D11SamplerState> nearest;
    D3D11_SAMPLER_DESC how = {D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP};
    how.MaxLOD = 100;
    OK(device->CreateSamplerState(&how, &nearest));
    // A slope of four steps of light for each pixel, and the corner by which the size is seen.
    auto slope = pixelShader(R"(float4 ps(float4 p : SV_Position) : SV_Target {
        int2 i = p.xy;
        if (i.x >= 20 && i.x < 60 && i.y >= 140) return (i.x + i.y) & 1 ? float4(1, 1, 1, 1) : float4(0, 0, 0, 1);
        return float4(saturate((p.x - 100) * 4 / 255), 0, 0, 1); })");
    auto copied = pixelShader("Texture2D t : register(t0); SamplerState s : register(s0); float4 ps(float4 p : SV_Position) : SV_Target { return t.Sample(s, p.xy / float2(320, 200)); }");
    ID3D11SamplerState* samplers[] = {nearest};
    context->PSSetSamplers(0, 1, samplers);
    bool small = false;
    int blocks = 0;
    for (int after = 0, i = 0; i < 2000 && after < 20; i++) {
        clear(world, 0, 0, 0, 1);
        drawInto(world);
        s.draw(slope);
        for (LONG k = 0; k < 30; k++) s.part(0, 0, 1, {200 + k * 3, 40, 202 + k * 3, 80});
        drawInto(s.back);
        s.draw(copied, {world.read});
        for (LONG k = 0; k < 6; k++) s.part(1, 1, 1, {200 + k * 3, 150, 201 + k * 3, 190});
        const Picture p = look(s.back.texture);
        small = !Smaller::sharp(p);
        if (small) after++;
        for (UINT x = 110; x < 150; x++) blocks += (p.at<uint32_t>(x + 1, 100) & 255) <= (p.at<uint32_t>(x, 100) & 255);
        CHECK(SUCCEEDED(s.chain->Present(0, 0)));
        Sleep(3);
    }
    CHECK(small);
    if (blocks) printf("info: %d pixels are like the ones beside them\n", blocks);
    CHECK(blocks == 0);
}
// Nothing but one layer of light is between the scene and the text, and now and then there is none of it to be
// seen, so that it is not drawn. The text is no part of the scene for that.
TEST(shown_text_sharp_without_light) {
    Smaller s("2");
    auto world = target(320, 200), grabbed = target(320, 200);
    P<ID3D11SamplerState> smooth;
    D3D11_SAMPLER_DESC how = {D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP};
    how.MaxLOD = 100;
    OK(device->CreateSamplerState(&how, &smooth));
    P<ID3D11BlendState> added;
    D3D11_BLEND_DESC add = {};
    add.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 15};
    OK(device->CreateBlendState(&add, &added));
    auto wide = vertexShader(R"(void vs(uint i : SV_VertexID, out float4 p : SV_Position, out float2 at : TEXCOORD) {
        at = float2(i == 1 ? 2 : 0, i == 2 ? 2 : 0);
        p = float4(at.x * 2 - 1, 1 - at.y * 2, 0, 1); })");
    auto light = pixelShader("cbuffer C : register(b0) { float4 c; } Texture2D t : register(t0); SamplerState s : register(s0); float4 ps(float4 p : SV_Position, float2 at : TEXCOORD) : SV_Target { return t.Sample(s, at) * c; }");
    auto copied = pixelShader("Texture2D t : register(t0); SamplerState s : register(s0); float4 ps(float4 p : SV_Position, float2 at : TEXCOORD) : SV_Target { return t.Sample(s, at); }");
    auto lines = pixelShader("float4 ps(float4 p : SV_Position) : SV_Target { int2 i = p.xy; return (i.x + i.y) & 1 ? float4(1, 1, 1, 1) : float4(0, 0, 0, 1); }");
    ID3D11SamplerState* samplers[] = {smooth};
    context->PSSetSamplers(0, 1, samplers);
    auto numbers = buffer(nullptr, 16, D3D11_BIND_CONSTANT_BUFFER);
    int wrong = 0;
    bool small = false;
    auto frame = [&](float strength) {
        clear(world, 0, 0, 0, 1);
        drawInto(world);
        s.draw(s.scene);
        for (LONG i = 0; i < 30; i++) s.part(0, 0, 1, {200 + i * 3, 40, 202 + i * 3, 80});
        context->CopyResource(grabbed.texture, world.texture);
        const float c[4] = {strength, strength, strength, strength};
        context->UpdateSubresource(numbers, 0, nullptr, c, 0, 0);
        ID3D11Buffer* b0 = numbers;
        context->PSSetConstantBuffers(0, 1, &b0);
        context->OMSetBlendState(added, nullptr, ~0u);
        context->VSSetShader(wide, nullptr, 0);
        s.draw(light, {grabbed.read});
        context->VSSetShader(s.vs, nullptr, 0);
        context->OMSetBlendState(nullptr, nullptr, ~0u);
        const D3D11_RECT box = {20, 140, 60, 190};
        context->RSSetState(s.cut);
        context->RSSetScissorRects(1, &box);
        s.draw(lines);
        context->RSSetState(nullptr);
        for (LONG i = 0; i < 6; i++) s.part(1, 1, 1, {200 + i * 3, 150, 201 + i * 3, 190});
        drawInto(s.back);
        context->VSSetShader(wide, nullptr, 0);
        s.draw(copied, {world.read});
        context->VSSetShader(s.vs, nullptr, 0);
        const Picture p = look(s.back.texture);
        wrong += !Smaller::sharp(p);
        for (UINT x = 200; x < 218; x++) wrong += ((p.at<uint32_t>(x, 170) & 0xff0000) == 0xff0000) != (x % 3 == 2);
        CHECK(SUCCEEDED(s.chain->Present(0, 0)));
        Sleep(3);
    };
    for (ULONGLONG end = GetTickCount64() + 10000; GetTickCount64() < end && !small;) {
        frame(0.25f);
        small = !Smaller::sharp(look(grabbed.texture));
    }
    CHECK(small);
    const bool told = getenv("GAMEDECK_PACE");
    bool without = !told;
    const ULONGLONG end = GetTickCount64() + 10000;
    for (int i = 0; i < 200 || (!without && GetTickCount64() < end); i++) {
        frame(i / 10 % 2 ? 0.25f : 0);
        without = without || figure(figures(), "vain") > 0;
    }
    CHECK(!Smaller::sharp(look(grabbed.texture)));
    CHECK(without);
    if (wrong) printf("info: %d times it was not as drawn\n", wrong);
    CHECK(wrong == 0);
}

// The same as the first of these with several samples, whose mean goes to a texture, or onto the screen.
TEST(shown_smaller_of_samples) {
    Smaller s("3");
    auto many = target(320, 200, DXGI_FORMAT_R8G8B8A8_UNORM, 4), mean = target(320, 200);
    P<ID3D11DepthStencilView> depth;
    auto deep = depthOf(4, &depth);
    D3D11_DEPTH_STENCIL_DESC on = {TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS_EQUAL};
    P<ID3D11DepthStencilState> tested;
    OK(device->CreateDepthStencilState(&on, &tested));
    context->OMSetDepthStencilState(tested, 0);
    auto shown = pixelShader("Texture2D t : register(t0); float4 ps(float4 p : SV_Position) : SV_Target { return t.Load(int3(p.xy, 0)); }");
    bool onto = false;
    auto frame = [&] {
        clear(many, 0, 0, 0, 1);
        context->ClearDepthStencilView(depth, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0);
        drawInto(many, depth);
        s.draw(s.scene);
        s.part(0, 0, 1, {200, 40, 260, 80});
        if (onto) {
            context->ResolveSubresource(s.back.texture, 0, many.texture, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
            drawInto(s.back);
        } else {
            context->ResolveSubresource(mean.texture, 0, many.texture, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
            clear(s.back, 0, 0, 0, 1);
            drawInto(s.back);
            s.draw(shown, {mean.read});
        }
        s.part(1, 1, 1, {300, 20, 310, 30});
    };
    auto right = [&](ID3D11Texture2D* t) {
        auto p = look(t);
        PIXEL(p, 80, 60, 255, 0, 0, 255);
        PIXEL(p, 180, 60, 0, 255, 0, 255);
        PIXEL(p, 230, 60, 0, 0, 255, 255);
        return Smaller::sharp(p);
    };
    for (bool direct : {false, true}) {
        onto = direct;
        ID3D11Texture2D* const result = onto ? s.back.texture : mean.texture;
        bool small = false;
        for (ULONGLONG end = GetTickCount64() + 10000; GetTickCount64() < end && !small;) {
            for (int i = 0; i < 40; i++) {
                frame();
                CHECK(SUCCEEDED(s.chain->Present(0, 0)));
                Sleep(4);
            }
            frame();
            small = !right(result);
        }
        CHECK(small);
        PIXEL(look(s.back.texture), 305, 25, 255, 255, 255, 255);
        PIXEL(look(s.back.texture), 80, 60, 255, 0, 0, 255);
    }
    // All at once somebody wants the samples themselves.
    auto third = pixelShader("Texture2DMS<float4> t : register(t0); float4 ps(float4 p : SV_Position) : SV_Target { return t.Load(int2(p.xy), 2); }");
    frame();
    ID3D11ShaderResourceView* reads[] = {many.read};
    auto copy = target(320, 200, DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    context->CopyResource(copy.texture, many.texture);
    drawInto(mean);
    reads[0] = copy.read;
    s.draw(third, {reads[0]});
    right(mean.texture);
}
