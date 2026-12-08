#include "win32_device.h"

#include <winhttp.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <tlhelp32.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>

namespace okef {

namespace {

std::wstring to_lower_w(std::wstring s) {
    for (wchar_t& c : s)
        c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string sha256_hex(const void* data, std::size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::uint8_t digest[32]{};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size), 0);
            BCryptFinishHash(hash, digest, sizeof(digest), 0);
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    char out[65]{};
    for (int i = 0; i < 32; ++i)
        std::snprintf(out + i * 2, 3, "%02x", digest[i]);
    return out;
}

std::string base64_encode(std::string_view in) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((in.size() + 2) / 3) * 4);
    int val = 0, valb = -6;
    for (unsigned char c : in) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) {
            out.push_back(kTab[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }
    if (valb > -6)
        out.push_back(kTab[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4)
        out.push_back('=');
    return out;
}

bool run_process_capture(const std::wstring& cmdline, std::string& stdout_utf8, DWORD timeout_ms = 10000) {
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0))
        return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;

    PROCESS_INFORMATION pi{};
    std::wstring mutable_cmd = cmdline;
    BOOL started = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                  nullptr, &si, &pi);
    CloseHandle(wr);
    if (!started) {
        CloseHandle(rd);
        return false;
    }

    std::string raw;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got > 0) {
        raw.append(buf, got);
    }
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, timeout_ms);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    UINT cp = (wlen > 0) ? CP_UTF8 : CP_ACP;
    wlen = MultiByteToWideChar(cp, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (wlen > 0) {
        std::wstring ws(static_cast<std::size_t>(wlen), L'\0');
        MultiByteToWideChar(cp, 0, raw.data(), static_cast<int>(raw.size()), ws.data(), wlen);
        stdout_utf8 = wide_to_utf8(ws);
    } else {
        stdout_utf8 = std::move(raw);
    }
    return exit_code == 0;
}

} // namespace


struct Win32Device::WgcState {
    using ComPtrDev = Microsoft::WRL::ComPtr<ID3D11Device>;
    using ComPtrCtx = Microsoft::WRL::ComPtr<ID3D11DeviceContext>;
    using ComPtrWinrtDev = Microsoft::WRL::ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>;
    using ComPtrItem = Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>;
    using ComPtrPool = Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool>;
    using ComPtrSession = Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession>;
    using ComPtrTex = Microsoft::WRL::ComPtr<ID3D11Texture2D>;

    HWND hwnd{nullptr};
    int pool_w{0};
    int pool_h{0};
    ComPtrDev d3d_dev;
    ComPtrCtx d3d_ctx;
    ComPtrWinrtDev winrt_dev;
    ComPtrItem item;
    ComPtrPool pool;
    ComPtrSession session;
    ComPtrTex staging_tex;
    int staging_w{0};
    int staging_h{0};
    FrameBuffer last_frame;

    static void close_inspectable(IInspectable* obj) noexcept {
        if (!obj)
            return;
        Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IClosable> closable;
        if (SUCCEEDED(obj->QueryInterface(IID_PPV_ARGS(&closable))) && closable)
            closable->Close();
    }

    void close_session() noexcept {
        close_inspectable(session.Get());
        session.Reset();
        close_inspectable(pool.Get());
        pool.Reset();
        item.Reset();
        staging_tex.Reset();
        staging_w = 0;
        staging_h = 0;
        pool_w = 0;
        pool_h = 0;
        hwnd = nullptr;
        last_frame = FrameBuffer{};
    }

    ~WgcState() {
        close_session();
    }
};

namespace {

struct CombaseWinrtApi {
    using PfnRoInitialize = HRESULT(WINAPI*)(RO_INIT_TYPE);
    using PfnRoGetActivationFactory = HRESULT(WINAPI*)(HSTRING, REFIID, void**);
    using PfnWindowsCreateStringReference = HRESULT(WINAPI*)(PCWSTR, UINT32, HSTRING_HEADER*, HSTRING*);

    PfnRoInitialize ro_init{nullptr};
    PfnRoGetActivationFactory get_factory{nullptr};
    PfnWindowsCreateStringReference create_hstr_ref{nullptr};
    bool ok{false};

    static const CombaseWinrtApi& instance() {
        static CombaseWinrtApi api = [] {
            CombaseWinrtApi a{};
            HMODULE mod = GetModuleHandleW(L"combase.dll");
            if (!mod)
                mod = LoadLibraryW(L"combase.dll");
            if (mod) {
                a.ro_init = reinterpret_cast<PfnRoInitialize>(GetProcAddress(mod, "RoInitialize"));
                a.get_factory = reinterpret_cast<PfnRoGetActivationFactory>(GetProcAddress(mod, "RoGetActivationFactory"));
                a.create_hstr_ref = reinterpret_cast<PfnWindowsCreateStringReference>(
                    GetProcAddress(mod, "WindowsCreateStringReference"));
                a.ok = (a.ro_init && a.get_factory && a.create_hstr_ref);
            }
            return a;
        }();
        return api;
    }

    HRESULT get_activation_factory(const wchar_t* runtime_class, REFIID iid, void** out) const noexcept {
        if (!ok)
            return E_NOTIMPL;
        HSTRING_HEADER hdr{};
        HSTRING hstr = nullptr;
        HRESULT hr = create_hstr_ref(runtime_class, static_cast<UINT32>(std::wcslen(runtime_class)), &hdr, &hstr);
        if (FAILED(hr))
            return hr;
        return get_factory(hstr, iid, out);
    }
};

} // namespace

Win32Device::Win32Device() : wgc_(std::make_unique<WgcState>()) {}

Win32Device::~Win32Device() {
    release_wgc();
}

void Win32Device::release_wgc() noexcept {
    std::lock_guard<std::mutex> lk(wgc_mutex_);
    if (wgc_)
        wgc_->close_session();
}

