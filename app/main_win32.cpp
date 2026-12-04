#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>

#include "../engine/vtx_sim.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

const UINT WM_APP_FRAME_READY = WM_APP + 1;
const UINT WM_APP_EXPORT_DONE = WM_APP + 2;

const int HOTKEY_OVERLAY = 1;
const int HOTKEY_ALPHA   = 2;
const int PANEL_WIDTH    = 504;

enum SourceMode {
    SRC_TEST_CARD = 0,
    SRC_VIDEO_FILE = 1,
    SRC_SCREEN_CAPTURE = 2
};

enum ViewMode {
    VIEW_VRX = 0,
    VIEW_SPLIT = 1,
    VIEW_SIDE_BY_SIDE = 2
};

enum ControlID {
    ID_BTN_OPEN = 101,
    ID_BTN_TESTCARD,
    ID_BTN_SCREEN,
    ID_BTN_PLAYPAUSE,
    ID_BTN_EXPORT_MP4,
    ID_BTN_EXPORT_IQ,
    ID_BTN_OVERLAY,

    ID_COMBO_PRESET = 120,
    ID_COMBO_VIEW,
    ID_COMBO_STD,
    ID_COMBO_QUAL,

    ID_CHK_MANUAL_SNR = 140,
    ID_CHK_PREEMP,
    ID_CHK_COLORKILLER,
    ID_CHK_OSD,

    ID_SLD_POWER = 200,
    ID_SLD_FREQ,
    ID_SLD_DIST,
    ID_SLD_OBSTACLE,
    ID_SLD_WEATHER,
    ID_SLD_JAMMER,
    ID_SLD_MULTIPATH,
    ID_SLD_INTERF,
    ID_SLD_INTERF_OFF,
    ID_SLD_FREQ_OFF,
    ID_SLD_BW,
    ID_SLD_FADING,
    ID_SLD_SNR,
    ID_SLD_ALPHA,
    ID_SLD_TIMELINE,
};

struct SliderCtrl {
    HWND slider = nullptr;
    HWND label = nullptr;
    int id = 0;
    const wchar_t* title = L"";
    float min_val = 0.0f;
    float max_val = 1.0f;
    int steps = 100;
    const wchar_t* unit = L"";
    int decimals = 0;
};

struct AppState {
    HWND hwnd = nullptr;
    HWND panel_hwnd = nullptr;
    HWND tooltip_hwnd = nullptr;
    HFONT ui_font = nullptr;
    HFONT bold_font = nullptr;
    HFONT mono_font = nullptr;

    std::mutex params_mtx;
    VtxSimParams params{};
    SourceMode src_mode = SRC_TEST_CARD;
    ViewMode view_mode = VIEW_VRX;
    bool playing = true;
    bool overlay_mode = false;
    int overlay_alpha_pct = 92;
    std::wstring video_path;
    double video_fps = 25.0;
    double video_duration_sec = 0.0;
    std::atomic<double> video_pos_sec{0.0};
    std::atomic<bool> seek_requested{false};
    double seek_target_sec = 0.0;

    std::mutex display_mtx;
    std::vector<uint8_t> disp_src_bgr;
    std::vector<uint8_t> disp_vrx_bgr;
    int disp_w = 720;
    int disp_h = 576;
    VtxTelemetry last_tel{};
    bool has_frame = false;

    std::mutex proc_mtx;
    HANDLE dec_proc = nullptr;
    HANDLE dec_stdout = nullptr;

    std::atomic<bool> running{true};
    std::atomic<bool> reopen_video{false};
    std::atomic<bool> exporting{false};
    std::thread worker;
    std::thread export_thread;

    int panel_content_h = 0;
    int panel_scroll_y = 0;

    HWND btn_open = nullptr, btn_test = nullptr, btn_screen = nullptr;
    HWND btn_play = nullptr, btn_exp_mp4 = nullptr, btn_exp_iq = nullptr, btn_overlay = nullptr;
    HWND cmb_preset = nullptr, cmb_view = nullptr, cmb_std = nullptr, cmb_qual = nullptr;
    HWND chk_snr = nullptr, chk_preemp = nullptr, chk_ck = nullptr, chk_osd = nullptr;
    HWND sld_timeline = nullptr, lbl_timeline = nullptr;
    HWND lbl_hint = nullptr;
    std::vector<SliderCtrl> sliders;

    WINDOWPLACEMENT saved_wp{sizeof(WINDOWPLACEMENT)};
    DWORD saved_style = 0;
    DWORD saved_exstyle = 0;
};

static AppState g_app;

// windwos dpi fix so overlay covers full monitor
static void enable_dpi_awareness() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        using SetDpiCtxFn = BOOL(WINAPI*)(HANDLE);
        auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn) {
            if (fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)))) return;
            if (fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-3)))) return;
        }
    }
    SetProcessDPIAware();
}

static std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(len > 0 ? len - 1 : 0, '\0');
    if (len > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), len, nullptr, nullptr);
    return s;
}

static void close_decoder_process() {
    std::lock_guard<std::mutex> lk(g_app.proc_mtx);
    if (g_app.dec_proc) {
        TerminateProcess(g_app.dec_proc, 0);
        WaitForSingleObject(g_app.dec_proc, 300);
        CloseHandle(g_app.dec_proc);
        g_app.dec_proc = nullptr;
    }
    if (g_app.dec_stdout) {
        CloseHandle(g_app.dec_stdout);
        g_app.dec_stdout = nullptr;
    }
}

static bool spawn_capture_cmd(const std::wstring& cmd_line, std::string& out_text) {
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return false;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;

    PROCESS_INFORMATION pi{};
    std::wstring mut_cmd = cmd_line;
    BOOL ok = CreateProcessW(nullptr, mut_cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(hWrite);
    if (!ok) {
        CloseHandle(hRead);
        return false;
    }

    char buf[1024];
    DWORD read_bytes = 0;
    out_text.clear();
    while (ReadFile(hRead, buf, sizeof(buf), &read_bytes, nullptr) && read_bytes > 0)
        out_text.append(buf, read_bytes);

    WaitForSingleObject(pi.hProcess, 2000);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(hRead);
    return true;
}

static void probe_video_metadata(const std::wstring& path, double& fps, double& dur) {
    fps = 25.0;
    dur = 0.0;
    std::string out;
    std::wstring cmd = L"ffprobe -v error -select_streams v:0 -show_entries stream=r_frame_rate -show_entries format=duration -of default=noprint_wrappers=1:nokey=1 \"" + path + L"\"";
    if (!spawn_capture_cmd(cmd, out)) return;

    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < out.size()) {
        size_t nl = out.find('\n', pos);
        if (nl == std::string::npos) nl = out.size();
        std::string line = out.substr(pos, nl - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) lines.push_back(line);
        pos = nl + 1;
    }
    for (const auto& l : lines) {
        int n = 0, d = 1;
        if (l.find('/') != std::string::npos && std::sscanf(l.c_str(), "%d/%d", &n, &d) == 2 && d > 0 && n > 0) {
            fps = static_cast<double>(n) / static_cast<double>(d);
        } else {
            double v = std::atof(l.c_str());
            if (v > 0.0) dur = v;
        }
    }
    if (fps < 1.0 || fps > 240.0) fps = 25.0;
}

static bool open_decoder_process(const std::wstring& path, int w, int h, double start_sec) {
    close_decoder_process();

    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 1024 * 1024)) return false;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    wchar_t ss_buf[64];
    std::swprintf(ss_buf, 64, L"%.3f", start_sec);
    wchar_t scale_buf[128];
    std::swprintf(scale_buf, 128, L"scale=%d:%d:flags=bilinear", w, h);

    std::wstring cmd = L"ffmpeg -v error";
    if (start_sec > 0.05) {
        cmd += L" -ss ";
        cmd += ss_buf;
    }
    cmd += L" -i \"" + path + L"\" -vf \"" + scale_buf + L"\" -f rawvideo -pix_fmt rgb24 -";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWrite;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(hWrite);
    if (!ok) {
        CloseHandle(hRead);
        return false;
    }
    CloseHandle(pi.hThread);

    std::lock_guard<std::mutex> lk(g_app.proc_mtx);
    g_app.dec_proc = pi.hProcess;
    g_app.dec_stdout = hRead;
    return true;
}

