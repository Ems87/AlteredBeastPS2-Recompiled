#include "launcher_ui.h"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi.h>
#include <wincodec.h>
#include <windows.h>
#include <windowsx.h>

#include <filesystem>
#include <string>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain* g_swapchain = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
ab_launcher::LauncherContext g_lctx{};

void create_rtv() {
    ID3D11Texture2D* back_buf = nullptr;
    if (SUCCEEDED(g_swapchain->GetBuffer(0, IID_PPV_ARGS(&back_buf))) && back_buf) {
        g_device->CreateRenderTargetView(back_buf, nullptr, &g_rtv);
        back_buf->Release();
    }
}

void cleanup_rtv() {
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
}

bool init_d3d11(HWND hwnd, std::string& out_gpu_name) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL fl{};
    const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        levels, 2, D3D11_SDK_VERSION,
        &sd, &g_swapchain, &g_device, &fl, &g_ctx);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
            levels, 2, D3D11_SDK_VERSION,
            &sd, &g_swapchain, &g_device, &fl, &g_ctx);
    }
    if (FAILED(hr)) return false;

    out_gpu_name = "Direct3D 11 GPU";
    IDXGIDevice* dxgiDev = nullptr;
    if (SUCCEEDED(g_device->QueryInterface(IID_PPV_ARGS(&dxgiDev))) && dxgiDev) {
        IDXGIAdapter* adapter = nullptr;
        if (SUCCEEDED(dxgiDev->GetAdapter(&adapter)) && adapter) {
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc))) {
                const int len = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nullptr, 0, nullptr, nullptr);
                if (len > 1) {
                    out_gpu_name.assign(static_cast<size_t>(len - 1), '\0');
                    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, out_gpu_name.data(), len, nullptr, nullptr);
                }
            }
            adapter->Release();
        }
        dxgiDev->Release();
    }

    create_rtv();
    return true;
}

void cleanup_d3d11() {
    cleanup_rtv();
    if (g_swapchain) { g_swapchain->Release(); g_swapchain = nullptr; }
    if (g_ctx) { g_ctx->Release(); g_ctx = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
}

bool load_image_srv(const std::filesystem::path& file_path,
                    ID3D11ShaderResourceView*& out_srv,
                    int& out_w, int& out_h) {
    out_srv = nullptr;
    out_w = 0;
    out_h = 0;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file_path, ec)) return false;

    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) || !factory) {
        return false;
    }

    bool ok = false;
    IWICBitmapDecoder* decoder = nullptr;
    if (SUCCEEDED(factory->CreateDecoderFromFilename(file_path.wstring().c_str(), nullptr,
                                                     GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) && decoder) {
        IWICBitmapFrameDecode* frame = nullptr;
        if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
            IWICFormatConverter* conv = nullptr;
            if (SUCCEEDED(factory->CreateFormatConverter(&conv)) && conv) {
                if (SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
                                               WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                    UINT w = 0, h = 0;
                    if (SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0) {
                        std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
                        if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4u, static_cast<UINT>(rgba.size()), rgba.data()))) {
                            D3D11_TEXTURE2D_DESC td{};
                            td.Width = w;
                            td.Height = h;
                            td.MipLevels = 1;
                            td.ArraySize = 1;
                            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                            td.SampleDesc.Count = 1;
                            td.Usage = D3D11_USAGE_IMMUTABLE;
                            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

                            D3D11_SUBRESOURCE_DATA init{};
                            init.pSysMem = rgba.data();
                            init.SysMemPitch = w * 4u;

                            ID3D11Texture2D* tex = nullptr;
                            if (SUCCEEDED(g_device->CreateTexture2D(&td, &init, &tex)) && tex) {
                                if (SUCCEEDED(g_device->CreateShaderResourceView(tex, nullptr, &out_srv))) {
                                    out_w = static_cast<int>(w);
                                    out_h = static_cast<int>(h);
                                    ok = true;
                                }
                                tex->Release();
                            }
                        }
                    }
                }
                conv->Release();
            }
            frame->Release();
        }
        decoder->Release();
    }
    factory->Release();
    return ok;
}