bool Win32Device::capture_wgc_window(HWND hwnd, int client_w, int client_h, FrameBuffer& out, std::string* err) {
    if (!hwnd || !IsWindow(hwnd) || IsIconic(hwnd) || client_w <= 0 || client_h <= 0) {
        if (err) *err = "WGC 目标窗口无效或处于最小化状态";
        return false;
    }

    const auto& winrt_api = CombaseWinrtApi::instance();
    if (!winrt_api.ok) {
        if (err) *err = "当前系统不支持 WinRT combase 接口";
        return false;
    }
    winrt_api.ro_init(RO_INIT_MULTITHREADED);

    std::lock_guard<std::mutex> lk(wgc_mutex_);
    if (!wgc_)
        wgc_ = std::make_unique<WgcState>();

    if (!wgc_->d3d_dev || !wgc_->winrt_dev) {
        wgc_->close_session();
        wgc_->d3d_dev.Reset();
        wgc_->d3d_ctx.Reset();
        wgc_->winrt_dev.Reset();

        D3D_FEATURE_LEVEL fls[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
        D3D_FEATURE_LEVEL fl_out{};
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, fls, 3,
                                       D3D11_SDK_VERSION, &wgc_->d3d_dev, &fl_out, &wgc_->d3d_ctx);
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, fls, 3,
                                   D3D11_SDK_VERSION, &wgc_->d3d_dev, &fl_out, &wgc_->d3d_ctx);
        }
        if (FAILED(hr) || !wgc_->d3d_dev) {
            if (err) *err = "WGC D3D11CreateDevice 失败";
            return false;
        }
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_dev;
        Microsoft::WRL::ComPtr<IInspectable> insp_dev;
        if (FAILED(wgc_->d3d_dev.As(&dxgi_dev)) ||
            FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgi_dev.Get(), &insp_dev)) ||
            FAILED(insp_dev.As(&wgc_->winrt_dev))) {
            if (err) *err = "WGC CreateDirect3D11DeviceFromDXGIDevice 失败";
            return false;
        }
    }

    if (wgc_->hwnd != hwnd || !wgc_->pool || !wgc_->session) {
        wgc_->close_session();

        Microsoft::WRL::ComPtr<IGraphicsCaptureItemInterop> interop;
        HRESULT hr = winrt_api.get_activation_factory(
            L"Windows.Graphics.Capture.GraphicsCaptureItem",
            __uuidof(IGraphicsCaptureItemInterop),
            reinterpret_cast<void**>(interop.GetAddressOf()));
        if (FAILED(hr) || !interop) {
            if (err) *err = "WGC IGraphicsCaptureItemInterop 获取失败";
            return false;
        }

        hr = interop->CreateForWindow(
            hwnd,
            __uuidof(ABI::Windows::Graphics::Capture::IGraphicsCaptureItem),
            reinterpret_cast<void**>(wgc_->item.GetAddressOf()));
        if (FAILED(hr) || !wgc_->item) {
            if (err) { char hbuf[64]{}; std::snprintf(hbuf, sizeof(hbuf), "WGC CreateForWindow 失败 (hr=0x%08lX)", static_cast<unsigned long>(hr)); *err = hbuf; }
            return false;
        }

        ABI::Windows::Graphics::SizeInt32 item_sz{};
        if (FAILED(wgc_->item->get_Size(&item_sz)) || item_sz.Width <= 0 || item_sz.Height <= 0) {
            wgc_->close_session();
            if (err) *err = "WGC GraphicsCaptureItem 尺寸无效";
            return false;
        }

        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePoolStatics2> pool_statics;
        hr = winrt_api.get_activation_factory(
            L"Windows.Graphics.Capture.Direct3D11CaptureFramePool",
            __uuidof(ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePoolStatics2),
            reinterpret_cast<void**>(pool_statics.GetAddressOf()));
        if (FAILED(hr) || !pool_statics) {
            wgc_->close_session();
            if (err) *err = "WGC IDirect3D11CaptureFramePoolStatics2 不支持";
            return false;
        }

        hr = pool_statics->CreateFreeThreaded(
            wgc_->winrt_dev.Get(),
            ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
            2,
            item_sz,
            &wgc_->pool);
        if (FAILED(hr) || !wgc_->pool) {
            wgc_->close_session();
            if (err) *err = "WGC CreateFreeThreaded 帧池创建失败";
            return false;
        }

        hr = wgc_->pool->CreateCaptureSession(wgc_->item.Get(), &wgc_->session);
        if (FAILED(hr) || !wgc_->session) {
            wgc_->close_session();
            if (err) *err = "WGC CreateCaptureSession 失败";
            return false;
        }

        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession2> s2;
        if (SUCCEEDED(wgc_->session.As(&s2)) && s2)
            s2->put_IsCursorCaptureEnabled(0);
        Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IGraphicsCaptureSession3> s3;
        if (SUCCEEDED(wgc_->session.As(&s3)) && s3)
            s3->put_IsBorderRequired(0);

        if (FAILED(wgc_->session->StartCapture())) {
            wgc_->close_session();
            if (err) *err = "WGC StartCapture 启动失败";
            return false;
        }
        wgc_->hwnd = hwnd;
        wgc_->pool_w = item_sz.Width;
        wgc_->pool_h = item_sz.Height;
    }

    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> latest;
    const int max_polls = wgc_->last_frame.empty() ? 15 : 1;
    for (int attempt = 0; attempt < max_polls; ++attempt) {
        while (true) {
            Microsoft::WRL::ComPtr<ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame> next_f;
            if (FAILED(wgc_->pool->TryGetNextFrame(&next_f)) || !next_f)
                break;
            if (latest)
                WgcState::close_inspectable(latest.Get());
            latest = std::move(next_f);
        }
        if (latest)
            break;
        if (attempt + 1 < max_polls)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (!latest) {
        if (!wgc_->last_frame.empty() && wgc_->last_frame.width == client_w && wgc_->last_frame.height == client_h) {
            out = wgc_->last_frame;
            return true;
        }
        if (err) *err = "WGC 尚未收到首帧 DWM 缓冲";
        return false;
    }

    ABI::Windows::Graphics::SizeInt32 content_sz{};
    latest->get_ContentSize(&content_sz);

    Microsoft::WRL::ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface> surf;
    HRESULT hr = latest->get_Surface(&surf);
    Microsoft::WRL::ComPtr<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> dxgi_access;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> src_tex;
    if (FAILED(hr) || !surf || FAILED(surf.As(&dxgi_access)) ||
        FAILED(dxgi_access->GetInterface(IID_PPV_ARGS(&src_tex))) || !src_tex) {
        WgcState::close_inspectable(latest.Get());
        if (err) *err = "WGC 提取 ID3D11Texture2D 失败";
        return false;
    }

    D3D11_TEXTURE2D_DESC tdesc{};
    src_tex->GetDesc(&tdesc);

    RECT dwm_rc{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &dwm_rc, sizeof(dwm_rc))))
        GetWindowRect(hwnd, &dwm_rc);
    POINT cli_pt{0, 0};
    ClientToScreen(hwnd, &cli_pt);

    int off_x = std::clamp(static_cast<int>(cli_pt.x - dwm_rc.left), 0, std::max(0, static_cast<int>(tdesc.Width) - 1));
    int off_y = std::clamp(static_cast<int>(cli_pt.y - dwm_rc.top), 0, std::max(0, static_cast<int>(tdesc.Height) - 1));
    int copy_w = std::min(client_w, static_cast<int>(tdesc.Width) - off_x);
    int copy_h = std::min(client_h, static_cast<int>(tdesc.Height) - off_y);
    if (copy_w <= 0 || copy_h <= 0) {
        WgcState::close_inspectable(latest.Get());
        if (err) *err = "WGC 客户区裁剪尺寸越界";
        return false;
    }

    if (!wgc_->staging_tex || wgc_->staging_w != copy_w || wgc_->staging_h != copy_h) {
        wgc_->staging_tex.Reset();
        D3D11_TEXTURE2D_DESC sdesc{};
        sdesc.Width = static_cast<UINT>(copy_w);
        sdesc.Height = static_cast<UINT>(copy_h);
        sdesc.MipLevels = 1;
        sdesc.ArraySize = 1;
        sdesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sdesc.SampleDesc.Count = 1;
        sdesc.Usage = D3D11_USAGE_STAGING;
        sdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(wgc_->d3d_dev->CreateTexture2D(&sdesc, nullptr, &wgc_->staging_tex)) || !wgc_->staging_tex) {
            WgcState::close_inspectable(latest.Get());
            if (err) *err = "WGC 创建 CPU Staging 纹理失败";
            return false;
        }
        wgc_->staging_w = copy_w;
        wgc_->staging_h = copy_h;
    }

    D3D11_BOX src_box{};
    src_box.left = static_cast<UINT>(off_x);
    src_box.top = static_cast<UINT>(off_y);
    src_box.front = 0;
    src_box.right = static_cast<UINT>(off_x + copy_w);
    src_box.bottom = static_cast<UINT>(off_y + copy_h);
    src_box.back = 1;
    wgc_->d3d_ctx->CopySubresourceRegion(wgc_->staging_tex.Get(), 0, 0, 0, 0, src_tex.Get(), 0, &src_box);

    src_tex.Reset();
    dxgi_access.Reset();
    surf.Reset();
    WgcState::close_inspectable(latest.Get());
    latest.Reset();

    if (content_sz.Width > 0 && content_sz.Height > 0 &&
        (content_sz.Width != wgc_->pool_w || content_sz.Height != wgc_->pool_h)) {
        if (SUCCEEDED(wgc_->pool->Recreate(
                wgc_->winrt_dev.Get(),
                ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized,
                2,
                content_sz))) {
            wgc_->pool_w = content_sz.Width;
            wgc_->pool_h = content_sz.Height;
        }
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(wgc_->d3d_ctx->Map(wgc_->staging_tex.Get(), 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData) {
        if (err) *err = "WGC Staging Map 读取失败";
        return false;
    }

    FrameBuffer captured;
    captured.allocate(client_w, client_h, 0xFF000000u);
    for (int y = 0; y < copy_h; ++y) {
        const auto* srow = reinterpret_cast<const std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch;
        auto* drow = captured.pixels.data() + static_cast<std::size_t>(y) * client_w;
        std::memcpy(drow, srow, static_cast<std::size_t>(copy_w) * 4);
        for (int x = 0; x < copy_w; ++x)
            drow[x] |= 0xFF000000u;
    }
    wgc_->d3d_ctx->Unmap(wgc_->staging_tex.Get(), 0);

    wgc_->last_frame = captured;
    out = std::move(captured);
    return true;
}

bool Win32Device::close_game(bool force_kill) {
    release_wgc();
    GameWindowInfo info = refresh_game_window();
    if (!info.hwnd && info.pid == 0)
        return true;
    if (info.hwnd && !force_kill) {
        PostMessageW(info.hwnd, WM_CLOSE, 0, 0);
        for (int i = 0; i < 35; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!IsWindow(info.hwnd))
                return true;
        }
    }
    if (info.pid != 0) {
        if (HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, info.pid)) {
            TerminateProcess(hp, 0);
            WaitForSingleObject(hp, 2000);
            CloseHandle(hp);
            return true;
        }
    }
    return false;
}