static bool read_exact_from_decoder(uint8_t* dst, size_t bytes) {
    HANDLE hPipe = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_app.proc_mtx);
        hPipe = g_app.dec_stdout;
    }
    if (!hPipe) return false;

    size_t got = 0;
    while (got < bytes) {
        DWORD chunk = 0;
        if (!ReadFile(hPipe, dst + got, static_cast<DWORD>(bytes - got), &chunk, nullptr) || chunk == 0)
            return false;
        got += chunk;
    }
    return true;
}

static void capture_desktop_rgb24(std::vector<uint8_t>& out_rgb, int w, int h) {
    out_rgb.resize(static_cast<size_t>(w) * h * 3);

    HMONITOR hmon = MonitorFromWindow(g_app.hwnd ? g_app.hwnd : GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(MONITORINFO)};
    int sx = 0, sy = 0;
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    if (GetMonitorInfoW(hmon, &mi)) {
        sx = mi.rcMonitor.left;
        sy = mi.rcMonitor.top;
        sw = mi.rcMonitor.right - mi.rcMonitor.left;
        sh = mi.rcMonitor.bottom - mi.rcMonitor.top;
    }

    HDC hdc_scr = GetDC(nullptr);
    HDC hdc_mem = CreateCompatibleDC(hdc_scr);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 24;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hbm = CreateDIBSection(hdc_mem, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(hdc_mem, hbm);
    SetStretchBltMode(hdc_mem, COLORONCOLOR);
    StretchBlt(hdc_mem, 0, 0, w, h, hdc_scr, sx, sy, sw, sh, SRCCOPY);

    const uint8_t* bgr = static_cast<const uint8_t*>(bits);
    size_t px_cnt = static_cast<size_t>(w) * h;
    for (size_t i = 0; i < px_cnt; ++i) {
        out_rgb[i * 3 + 0] = bgr[i * 3 + 2];
        out_rgb[i * 3 + 1] = bgr[i * 3 + 1];
        out_rgb[i * 3 + 2] = bgr[i * 3 + 0];
    }

    SelectObject(hdc_mem, old);
    DeleteObject(hbm);
    DeleteDC(hdc_mem);
    ReleaseDC(nullptr, hdc_scr);
}

static void rgb_to_bgr(const uint8_t* src, uint8_t* dst, int w, int h) {
    size_t n = static_cast<size_t>(w) * h;
    for (size_t i = 0; i < n; ++i) {
        dst[i * 3 + 0] = src[i * 3 + 2];
        dst[i * 3 + 1] = src[i * 3 + 1];
        dst[i * 3 + 2] = src[i * 3 + 0];
    }
}

static void worker_loop() {
    VtxSimHandle* sim = vtx_create(0);
    std::vector<uint8_t> src_rgb(720 * 576 * 3);
    std::vector<uint8_t> vrx_rgb(720 * 576 * 3);
    std::vector<uint8_t> tmp_src_bgr(720 * 576 * 3);
    std::vector<uint8_t> tmp_vrx_bgr(720 * 576 * 3);

    int open_w = 0, open_h = 0;
    uint32_t frame_idx = 0;
    auto next_tick = std::chrono::steady_clock::now();

    while (g_app.running.load()) {
        VtxSimParams p;
        SourceMode mode;
        bool is_playing;
        std::wstring path;
        double fps;
        {
            std::lock_guard<std::mutex> lk(g_app.params_mtx);
            p = g_app.params;
            mode = g_app.src_mode;
            is_playing = g_app.playing;
            path = g_app.video_path;
            fps = g_app.video_fps;
        }

        int w = 720;
        int h = (p.standard == VTX_STD_PAL) ? 576 : 480;
        size_t frame_bytes = static_cast<size_t>(w) * h * 3;
        src_rgb.resize(frame_bytes);
        vrx_rgb.resize(frame_bytes);
        tmp_src_bgr.resize(frame_bytes);
        tmp_vrx_bgr.resize(frame_bytes);

        if (mode == SRC_VIDEO_FILE && !path.empty()) {
            if (g_app.reopen_video.exchange(false) || open_w != w || open_h != h) {
                double ss = g_app.seek_requested.exchange(false) ? g_app.seek_target_sec : g_app.video_pos_sec.load();
                open_decoder_process(path, w, h, ss);
                open_w = w;
                open_h = h;
                next_tick = std::chrono::steady_clock::now();
            } else if (g_app.seek_requested.exchange(false)) {
                open_decoder_process(path, w, h, g_app.seek_target_sec);
                g_app.video_pos_sec.store(g_app.seek_target_sec);
                next_tick = std::chrono::steady_clock::now();
            }

            if (is_playing) {
                if (!read_exact_from_decoder(src_rgb.data(), frame_bytes)) {
                    g_app.video_pos_sec.store(0.0);
                    open_decoder_process(path, w, h, 0.0);
                    if (!read_exact_from_decoder(src_rgb.data(), frame_bytes)) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(30));
                        continue;
                    }
                }
                g_app.video_pos_sec.store(g_app.video_pos_sec.load() + 1.0 / std::max(1.0, fps));
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            }
        } else if (mode == SRC_SCREEN_CAPTURE) {
            close_decoder_process();
            open_w = open_h = 0;
            capture_desktop_rgb24(src_rgb, w, h);
        } else {
            close_decoder_process();
            open_w = open_h = 0;
            vtx_generate_test_card(src_rgb.data(), w, h, is_playing ? frame_idx : 12);
        }

        p.frame_index = frame_idx++;
        VtxTelemetry tel{};
        vtx_process_rgb24(sim, src_rgb.data(), w, h, &p, vrx_rgb.data(), &tel, nullptr, 0);

        rgb_to_bgr(src_rgb.data(), tmp_src_bgr.data(), w, h);
        rgb_to_bgr(vrx_rgb.data(), tmp_vrx_bgr.data(), w, h);

        {
            std::lock_guard<std::mutex> lk(g_app.display_mtx);
            g_app.disp_src_bgr.swap(tmp_src_bgr);
            g_app.disp_vrx_bgr.swap(tmp_vrx_bgr);
            g_app.disp_w = w;
            g_app.disp_h = h;
            g_app.last_tel = tel;
            g_app.has_frame = true;
        }

        if (g_app.hwnd) PostMessageW(g_app.hwnd, WM_APP_FRAME_READY, 0, 0);

        double target_fps = (mode == SRC_VIDEO_FILE) ? fps : ((p.standard == VTX_STD_PAL) ? 25.0 : 29.97);
        auto frame_period = std::chrono::microseconds(static_cast<long long>(1e6 / std::clamp(target_fps, 5.0, 60.0)));
        next_tick += frame_period;
        auto now = std::chrono::steady_clock::now();
        if (next_tick > now) std::this_thread::sleep_until(next_tick);
        else next_tick = now;
    }

    close_decoder_process();
    vtx_destroy(sim);
}

static void set_slider_label_text(const SliderCtrl& s, float val) {
    wchar_t num_buf[64];
    if (s.decimals == 0) std::swprintf(num_buf, 64, L"%.0f", val);
    else std::swprintf(num_buf, 64, L"%.*f", s.decimals, val);
    std::wstring text = std::wstring(s.title) + L": " + num_buf + L" " + s.unit;
    SetWindowTextW(s.label, text.c_str());
}

static void update_slider_ui(const SliderCtrl& s, float val) {
    float t = (val - s.min_val) / (s.max_val - s.min_val);
    int pos = std::clamp(static_cast<int>(roundf(t * s.steps)), 0, s.steps);
    SendMessageW(s.slider, TBM_SETPOS, TRUE, pos);
    set_slider_label_text(s, val);
}

