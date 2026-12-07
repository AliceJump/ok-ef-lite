#include "config_store.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace okef {

namespace {

std::string trim_ascii(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
        ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
        --b;
    return std::string(s.substr(a, b - a));
}

std::string account_name_from_line(std::string_view raw_line) {
    std::string line = trim_ascii(raw_line);
    if (line.empty() || line[0] == '#')
        return {};
    auto comma = line.find(',');
    if (comma != std::string::npos)
        line = trim_ascii(std::string_view(line).substr(0, comma));
    return line;
}

std::string random_account_id() {
    std::uint8_t rnd[6]{};
    BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    char hex[16]{};
    std::snprintf(hex, sizeof(hex), "%02x%02x%02x%02x%02x%02x", rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5]);
    return std::string("acc_") + hex;
}

std::vector<std::string> as_key_list(const JsonVal& v) {
    std::vector<std::string> out;
    if (v.is_string()) {
        out.push_back(v.as_string());
    } else if (v.is_array()) {
        for (const auto& item : v.as_array()) {
            if (item.is_string())
                out.push_back(item.as_string());
        }
    }
    return out;
}

bool is_button_config(const JsonVal* meta) {
    if (!meta || !meta->is_object())
        return false;
    if (meta->get("type").as_string() == "button")
        return true;
    return !meta->contains("type") && (meta->contains("buttons") || meta->contains("has_callback"));
}

std::string choice_key_for_value(const JsonVal& val) {
    if (val.is_bool())
        return val.as_bool() ? "true" : "false";
    if (val.is_string())
        return val.as_string();
    return val.to_display_string();
}

} // namespace

bool AppConfigStore::init(const PakArchive& pak, const std::filesystem::path& config_dir, std::string* error_out) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_dir_ = config_dir;
    std::error_code ec;
    std::filesystem::create_directories(config_dir_, ec);

    PakView mv = pak.find("manifest.json");
    if (!mv.valid()) {
        if (error_out)
            *error_out = "manifest.json missing in okef.pak";
        return false;
    }
    JsonVal root;
    if (!JsonVal::parse(mv.as_string(), root, error_out))
        return false;

    version_ = root.get("version").is_string() ? root.get("version").as_string() : "v2.4.12";
    app_name_ = root.get("app_name").is_string() ? root.get("app_name").as_string() : "OK-EF";
    links_ = root.get("links");

    daily_fixed_order_.clear();
    for (const auto& item : root.get("daily_fixed_order").as_array()) {
        if (item.is_string())
            daily_fixed_order_.push_back(item.as_string());
    }

    // World areas from data/world_map.json if available
    world_areas_.clear();
    if (PakView wmv = pak.find("data/world_map.json"); wmv.valid()) {
        JsonVal wm = JsonVal::parse_or_null(wmv.as_string());
        if (wm.is_object()) {
            for (const auto& kv : wm.as_object())
                world_areas_.push_back(kv.first);
        } else if (wm.is_array()) {
            for (const auto& item : wm.as_array()) {
                if (item.is_string())
                    world_areas_.push_back(item.as_string());
                else if (item.is_object() && item.get("name").is_string())
                    world_areas_.push_back(item.get("name").as_string());
            }
        }
    }

    tasks_.clear();
    for (const auto& tj : root.get("tasks").as_array()) {
        TaskSchema ts;
        ts.module = tj.get("module").as_string();
        ts.class_name = tj.get("class_name").as_string();
        ts.is_trigger = tj.get("is_trigger").as_bool(false);
        ts.name = tj.get("name").as_string();
        ts.description = tj.get("description").as_string();
        ts.group_name = tj.get("group_name").as_string();
        ts.group_icon = tj.get("group_icon").as_string();
        ts.workspace_id = tj.get("workspace_id").as_string();
        ts.tab_id = tj.get("tab_id").as_string();
        ts.daily_section = tj.get("daily_section").as_string();
        if (const auto* dr = tj.find("daily_roster"); dr && dr->is_array() && dr->size() >= 2) {
            ts.daily_group_title = dr->as_array()[0].as_string();
            ts.daily_enable_key = dr->as_array()[1].as_string();
        }
        ts.support_multi_account = tj.get("support_multi_account").as_bool(false);
        ts.account_config_blacklist = as_key_list(tj.get("account_config_blacklist"));
        ts.account_config_whitelist = as_key_list(tj.get("account_config_whitelist"));
        ts.account_config_defaults = tj.get("account_config_defaults");
        ts.default_config = tj.get("default_config");
        ts.config_description = tj.get("config_description");
        ts.config_type = tj.get("config_type");
        ts.default_config_group = tj.get("default_config_group");
        tasks_.push_back(std::move(ts));
    }

    global_configs_.clear();
    for (const auto& gj : root.get("global_configs").as_array()) {
        GlobalConfigSchema gs;
        gs.name = gj.get("name").as_string();
        gs.title = gj.get("title").as_string();
        gs.description = gj.get("description").as_string();
        gs.target_tab = gj.get("target_tab").as_string();
        gs.default_config = gj.get("default_config");
        gs.config_description = gj.get("config_description");
        gs.config_type = gj.get("config_type");
        if (gs.name == "Daily Region Config" && world_areas_.empty()) {
            if (const auto* rl = gs.config_type.find("地区列表"); rl && rl->is_object()) {
                world_areas_ = as_key_list(rl->get("options"));
            }
        }
        global_configs_.push_back(std::move(gs));
    }

    i18n_.clear();
    const JsonVal& i18n_j = root.get("i18n");
    if (i18n_j.is_object()) {
        for (const auto& [loc, map_j] : i18n_j.as_object()) {
            if (!map_j.is_object())
                continue;
            auto& dst = i18n_[loc];
            for (const auto& [k, v] : map_j.as_object()) {
                if (v.is_string())
                    dst[k] = v.as_string();
            }
        }
    }

    config_cache_.clear();
    load_account_store_nolock();

    // Sync locale from Basic Options if persisted
    JsonVal basic = load_json_file_nolock(config_dir_ / "Basic Options.json");
    if (basic.is_object() && basic.get("界面语言").is_string()) {
        locale_ = basic.get("界面语言").as_string();
    }
    return true;
}