GameWindowInfo Win32Device::refresh_game_window() {
    struct SearchCtx {
        GameWindowInfo found{};
    } ctx;

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            if (!IsWindowVisible(hwnd))
                return TRUE;
            wchar_t cls[128]{};
            GetClassNameW(hwnd, cls, 127);
            wchar_t title[256]{};
            GetWindowTextW(hwnd, title, 255);

            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            wchar_t exe_buf[MAX_PATH]{};
            if (HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
                DWORD sz = MAX_PATH;
                QueryFullProcessImageNameW(hp, 0, exe_buf, &sz);
                CloseHandle(hp);
            }
            std::wstring exe_low = to_lower_w(exe_buf);
            std::wstring title_w(title);
            const bool is_endfield_exe = exe_low.find(L"endfield.exe") != std::wstring::npos;
            const bool is_unity_title = (std::wcscmp(cls, L"UnityWndClass") == 0) &&
                                        (title_w.find(L"终末地") != std::wstring::npos ||
                                         to_lower_w(title_w).find(L"endfield") != std::wstring::npos);
            if (!is_endfield_exe && !is_unity_title)
                return TRUE;

            RECT rc{};
            GetClientRect(hwnd, &rc);
            int cw = rc.right - rc.left;
            int ch = rc.bottom - rc.top;
            auto* out = reinterpret_cast<SearchCtx*>(lp);
            out->found.hwnd = hwnd;
            out->found.pid = pid;
            out->found.title = title_w;
            out->found.exe_path = exe_buf;
            out->found.client_w = cw;
            out->found.client_h = ch;
            out->found.is_minimized = IsIconic(hwnd) != FALSE;
            out->found.is_foreground = (GetForegroundWindow() == hwnd);
            out->found.is_16_9 = (cw >= 1280 && ch >= 720 && std::abs(cw * 9 - ch * 16) <= 18);
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    std::lock_guard<std::mutex> lock(mutex_);
    win_info_ = ctx.found;
    return win_info_;
}

GameWindowInfo Win32Device::current_window() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return win_info_;
}

bool Win32Device::launch_game(const std::wstring& configured_path, std::string* err) {
    GameWindowInfo cur = refresh_game_window();
    if (cur.connected())
        return bring_to_front();

    std::vector<std::filesystem::path> candidates;
    if (!configured_path.empty())
        candidates.emplace_back(configured_path);
    if (!cur.exe_path.empty())
        candidates.emplace_back(cur.exe_path);

    candidates.emplace_back(LR"(C:\Program Files\Hypergryph Launcher\games\Endfield Game\Endfield.exe)");
    candidates.emplace_back(LR"(D:\Games\Endfield\Endfield.exe)");
    candidates.emplace_back(LR"(D:\Hypergryph Launcher\games\Endfield Game\Endfield.exe)");
    candidates.emplace_back(LR"(C:\Program Files\Hypergryph Launcher\Hypergryph Launcher.exe)");
    candidates.emplace_back(LR"(D:\Hypergryph Launcher\Hypergryph Launcher.exe)");

    for (const auto& p : candidates) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(p, ec)) {
            HINSTANCE h = ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, p.parent_path().c_str(), SW_SHOWNORMAL);
            if (reinterpret_cast<INT_PTR>(h) > 32)
                return true;
        }
    }
    if (err)
        *err = "未找到 Endfield.exe 或鹰角启动器路径，请在「全局配置」或游戏运行后自动记录路径";
    return false;
}

bool Win32Device::bring_to_front() {
    GameWindowInfo info = refresh_game_window();
    if (!info.hwnd)
        return false;
    if (IsIconic(info.hwnd))
        ShowWindow(info.hwnd, SW_RESTORE);
    SetForegroundWindow(info.hwnd);
    return true;
}