static void sync_controls_from_params() {
    VtxSimParams p;
    int alpha_pct;
    {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        p = g_app.params;
        alpha_pct = g_app.overlay_alpha_pct;
    }

    auto set_sld = [&](int id, float val) {
        for (const auto& s : g_app.sliders) {
            if (s.id == id) { update_slider_ui(s, val); break; }
        }
    };

    set_sld(ID_SLD_POWER, p.power_mw);
    set_sld(ID_SLD_FREQ, p.frequency_mhz);
    set_sld(ID_SLD_DIST, p.distance_m);
    set_sld(ID_SLD_OBSTACLE, p.obstacle_loss_db);
    set_sld(ID_SLD_WEATHER, p.weather_severity * 100.0f);
    set_sld(ID_SLD_JAMMER, p.jammer_level * 100.0f);
    set_sld(ID_SLD_MULTIPATH, p.multipath_amount * 100.0f);
    set_sld(ID_SLD_INTERF, p.interference_level * 100.0f);
    set_sld(ID_SLD_INTERF_OFF, p.interference_off_mhz);
    set_sld(ID_SLD_FREQ_OFF, p.freq_offset_mhz);
    set_sld(ID_SLD_BW, p.rx_bandwidth_mhz);
    set_sld(ID_SLD_FADING, p.fading_depth * 100.0f);
    set_sld(ID_SLD_SNR, p.manual_snr_db);
    set_sld(ID_SLD_ALPHA, static_cast<float>(alpha_pct));

    SendMessageW(g_app.chk_snr, BM_SETCHECK, p.manual_snr_override ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_app.chk_preemp, BM_SETCHECK, p.preemphasis_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_app.chk_ck, BM_SETCHECK, p.color_killer ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_app.chk_osd, BM_SETCHECK, p.show_vtx_osd ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_app.cmb_std, CB_SETCURSEL, p.standard, 0);
    SendMessageW(g_app.cmb_qual, CB_SETCURSEL, p.quality_mode, 0);
}

static void apply_preset(int idx) {
    {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        auto& p = g_app.params;
        p.manual_snr_override = 0;
        p.multipath_amount = 0.0f;
        p.interference_level = 0.0f;
        p.freq_offset_mhz = 0.0f;
        p.obstacle_loss_db = 0.0f;
        p.weather_severity = 0.0f;
        p.jammer_level = 0.0f;
        p.rx_bandwidth_mhz = 16.0f;
        p.fading_depth = 0.10f;

        switch (idx) {
            case 0: p.power_mw = 25.0f; p.distance_m = 50.0f; break;
            case 1: p.power_mw = 25.0f; p.distance_m = 700.0f; p.fading_depth = 0.25f; break;
            case 2: p.power_mw = 25.0f; p.distance_m = 1350.0f; p.fading_depth = 0.35f; break;
            case 3:
                p.power_mw = 200.0f; p.distance_m = 260.0f; p.obstacle_loss_db = 14.0f;
                p.multipath_amount = 0.85f; p.multipath_delay_ns = 320.0f; p.fading_depth = 0.45f; break;
            case 4: p.power_mw = 100.0f; p.distance_m = 550.0f; p.weather_severity = 0.85f; p.fading_depth = 0.40f; break;
            case 5: p.power_mw = 200.0f; p.distance_m = 300.0f; p.jammer_level = 0.65f; break;
            case 6:
                p.power_mw = 25.0f; p.distance_m = 120.0f;
                p.interference_level = 0.55f; p.interference_off_mhz = 2.6f; break;
            case 7: p.power_mw = 25.0f; p.distance_m = 180.0f; p.freq_offset_mhz = 2.2f; break;
        }
    }
    sync_controls_from_params();
}

static void update_overlay_alpha() {
    if (!g_app.overlay_mode) return;
    int pct = 92;
    {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        pct = g_app.overlay_alpha_pct;
    }
    BYTE alpha = static_cast<BYTE>(std::clamp(pct * 255 / 100, 60, 255));
    SetLayeredWindowAttributes(g_app.hwnd, 0, alpha, LWA_ALPHA);
}