const TaskSchema* AppConfigStore::find_task(std::string_view class_or_name) const noexcept {
    for (const auto& t : tasks_) {
        if (t.class_name == class_or_name || t.name == class_or_name)
            return &t;
    }
    return nullptr;
}

const GlobalConfigSchema* AppConfigStore::find_global_config(std::string_view name) const noexcept {
    for (const auto& g : global_configs_) {
        if (g.name == name || g.title == name)
            return &g;
    }
    return nullptr;
}

std::string AppConfigStore::locale() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return locale_;
}

void AppConfigStore::set_locale(std::string_view loc) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        locale_ = std::string(loc);
    }
    set_global_config_value("Basic Options", "界面语言", JsonVal(std::string(loc)));
}

std::string AppConfigStore::tr(std::string_view key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto lit = i18n_.find(locale_);
    if (lit != i18n_.end()) {
        auto kit = lit->second.find(std::string(key));
        if (kit != lit->second.end() && !kit->second.empty())
            return kit->second;
    }
    return std::string(key);
}

JsonVal AppConfigStore::load_json_file_nolock(const std::filesystem::path& p) const {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec))
        return JsonVal(nullptr);
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs)
        return JsonVal(nullptr);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return JsonVal::parse_or_null(oss.str());
}

bool AppConfigStore::atomic_write_json_nolock(const std::filesystem::path& p, const JsonVal& data) const {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    auto tmp = p;
    tmp += L".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs)
            return false;
        std::string txt = data.dump(2);
        ofs.write(txt.data(), static_cast<std::streamsize>(txt.size()));
        ofs.flush();
        if (!ofs.good())
            return false;
    }
    if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

JsonVal AppConfigStore::get_task_config(std::string_view class_name, std::string_view account_id_or_user) const {
    const TaskSchema* ts = find_task(class_name);
    if (!ts)
        return JsonVal::object();

    JsonVal merged = ts->default_config.is_object() ? ts->default_config : JsonVal::object();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string key(ts->class_name);
        auto it = config_cache_.find(key);
        if (it == config_cache_.end()) {
            JsonVal disk = load_json_file_nolock(config_dir_ / (key + ".json"));
            if (!disk.is_object() && !ts->name.empty())
                disk = load_json_file_nolock(config_dir_ / (ts->name + ".json"));
            it = config_cache_.emplace(key, disk.is_object() ? std::move(disk) : JsonVal::object()).first;
        }
        for (const auto& [k, v] : it->second.as_object()) {
            merged.set(k, v);
        }
    }

    if (!account_id_or_user.empty()) {
        JsonVal ov = get_account_task_overrides(account_id_or_user, ts->class_name);
        for (const auto& [k, v] : ov.as_object()) {
            merged.set(k, v);
        }
    }
    return merged;
}

bool AppConfigStore::set_task_config_value(std::string_view class_name, std::string_view key, JsonVal val) {
    JsonVal cur = get_task_config(class_name);
    cur.set(key, std::move(val));
    return save_task_config(class_name, cur);
}