bool Win32Device::capture_print_window(HWND hwnd, int w, int h, FrameBuffer& out) {
    HDC wnd_dc = GetDC(hwnd);
    if (!wnd_dc)
        return false;
    HDC mem_dc = CreateCompatibleDC(wnd_dc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(wnd_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) {
        if (dib) DeleteObject(dib);
        DeleteDC(mem_dc);
        ReleaseDC(hwnd, wnd_dc);
        return false;
    }
    HGDIOBJ old = SelectObject(mem_dc, dib);
    BOOL ok = PrintWindow(hwnd, mem_dc, 3);
    if (!ok)
        ok = BitBlt(mem_dc, 0, 0, w, h, wnd_dc, 0, 0, SRCCOPY);

    if (ok) {
        out.allocate(w, h);
        std::memcpy(out.pixels.data(), bits, static_cast<std::size_t>(w) * h * 4);
        for (auto& px : out.pixels)
            px |= 0xFF000000u;
    }
    SelectObject(mem_dc, old);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    ReleaseDC(hwnd, wnd_dc);
    return ok != FALSE;
}

bool Win32Device::capture_bitblt(HWND hwnd, int w, int h, FrameBuffer& out) {
    POINT pt{0, 0};
    ClientToScreen(hwnd, &pt);
    HDC scr_dc = GetDC(nullptr);
    if (!scr_dc)
        return false;
    HDC mem_dc = CreateCompatibleDC(scr_dc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(scr_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) {
        if (dib) DeleteObject(dib);
        DeleteDC(mem_dc);
        ReleaseDC(nullptr, scr_dc);
        return false;
    }
    HGDIOBJ old = SelectObject(mem_dc, dib);
    BOOL ok = BitBlt(mem_dc, 0, 0, w, h, scr_dc, pt.x, pt.y, SRCCOPY);
    if (ok) {
        out.allocate(w, h);
        std::memcpy(out.pixels.data(), bits, static_cast<std::size_t>(w) * h * 4);
        for (auto& px : out.pixels)
            px |= 0xFF000000u;
    }
    SelectObject(mem_dc, old);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, scr_dc);
    return ok != FALSE;
}

bool Win32Device::capture_frame(FrameBuffer& out, std::string* err) {
    GameWindowInfo info = refresh_game_window();
    if (!info.connected()) {
        if (err)
            *err = "Endfield.exe 未连接或窗口最小化";
        return false;
    }
    bool ok = false;
    if (capture_backend_ == CaptureBackend::Wgc) {
        if (!info.is_minimized)
            ok = capture_wgc_window(info.hwnd, info.client_w, info.client_h, out, err);
        if (!ok)
            ok = capture_print_window(info.hwnd, info.client_w, info.client_h, out);
        if (!ok)
            ok = capture_bitblt(info.hwnd, info.client_w, info.client_h, out);
    } else if (capture_backend_ == CaptureBackend::BitBlt) {
        ok = capture_bitblt(info.hwnd, info.client_w, info.client_h, out);
    } else {
        ok = capture_print_window(info.hwnd, info.client_w, info.client_h, out);
        if (!ok)
            ok = capture_bitblt(info.hwnd, info.client_w, info.client_h, out);
    }
    if (ok && mask_uid_)
        apply_uid_privacy_mask(out);
    if (!ok && err)
        *err = "窗口帧捕获失败";
    return ok;
}

WORD Win32Device::parse_vk(std::string_view key_name) noexcept {
    std::string k = to_lower_ascii(key_name);
    if (k.size() == 1) {
        char c = k[0];
        if (c >= 'a' && c <= 'z') return static_cast<WORD>('A' + (c - 'a'));
        if (c >= '0' && c <= '9') return static_cast<WORD>('0' + (c - '0'));
    }
    if (k == "esc" || k == "escape") return VK_ESCAPE;
    if (k == "space") return VK_SPACE;
    if (k == "enter" || k == "return") return VK_RETURN;
    if (k == "tab") return VK_TAB;
    if (k == "capslock") return VK_CAPITAL;
    if (k == "lshift" || k == "shift") return VK_LSHIFT;
    if (k == "lctrl" || k == "ctrl") return VK_LCONTROL;
    if (k == "lalt" || k == "alt") return VK_LMENU;
    if (k == "f1") return VK_F1;
    if (k == "f2") return VK_F2;
    if (k == "f3") return VK_F3;
    if (k == "f4") return VK_F4;
    if (k == "f5") return VK_F5;
    if (k == "f6") return VK_F6;
    if (k == "f7") return VK_F7;
    if (k == "f8") return VK_F8;
    if (k == "f9") return VK_F9;
    if (k == "f10") return VK_F10;
    if (k == "f11") return VK_F11;
    if (k == "f12") return VK_F12;
    return 0;
}

bool Win32Device::click(int client_x, int client_y, int button, int hold_ms) {
    GameWindowInfo info = current_window();
    if (!info.connected())
        info = refresh_game_window();
    if (!info.connected())
        return false;

    if (interaction_backend_ == InteractionBackend::PostMessageBg) {
        LPARAM lp = MAKELPARAM(client_x, client_y);
        UINT down_msg = (button == 1) ? WM_RBUTTONDOWN : (button == 2 ? WM_MBUTTONDOWN : WM_LBUTTONDOWN);
        UINT up_msg = (button == 1) ? WM_RBUTTONUP : (button == 2 ? WM_MBUTTONUP : WM_LBUTTONUP);
        WPARAM wp = (button == 1) ? MK_RBUTTON : (button == 2 ? MK_MBUTTON : MK_LBUTTON);
        PostMessageW(info.hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
        PostMessageW(info.hwnd, WM_MOUSEMOVE, 0, lp);
        PostMessageW(info.hwnd, down_msg, wp, lp);
        if (hold_ms > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
        PostMessageW(info.hwnd, up_msg, 0, lp);
        return true;
    }

    POINT saved{};
    GetCursorPos(&saved);
    ClipCursor(nullptr);
    POINT target{client_x, client_y};
    ClientToScreen(info.hwnd, &target);
    SetCursorPos(target.x, target.y);

    INPUT down{}, up{};
    down.type = INPUT_MOUSE;
    up.type = INPUT_MOUSE;
    down.mi.dwFlags = (button == 1) ? MOUSEEVENTF_RIGHTDOWN : (button == 2 ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_LEFTDOWN);
    up.mi.dwFlags = (button == 1) ? MOUSEEVENTF_RIGHTUP : (button == 2 ? MOUSEEVENTF_MIDDLEUP : MOUSEEVENTF_LEFTUP);
    SendInput(1, &down, sizeof(INPUT));
    if (hold_ms > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
    SendInput(1, &up, sizeof(INPUT));
    SetCursorPos(saved.x, saved.y);
    return true;
}

bool Win32Device::click_norm(double nx, double ny, int button, int hold_ms) {
    GameWindowInfo info = current_window();
    if (!info.connected())
        info = refresh_game_window();
    if (!info.connected())
        return false;
    int cx = std::clamp(static_cast<int>(std::llround(nx * info.client_w)), 0, info.client_w - 1);
    int cy = std::clamp(static_cast<int>(std::llround(ny * info.client_h)), 0, info.client_h - 1);
    return click(cx, cy, button, hold_ms);
}


bool Win32Device::click_with_modifier(WORD mod_vk, int client_x, int client_y, int button, int hold_ms) {
    GameWindowInfo info = current_window();
    if (!info.connected())
        info = refresh_game_window();
    if (!info.connected())
        return false;

    const bool is_ctrl = (mod_vk == VK_CONTROL || mod_vk == VK_LCONTROL || mod_vk == VK_RCONTROL);
    const bool is_shift = (mod_vk == VK_SHIFT || mod_vk == VK_LSHIFT || mod_vk == VK_RSHIFT);
    const bool is_alt = (mod_vk == VK_MENU || mod_vk == VK_LMENU || mod_vk == VK_RMENU);
    UINT sc = MapVirtualKeyW(mod_vk, MAPVK_VK_TO_VSC);

    if (interaction_backend_ == InteractionBackend::PostMessageBg) {
        LPARAM lp = MAKELPARAM(client_x, client_y);
        UINT down_msg = (button == 1) ? WM_RBUTTONDOWN : (button == 2 ? WM_MBUTTONDOWN : WM_LBUTTONDOWN);
        UINT up_msg = (button == 1) ? WM_RBUTTONUP : (button == 2 ? WM_MBUTTONUP : WM_LBUTTONUP);
        WPARAM wp = (button == 1) ? MK_RBUTTON : (button == 2 ? MK_MBUTTON : MK_LBUTTON);
        if (is_ctrl) wp |= MK_CONTROL;
        if (is_shift) wp |= MK_SHIFT;

        PostMessageW(info.hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
        if (is_alt)
            PostMessageW(info.hwnd, WM_SYSKEYDOWN, VK_MENU, 1 | (sc << 16) | (1u << 29));
        else if (mod_vk)
            PostMessageW(info.hwnd, WM_KEYDOWN, mod_vk, 1 | (sc << 16));

        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        PostMessageW(info.hwnd, WM_MOUSEMOVE, is_ctrl ? MK_CONTROL : 0, lp);
        PostMessageW(info.hwnd, down_msg, wp, lp);
        if (hold_ms > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
        PostMessageW(info.hwnd, up_msg, is_ctrl ? MK_CONTROL : 0, lp);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));

        if (is_alt)
            PostMessageW(info.hwnd, WM_SYSKEYUP, VK_MENU, 1 | (sc << 16) | (3u << 30));
        else if (mod_vk)
            PostMessageW(info.hwnd, WM_KEYUP, mod_vk, 1 | (sc << 16) | (3u << 30));
        return true;
    }

    INPUT kd{};
    kd.type = INPUT_KEYBOARD;
    kd.ki.wVk = mod_vk;
    kd.ki.wScan = static_cast<WORD>(sc);
    if (mod_vk)
        SendInput(1, &kd, sizeof(INPUT));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    bool ok = click(client_x, client_y, button, hold_ms);
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    if (mod_vk) {
        kd.ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(1, &kd, sizeof(INPUT));
    }
    return ok;
}

bool Win32Device::drag_scan_area(NormBox area, int rows, int row_duration_ms) {
    GameWindowInfo info = current_window();
    if (!info.connected())
        info = refresh_game_window();
    if (!info.connected())
        return false;
    RectI px = area.to_pixels(info.client_w, info.client_h);
    if (px.empty())
        return false;
    int rcount = std::max(2, rows);
    for (int r = 0; r < rcount; ++r) {
        int y = px.y + (px.h * r) / std::max(1, rcount - 1);
        int x0 = (r % 2 == 0) ? px.x : px.right() - 1;
        int x1 = (r % 2 == 0) ? px.right() - 1 : px.x;
        if (!drag_client(x0, y, x1, y, row_duration_ms))
            return false;
    }
    return true;
}

bool Win32Device::is_process_running(std::wstring_view exe_name) {
    if (exe_name.empty())
        return false;
    std::wstring target = to_lower_w(std::wstring(exe_name));
    auto slash = target.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        target = target.substr(slash + 1);

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (to_lower_w(pe.szExeFile) == target) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

bool Win32Device::run_external_command(std::string_view cmd, std::string_view work_dir, bool wait_exit,
                                       bool skip_if_running, std::string* err) {
    std::string trimmed(cmd);
    while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t')) trimmed.pop_back();
    if (trimmed.empty())
        return true;

    if (skip_if_running) {
        std::wstring wcmd = utf8_to_wide(trimmed);
        std::wstring first_tok;
        if (!wcmd.empty() && wcmd.front() == L'"') {
            auto endq = wcmd.find(L'"', 1);
            first_tok = (endq != std::wstring::npos) ? wcmd.substr(1, endq - 1) : wcmd.substr(1);
        } else {
            auto sp = wcmd.find(L' ');
            first_tok = (sp != std::wstring::npos) ? wcmd.substr(0, sp) : wcmd;
        }
        if (!first_tok.empty() && is_process_running(first_tok))
            return true;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring full_cmd = L"cmd.exe /d /c " + utf8_to_wide(trimmed);
    std::wstring wdir = utf8_to_wide(work_dir);
    BOOL ok = CreateProcessW(nullptr, full_cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                             wdir.empty() ? nullptr : wdir.c_str(), &si, &pi);
    if (!ok) {
        if (err) *err = "外部命令启动失败: " + trimmed;
        return false;
    }
    if (wait_exit)
        WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool Win32Device::execute_post_action(std::string_view action_zh, Win32Device& dev, std::string* err) {
    if (action_zh.empty() || action_zh == "保持待机")
        return true;
    if (action_zh == "关闭游戏") {
        return dev.close_game(false);
    }
    if (action_zh == "关闭游戏并退出") {
        dev.close_game(false);
        PostQuitMessage(0);
        return true;
    }
    if (action_zh == "退出程序") {
        PostQuitMessage(0);
        return true;
    }
    if (action_zh == "系统休眠") {
        std::string out;
        bool ok = run_process_capture(L"shutdown.exe /h", out, 5000);
        if (!ok && err) *err = out;
        return ok;
    }
    if (action_zh == "系统关机") {
        std::string out;
        bool ok = run_process_capture(LR"(shutdown.exe /s /t 60 /c "OK-EF Lite 一条龙已完成，将在 60 秒后关机")", out, 5000);
        if (!ok && err) *err = out;
        return ok;
    }
    return true;
}

bool Win32Device::drag_client(int x0, int y0, int x1, int y1, int duration_ms) {
    GameWindowInfo info = current_window();
    if (!info.connected())
        info = refresh_game_window();
    if (!info.connected())
        return false;

    const int steps = std::max(8, duration_ms / 16);
    if (interaction_backend_ == InteractionBackend::PostMessageBg) {
        PostMessageW(info.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x0, y0));
        for (int i = 1; i <= steps; ++i) {
            int cx = x0 + (x1 - x0) * i / steps;
            int cy = y0 + (y1 - y0) * i / steps;
            PostMessageW(info.hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(cx, cy));
            std::this_thread::sleep_for(std::chrono::milliseconds(std::max(1, duration_ms / steps)));
        }
        PostMessageW(info.hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x1, y1));
        return true;
    }

    POINT p0{x0, y0}, p1{x1, y1};
    ClientToScreen(info.hwnd, &p0);
    ClientToScreen(info.hwnd, &p1);
    SetCursorPos(p0.x, p0.y);
    INPUT down{}; down.type = INPUT_MOUSE; down.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    SendInput(1, &down, sizeof(INPUT));
    for (int i = 1; i <= steps; ++i) {
        SetCursorPos(p0.x + (p1.x - p0.x) * i / steps, p0.y + (p1.y - p0.y) * i / steps);
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(1, duration_ms / steps)));
    }
    INPUT up{}; up.type = INPUT_MOUSE; up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(1, &up, sizeof(INPUT));
    return true;
}

bool Win32Device::move_cursor_smooth(double nx0, double ny0, double nx1, double ny1, int duration_ms) {
    GameWindowInfo info = refresh_game_window();
    if (!info.connected())
        return false;
    bring_to_front();
    POINT p0{static_cast<int>(std::llround(nx0 * info.client_w)), static_cast<int>(std::llround(ny0 * info.client_h))};
    POINT p1{static_cast<int>(std::llround(nx1 * info.client_w)), static_cast<int>(std::llround(ny1 * info.client_h))};
    ClientToScreen(info.hwnd, &p0);
    ClientToScreen(info.hwnd, &p1);
    const int steps = std::max(8, duration_ms / 15);
    for (int i = 0; i <= steps; ++i) {
        SetCursorPos(p0.x + (p1.x - p0.x) * i / steps, p0.y + (p1.y - p0.y) * i / steps);
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(1, duration_ms / steps)));
    }
    return true;
}

bool Win32Device::drag_norm_fg(double nx0, double ny0, double nx1, double ny1, int duration_ms) {
    GameWindowInfo info = refresh_game_window();
    if (!info.connected())
        return false;
    bring_to_front();
    POINT p0{static_cast<int>(std::llround(nx0 * info.client_w)), static_cast<int>(std::llround(ny0 * info.client_h))};
    POINT p1{static_cast<int>(std::llround(nx1 * info.client_w)), static_cast<int>(std::llround(ny1 * info.client_h))};
    ClientToScreen(info.hwnd, &p0);
    ClientToScreen(info.hwnd, &p1);
    SetCursorPos(p0.x, p0.y);
    INPUT down{}; down.type = INPUT_MOUSE; down.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    SendInput(1, &down, sizeof(INPUT));
    const int steps = std::max(8, duration_ms / 15);
    for (int i = 1; i <= steps; ++i) {
        SetCursorPos(p0.x + (p1.x - p0.x) * i / steps, p0.y + (p1.y - p0.y) * i / steps);
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(1, duration_ms / steps)));
    }
    INPUT up{}; up.type = INPUT_MOUSE; up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(1, &up, sizeof(INPUT));
    return true;
}