static void toggle_overlay_mode() {
    g_app.overlay_mode = !g_app.overlay_mode;
    HWND hwnd = g_app.hwnd;
    if (g_app.overlay_mode) {
        {
            std::lock_guard<std::mutex> lk(g_app.params_mtx);
            if (g_app.src_mode == SRC_TEST_CARD) {
                g_app.src_mode = SRC_SCREEN_CAPTURE;
                g_app.playing = true;
            }
        }

        GetWindowPlacement(hwnd, &g_app.saved_wp);
        g_app.saved_style = GetWindowLongW(hwnd, GWL_STYLE);
        g_app.saved_exstyle = GetWindowLongW(hwnd, GWL_EXSTYLE);

        ShowWindow(g_app.panel_hwnd, SW_HIDE);

        HMONITOR hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(MONITORINFO)};
        int mx = 0, my = 0;
        int mw = GetSystemMetrics(SM_CXSCREEN);
        int mh = GetSystemMetrics(SM_CYSCREEN);
        if (GetMonitorInfoW(hmon, &mi)) {
            mx = mi.rcMonitor.left;
            my = mi.rcMonitor.top;
            mw = mi.rcMonitor.right - mi.rcMonitor.left;
            mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
        }

        SetWindowLongW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        // click through overlay
        SetWindowLongW(hwnd, GWL_EXSTYLE,
                       WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
        update_overlay_alpha();
        SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);
        SetWindowPos(hwnd, HWND_TOPMOST, mx, my, mw, mh, SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else {
        SetWindowLongW(hwnd, GWL_STYLE, g_app.saved_style);
        SetWindowLongW(hwnd, GWL_EXSTYLE, g_app.saved_exstyle);
        SetWindowPlacement(hwnd, &g_app.saved_wp);
        SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        ShowWindow(g_app.panel_hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
    }
    InvalidateRect(hwnd, nullptr, TRUE);
}

static void start_export_mp4(const std::wstring& out_path) {
    if (g_app.exporting.exchange(true)) return;
    std::wstring in_path;
    VtxSimParams p;
    double fps;
    SourceMode mode;
    {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        in_path = g_app.video_path;
        p = g_app.params;
        fps = g_app.video_fps;
        mode = g_app.src_mode;
    }

    if (g_app.export_thread.joinable()) g_app.export_thread.join();
    g_app.export_thread = std::thread([in_path, out_path, p, fps, mode]() mutable {
        bool ok = false;
        int w = 720;
        int h = (p.standard == VTX_STD_PAL) ? 576 : 480;
        VtxSimHandle* sim = vtx_create(0);
        std::vector<uint8_t> src(w * h * 3), dst(w * h * 3);

        if (mode == SRC_VIDEO_FILE && !in_path.empty()) {
            std::string in_u8 = wide_to_utf8(in_path);
            std::string out_u8 = wide_to_utf8(out_path);
            std::string dec = "ffmpeg -v error -i \"" + in_u8 + "\" -vf \"scale=" + std::to_string(w) + ":" + std::to_string(h) + ":flags=bilinear\" -f rawvideo -pix_fmt rgb24 -";
            std::string enc = "ffmpeg -y -v error -f rawvideo -pix_fmt rgb24 -s " + std::to_string(w) + "x" + std::to_string(h)
                + " -r " + std::to_string(fps) + " -i - -i \"" + in_u8 + "\" -map 0:v -map 1:a? -c:v libx264 -pix_fmt yuv420p -crf 18 -c:a copy \"" + out_u8 + "\"";

            FILE* fi = _popen(dec.c_str(), "rb");
            FILE* fo = _popen(enc.c_str(), "wb");
            if (fi && fo) {
                uint32_t fidx = 0;
                size_t fb = static_cast<size_t>(w) * h * 3;
                while (std::fread(src.data(), 1, fb, fi) == fb) {
                    p.frame_index = fidx++;
                    vtx_process_rgb24(sim, src.data(), w, h, &p, dst.data(), nullptr, nullptr, 0);
                    std::fwrite(dst.data(), 1, fb, fo);
                }
                ok = (fidx > 0);
            }
            if (fi) _pclose(fi);
            if (fo) _pclose(fo);
        } else {
            std::string out_u8 = wide_to_utf8(out_path);
            std::string enc = "ffmpeg -y -v error -f rawvideo -pix_fmt rgb24 -s " + std::to_string(w) + "x" + std::to_string(h)
                + " -r 25 -i - -c:v libx264 -pix_fmt yuv420p -crf 18 \"" + out_u8 + "\"";
            FILE* fo = _popen(enc.c_str(), "wb");
            if (fo) {
                for (uint32_t fidx = 0; fidx < 125; ++fidx) {
                    vtx_generate_test_card(src.data(), w, h, fidx);
                    p.frame_index = fidx;
                    vtx_process_rgb24(sim, src.data(), w, h, &p, dst.data(), nullptr, nullptr, 0);
                    std::fwrite(dst.data(), 1, static_cast<size_t>(w) * h * 3, fo);
                }
                _pclose(fo);
                ok = true;
            }
        }
        vtx_destroy(sim);
        g_app.exporting.store(false);
        PostMessageW(g_app.hwnd, WM_APP_EXPORT_DONE, ok ? 1 : 0, 0);
    });
}

static void export_iq_snapshot(const std::wstring& out_path) {
    VtxSimParams p;
    {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        p = g_app.params;
    }
    int w = 720;
    int h = (p.standard == VTX_STD_PAL) ? 576 : 480;
    std::vector<uint8_t> src(w * h * 3), dst(w * h * 3);
    {
        std::lock_guard<std::mutex> lk(g_app.display_mtx);
        if (g_app.has_frame && g_app.disp_w == w && g_app.disp_h == h)
            rgb_to_bgr(g_app.disp_src_bgr.data(), src.data(), w, h);
        else
            vtx_generate_test_card(src.data(), w, h, p.frame_index);
    }
    VtxSimHandle* sim = vtx_create(0);
    std::vector<float> iq(2000000);
    VtxTelemetry tel{};
    int iq_n = vtx_process_rgb24(sim, src.data(), w, h, &p, dst.data(), &tel, iq.data(), static_cast<int>(iq.size() / 2));
    vtx_destroy(sim);

    std::string u8 = wide_to_utf8(out_path);
    FILE* f = std::fopen(u8.c_str(), "wb");
    if (f && iq_n > 0) {
        std::fwrite(iq.data(), sizeof(float) * 2, static_cast<size_t>(iq_n), f);
        std::fclose(f);
        wchar_t msg[256];
        std::swprintf(msg, 256, L"Saved %d complex float32 IQ samples (.cf32)\nSample rate: %.1f MS/s",
                      iq_n, (p.quality_mode == VTX_QUAL_FULL_FRAME ? 18.0f : 16.0f));
        MessageBoxW(g_app.hwnd, msg, L"IQ Export Complete", MB_OK | MB_ICONINFORMATION);
    } else {
        if (f) std::fclose(f);
        MessageBoxW(g_app.hwnd, L"Failed to save IQ file.", L"Error", MB_OK | MB_ICONERROR);
    }
}

static void draw_scope_boxes(HDC hdc, RECT rc, const VtxTelemetry& tel, const VtxSimParams& p) {
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w < 120 || h < 60) return;

    int gap = 10;
    int box_w = (w - gap * 2) / 3;

    RECT r_spec{rc.left, rc.top, rc.left + box_w, rc.bottom};
    HBRUSH bg_br = CreateSolidBrush(RGB(14, 18, 24));
    FillRect(hdc, &r_spec, bg_br);
    FrameRect(hdc, &r_spec, static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));

    float fs_mhz = (p.quality_mode == VTX_QUAL_FULL_FRAME) ? 18.0f : 16.0f;
    float bw_frac = std::clamp(p.rx_bandwidth_mhz / fs_mhz, 0.05f, 1.0f);
    int bw_px = static_cast<int>(box_w * bw_frac * 0.5f);
    int mid_x = r_spec.left + box_w / 2;
    RECT r_if{mid_x - bw_px, r_spec.top + 20, mid_x + bw_px, r_spec.bottom - 4};
    HBRUSH if_br = CreateSolidBrush(RGB(22, 38, 48));
    FillRect(hdc, &r_if, if_br);
    DeleteObject(if_br);

    HPEN spec_pen = CreatePen(PS_SOLID, 2, RGB(70, 220, 255));
    HGDIOBJ old_pen = SelectObject(hdc, spec_pen);
    for (int k = 0; k < 256; ++k) {
        int x = r_spec.left + 4 + (k * (box_w - 8)) / 255;
        float db = std::clamp(tel.rf_spectrum_db[k], -65.0f, 0.0f);
        float norm = (db + 65.0f) / 65.0f;
        int y = r_spec.bottom - 6 - static_cast<int>(norm * (h - 28));
        if (k == 0) MoveToEx(hdc, x, y, nullptr);
        else LineTo(hdc, x, y);
    }
    SelectObject(hdc, old_pen);
    DeleteObject(spec_pen);

    RECT r_cvbs{r_spec.right + gap, rc.top, r_spec.right + gap + box_w, rc.bottom};
    FillRect(hdc, &r_cvbs, bg_br);
    FrameRect(hdc, &r_cvbs, static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));

    HPEN ref_pen = CreatePen(PS_DOT, 1, RGB(70, 70, 80));
    SelectObject(hdc, ref_pen);
    int zero_y = r_cvbs.bottom - 6 - static_cast<int>((0.45f / 1.45f) * (h - 28));
    MoveToEx(hdc, r_cvbs.left + 4, zero_y, nullptr);
    LineTo(hdc, r_cvbs.right - 4, zero_y);
    DeleteObject(ref_pen);

    HPEN cvbs_pen = CreatePen(PS_SOLID, 2, RGB(120, 255, 130));
    SelectObject(hdc, cvbs_pen);
    for (int k = 0; k < 256; ++k) {
        int x = r_cvbs.left + 4 + (k * (box_w - 8)) / 255;
        float v = std::clamp(tel.cvbs_line_v[k], -0.45f, 1.0f);
        float norm = (v + 0.45f) / 1.45f;
        int y = r_cvbs.bottom - 6 - static_cast<int>(norm * (h - 28));
        if (k == 0) MoveToEx(hdc, x, y, nullptr);
        else LineTo(hdc, x, y);
    }
    SelectObject(hdc, old_pen);
    DeleteObject(cvbs_pen);

    RECT r_tel{r_cvbs.right + gap, rc.top, rc.right, rc.bottom};
    FillRect(hdc, &r_tel, bg_br);
    FrameRect(hdc, &r_tel, static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));
    DeleteObject(bg_br);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(180, 225, 255));
    SelectObject(hdc, g_app.ui_font);
    TextOutW(hdc, r_spec.left + 6, r_spec.top + 3, L"5.8 GHz RF Spectrum (IQ FFT)", 28);
    SetTextColor(hdc, RGB(150, 255, 165));
    TextOutW(hdc, r_cvbs.left + 6, r_cvbs.top + 3, L"VRX Demodulated CVBS Line (V)", 29);

    SelectObject(hdc, g_app.mono_font);
    SetTextColor(hdc, RGB(230, 235, 240));
    wchar_t tbuf[512];
    std::swprintf(
        tbuf, 512,
        L"RSSI: %3.0f%%    SNR: %+5.1f dB\n"
        L"Rx: %+5.1f dBm   Loss: %4.1f dB\n"
        L"HSYNC: %5.1f%%  VSYNC: %ls\n"
        L"Burst: %4.0f%%   Color: %ls\n"
        L"DSP: %.1f ms (%d kIQ)",
        tel.rssi_pct, tel.snr_db,
        tel.rx_power_dbm, tel.fspl_db,
        tel.hsync_lock_pct, tel.vsync_locked ? L"LOCK" : L"ROLL",
        tel.burst_lock_pct, tel.color_active ? L"PAL/NTSC" : L"B&W",
        tel.process_time_ms, tel.iq_sample_count / 1000
    );
    RECT r_txt{r_tel.left + 8, r_tel.top + 6, r_tel.right - 6, r_tel.bottom - 4};
    DrawTextW(hdc, tbuf, -1, &r_txt, DT_LEFT | DT_TOP);
}

