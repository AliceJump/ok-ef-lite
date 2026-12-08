#pragma once

#include "../core/config_store.h"
#include "../vision/vision_avx2.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace okef {

enum class CaptureBackend {
    Wgc = 0,
    PrintWindow,
    BitBlt
};

enum class InteractionBackend {
    PostMessageBg = 0,
    SendInputFg
};

struct GameWindowInfo {
    HWND hwnd{nullptr};
    DWORD pid{0};
    std::wstring title;
    std::wstring exe_path;
    int client_w{0};
    int client_h{0};
    bool is_16_9{false};
    bool is_minimized{false};
    bool is_foreground{false};

    bool connected() const noexcept { return hwnd != nullptr && IsWindow(hwnd) && client_w > 0 && client_h > 0; }
};

struct ScheduledTaskEntry {
    std::string name;
    std::string task_arg;
    std::string time_hhmm;
    std::string status;
};

struct ZiplineNode {
    std::string id;
    std::string map_id;
    double x{0.0};
    double z{0.0};
    double max_range_m{80.0};
    bool is_shared{false};
};

struct PosePacket {
    bool valid{false};
    bool has_heading{false};
    bool flow_alive{true};
    std::string map_id;
    std::string health_state; // "ok", "decoding", "no_connection", "missed_handshake", "handshake_pending", "backend_down"
    double x{0.0};
    double y{0.0};
    double z{0.0};
    double heading_deg{0.0};
    double speed{0.0};
    double age_s{0.0};
    int flow_id{-1};
};

class Win32Device {
public:
    Win32Device();
    ~Win32Device();

    // Window discovery & launch
    GameWindowInfo refresh_game_window();
    GameWindowInfo current_window() const;
    bool launch_game(const std::wstring& configured_path = {}, std::string* err = nullptr);
    bool bring_to_front();
    bool close_game(bool force_kill = false);

    // Capture (WGC / PrintWindow / BitBlt) + optional UID privacy mask
    void set_capture_backend(CaptureBackend backend) noexcept { capture_backend_ = backend; }
    CaptureBackend capture_backend() const noexcept { return capture_backend_; }
    void set_uid_mask_enabled(bool enabled) noexcept { mask_uid_ = enabled; }
    bool capture_frame(FrameBuffer& out, std::string* err = nullptr);
    bool capture_wgc_window(HWND hwnd, int client_w, int client_h, FrameBuffer& out, std::string* err = nullptr);
    void release_wgc() noexcept;

    // EfInteraction (Background PostMessageW & Foreground SendInput with cursor save/restore)
    void set_interaction_backend(InteractionBackend backend) noexcept { interaction_backend_ = backend; }
    InteractionBackend interaction_backend() const noexcept { return interaction_backend_; }

    bool click(int client_x, int client_y, int button = 0, int hold_ms = 35);
    bool click_norm(double nx, double ny, int button = 0, int hold_ms = 35);
    bool click_with_modifier(WORD mod_vk, int client_x, int client_y, int button = 0, int hold_ms = 35);
    bool drag_scan_area(NormBox area, int rows = 5, int row_duration_ms = 160);
    bool drag_client(int x0, int y0, int x1, int y1, int duration_ms = 240);
    bool move_cursor_smooth(double nx0, double ny0, double nx1, double ny1, int duration_ms = 300);
    bool drag_norm_fg(double nx0, double ny0, double nx1, double ny1, int duration_ms = 300);
    bool move_mouse_delta(int dx, int dy, bool activate = true, int steps = 2, int step_delay_ms = 5);
    bool scroll_client(int client_x, int client_y, int wheel_delta);
    bool rotate_camera_yaw(double delta_deg, double pixels_per_deg = 8.4);
    bool send_key(std::string_view key_name, int hold_ms = 40);
    bool key_down(std::string_view key_name);
    bool key_up(std::string_view key_name);
    static WORD parse_vk(std::string_view key_name) noexcept;
    static bool is_key_down_async(std::string_view key_name) noexcept;

    // EndCommandMixin & Post-Task System Actions
    static bool is_process_running(std::wstring_view exe_name);
    static bool run_external_command(std::string_view cmd, std::string_view work_dir, bool wait_exit,
                                     bool skip_if_running, std::string* err = nullptr);
    static bool execute_post_action(std::string_view action_zh, Win32Device& dev, std::string* err = nullptr);

    // Windows Task Scheduler (schtasks.exe)
    static std::vector<ScheduledTaskEntry> list_scheduled_tasks();
    static bool create_scheduled_task(std::string_view name, std::string_view task_class, std::string_view hhmm,
                                      std::string* err = nullptr);
    static bool delete_scheduled_task(std::string_view name, std::string* err = nullptr);

    // Network services: Official Map Zipline Query, Local Experimental Pose HTTP Probe, SMTP Email
    static bool fetch_official_ziplines(std::string_view content_token, std::string_view map_id,
                                        std::vector<ZiplineNode>& out, std::string* err = nullptr);
    static PosePacket poll_experimental_pose(int port = 8765);
    static bool send_smtp_notification(const JsonVal& email_cfg, std::string_view subject,
                                       std::string_view html_body, std::string* err = nullptr);

    // Diagnostics bundle exporter (logs + configs + latest screenshot + _boxes.json sidecar + SHA-256 manifest)
    static bool export_diagnostics_bundle(const std::filesystem::path& app_root,
                                          const AppConfigStore& store,
                                          const FrameBuffer* latest_frame,
                                          const JsonVal& latest_boxes,
                                          std::filesystem::path& out_bundle_dir,
                                          std::string* err = nullptr);

private:
    bool capture_print_window(HWND hwnd, int w, int h, FrameBuffer& out);
    bool capture_bitblt(HWND hwnd, int w, int h, FrameBuffer& out);

    mutable std::mutex mutex_;
    GameWindowInfo win_info_{};
    CaptureBackend capture_backend_{CaptureBackend::Wgc};
    InteractionBackend interaction_backend_{InteractionBackend::PostMessageBg};
    bool mask_uid_{true};

    struct WgcState;
    std::mutex wgc_mutex_;
    std::unique_ptr<WgcState> wgc_;
};

} // namespace okef