bool Win32Device::move_mouse_delta(int dx, int dy, bool activate, int steps, int step_delay_ms) {
    if (activate)
        bring_to_front();
    if (dx == 0 && dy == 0)
        return true;
    const int sc = std::max(1, steps);
    int prev_x = 0, prev_y = 0;
    for (int i = 1; i <= sc; ++i) {
        int tx = (dx * i) / sc;
        int ty = (dy * i) / sc;
        INPUT mv{};
        mv.type = INPUT_MOUSE;
        mv.mi.dx = tx - prev_x;
        mv.mi.dy = ty - prev_y;
        mv.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &mv, sizeof(INPUT));
        prev_x = tx;
        prev_y = ty;
        if (step_delay_ms > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(step_delay_ms));
    }
    return true;
}

bool Win32Device::is_key_down_async(std::string_view key_name) noexcept {
    WORD vk = parse_vk(key_name);
    if (!vk)
        return false;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

bool Win32Device::scroll_client(int client_x, int client_y, int wheel_delta) {
    GameWindowInfo info = current_window();
    if (!info.connected())
        info = refresh_game_window();
    if (!info.connected())
        return false;
    POINT sp{client_x, client_y};
    ClientToScreen(info.hwnd, &sp);
    PostMessageW(info.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, wheel_delta), MAKELPARAM(sp.x, sp.y));
    return true;
}

