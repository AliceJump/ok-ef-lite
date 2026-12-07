#pragma once

#include "json_val.h"
#include "pak_archive.h"

#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace okef {

struct TaskSchema {
    std::string module;
    std::string class_name;
    bool is_trigger{false};
    std::string name;
    std::string description;
    std::string group_name;
    std::string group_icon;
    std::string workspace_id;  // 02_DAILY, 03_OPERATIONS, 05_DEVELOPER
    std::string tab_id;        // DIJIANG, COMBAT, REWARDS, OTHERS, WORLD, AUTO, DUNGEON, DEBUG
    std::string daily_section;
    std::string daily_group_title;
    std::string daily_enable_key;
    bool support_multi_account{false};
    std::vector<std::string> account_config_blacklist;
    std::vector<std::string> account_config_whitelist;
    JsonVal account_config_defaults;
    JsonVal default_config;
    JsonVal config_description;
    JsonVal config_type;
    JsonVal default_config_group;
};

struct GlobalConfigSchema {
    std::string name;
    std::string title;
    std::string description;
    std::string target_tab; // GLOBAL, NOTICE, SETTINGS
    JsonVal default_config;
    JsonVal config_description;
    JsonVal config_type;
};

struct NavProfile {
    double scale{0.8888};
    std::string map_to_world{"0.8888,0,0,-0.8888"};
    std::string source{"1K档位(1920px)"};
    std::string tier{"1K"};
};

struct ParamPreviewNode {
    enum class Type { Item, StaticGroup, CondGroup };
    Type type{Type::Item};
    std::string key;
    std::string label;
    std::string badge;
    std::string tag;
    int count{0};
    struct Rule {
        std::string label;
        int count{0};
        std::vector<ParamPreviewNode> nodes;
    };
    std::vector<ParamPreviewNode> nodes;
    std::vector<Rule> rules;
};

struct ParamPreviewModel {
    struct Block {
        std::string type; // "static", "cond", "others"
        std::string key;
        std::string name;
        std::string tag;
        int count{0};
        std::vector<ParamPreviewNode> nodes;
        std::vector<ParamPreviewNode::Rule> rules;
    };
    std::vector<Block> blocks;
    bool empty() const noexcept { return blocks.empty(); }
};

struct AccountEntry {
    std::string account_id;
    std::string username; // Phone number / identifier
    std::vector<std::string> aliases;
    std::string map_content;
    int overridden_task_count{0};
};

struct AccountSyncSummary {
    int total_valid{0};
    int invalid_count{0};
    int reused_count{0};
    int created_count{0};
};

class AppConfigStore {
public:
    AppConfigStore() = default;

    bool init(const PakArchive& pak, const std::filesystem::path& config_dir, std::string* error_out = nullptr);

    const std::string& version() const noexcept { return version_; }
    const std::string& app_name() const noexcept { return app_name_; }
    const JsonVal& links() const noexcept { return links_; }
    const std::vector<std::string>& daily_fixed_order() const noexcept { return daily_fixed_order_; }

    const std::vector<TaskSchema>& tasks() const noexcept { return tasks_; }
    const TaskSchema* find_task(std::string_view class_or_name) const noexcept;

    const std::vector<GlobalConfigSchema>& global_configs() const noexcept { return global_configs_; }
    const GlobalConfigSchema* find_global_config(std::string_view name) const noexcept;

    // Localization
    std::string locale() const;
    void set_locale(std::string_view loc);
    std::string tr(std::string_view key) const;

    // Task & Global Config read/write (persisted to configs/<Name>.json)
    JsonVal get_task_config(std::string_view class_name, std::string_view account_id_or_user = {}) const;
    bool set_task_config_value(std::string_view class_name, std::string_view key, JsonVal val);
    bool save_task_config(std::string_view class_name, const JsonVal& full_cfg);
    bool reset_task_config(std::string_view class_name);

    JsonVal get_global_config(std::string_view config_name) const;
    bool set_global_config_value(std::string_view config_name, std::string_view key, JsonVal val);
    bool save_global_config(std::string_view config_name, const JsonVal& full_cfg);

    // Visibility rules (sub_configs evaluation)
    static std::vector<std::string> visible_config_keys(const JsonVal& current_cfg,
                                                        const JsonVal& default_cfg,
                                                        const JsonVal& config_type,
                                                        const JsonVal& default_groups = JsonVal::object());

    // Eye Popup ParamPreviewModel (1:1 port of src/core/param_preview_model.py)
    ParamPreviewModel build_task_param_preview(std::string_view class_name) const;

    // Multi-account phone-number registry & per-account overrides (configs/account_scoped_overrides.json)
    std::string get_account_list_text() const;
    AccountSyncSummary sync_account_list_text(std::string_view text);
    std::vector<AccountEntry> list_accounts() const;
    std::string resolve_account_id(std::string_view username, bool create_if_missing = false);
    JsonVal get_account_task_overrides(std::string_view account, std::string_view task_class) const;
    JsonVal get_account_task_diff(std::string_view account, std::string_view task_class) const;
    bool set_account_task_overrides(std::string_view account, std::string_view task_class, const JsonVal& overrides);
    bool clear_account_task_overrides(std::string_view account, std::string_view task_class);
    std::string get_account_map_content(std::string_view account) const;
    bool set_account_map_content(std::string_view account, std::string_view content);

    // Region & Navigation adaptive helpers
    std::vector<std::string> resolve_region_areas(std::string_view mode, const std::vector<std::string>& selected) const;
    NavProfile nav_profile_for_width(int frame_width) const;

    // Export / Import all configs
    bool export_bundle_json(const std::filesystem::path& out_file, std::string* err = nullptr) const;
    bool import_bundle_json(const std::filesystem::path& in_file, std::string* err = nullptr);

    const std::filesystem::path& config_dir() const noexcept { return config_dir_; }

private:
    JsonVal load_json_file_nolock(const std::filesystem::path& p) const;
    bool atomic_write_json_nolock(const std::filesystem::path& p, const JsonVal& data) const;
    void load_account_store_nolock();
    bool save_account_store_nolock() const;

    mutable std::mutex mutex_;
    std::filesystem::path config_dir_;
    std::string version_{"v2.4.12"};
    std::string app_name_{"OK-EF"};
    std::string locale_{"zh_CN"};
    JsonVal links_;
    std::vector<std::string> daily_fixed_order_;
    std::vector<std::string> world_areas_;
    std::vector<TaskSchema> tasks_;
    std::vector<GlobalConfigSchema> global_configs_;
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> i18n_;

    mutable std::unordered_map<std::string, JsonVal> config_cache_;
    JsonVal account_store_;
};

} // namespace okef