bool AppConfigStore::save_task_config(std::string_view class_name, const JsonVal& full_cfg) {
    const TaskSchema* ts = find_task(class_name);
    std::string cname = ts ? ts->class_name : std::string(class_name);
    JsonVal merged = (ts && ts->default_config.is_object()) ? ts->default_config : JsonVal::object();
    if (full_cfg.is_object()) {
        for (const auto& [k, v] : full_cfg.as_object())
            merged.set(k, v);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    config_cache_[cname] = merged;
    return atomic_write_json_nolock(config_dir_ / (cname + ".json"), merged);
}

bool AppConfigStore::reset_task_config(std::string_view class_name) {
    const TaskSchema* ts = find_task(class_name);
    if (!ts)
        return false;
    return save_task_config(ts->class_name, ts->default_config);
}

JsonVal AppConfigStore::get_global_config(std::string_view config_name) const {
    const GlobalConfigSchema* gs = find_global_config(config_name);
    JsonVal merged = (gs && gs->default_config.is_object()) ? gs->default_config : JsonVal::object();
    std::string cname = gs ? gs->name : std::string(config_name);
    std::lock_guard<std::mutex> lock(mutex_);
    std::string ckey = "global::" + cname;
    auto it = config_cache_.find(ckey);
    if (it == config_cache_.end()) {
        JsonVal disk = load_json_file_nolock(config_dir_ / (cname + ".json"));
        it = config_cache_.emplace(ckey, disk.is_object() ? std::move(disk) : JsonVal::object()).first;
    }
    for (const auto& [k, v] : it->second.as_object())
        merged.set(k, v);
    return merged;
}

bool AppConfigStore::set_global_config_value(std::string_view config_name, std::string_view key, JsonVal val) {
    JsonVal cur = get_global_config(config_name);
    cur.set(key, std::move(val));
    return save_global_config(config_name, cur);
}

bool AppConfigStore::save_global_config(std::string_view config_name, const JsonVal& full_cfg) {
    const GlobalConfigSchema* gs = find_global_config(config_name);
    std::string cname = gs ? gs->name : std::string(config_name);
    JsonVal merged = (gs && gs->default_config.is_object()) ? gs->default_config : JsonVal::object();
    if (full_cfg.is_object()) {
        for (const auto& [k, v] : full_cfg.as_object())
            merged.set(k, v);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (cname == "Basic Options" && merged.get("界面语言").is_string())
        locale_ = merged.get("界面语言").as_string();
    config_cache_["global::" + cname] = merged;
    return atomic_write_json_nolock(config_dir_ / (cname + ".json"), merged);
}

std::vector<std::string> AppConfigStore::visible_config_keys(const JsonVal& current_cfg,
                                                             const JsonVal& default_cfg,
                                                             const JsonVal& config_type,
                                                             const JsonVal& /*default_groups*/) {
    // Collect ordered candidate keys
    std::vector<std::string> all_keys;
    std::unordered_set<std::string> seen;
    auto add_from = [&](const JsonVal& obj) {
        if (!obj.is_object())
            return;
        for (const auto& [k, _] : obj.as_object()) {
            if (k.empty() || k[0] == '_')
                continue;
            const auto* meta = config_type.find(k);
            if (meta && meta->is_object() && meta->get("hidden").as_bool(false))
                continue;
            if (seen.insert(k).second)
                all_keys.push_back(k);
        }
    };
    add_from(default_cfg);
    add_from(current_cfg);
    add_from(config_type);

    // Determine which keys are controlled by any sub_configs
    std::unordered_set<std::string> all_controlled;
    if (config_type.is_object()) {
        for (const auto& [parent_k, meta] : config_type.as_object()) {
            (void)parent_k;
            const auto* sc = meta.find("sub_configs");
            if (!sc || !sc->is_object())
                continue;
            for (const auto& [_, child_list] : sc->as_object()) {
                for (const auto& ck : as_key_list(child_list))
                    all_controlled.insert(ck);
            }
        }
    }

    // Recursively unlock active sub_configs starting from root (uncontrolled) fields
    std::unordered_set<std::string> unlocked;
    for (const auto& k : all_keys) {
        if (!all_controlled.contains(k))
            unlocked.insert(k);
    }

    bool changed = true;
    int guard = 0;
    while (changed && guard++ < 16) {
        changed = false;
        for (const auto& k : all_keys) {
            if (!unlocked.contains(k))
                continue;
            const auto* meta = config_type.find(k);
            if (!meta || !meta->is_object())
                continue;
            const auto* sc = meta->find("sub_configs");
            if (!sc || !sc->is_object())
                continue;
            const JsonVal* val_p = current_cfg.find(k);
            if (!val_p)
                val_p = default_cfg.find(k);
            if (!val_p)
                continue;
            std::string choice = choice_key_for_value(*val_p);
            const auto* branch = sc->find(choice);
            if (!branch && val_p->is_bool())
                branch = sc->find(val_p->as_bool() ? "True" : "False");
            if (branch) {
                for (const auto& ck : as_key_list(*branch)) {
                    if (unlocked.insert(ck).second)
                        changed = true;
                }
            }
        }
    }

    std::vector<std::string> visible;
    visible.reserve(all_keys.size());
    for (const auto& k : all_keys) {
        if (unlocked.contains(k))
            visible.push_back(k);
    }
    return visible;
}

ParamPreviewModel AppConfigStore::build_task_param_preview(std::string_view class_name) const {
    ParamPreviewModel result;
    const TaskSchema* ts = find_task(class_name);
    if (!ts)
        return result;

    JsonVal cfg = get_task_config(ts->class_name);
    const JsonVal& def_cfg = ts->default_config;
    const JsonVal& cfg_type = ts->config_type;
    const JsonVal& def_grp = ts->default_config_group;

    // 1. Build ordered static groups
    std::vector<std::pair<std::string, std::vector<std::string>>> groups;
    auto find_grp = [&](std::string_view gname) -> std::vector<std::string>* {
        for (auto& kv : groups) {
            if (kv.first == gname)
                return &kv.second;
        }
        return nullptr;
    };
    if (def_grp.is_object()) {
        for (const auto& [gname, children] : def_grp.as_object()) {
            groups.emplace_back(gname, as_key_list(children));
        }
    }

    // Check find_group_selector
    if (cfg_type.is_object() && !groups.empty()) {
        for (const auto& [k, meta] : cfg_type.as_object()) {
            (void)k;
            if (!meta.is_object() || meta.get("type").as_string() != "drop_down")
                continue;
            const auto* opts = meta.find("options");
            const auto* rules = meta.find("sub_configs");
            if (!opts || !opts->is_array() || !rules || !rules->is_object())
                continue;
            bool match_all = true;
            for (const auto& [gname, gchildren] : groups) {
                const auto* r = rules->find(gname);
                if (!r || as_key_list(*r) != gchildren) {
                    match_all = false;
                    break;
                }
            }
            if (match_all) {
                for (const auto& [rname, rchildren] : rules->as_object()) {
                    if (auto* gp = find_grp(rname))
                        *gp = as_key_list(rchildren);
                    else
                        groups.emplace_back(rname, as_key_list(rchildren));
                }
                break;
            }
        }
    }

    std::unordered_set<std::string> pure_group_labels;
    for (const auto& [gname, _] : groups) {
        if (!def_cfg.contains(gname) && !cfg.contains(gname))
            pure_group_labels.insert(gname);
    }

    struct RawRule {
        std::string label;
        std::vector<std::string> keys;
    };
    struct FieldInfo {
        std::string key;
        std::vector<RawRule> rules;
    };

    auto rule_val_label = [&](std::string_view choice, bool is_bool) -> std::string {
        if (is_bool) {
            if (choice == "true" || choice == "True")
                return tr("开");
            if (choice == "false" || choice == "False")
                return tr("关");
        }
        return tr(choice);
    };

    std::vector<FieldInfo> fields;
    std::unordered_map<std::string, std::size_t> field_idx;
    auto try_add_field = [&](const std::string& key) {
        if (key.empty() || key[0] == '_' || field_idx.contains(key) || pure_group_labels.contains(key))
            return;
        const auto* meta = cfg_type.find(key);
        if (meta && meta->is_object() && meta->get("hidden").as_bool(false))
            return;
        if (is_button_config(meta))
            return;
        if (!cfg.contains(key) && !def_cfg.contains(key) && (!meta || !meta->is_object()))
            return;

        FieldInfo fi;
        fi.key = key;
        if (meta && meta->is_object()) {
            if (const auto* sc = meta->find("sub_configs"); sc && sc->is_object()) {
                bool is_b = cfg.get(key).is_bool() || def_cfg.get(key).is_bool();
                for (const auto& [ch, ch_keys] : sc->as_object()) {
                    auto kl = as_key_list(ch_keys);
                    if (!kl.empty())
                        fi.rules.push_back({rule_val_label(ch, is_b), std::move(kl)});
                }
            }
        }
        field_idx[key] = fields.size();
        fields.push_back(std::move(fi));
    };

    if (cfg.is_object())
        for (const auto& [k, _] : cfg.as_object()) try_add_field(k);
    if (def_cfg.is_object())
        for (const auto& [k, _] : def_cfg.as_object()) try_add_field(k);
    if (cfg_type.is_object())
        for (const auto& [k, _] : cfg_type.as_object()) try_add_field(k);

    if (fields.empty())
        return result;

    // Rule 1: Static group absorbs its own sub_configs
    for (auto& [gname, gchildren] : groups) {
        auto it = field_idx.find(gname);
        if (it == field_idx.end())
            continue;
        std::unordered_set<std::string> decl(gchildren.begin(), gchildren.end());
        for (const auto& r : fields[it->second].rules) {
            for (const auto& ck : r.keys) {
                if (decl.insert(ck).second)
                    gchildren.push_back(ck);
            }
        }
    }

    std::unordered_set<std::string> group_children;
    for (const auto& [_, gc] : groups)
        for (const auto& ck : gc) group_children.insert(ck);

    std::unordered_set<std::string> controlled_all;
    auto collect_ctrl = [&](auto& self, const std::string& k, std::unordered_set<std::string>& seen) -> void {
        auto it = field_idx.find(k);
        if (it == field_idx.end())
            return;
        for (const auto& r : fields[it->second].rules) {
            for (const auto& ck : r.keys) {
                if (!field_idx.contains(ck) || seen.contains(ck))
                    continue;
                if (controlled_all.insert(ck).second) {
                    seen.insert(ck);
                    self(self, ck, seen);
                    seen.erase(ck);
                }
            }
        }
    };
    for (const auto& f : fields) {
        if (!f.rules.empty()) {
            std::unordered_set<std::string> seen{f.key};
            collect_ctrl(collect_ctrl, f.key, seen);
        }
    }

    std::unordered_set<std::string> group_names_set;
    for (const auto& [gn, _] : groups) group_names_set.insert(gn);

    std::vector<std::string> cond_parents;
    std::unordered_set<std::string> cond_parent_set;
    for (const auto& f : fields) {
        if (!group_names_set.contains(f.key) && !group_children.contains(f.key) &&
            !controlled_all.contains(f.key) && !f.rules.empty()) {
            cond_parents.push_back(f.key);
            cond_parent_set.insert(f.key);
        }
    }

    std::unordered_set<std::string> rendered;
    constexpr int kCondNestCap = 2;

    auto make_badge = [&](const std::vector<RawRule>& rules) -> std::string {
        std::string out;
        for (std::size_t i = 0; i < rules.size(); ++i) {
            if (i)
                out += "；";
            out += rules[i].label + "→";
            for (std::size_t j = 0; j < rules[i].keys.size(); ++j) {
                if (j)
                    out += "、";
                out += tr(rules[i].keys[j]);
            }
        }
        return out;
    };

    auto render_item = [&](auto& self_item, auto& self_cond, const std::string& key,
                           std::vector<ParamPreviewNode>& dst, int depth) -> void {
        if (rendered.contains(key) || !field_idx.contains(key))
            return;
        rendered.insert(key);
        const auto& fi = fields[field_idx[key]];
        ParamPreviewNode node;
        node.type = ParamPreviewNode::Type::Item;
        node.key = key;
        node.label = tr(key);
        if (!fi.rules.empty() && depth >= kCondNestCap)
            node.badge = make_badge(fi.rules);
        dst.push_back(std::move(node));
        if (!fi.rules.empty() && depth < kCondNestCap)
            self_cond(self_item, self_cond, key, fi.rules, dst, depth);
    };

    auto append_cond_node = [&](auto& self_item, auto& self_cond, const std::string& key,
                                const std::vector<RawRule>& rules, std::vector<ParamPreviewNode>& dst,
                                int depth) -> bool {
        bool has_pending = false;
        for (const auto& r : rules) {
            for (const auto& ck : r.keys) {
                if (field_idx.contains(ck) && !rendered.contains(ck)) {
                    has_pending = true;
                    break;
                }
            }
        }
        if (!has_pending)
            return false;
        rendered.insert(key);
        ParamPreviewNode cnode;
        cnode.type = ParamPreviewNode::Type::CondGroup;
        cnode.key = key;
        cnode.label = tr(key);
        cnode.tag = tr("显隐组");
        for (const auto& r : rules) {
            ParamPreviewNode::Rule pr;
            pr.label = r.label;
            for (const auto& ck : r.keys)
                self_item(self_item, self_cond, ck, pr.nodes, depth + 1);
            pr.count = static_cast<int>(pr.nodes.size());
            cnode.rules.push_back(std::move(pr));
        }
        dst.push_back(std::move(cnode));
        return true;
    };

    // Render top-level static groups
    std::unordered_set<std::string> nested_groups;
    for (const auto& [gn, gc] : groups) {
        for (const auto& ck : gc) {
            if (group_names_set.contains(ck) && ck != gn)
                nested_groups.insert(ck);
        }
    }

    for (const auto& [gn, gc] : groups) {
        if (nested_groups.contains(gn))
            continue;
        ParamPreviewModel::Block blk;
        blk.type = "static";
        blk.key = gn;
        blk.name = tr(gn);
        for (const auto& ck : gc) {
            render_item(render_item, append_cond_node, ck, blk.nodes, 0);
        }
        blk.count = static_cast<int>(blk.nodes.size());
        result.blocks.push_back(std::move(blk));
    }

    // Root condition groups
    std::unordered_set<std::string> skipped_cond;
    for (const auto& cpk : cond_parents) {
        const auto& rules = fields[field_idx[cpk]].rules;
        bool has_pending = false;
        for (const auto& r : rules)
            for (const auto& ck : r.keys)
                if (field_idx.contains(ck) && !rendered.contains(ck))
                    has_pending = true;
        if (!has_pending) {
            skipped_cond.insert(cpk);
            continue;
        }
        rendered.insert(cpk);
        ParamPreviewModel::Block blk;
        blk.type = "cond";
        blk.key = cpk;
        blk.name = tr(cpk);
        blk.tag = tr("显隐组");
        for (const auto& r : rules) {
            ParamPreviewNode::Rule pr;
            pr.label = r.label;
            for (const auto& ck : r.keys)
                render_item(render_item, append_cond_node, ck, pr.nodes, 1);
            pr.count = static_cast<int>(pr.nodes.size());
            blk.rules.push_back(std::move(pr));
        }
        result.blocks.push_back(std::move(blk));
    }

    // Orphan others
    std::vector<std::string> others;
    for (const auto& f : fields) {
        if (!rendered.contains(f.key) && !group_names_set.contains(f.key) &&
            (!cond_parent_set.contains(f.key) || skipped_cond.contains(f.key))) {
            others.push_back(f.key);
        }
    }
    if (!others.empty()) {
        ParamPreviewModel::Block blk;
        blk.type = "others";
        blk.name = groups.empty() ? tr("参数") : tr("其他参数");
        for (const auto& ok : others)
            render_item(render_item, append_cond_node, ok, blk.nodes, 0);
        blk.count = static_cast<int>(others.size());
        result.blocks.push_back(std::move(blk));
    }

    return result;
}

void AppConfigStore::load_account_store_nolock() {
    auto p = config_dir_ / "account_scoped_overrides.json";
    JsonVal d = load_json_file_nolock(p);
    if (!d.is_object()) {
        account_store_ = JsonVal::object();
        account_store_.set("account_list_text", JsonVal(""));
        account_store_.set("account_registry", JsonVal::object());
        account_store_.set("accounts", JsonVal::object());
        account_store_.set("map_contents", JsonVal::object());
        return;
    }
    if (!d.contains("account_list_text")) d.set("account_list_text", JsonVal(""));
    if (!d.get("account_registry").is_object()) d.set("account_registry", JsonVal::object());
    if (!d.get("accounts").is_object()) d.set("accounts", JsonVal::object());
    if (!d.get("map_contents").is_object()) d.set("map_contents", JsonVal::object());
    account_store_ = std::move(d);
}

bool AppConfigStore::save_account_store_nolock() const {
    return atomic_write_json_nolock(config_dir_ / "account_scoped_overrides.json", account_store_);
}

std::string AppConfigStore::get_account_list_text() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return account_store_.get("account_list_text").as_string();
}

AccountSyncSummary AppConfigStore::sync_account_list_text(std::string_view text) {
    std::lock_guard<std::mutex> lock(mutex_);
    AccountSyncSummary sum;
    std::vector<std::string> valid_users;

    std::size_t pos = 0;
    while (pos <= text.size()) {
        auto nl = text.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        std::string trimmed = trim_ascii(line);
        if (!trimmed.empty()) {
            std::string uname = account_name_from_line(trimmed);
            if (uname.empty()) {
                sum.invalid_count++;
            } else {
                valid_users.push_back(uname);
            }
        }
        if (nl == std::string_view::npos)
            break;
        pos = nl + 1;
    }
    sum.total_valid = static_cast<int>(valid_users.size());

    JsonVal& reg = *account_store_.find_mut("account_registry");
    const JsonVal& accs = account_store_.get("accounts");
    const JsonVal& maps = account_store_.get("map_contents");

    std::unordered_set<std::string> keep_ids;
    std::string cleaned_text;
    for (std::size_t i = 0; i < valid_users.size(); ++i) {
        const auto& u = valid_users[i];
        if (i)
            cleaned_text.push_back('\n');
        cleaned_text += u;

        std::string found_id;
        for (const auto& [aid, meta] : reg.as_object()) {
            if (meta.get("username").as_string() == u) {
                found_id = aid;
                break;
            }
        }
        if (!found_id.empty()) {
            sum.reused_count++;
        } else {
            do {
                found_id = random_account_id();
            } while (reg.contains(found_id));
            JsonVal meta = JsonVal::object();
            meta.set("username", JsonVal(u));
            JsonVal aliases = JsonVal::array();
            aliases.push_back(JsonVal(u));
            meta.set("aliases", std::move(aliases));
            reg.set(found_id, std::move(meta));
            sum.created_count++;
        }
        keep_ids.insert(found_id);
    }

    for (const auto& [aid, _] : accs.as_object()) keep_ids.insert(aid);
    for (const auto& [aid, _] : maps.as_object()) keep_ids.insert(aid);

    std::vector<std::string> to_drop;
    for (const auto& [aid, _] : reg.as_object()) {
        if (!keep_ids.contains(aid))
            to_drop.push_back(aid);
    }
    for (const auto& aid : to_drop)
        reg.erase(aid);

    account_store_.set("account_list_text", JsonVal(cleaned_text));
    save_account_store_nolock();
    return sum;
}

std::vector<AccountEntry> AppConfigStore::list_accounts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<AccountEntry> out;
    const JsonVal& reg = account_store_.get("account_registry");
    const JsonVal& accs = account_store_.get("accounts");
    const JsonVal& maps = account_store_.get("map_contents");

    for (const auto& [aid, meta] : reg.as_object()) {
        AccountEntry e;
        e.account_id = aid;
        e.username = meta.get("username").as_string();
        e.aliases = as_key_list(meta.get("aliases"));
        e.map_content = maps.get(aid).as_string();
        if (const auto* tm = accs.find(aid); tm && tm->is_object())
            e.overridden_task_count = static_cast<int>(tm->size());
        out.push_back(std::move(e));
    }
    return out;
}