bool Win32Device::rotate_camera_yaw(double delta_deg, double pixels_per_deg) {
    int total_dx = static_cast<int>(std::llround(delta_deg * pixels_per_deg));
    if (total_dx == 0)
        return true;
    const int max_step = 48;
    while (total_dx != 0) {
        int step = std::clamp(total_dx, -max_step, max_step);
        INPUT mv{};
        mv.type = INPUT_MOUSE;
        mv.mi.dx = step;
        mv.mi.dy = 0;
        mv.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &mv, sizeof(INPUT));
        total_dx -= step;
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    return true;
}

bool Win32Device::key_down(std::string_view key_name) {
    WORD vk = parse_vk(key_name);
    if (!vk)
        return false;
    GameWindowInfo info = current_window();
    if (!info.connected())
        info = refresh_game_window();
    if (!info.connected())
        return false;

    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    if (interaction_backend_ == InteractionBackend::PostMessageBg) {
        LPARAM lp = 1 | (sc << 16);
        PostMessageW(info.hwnd, WM_KEYDOWN, vk, lp);
        return true;
    }
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = static_cast<WORD>(sc);
    SendInput(1, &in, sizeof(INPUT));
    return true;
}

bool Win32Device::key_up(std::string_view key_name) {
    WORD vk = parse_vk(key_name);
    if (!vk)
        return false;
    GameWindowInfo info = current_window();
    if (!info.connected())
        return false;

    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    if (interaction_backend_ == InteractionBackend::PostMessageBg) {
        LPARAM lp = 1 | (sc << 16) | (3u << 30);
        PostMessageW(info.hwnd, WM_KEYUP, vk, lp);
        return true;
    }
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = static_cast<WORD>(sc);
    in.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(INPUT));
    return true;
}