LRESULT WINAPI launcher_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) {
        return TRUE;
    }
    switch (msg) {
        case WM_NCHITTEST: {
            if (g_lctx.titlebar_hovered) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_SIZE:
            if (g_device && wp != SIZE_MINIMIZED) {
                cleanup_rtv();
                g_swapchain->ResizeBuffers(0, LOWORD(lp), HIWORD(lp), DXGI_FORMAT_UNKNOWN, 0);
                create_rtv();
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int main(int argc, char* argv[]) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    namespace fs = std::filesystem;
    std::error_code ec;
    wchar_t exe_buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    g_lctx.launcher_root = fs::path(exe_buf).parent_path();
    fs::current_path(g_lctx.launcher_root, ec);
    (void)argc;
    (void)argv;

    constexpr int kWinW = 1120;
    constexpr int kWinH = 650;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = launcher_wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = L"AlteredBeastLauncherWnd";
    RegisterClassExW(&wc);

    const int screenW = GetSystemMetrics(SM_CXSCREEN);
    const int screenH = GetSystemMetrics(SM_CYSCREEN);
    const int winX = (screenW - kWinW) / 2;
    const int winY = (screenH - kWinH) / 2;

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Altered Beast - Native PC Port",
        WS_POPUP | WS_MINIMIZEBOX,
        winX, winY, kWinW, kWinH,
        nullptr, nullptr, wc.hInstance, nullptr);

    // Cantos sutis no Windows 11
    const DWORD corner_pref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner_pref, sizeof(corner_pref));

    if (!init_d3d11(hwnd, g_lctx.gpu_name)) {
        cleanup_d3d11();
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        CoUninitialize();
        return 1;
    }

    // Carrega assets/Background.jpg
    load_image_srv(g_lctx.launcher_root / "assets" / "Background.jpg", g_lctx.bg_srv, g_lctx.bg_width, g_lctx.bg_height);

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Zero arquivos imgui.ini

    // Tipografia serifada elegante fiel a 001.jpg - 005.jpg (Georgia / Times New Roman do Windows)
    const char* font_candidates[] = {
        "C:\\Windows\\Fonts\\georgia.ttf",
        "C:\\Windows\\Fonts\\times.ttf",
        "C:\\Windows\\Fonts\\segoeui.ttf"
    };
    const char* chosen_font = nullptr;
    for (const char* fp : font_candidates) {
        if (fs::is_regular_file(fp, ec)) {
            chosen_font = fp;
            break;
        }
    }
    if (chosen_font) {
        g_lctx.font_body  = io.Fonts->AddFontFromFileTTF(chosen_font, 18.0f);
        g_lctx.font_small = io.Fonts->AddFontFromFileTTF(chosen_font, 14.0f);
        g_lctx.font_large = io.Fonts->AddFontFromFileTTF(chosen_font, 22.0f);
    }

    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.0f;
    st.PopupRounding = 0.0f;
    st.PopupBorderSize = 1.0f;
    st.Colors[ImGuiCol_PopupBg] = ImVec4(0.09f, 0.10f, 0.095f, 0.98f);
    st.Colors[ImGuiCol_Border] = ImVec4(0.28f, 0.30f, 0.29f, 0.90f);
    st.Colors[ImGuiCol_Header] = ImVec4(0.62f, 0.27f, 0.33f, 0.85f);
    st.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.70f, 0.32f, 0.39f, 0.95f);
    st.Colors[ImGuiCol_Text] = ImVec4(0.90f, 0.89f, 0.87f, 1.0f);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_ctx);

    ab_launcher::init_launcher_ui(g_lctx);

    bool running = true;
    while (running) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;

        if (g_lctx.request_minimize) {
            g_lctx.request_minimize = false;
            ShowWindow(hwnd, SW_MINIMIZE);
        }
        if (g_lctx.request_close) {
            running = false;
            break;
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        RECT rc{};
        GetClientRect(hwnd, &rc);
        ab_launcher::draw_launcher_ui(g_lctx, static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top));

        ImGui::Render();
        const float clear_col[4] = { 0.055f, 0.065f, 0.062f, 1.0f };
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear_col);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swapchain->Present(1, 0);
    }

    ab_launcher::shutdown_launcher_ui();
    if (g_lctx.bg_srv) {
        g_lctx.bg_srv->Release();
        g_lctx.bg_srv = nullptr;
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanup_d3d11();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    CoUninitialize();
    return 0;
}