static void paint_window(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc_win = BeginPaint(hwnd, &ps);

    RECT client;
    GetClientRect(hwnd, &client);
    int cw = client.right - client.left;
    int ch = client.bottom - client.top;

    int vx = g_app.overlay_mode ? 0 : (PANEL_WIDTH + 10);
    int vy = g_app.overlay_mode ? 0 : 10;
    int scope_h = g_app.overlay_mode ? 0 : 124;
    int vw = std::max(64, cw - vx - (g_app.overlay_mode ? 0 : 10));
    int vh = std::max(64, ch - vy - scope_h - (g_app.overlay_mode ? 0 : 20));

    HDC hdc = CreateCompatibleDC(hdc_win);
    HBITMAP hbm = CreateCompatibleBitmap(hdc_win, vw, ch);
    HGDIOBJ old_bm = SelectObject(hdc, hbm);

    RECT bg_rc{0, 0, vw, ch};
    HBRUSH dark_br = CreateSolidBrush(RGB(22, 24, 29));
    FillRect(hdc, &bg_rc, dark_br);
    DeleteObject(dark_br);

    std::vector<uint8_t> src_bgr, vrx_bgr;
    int fw = 720, fh = 576;
    VtxTelemetry tel{};
    bool has = false;
    {
        std::lock_guard<std::mutex> lk(g_app.display_mtx);
        if (g_app.has_frame) {
            src_bgr = g_app.disp_src_bgr;
            vrx_bgr = g_app.disp_vrx_bgr;
            fw = g_app.disp_w;
            fh = g_app.disp_h;
            tel = g_app.last_tel;
            has = true;
        }
    }

    VtxSimParams p;
    ViewMode vm;
    {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        p = g_app.params;
        vm = g_app.view_mode;
    }

    if (has && static_cast<int>(vrx_bgr.size()) == fw * fh * 3) {
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = fw;
        bmi.bmiHeader.biHeight = -fh;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 24;
        bmi.bmiHeader.biCompression = BI_RGB;

        SetStretchBltMode(hdc, g_app.overlay_mode ? COLORONCOLOR : HALFTONE);
        if (vm == VIEW_SIDE_BY_SIDE && !g_app.overlay_mode) {
            int half_w = (vw - 8) / 2;
            float aspect = static_cast<float>(fh) / static_cast<float>(fw);
            int dw = half_w;
            int dh = static_cast<int>(dw * aspect);
            if (dh > vh) { dh = vh; dw = static_cast<int>(dh / aspect); }
            int dy = vy + (vh - dh) / 2;
            StretchDIBits(hdc, 0, dy, dw, dh, 0, 0, fw, fh, src_bgr.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
            StretchDIBits(hdc, half_w + 8, dy, dw, dh, 0, 0, fw, fh, vrx_bgr.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(240, 240, 240));
            SelectObject(hdc, g_app.ui_font);
            TextOutW(hdc, 8, dy + 6, L"ORIGINAL", 8);
            TextOutW(hdc, half_w + 16, dy + 6, L"VRX ANALOG", 10);
        } else {
            if (vm == VIEW_SPLIT && !g_app.overlay_mode && static_cast<int>(src_bgr.size()) == fw * fh * 3) {
                for (int y = 0; y < fh; ++y) {
                    std::memcpy(vrx_bgr.data() + y * fw * 3, src_bgr.data() + y * fw * 3, (fw / 2) * 3);
                    uint8_t* mid = vrx_bgr.data() + (y * fw + fw / 2) * 3;
                    mid[0] = 0; mid[1] = 220; mid[2] = 255;
                }
            }
            if (g_app.overlay_mode) {
                StretchDIBits(hdc, 0, 0, cw, ch, 0, 0, fw, fh, vrx_bgr.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
            } else {
                float aspect = static_cast<float>(fh) / static_cast<float>(fw);
                int dw = vw;
                int dh = static_cast<int>(dw * aspect);
                if (dh > vh) { dh = vh; dw = static_cast<int>(dh / aspect); }
                int dx = (vw - dw) / 2;
                int dy = vy + (vh - dh) / 2;
                StretchDIBits(hdc, dx, dy, dw, dh, 0, 0, fw, fh, vrx_bgr.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
            }
        }
    }

    if (!g_app.overlay_mode) {
        RECT r_scope{0, vy + vh + 8, vw, ch - 10};
        draw_scope_boxes(hdc, r_scope, tel, p);
        BitBlt(hdc_win, vx, 0, vw, ch, hdc, 0, 0, SRCCOPY);
    } else {
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 220, 90));
        SelectObject(hdc, g_app.bold_font);
        const wchar_t* ov_msg = L"FPV OVERLAY (Click-Through) | F9: Exit | F10: Opacity";
        TextOutW(hdc, 18, 12, ov_msg, static_cast<int>(wcslen(ov_msg)));
        BitBlt(hdc_win, 0, 0, cw, ch, hdc, 0, 0, SRCCOPY);
    }

    SelectObject(hdc, old_bm);
    DeleteObject(hbm);
    DeleteDC(hdc);
    EndPaint(hwnd, &ps);
}

static void add_tooltip(HWND target, const wchar_t* text) {
    if (!g_app.tooltip_hwnd || !target || !text) return;
    TOOLINFOW ti{};
    ti.cbSize = sizeof(ti);
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = g_app.panel_hwnd;
    ti.uId = reinterpret_cast<UINT_PTR>(target);
    ti.lpszText = const_cast<LPWSTR>(text);
    SendMessageW(g_app.tooltip_hwnd, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
}

static void add_slider(HWND parent, int id, int x, int& y, int w, const wchar_t* title,
                       float min_v, float max_v, int steps, const wchar_t* unit, int dec,
                       const wchar_t* tip) {
    HWND lbl = CreateWindowW(L"STATIC", title, WS_CHILD | WS_VISIBLE, x, y, w, 20, parent, nullptr, nullptr, nullptr);
    SendMessageW(lbl, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.ui_font), TRUE);
    HWND sld = CreateWindowW(TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS,
                             x, y + 20, w, 24, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
    SendMessageW(sld, TBM_SETRANGE, TRUE, MAKELPARAM(0, steps));
    add_tooltip(sld, tip);
    add_tooltip(lbl, tip);
    g_app.sliders.push_back({sld, lbl, id, title, min_v, max_v, steps, unit, dec});
    y += 47;
}

static void add_section_header(HWND parent, int x, int& y, int w, const wchar_t* title) {
    HWND h = CreateWindowW(L"STATIC", title, WS_CHILD | WS_VISIBLE, x, y + 2, w, 22, parent, nullptr, nullptr, nullptr);
    SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.bold_font), TRUE);
    y += 26;
}

static void handle_slider_scroll(HWND sld_hwnd) {
    for (const auto& s : g_app.sliders) {
        if (s.slider == sld_hwnd) {
            int pos = static_cast<int>(SendMessageW(sld_hwnd, TBM_GETPOS, 0, 0));
            float val = s.min_val + (static_cast<float>(pos) / s.steps) * (s.max_val - s.min_val);

            set_slider_label_text(s, val);

            bool alpha_changed = false;
            {
                std::lock_guard<std::mutex> lk(g_app.params_mtx);
                auto& p = g_app.params;
                switch (s.id) {
                    case ID_SLD_POWER: p.power_mw = val; break;
                    case ID_SLD_FREQ: p.frequency_mhz = val; break;
                    case ID_SLD_DIST: p.distance_m = val; break;
                    case ID_SLD_OBSTACLE: p.obstacle_loss_db = val; break;
                    case ID_SLD_WEATHER: p.weather_severity = val * 0.01f; break;
                    case ID_SLD_JAMMER: p.jammer_level = val * 0.01f; break;
                    case ID_SLD_MULTIPATH: p.multipath_amount = val * 0.01f; break;
                    case ID_SLD_INTERF: p.interference_level = val * 0.01f; break;
                    case ID_SLD_INTERF_OFF: p.interference_off_mhz = val; break;
                    case ID_SLD_FREQ_OFF: p.freq_offset_mhz = val; break;
                    case ID_SLD_BW: p.rx_bandwidth_mhz = val; break;
                    case ID_SLD_FADING: p.fading_depth = val * 0.01f; break;
                    case ID_SLD_SNR: p.manual_snr_db = val; break;
                    case ID_SLD_ALPHA: g_app.overlay_alpha_pct = static_cast<int>(roundf(val)); alpha_changed = true; break;
                }
            }
            if (alpha_changed) update_overlay_alpha();
            return;
        }
    }
    if (sld_hwnd == g_app.sld_timeline) {
        int pos = static_cast<int>(SendMessageW(g_app.sld_timeline, TBM_GETPOS, 0, 0));
        double dur = g_app.video_duration_sec;
        if (dur > 0.1) {
            g_app.seek_target_sec = (static_cast<double>(pos) / 1000.0) * dur;
            g_app.seek_requested.store(true);
        }
    }
}