std::string AppConfigStore::resolve_account_id(std::string_view username, bool create_if_missing) {
    std::string u = trim_ascii(username);
    if (u.empty())
        return {};
    std::lock_guard<std::mutex> lock(mutex_);
    JsonVal& reg = *account_store_.find_mut("account_registry");
    if (reg.contains(u))
        return u;
    for (const auto& [aid, meta] : reg.as_object()) {
        if (meta.get("username").as_string() == u)
            return aid;
    }
    if (!create_if_missing)
        return {};
    std::string nid;
    do {
        nid = random_account_id();
    } while (reg.contains(nid));
    JsonVal meta = JsonVal::object();
    meta.set("username", JsonVal(u));
    JsonVal aliases = JsonVal::array();
    aliases.push_back(JsonVal(u));
    meta.set("aliases", std::move(aliases));
    reg.set(nid, std::move(meta));
    save_account_store_nolock();
    return nid;
}

JsonVal AppConfigStore::get_account_task_overrides(std::string_view account, std::string_view task_class) const {
    std::string a = trim_ascii(account);
    if (a.empty() || task_class.empty())
        return JsonVal::object();
    std::lock_guard<std::mutex> lock(mutex_);
    const JsonVal& reg = account_store_.get("account_registry");
    const JsonVal& accs = account_store_.get("accounts");
    std::string aid = reg.contains(a) ? a : "";
    if (aid.empty()) {
        for (const auto& [id, meta] : reg.as_object()) {
            if (meta.get("username").as_string() == a) {
                aid = id;
                break;
            }
        }
    }
    if (!aid.empty()) {
        if (const auto* tm = accs.find(aid); tm && tm->is_object()) {
            if (const auto* ov = tm->find(task_class); ov && ov->is_object())
                return *ov;
        }
    }
    return JsonVal::object();
}