bool Win32Device::send_key(std::string_view key_name, int hold_ms) {
    if (!key_down(key_name))
        return false;
    if (hold_ms > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
    return key_up(key_name);
}

std::vector<ScheduledTaskEntry> Win32Device::list_scheduled_tasks() {
    std::vector<ScheduledTaskEntry> out;
    std::string csv;
    if (!run_process_capture(L"schtasks.exe /Query /FO CSV /NH", csv))
        return out;
    std::size_t pos = 0;
    while (pos < csv.size()) {
        std::size_t nl = csv.find('\n', pos);
        std::string_view line = (nl == std::string::npos) ? std::string_view(csv).substr(pos)
                                                          : std::string_view(csv).substr(pos, nl - pos);
        if (line.find("OKEF_") != std::string_view::npos) {
            std::vector<std::string> cols;
            bool in_q = false;
            std::string cur;
            for (char c : line) {
                if (c == '"') in_q = !in_q;
                else if (c == ',' && !in_q) { cols.push_back(std::move(cur)); cur.clear(); }
                else if (c != '\r') cur.push_back(c);
            }
            cols.push_back(std::move(cur));
            if (cols.size() >= 3) {
                std::string tname = cols[0];
                if (!tname.empty() && tname[0] == '\\')
                    tname.erase(0, 1);
                out.push_back({std::move(tname), "DailyTask", std::move(cols[1]), std::move(cols[2])});
            }
        }
        if (nl == std::string::npos)
            break;
        pos = nl + 1;
    }
    return out;
}

bool Win32Device::create_scheduled_task(std::string_view name, std::string_view task_class, std::string_view hhmm,
                                        std::string* err) {
    wchar_t exe_path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    std::string full_name = name.starts_with("OKEF_") ? std::string(name) : ("OKEF_" + std::string(name));
    std::wstring cmd = L"schtasks.exe /Create /F /SC DAILY /ST " + utf8_to_wide(hhmm) + L" /TN \"" +
                       utf8_to_wide(full_name) + L"\" /TR \"\\\"" + std::wstring(exe_path) + L"\\\" -t " +
                       utf8_to_wide(task_class) + L" -e\"";
    std::string out;
    bool ok = run_process_capture(cmd, out);
    if (!ok && err)
        *err = out;
    return ok;
}

bool Win32Device::delete_scheduled_task(std::string_view name, std::string* err) {
    std::string full_name = name.starts_with("OKEF_") ? std::string(name) : ("OKEF_" + std::string(name));
    std::wstring cmd = L"schtasks.exe /Delete /F /TN \"" + utf8_to_wide(full_name) + L"\"";
    std::string out;
    bool ok = run_process_capture(cmd, out);
    if (!ok && err)
        *err = out;
    return ok;
}

bool Win32Device::fetch_official_ziplines(std::string_view content_token, std::string_view map_id,
                                          std::vector<ZiplineNode>& out, std::string* err) {
    out.clear();
    if (content_token.empty()) {
        if (err) *err = "地图同步 content 凭证为空";
        return false;
    }
    HINTERNET hSession = WinHttpOpen(L"OK-EF-Lite/2.4", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession)
        return false;
    HINTERNET hConnect = WinHttpConnect(hSession, L"zonai.skland.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return false;
    }
    std::wstring path = L"/web/v1/game/endfield/map/facilities?mapId=" + utf8_to_wide(map_id.empty() ? "map01" : map_id);
    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    bool ok = false;
    std::string resp_body;
    if (hReq) {
        std::wstring hdr = L"Content-Type: application/json\r\nX-Map-Content: " + utf8_to_wide(content_token);
        if (WinHttpSendRequest(hReq, hdr.c_str(), static_cast<DWORD>(hdr.size()), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hReq, nullptr)) {
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                std::string chunk(avail, '\0');
                DWORD read_n = 0;
                if (WinHttpReadData(hReq, chunk.data(), avail, &read_n)) {
                    chunk.resize(read_n);
                    resp_body += chunk;
                }
            }
            ok = !resp_body.empty();
        }
        WinHttpCloseHandle(hReq);
    }
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (ok) {
        JsonVal j = JsonVal::parse_or_null(resp_body);
        const auto& list = j.get("data").get("facilities").as_array();
        for (const auto& item : list) {
            ZiplineNode z;
            z.id = item.get("id").to_display_string();
            z.map_id = std::string(map_id.empty() ? "map01" : map_id);
            z.x = item.get("x").as_number();
            z.z = item.get("z").as_number();
            z.max_range_m = item.get("long_range").as_bool(false) ? 110.0 : 80.0;
            z.is_shared = item.get("shared").as_bool(false);
            out.push_back(std::move(z));
        }
    }
    return ok;
}