static void scroll_panel_to(int new_y) {
    RECT rc;
    GetClientRect(g_app.panel_hwnd, &rc);
    int vis_h = rc.bottom - rc.top;
    int max_scroll = std::max(0, g_app.panel_content_h - vis_h);
    new_y = std::clamp(new_y, 0, max_scroll);
    int dy = g_app.panel_scroll_y - new_y;
    g_app.panel_scroll_y = new_y;
    if (dy != 0)
        ScrollWindowEx(g_app.panel_hwnd, 0, dy, nullptr, nullptr, nullptr, nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
    SCROLLINFO si{sizeof(SCROLLINFO), SIF_RANGE | SIF_PAGE | SIF_POS, 0, std::max(0, g_app.panel_content_h - 1), static_cast<UINT>(vis_h), new_y, 0};
    SetScrollInfo(g_app.panel_hwnd, SB_VERT, &si, TRUE);
}

static void handle_control_command(HWND hwnd, WPARAM wParam, LPARAM) {
    int id = LOWORD(wParam);
    int code = HIWORD(wParam);
    if (id == ID_BTN_OPEN) {
        wchar_t file[MAX_PATH] = {};
        OPENFILENAMEW ofn{sizeof(OPENFILENAMEW)};
        ofn.hwndOwner = hwnd;
        ofn.lpstrFilter = L"Video Files\0*.mp4;*.mkv;*.avi;*.mov;*.webm;*.ts\0All Files\0*.*\0";
        ofn.lpstrFile = file;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (GetOpenFileNameW(&ofn)) {
            double fps = 25.0, dur = 0.0;
            probe_video_metadata(file, fps, dur);
            {
                std::lock_guard<std::mutex> lk(g_app.params_mtx);
                g_app.video_path = file;
                g_app.video_fps = fps;
                g_app.video_duration_sec = dur;
                g_app.src_mode = SRC_VIDEO_FILE;
                g_app.playing = true;
            }
            g_app.video_pos_sec.store(0.0);
            g_app.reopen_video.store(true);
            SetWindowTextW(g_app.btn_play, L"Pause");
        }
    } else if (id == ID_BTN_TESTCARD) {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        g_app.src_mode = SRC_TEST_CARD;
        g_app.playing = true;
        SetWindowTextW(g_app.btn_play, L"Pause");
        SetWindowTextW(g_app.lbl_timeline, L"Source: PAL/NTSC Test Card");
    } else if (id == ID_BTN_SCREEN) {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        g_app.src_mode = SRC_SCREEN_CAPTURE;
        g_app.playing = true;
        SetWindowTextW(g_app.btn_play, L"Pause");
        SetWindowTextW(g_app.lbl_timeline, L"Source: Live Screen / Game Capture");
    } else if (id == ID_BTN_PLAYPAUSE) {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        g_app.playing = !g_app.playing;
        SetWindowTextW(g_app.btn_play, g_app.playing ? L"Pause" : L"Play");
    } else if (id == ID_BTN_OVERLAY) {
        toggle_overlay_mode();
    } else if (id == ID_BTN_EXPORT_MP4) {
        if (g_app.exporting.load()) return;
        wchar_t file[MAX_PATH] = L"fpv_vrx_output.mp4";
        OPENFILENAMEW ofn{sizeof(OPENFILENAMEW)};
        ofn.hwndOwner = hwnd;
        ofn.lpstrFilter = L"MP4 Video\0*.mp4\0";
        ofn.lpstrFile = file;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrDefExt = L"mp4";
        ofn.Flags = OFN_OVERWRITEPROMPT;
        if (GetSaveFileNameW(&ofn)) {
            EnableWindow(g_app.btn_exp_mp4, FALSE);
            SetWindowTextW(g_app.btn_exp_mp4, L"Exporting...");
            start_export_mp4(file);
        }
    } else if (id == ID_BTN_EXPORT_IQ) {
        wchar_t file[MAX_PATH] = L"vtx_frame_16msps.cf32";
        OPENFILENAMEW ofn{sizeof(OPENFILENAMEW)};
        ofn.hwndOwner = hwnd;
        ofn.lpstrFilter = L"Complex Float32 IQ (*.cf32)\0*.cf32\0All Files\0*.*\0";
        ofn.lpstrFile = file;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrDefExt = L"cf32";
        ofn.Flags = OFN_OVERWRITEPROMPT;
        if (GetSaveFileNameW(&ofn)) export_iq_snapshot(file);
    } else if (id == ID_COMBO_PRESET && code == CBN_SELCHANGE) {
        apply_preset(static_cast<int>(SendMessageW(g_app.cmb_preset, CB_GETCURSEL, 0, 0)));
    } else if (id == ID_COMBO_VIEW && code == CBN_SELCHANGE) {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        g_app.view_mode = static_cast<ViewMode>(SendMessageW(g_app.cmb_view, CB_GETCURSEL, 0, 0));
    } else if (id == ID_COMBO_STD && code == CBN_SELCHANGE) {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        g_app.params.standard = static_cast<int32_t>(SendMessageW(g_app.cmb_std, CB_GETCURSEL, 0, 0));
    } else if (id == ID_COMBO_QUAL && code == CBN_SELCHANGE) {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        g_app.params.quality_mode = static_cast<int32_t>(SendMessageW(g_app.cmb_qual, CB_GETCURSEL, 0, 0));
    } else if (id == ID_CHK_MANUAL_SNR) {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        g_app.params.manual_snr_override = (SendMessageW(g_app.chk_snr, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
    } else if (id == ID_CHK_PREEMP) {
        int v = (SendMessageW(g_app.chk_preemp, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        g_app.params.preemphasis_enabled = v;
        g_app.params.deemphasis_enabled = v;
    } else if (id == ID_CHK_COLORKILLER) {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        g_app.params.color_killer = (SendMessageW(g_app.chk_ck, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
    } else if (id == ID_CHK_OSD) {
        std::lock_guard<std::mutex> lk(g_app.params_mtx);
        g_app.params.show_vtx_osd = (SendMessageW(g_app.chk_osd, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
    }
}

static LRESULT CALLBACK PanelProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_HSCROLL:
            handle_slider_scroll(reinterpret_cast<HWND>(lParam));
            return 0;
        case WM_COMMAND:
            handle_control_command(g_app.hwnd, wParam, lParam);
            return 0;
        case WM_VSCROLL: {
            SCROLLINFO si{sizeof(SCROLLINFO), SIF_ALL};
            GetScrollInfo(hwnd, SB_VERT, &si);
            int y = si.nPos;
            switch (LOWORD(wParam)) {
                case SB_LINEUP: y -= 30; break;
                case SB_LINEDOWN: y += 30; break;
                case SB_PAGEUP: y -= si.nPage; break;
                case SB_PAGEDOWN: y += si.nPage; break;
                case SB_THUMBTRACK: y = si.nTrackPos; break;
            }
            scroll_panel_to(y);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            scroll_panel_to(g_app.panel_scroll_y - (delta / 120) * 48);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void create_controls(HWND main_hwnd) {
    g_app.ui_font = CreateFontW(18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_app.bold_font = CreateFontW(18, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_app.mono_font = CreateFontW(17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

    WNDCLASSEXW pwc{sizeof(WNDCLASSEXW)};
    pwc.lpfnWndProc = PanelProc;
    pwc.hInstance = GetModuleHandleW(nullptr);
    pwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    pwc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    pwc.lpszClassName = L"AnalogFPVPanel";
    RegisterClassExW(&pwc);

    RECT crc;
    GetClientRect(main_hwnd, &crc);
    g_app.panel_hwnd = CreateWindowExW(
        0, pwc.lpszClassName, L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL,
        0, 0, PANEL_WIDTH, crc.bottom,
        main_hwnd, nullptr, pwc.hInstance, nullptr
    );

    HWND p = g_app.panel_hwnd;
    g_app.tooltip_hwnd = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                                         WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                         CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                         p, nullptr, pwc.hInstance, nullptr);
    SendMessageW(g_app.tooltip_hwnd, TTM_SETMAXTIPWIDTH, 0, 360);

    auto mk = [&](HWND h) {
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.ui_font), TRUE);
        return h;
    };

    int xL = 12;
    int colW = 228;
    int xR = xL + colW + 14;
    int fullW = colW * 2 + 14;
    int y = 10;

    g_app.btn_open = mk(CreateWindowW(L"BUTTON", L"Open Video...", WS_CHILD | WS_VISIBLE, xL, y, 114, 28, p, reinterpret_cast<HMENU>(ID_BTN_OPEN), nullptr, nullptr));
    add_tooltip(g_app.btn_open, L"Open MP4/MKV/AVI/MOV file and pass it through the virtual VTX/VRX");
    g_app.btn_test = mk(CreateWindowW(L"BUTTON", L"Test Card", WS_CHILD | WS_VISIBLE, xL + 120, y, 108, 28, p, reinterpret_cast<HMENU>(ID_BTN_TESTCARD), nullptr, nullptr));
    add_tooltip(g_app.btn_test, L"Built-in PAL/NTSC calibration card");
    g_app.btn_screen = mk(CreateWindowW(L"BUTTON", L"Screen Live", WS_CHILD | WS_VISIBLE, xL + 234, y, 114, 28, p, reinterpret_cast<HMENU>(ID_BTN_SCREEN), nullptr, nullptr));
    add_tooltip(g_app.btn_screen, L"Capture desktop or Borderless game live through the analog link");
    g_app.btn_overlay = mk(CreateWindowW(L"BUTTON", L"Overlay F9", WS_CHILD | WS_VISIBLE, xL + 354, y, 116, 28, p, reinterpret_cast<HMENU>(ID_BTN_OVERLAY), nullptr, nullptr));
    add_tooltip(g_app.btn_overlay, L"Click-through fullscreen overlay over games. Toggle anytime with F9");
    y += 34;

    g_app.btn_play = mk(CreateWindowW(L"BUTTON", L"Pause", WS_CHILD | WS_VISIBLE, xL, y, 90, 28, p, reinterpret_cast<HMENU>(ID_BTN_PLAYPAUSE), nullptr, nullptr));
    g_app.btn_exp_mp4 = mk(CreateWindowW(L"BUTTON", L"Export MP4", WS_CHILD | WS_VISIBLE, xL + 96, y, 120, 28, p, reinterpret_cast<HMENU>(ID_BTN_EXPORT_MP4), nullptr, nullptr));
    add_tooltip(g_app.btn_exp_mp4, L"Save processed analog FPV video as MP4 with original audio");
    g_app.btn_exp_iq = mk(CreateWindowW(L"BUTTON", L"Save Radio IQ", WS_CHILD | WS_VISIBLE, xL + 222, y, 130, 28, p, reinterpret_cast<HMENU>(ID_BTN_EXPORT_IQ), nullptr, nullptr));
    add_tooltip(g_app.btn_exp_iq, L"Save raw 5.8 GHz complex float32 IQ samples (.cf32)");
    y += 34;

    g_app.lbl_timeline = mk(CreateWindowW(L"STATIC", L"Hover any slider for explanation", WS_CHILD | WS_VISIBLE, xL, y, fullW, 20, p, nullptr, nullptr, nullptr));
    y += 20;
    g_app.sld_timeline = mk(CreateWindowW(TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, xL, y, fullW, 22, p, reinterpret_cast<HMENU>(ID_SLD_TIMELINE), nullptr, nullptr));
    SendMessageW(g_app.sld_timeline, TBM_SETRANGE, TRUE, MAKELPARAM(0, 1000));
    y += 26;

    g_app.cmb_preset = mk(CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, xL, y, colW, 240, p, reinterpret_cast<HMENU>(ID_COMBO_PRESET), nullptr, nullptr));
    SendMessageW(g_app.cmb_preset, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Preset: Clean (25mW, 50m)"));
    SendMessageW(g_app.cmb_preset, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Preset: Weak Signal (700m)"));
    SendMessageW(g_app.cmb_preset, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Preset: Far Limit (1.35km)"));
    SendMessageW(g_app.cmb_preset, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Preset: Concrete / Echoes"));
    SendMessageW(g_app.cmb_preset, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Preset: Heavy Rain & Fog"));
    SendMessageW(g_app.cmb_preset, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Preset: Signal Jammer"));
    SendMessageW(g_app.cmb_preset, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Preset: Other Drone Nearby"));
    SendMessageW(g_app.cmb_preset, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Preset: Wrong Channel (+2.2MHz)"));
    SendMessageW(g_app.cmb_preset, CB_SETCURSEL, 0, 0);

    g_app.cmb_view = mk(CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, xR, y, colW, 150, p, reinterpret_cast<HMENU>(ID_COMBO_VIEW), nullptr, nullptr));
    SendMessageW(g_app.cmb_view, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"View: Analog Output"));
    SendMessageW(g_app.cmb_view, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"View: Split Compare"));
    SendMessageW(g_app.cmb_view, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"View: Side by Side"));
    SendMessageW(g_app.cmb_view, CB_SETCURSEL, 0, 0);
    y += 32;

    g_app.cmb_std = mk(CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, xL, y, colW, 100, p, reinterpret_cast<HMENU>(ID_COMBO_STD), nullptr, nullptr));
    SendMessageW(g_app.cmb_std, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"PAL 625 (50 Hz)"));
    SendMessageW(g_app.cmb_std, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"NTSC 525 (60 Hz)"));

    g_app.cmb_qual = mk(CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, xR, y, colW, 100, p, reinterpret_cast<HMENU>(ID_COMBO_QUAL), nullptr, nullptr));
    SendMessageW(g_app.cmb_qual, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fast Mode (1 Field)"));
    SendMessageW(g_app.cmb_qual, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Full Interlaced"));
    y += 34;

    int yL = y;
    int yR = y;

    add_section_header(p, xL, yL, colW, L"Flight & Interference");
    add_slider(p, ID_SLD_DIST, xL, yL, colW, L"Flight Distance", 5.0f, 2500.0f, 499, L"m", 0,
               L"How far the drone is. Farther = weaker signal and more static snow.");
    add_slider(p, ID_SLD_OBSTACLE, xL, yL, colW, L"Walls & Trees", 0.0f, 36.0f, 72, L"dB", 1,
               L"How much trees, buildings, or concrete block the signal.");
    add_slider(p, ID_SLD_WEATHER, xL, yL, colW, L"Rain & Fog", 0.0f, 100.0f, 100, L"%", 0,
               L"Bad weather weakens 5.8 GHz radio waves and causes signal shimmer.");
    add_slider(p, ID_SLD_JAMMER, xL, yL, colW, L"Signal Jammer", 0.0f, 100.0f, 100, L"%", 0,
               L"Electronic jammer sweeping the band: heavy static bursts and screen tearing.");
    add_slider(p, ID_SLD_MULTIPATH, xL, yL, colW, L"Wall Echo / Ghosting", 0.0f, 100.0f, 100, L"%", 0,
               L"Radio reflections inside hangars/cities: creates double outlines and color shifts.");
    add_slider(p, ID_SLD_INTERF, xL, yL, colW, L"Other Drone Nearby", 0.0f, 100.0f, 100, L"%", 0,
               L"Another pilot transmitting nearby: creates rolling diagonal stripes.");
    add_slider(p, ID_SLD_INTERF_OFF, xL, yL, colW, L"Other Drone Freq Gap", -5.0f, 5.0f, 100, L"MHz", 1,
               L"Channel distance to the other drone (changes stripe speed and angle).");

    add_section_header(p, xR, yR, colW, L"Drone & Goggles");
    add_slider(p, ID_SLD_POWER, xR, yR, colW, L"Transmitter Power", 25.0f, 1000.0f, 195, L"mW", 0,
               L"Drone VTX power (25 mW for close range, 400-1000 mW for long distance).");
    add_slider(p, ID_SLD_FREQ, xR, yR, colW, L"Radio Channel", 5658.0f, 5945.0f, 287, L"MHz", 0,
               L"5.8 GHz channel frequency.");
    add_slider(p, ID_SLD_FADING, xR, yR, colW, L"Drone Tilt / Wobble", 0.0f, 100.0f, 100, L"%", 0,
               L"Signal dips when the drone flips/turns and antennas lose alignment.");
    add_slider(p, ID_SLD_FREQ_OFF, xR, yR, colW, L"Wrong Channel Drift", -3.0f, 3.0f, 120, L"MHz", 2,
               L"Goggles slightly off-frequency: clips bright whites and shifts picture.");
    add_slider(p, ID_SLD_BW, xR, yR, colW, L"Filter Width / Sharpness", 8.0f, 22.0f, 56, L"MHz", 1,
               L"Narrower = less static noise, Wider = sharper white edges.");
    add_slider(p, ID_SLD_SNR, xR, yR, colW, L"Manual Static Noise", -4.0f, 38.0f, 84, L"dB", 1,
               L"Direct Signal-to-Noise (only active when 'Use Manual Noise' is checked).");
    add_slider(p, ID_SLD_ALPHA, xR, yR, colW, L"Overlay Transparency", 35.0f, 100.0f, 65, L"%", 0,
               L"Visibility of Overlay F9 over the game (100% = full goggles, 65% = see-through).");

    y = std::max(yL, yR) + 6;

    g_app.chk_snr = mk(CreateWindowW(L"BUTTON", L"Use Manual Noise", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                     xL, y, colW, 22, p, reinterpret_cast<HMENU>(ID_CHK_MANUAL_SNR), nullptr, nullptr));
    add_tooltip(g_app.chk_snr, L"Ignore distance/power math and use the Manual Static Noise slider directly");

    g_app.chk_preemp = mk(CreateWindowW(L"BUTTON", L"Realistic FM Sparks", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                        xR, y, colW, 22, p, reinterpret_cast<HMENU>(ID_CHK_PREEMP), nullptr, nullptr));
    add_tooltip(g_app.chk_preemp, L"Physical FM pre-emphasis/de-emphasis that creates authentic analog sparklies");
    y += 26;

    g_app.chk_ck = mk(CreateWindowW(L"BUTTON", L"B&W on Weak Signal", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                    xL, y, colW, 22, p, reinterpret_cast<HMENU>(ID_CHK_COLORKILLER), nullptr, nullptr));
    add_tooltip(g_app.chk_ck, L"Real goggles drop color and turn black & white when signal gets weak");

    g_app.chk_osd = mk(CreateWindowW(L"BUTTON", L"Show Drone HUD (OSD)", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                     xR, y, colW, 22, p, reinterpret_cast<HMENU>(ID_CHK_OSD), nullptr, nullptr));
    add_tooltip(g_app.chk_osd, L"Draws drone OSD before radio transmission so it degrades realistically");
    y += 28;

    g_app.lbl_hint = mk(CreateWindowW(L"STATIC", L"Hotkeys in game: F9 = Overlay | F10 = Opacity", WS_CHILD | WS_VISIBLE, xL, y, fullW, 22, p, nullptr, nullptr, nullptr));
    y += 28;

    g_app.panel_content_h = y;
    scroll_panel_to(0);
    sync_controls_from_params();
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE:
            create_controls(hwnd);
            RegisterHotKey(hwnd, HOTKEY_OVERLAY, 0, VK_F9);
            RegisterHotKey(hwnd, HOTKEY_ALPHA, 0, VK_F10);
            return 0;

        case WM_SIZE:
            if (!g_app.overlay_mode && g_app.panel_hwnd) {
                RECT rc;
                GetClientRect(hwnd, &rc);
                MoveWindow(g_app.panel_hwnd, 0, 0, PANEL_WIDTH, rc.bottom - rc.top, TRUE);
                scroll_panel_to(g_app.panel_scroll_y);
            }
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            paint_window(hwnd);
            return 0;

        case WM_HOTKEY:
            if (wParam == HOTKEY_OVERLAY) {
                toggle_overlay_mode();
                return 0;
            } else if (wParam == HOTKEY_ALPHA && g_app.overlay_mode) {
                {
                    std::lock_guard<std::mutex> lk(g_app.params_mtx);
                    if (g_app.overlay_alpha_pct > 82) g_app.overlay_alpha_pct = 72;
                    else if (g_app.overlay_alpha_pct > 55) g_app.overlay_alpha_pct = 48;
                    else g_app.overlay_alpha_pct = 96;
                }
                update_overlay_alpha();
                sync_controls_from_params();
                return 0;
            }
            break;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE && g_app.overlay_mode) {
                toggle_overlay_mode();
                return 0;
            }
            break;

        case WM_APP_FRAME_READY: {
            if (!g_app.overlay_mode && g_app.src_mode == SRC_VIDEO_FILE && g_app.video_duration_sec > 0.1) {
                double pos = g_app.video_pos_sec.load();
                double dur = g_app.video_duration_sec;
                int p_i = static_cast<int>(pos);
                int d_i = static_cast<int>(dur);
                wchar_t tb[64];
                std::swprintf(tb, 64, L"Timeline: %02d:%02d / %02d:%02d", p_i / 60, p_i % 60, d_i / 60, d_i % 60);
                SetWindowTextW(g_app.lbl_timeline, tb);
                int sld_pos = std::clamp(static_cast<int>((pos / dur) * 1000.0), 0, 1000);
                SendMessageW(g_app.sld_timeline, TBM_SETPOS, TRUE, sld_pos);
            }
            RECT client;
            GetClientRect(hwnd, &client);
            if (!g_app.overlay_mode) client.left = PANEL_WIDTH;
            InvalidateRect(hwnd, &client, FALSE);
            return 0;
        }

        case WM_APP_EXPORT_DONE:
            SetWindowTextW(g_app.btn_exp_mp4, L"Export MP4");
            EnableWindow(g_app.btn_exp_mp4, TRUE);
            MessageBoxW(hwnd, wParam ? L"MP4 exported successfully!" : L"MP4 export failed (check ffmpeg).",
                        L"AnalogFPV Export", MB_OK | (wParam ? MB_ICONINFORMATION : MB_ICONERROR));
            return 0;

        case WM_COMMAND:
            handle_control_command(hwnd, wParam, lParam);
            return 0;

        case WM_DESTROY:
            UnregisterHotKey(hwnd, HOTKEY_OVERLAY);
            UnregisterHotKey(hwnd, HOTKEY_ALPHA);
            g_app.running.store(false);
            close_decoder_process();
            if (g_app.worker.joinable()) g_app.worker.join();
            if (g_app.export_thread.joinable()) g_app.export_thread.join();
            if (g_app.ui_font) DeleteObject(g_app.ui_font);
            if (g_app.bold_font) DeleteObject(g_app.bold_font);
            if (g_app.mono_font) DeleteObject(g_app.mono_font);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    enable_dpi_awareness();

    INITCOMMONCONTROLSEX icex{sizeof(INITCOMMONCONTROLSEX), ICC_BAR_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icex);

    vtx_default_params(&g_app.params);

    WNDCLASSEXW wc{sizeof(WNDCLASSEXW)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"AnalogFPVSimWnd";
    RegisterClassExW(&wc);

    g_app.hwnd = CreateWindowExW(
        0, wc.lpszClassName,
        L"AnalogFPV Simulator - Real Physical CVBS / 5.8 GHz FM VTX / RF / VRX",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1440, 860,
        nullptr, nullptr, hInst, nullptr
    );
    if (!g_app.hwnd) return 1;

    SetWindowDisplayAffinity(g_app.hwnd, WDA_EXCLUDEFROMCAPTURE);

    ShowWindow(g_app.hwnd, nCmdShow);
    UpdateWindow(g_app.hwnd);

    g_app.worker = std::thread(worker_loop);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