JsonVal AppConfigStore::get_account_task_diff(std::string_view account, std::string_view task_class) const {
    JsonVal base = get_task_config(task_class);
    JsonVal ov = get_account_task_overrides(account, task_class);
    JsonVal diff = JsonVal::object();
    for (const auto& [k, v] : ov.as_object()) {
        const auto* bp = base.find(k);
        if (!bp || *bp != v)
            diff.set(k, v);
    }
    return diff;
}

bool AppConfigStore::set_account_task_overrides(std::string_view account, std::string_view task_class,
                                                const JsonVal& overrides) {
    std::string aid = resolve_account_id(account, true);
    if (aid.empty() || task_class.empty())
        return false;
    JsonVal base = get_task_config(task_class);
    JsonVal clean_diff = JsonVal::object();
    if (overrides.is_object()) {
        for (const auto& [k, v] : overrides.as_object()) {
            const auto* bp = base.find(k);
            if (!bp || *bp != v)
                clean_diff.set(k, v);
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    JsonVal& accs = *account_store_.find_mut("accounts");
    JsonVal tm = accs.get(aid).is_object() ? accs.get(aid) : JsonVal::object();
    if (clean_diff.as_object().empty())
        tm.erase(task_class);
    else
        tm.set(task_class, std::move(clean_diff));
    if (tm.as_object().empty())
        accs.erase(aid);
    else
        accs.set(aid, std::move(tm));
    return save_account_store_nolock();
}

bool AppConfigStore::clear_account_task_overrides(std::string_view account, std::string_view task_class) {
    return set_account_task_overrides(account, task_class, JsonVal::object());
}

std::string AppConfigStore::get_account_map_content(std::string_view account) const {
    std::string a = trim_ascii(account);
    if (a.empty())
        return {};
    std::lock_guard<std::mutex> lock(mutex_);
    const JsonVal& reg = account_store_.get("account_registry");
    const JsonVal& maps = account_store_.get("map_contents");
    std::string aid = reg.contains(a) ? a : "";
    if (aid.empty()) {
        for (const auto& [id, meta] : reg.as_object()) {
            if (meta.get("username").as_string() == a) {
                aid = id;
                break;
            }
        }
    }
    return aid.empty() ? std::string{} : maps.get(aid).as_string();
}

bool AppConfigStore::set_account_map_content(std::string_view account, std::string_view content) {
    std::string aid = resolve_account_id(account, true);
    if (aid.empty())
        return false;
    std::string c = trim_ascii(content);
    std::lock_guard<std::mutex> lock(mutex_);
    JsonVal& maps = *account_store_.find_mut("map_contents");
    if (c.empty())
        maps.erase(aid);
    else
        maps.set(aid, JsonVal(c));
    return save_account_store_nolock();
}

std::vector<std::string> AppConfigStore::resolve_region_areas(std::string_view mode,
                                                              const std::vector<std::string>& selected) const {
    std::unordered_set<std::string> sel(selected.begin(), selected.end());
    std::vector<std::string> out;
    const bool include_only = (mode == "仅执行所选地区");
    for (const auto& area : world_areas_) {
        const bool in_sel = sel.contains(area);
        if (include_only ? in_sel : !in_sel)
            out.push_back(area);
    }
    return out;
}

NavProfile AppConfigStore::nav_profile_for_width(int frame_width) const {
    NavProfile prof;
    if (frame_width <= 0)
        frame_width = 1920;
    JsonVal nav = get_global_config("Nav Config");
    auto check_tier = [&](const char* tier_name, int tier_w) -> bool {
        if (frame_width != tier_w)
            return false;
        double sc = nav.get(std::string(tier_name) + "比例尺(米/像素)").as_number(0.0);
        std::string mat = nav.get(std::string(tier_name) + "轴映射(逗号4值)").as_string();
        if (sc > 0.0 && !mat.empty()) {
            prof.scale = sc;
            prof.map_to_world = mat;
            prof.tier = tier_name;
            prof.source = std::string(tier_name) + "档位(" + std::to_string(tier_w) + "px)";
            return true;
        }
        return false;
    };
    if (check_tier("1K", 1920) || check_tier("2K", 2560) || check_tier("4K", 3840))
        return prof;
    double c = nav.get("比例尺常数(米)").as_number(1706.5);
    if (c <= 0.0)
        c = 1706.5;
    prof.scale = c / static_cast<double>(frame_width);
    char buf[96]{};
    std::snprintf(buf, sizeof(buf), "%.6f,0,0,-%.6f", prof.scale, prof.scale);
    prof.map_to_world = buf;
    prof.tier.clear();
    prof.source = "比例尺常数/宽度(" + std::to_string(frame_width) + "px)";
    return prof;
}

bool AppConfigStore::export_bundle_json(const std::filesystem::path& out_file, std::string* err) const {
    JsonVal bundle = JsonVal::object();
    bundle.set("version", JsonVal(version_));
    JsonVal tasks_obj = JsonVal::object();
    for (const auto& t : tasks_)
        tasks_obj.set(t.class_name, get_task_config(t.class_name));
    bundle.set("tasks", std::move(tasks_obj));

    JsonVal globals_obj = JsonVal::object();
    for (const auto& g : global_configs_)
        globals_obj.set(g.name, get_global_config(g.name));
    bundle.set("globals", std::move(globals_obj));

    {
        std::lock_guard<std::mutex> lock(mutex_);
        bundle.set("accounts", account_store_);
    }
    if (!atomic_write_json_nolock(out_file, bundle)) {
        if (err)
            *err = "无法写入配置导出文件";
        return false;
    }
    return true;
}

bool AppConfigStore::import_bundle_json(const std::filesystem::path& in_file, std::string* err) {
    JsonVal bundle = load_json_file_nolock(in_file);
    if (!bundle.is_object()) {
        if (err)
            *err = "配置文件格式无效";
        return false;
    }
    if (const auto* tj = bundle.find("tasks"); tj && tj->is_object()) {
        for (const auto& [cname, cfg] : tj->as_object()) {
            if (cfg.is_object())
                save_task_config(cname, cfg);
        }
    }
    if (const auto* gj = bundle.find("globals"); gj && gj->is_object()) {
        for (const auto& [gname, cfg] : gj->as_object()) {
            if (cfg.is_object())
                save_global_config(gname, cfg);
        }
    }
    if (const auto* aj = bundle.find("accounts"); aj && aj->is_object()) {
        std::lock_guard<std::mutex> lock(mutex_);
        account_store_ = *aj;
        save_account_store_nolock();
    }
    return true;
}

} // namespace okef