PosePacket Win32Device::poll_experimental_pose(int port) {
    PosePacket pkt;
    pkt.health_state = "backend_down";
    HINTERNET hSession = WinHttpOpen(L"OK-EF-Lite-Pose/2.4", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession)
        return pkt;
    WinHttpSetTimeouts(hSession, 150, 150, 150, 150);
    HINTERNET hConnect = WinHttpConnect(hSession, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0);
    auto http_get = [&](const wchar_t* path) -> std::string {
        std::string body;
        if (!hConnect) return body;
        HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        if (hReq) {
            if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hReq, nullptr)) {
                DWORD avail = 0;
                while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                    std::string chunk(avail, '\0');
                    DWORD got = 0;
                    if (WinHttpReadData(hReq, chunk.data(), avail, &got)) {
                        chunk.resize(got);
                        body += chunk;
                    }
                }
            }
            WinHttpCloseHandle(hReq);
        }
        return body;
    };

    // 1. Primary: endfield-capture-backend /api/state contract
    std::string state_body = http_get(L"/api/state");
    if (!state_body.empty()) {
        JsonVal st = JsonVal::parse_or_null(state_body);
        if (st.is_object()) {
            const double now_unix = static_cast<double>(std::time(nullptr));
            const JsonVal& flows = st.get("flows");
            if (!flows.is_array() || flows.as_array().empty()) {
                pkt.health_state = "no_connection";
            } else {
                bool any_decoding = false, any_missed = false, any_pending = false;
                for (const auto& f : flows.as_array()) {
                    std::string fstat = f.get("status").as_string();
                    double last_pkt = f.get("lastPacket").as_number(now_unix);
                    if (fstat.starts_with("缺少连接起点")) { any_missed = true; continue; }
                    if (fstat == "连接已结束" || fstat.starts_with("解码停止") || (now_unix - last_pkt > 30.0)) continue;
                    if (fstat == "等待登录初始化") { any_pending = true; continue; }
                    any_decoding = true;
                }
                pkt.health_state = any_decoding ? "decoding" : (any_missed ? "missed_handshake" : (any_pending ? "handshake_pending" : "no_connection"));
            }

            const JsonVal& last = st.get("lastPosition");
            if (last.is_object() && last.contains("x") && last.contains("z")) {
                pkt.x = last.get("x").as_number();
                pkt.y = last.get("y").as_number();
                pkt.z = last.get("z").as_number();
                if (last.contains("yaw") && !last.get("yaw").is_null()) {
                    pkt.has_heading = true;
                    pkt.heading_deg = last.get("yaw").as_number();
                }
                pkt.speed = last.get("speed").as_number(0.0);
                double cap_t = last.get("time").as_number(0.0);
                pkt.age_s = (cap_t > 0.0) ? std::max(0.0, now_unix - cap_t) : 0.0;
                pkt.flow_id = static_cast<int>(last.get("flow").as_int(-1));

                // Liveness check on lastPosition.flow
                pkt.flow_alive = true;
                if (flows.is_array() && pkt.flow_id >= 0) {
                    pkt.flow_alive = false;
                    for (const auto& f : flows.as_array()) {
                        if (static_cast<int>(f.get("id").as_int(-2)) == pkt.flow_id) {
                            std::string fs = f.get("status").as_string();
                            double lp = f.get("lastPacket").as_number(now_unix);
                            bool term = (fs == "连接已结束" || fs.starts_with("解码停止") || fs.starts_with("缺少连接起点"));
                            pkt.flow_alive = (!term && (now_unix - lp <= 30.0));
                            break;
                        }
                    }
                }

                // Resolve map_id (scene table -> ws -> SCENE_MAP_NAMES)
                std::string level_id = last.get("levelId").as_string();
                std::string decl_map = last.get("mapId").as_string();
                std::string ws_map = st.get("ws").get("lastPosition").get("mapId").as_string();
                if (!level_id.empty()) {
                    pkt.map_id = !decl_map.empty() ? decl_map : ws_map;
                } else if (!ws_map.empty()) {
                    pkt.map_id = ws_map;
                } else {
                    int scene_id = static_cast<int>(last.get("scene").as_int(0));
                    if (scene_id == 102 || scene_id == 232)
                        pkt.map_id = "map02";
                }
                pkt.valid = pkt.flow_alive && !pkt.map_id.empty();
                if (pkt.valid)
                    pkt.health_state = "ok";
            }
            if (hConnect) WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            return pkt;
        }
    }

    // 2. Fallback: lightweight /pose JSON endpoint
    std::string pose_body = http_get(L"/pose");
    if (!pose_body.empty()) {
        JsonVal j = JsonVal::parse_or_null(pose_body);
        if (j.is_object() && j.contains("x")) {
            pkt.valid = true;
            pkt.health_state = "ok";
            pkt.map_id = j.get("mapId").as_string();
            pkt.x = j.get("x").as_number();
            pkt.y = j.get("y").as_number();
            pkt.z = j.get("z").as_number();
            if (j.contains("heading")) {
                pkt.has_heading = true;
                pkt.heading_deg = j.get("heading").as_number();
            }
        }
    }

    if (hConnect) WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return pkt;
}
bool Win32Device::send_smtp_notification(const JsonVal& email_cfg, std::string_view subject,
                                         std::string_view html_body, std::string* err) {
    const std::string host = email_cfg.get("SMTP服务器").as_string();
    const int port = static_cast<int>(email_cfg.get("SMTP端口").as_int(465));
    const std::string sender = email_cfg.get("发件邮箱").as_string();
    const std::string auth = email_cfg.get("授权码").as_string();
    std::string rcpt = email_cfg.get("默认收件人").as_string();
    if (rcpt.empty())
        rcpt = sender;
    const std::string prefix = email_cfg.get("主题前缀").is_string() ? email_cfg.get("主题前缀").as_string() : "[ok-ef]";

    if (host.empty() || sender.empty() || auth.empty() || rcpt.empty()) {
        if (err) *err = "请先在「通知」页填写完整的 SMTP 服务器、发件邮箱、授权码与收件人";
        return false;
    }

    std::filesystem::path tmp_body = std::filesystem::temp_directory_path() / "okef_mail_body.html";
    write_file_bytes(tmp_body, html_body);

    std::string full_subj = prefix + " " + std::string(subject);
    std::string ps;
    ps.reserve(1024);
    ps += "$ErrorActionPreference='Stop';";
    ps += "$tc=New-Object System.Net.Sockets.TcpClient('" + host + "'," + std::to_string(port) + ");";
    ps += "$st=$tc.GetStream();";
    ps += std::string("if(") + (port == 465 ? "$true" : "$false") + "){";
    ps += "$ssl=New-Object System.Net.Security.SslStream($st,$false);";
    ps += "$ssl.AuthenticateAsClient('" + host + "');$io=$ssl}else{$io=$st};";
    ps += "$rd=New-Object System.IO.StreamReader($io,[Text.Encoding]::ASCII);";
    ps += "$wr=New-Object System.IO.StreamWriter($io,[Text.Encoding]::UTF8);$wr.AutoFlush=$true;";
    ps += "$null=$rd.ReadLine();$wr.WriteLine('EHLO okef-lite');";
    ps += "while(($l=$rd.ReadLine()) -and $l.Length -ge 4 -and $l[3] -eq '-'){} ";
    ps += "$wr.WriteLine('AUTH LOGIN');$null=$rd.ReadLine();";
    ps += "$wr.WriteLine('" + base64_encode(sender) + "');$null=$rd.ReadLine();";
    ps += "$wr.WriteLine('" + base64_encode(auth) + "');$resp=$rd.ReadLine();";
    ps += "if(-not $resp.StartsWith('235')){throw $resp};";
    ps += "$wr.WriteLine('MAIL FROM:<" + sender + ">');$null=$rd.ReadLine();";
    ps += "$wr.WriteLine('RCPT TO:<" + rcpt + ">');$null=$rd.ReadLine();";
    ps += "$wr.WriteLine('DATA');$null=$rd.ReadLine();";
    ps += "$body=[IO.File]::ReadAllText('" + wide_to_utf8(tmp_body.wstring()) + "',[Text.Encoding]::UTF8);";
    ps += "$wr.WriteLine('From: " + sender + "');";
    ps += "$wr.WriteLine('To: " + rcpt + "');";
    ps += "$wr.WriteLine('Subject: =?UTF-8?B?" + base64_encode(full_subj) + "?=');";
    ps += "$wr.WriteLine('MIME-Version: 1.0');";
    ps += "$wr.WriteLine('Content-Type: text/html; charset=UTF-8');";
    ps += "$wr.WriteLine('');$wr.WriteLine($body);$wr.WriteLine('.');$null=$rd.ReadLine();";
    ps += "$wr.WriteLine('QUIT');$tc.Close();";

    std::wstring cmd = L"powershell.exe -NoProfile -NonInteractive -Command \"" + utf8_to_wide(ps) + L"\"";
    std::string out;
    bool ok = run_process_capture(cmd, out, 30000);
    std::error_code ec;
    std::filesystem::remove(tmp_body, ec);
    if (!ok && err)
        *err = out;
    return ok;
}

bool Win32Device::export_diagnostics_bundle(const std::filesystem::path& app_root,
                                            const AppConfigStore& store,
                                            const FrameBuffer* latest_frame,
                                            const JsonVal& latest_boxes,
                                            std::filesystem::path& out_bundle_dir,
                                            std::string* err) {
    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_s(&tm_now, &now);
    char ts[32]{};
    std::snprintf(ts, sizeof(ts), "%04d%02d%02d_%02d%02d%02d",
                  tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                  tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);

    out_bundle_dir = app_root / "logs" / (std::string("diagnosis_") + ts);
    std::error_code ec;
    std::filesystem::create_directories(out_bundle_dir, ec);

    std::string cfg_err;
    auto cfg_out = out_bundle_dir / "configs_snapshot.json";
    store.export_bundle_json(cfg_out, &cfg_err);

    JsonVal manifest = JsonVal::object();
    manifest.set("timestamp", JsonVal(ts));
    manifest.set("version", JsonVal(store.version()));

    if (latest_frame && !latest_frame->empty()) {
        FrameBuffer masked = *latest_frame;
        apply_uid_privacy_mask(masked);
        std::vector<std::uint8_t> png;
        if (wic_encode_png_memory(masked.view(), png)) {
            std::string sha = sha256_hex(png.data(), png.size());
            manifest.set("frame_sha256", JsonVal(sha));
            auto img_path = out_bundle_dir / ("frame_" + sha.substr(0, 12) + ".png");
            write_file_bytes(img_path, std::string_view(reinterpret_cast<const char*>(png.data()), png.size()));

            auto sidecar = out_bundle_dir / ("frame_" + sha.substr(0, 12) + "_boxes.json");
            write_file_bytes(sidecar, latest_boxes.dump(2));
        }
    }

    auto mf_path = out_bundle_dir / "diagnosis_manifest.json";
    if (!write_file_bytes(mf_path, manifest.dump(2))) {
        if (err) *err = "无法写入诊断清单";
        return false;
    }
    return true;
}

} // namespace okef
