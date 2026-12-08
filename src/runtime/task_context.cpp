#include "task_context.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace okef {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string to_lower_copy(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::vector<std::uint32_t> decode_utf8_codepoints(std::string_view s) {
    std::vector<std::uint32_t> cps;
    cps.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        unsigned char c0 = static_cast<unsigned char>(s[i]);
        if (c0 < 0x80u) {
            cps.push_back(c0);
            ++i;
        } else if ((c0 & 0xE0u) == 0xC0u && i + 1 < s.size()) {
            std::uint32_t cp = ((c0 & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            cps.push_back(cp);
            i += 2;
        } else if ((c0 & 0xF0u) == 0xE0u && i + 2 < s.size()) {
            std::uint32_t cp = ((c0 & 0x0Fu) << 12) |
                               ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                               (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            cps.push_back(cp);
            i += 3;
        } else if ((c0 & 0xF8u) == 0xF0u && i + 3 < s.size()) {
            std::uint32_t cp = ((c0 & 0x07u) << 18) |
                               ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                               ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                               (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
            cps.push_back(cp);
            i += 4;
        } else {
            cps.push_back(c0);
            ++i;
        }
    }
    return cps;
}

void rgb_to_hsv_opencv(std::uint8_t r, std::uint8_t g, std::uint8_t b, int& h_out, int& s_out, int& v_out) noexcept {
    const int maxc = std::max({static_cast<int>(r), static_cast<int>(g), static_cast<int>(b)});
    const int minc = std::min({static_cast<int>(r), static_cast<int>(g), static_cast<int>(b)});
    const int diff = maxc - minc;
    v_out = maxc;
    s_out = (maxc == 0) ? 0 : (diff * 255) / maxc;
    if (diff == 0) {
        h_out = 0;
        return;
    }
    double hd = 0.0;
    if (maxc == r)
        hd = 60.0 * (static_cast<int>(g) - static_cast<int>(b)) / static_cast<double>(diff);
    else if (maxc == g)
        hd = 120.0 + 60.0 * (static_cast<int>(b) - static_cast<int>(r)) / static_cast<double>(diff);
    else
        hd = 240.0 + 60.0 * (static_cast<int>(r) - static_cast<int>(g)) / static_cast<double>(diff);
    if (hd < 0.0)
        hd += 360.0;
    h_out = std::clamp(static_cast<int>(std::llround(hd * 0.5)), 0, 179);
}

constexpr std::string_view kPickBlackList[] = {
    "协议核心", "激活箱子"
};

constexpr std::string_view kProduciblePlants[] = {
    "琼叶参", "金石稻", "芽针", "锦草", "苦叶椒",
    "砂叶", "灰芦麦", "柑实", "荞花", "酮化灌木"
};

constexpr std::string_view kPickablePlantVariants[] = {
    "荆刺芽针", "蓬茸锦草", "黯银柑实", "映火荞花"
};

constexpr std::string_view kPickWhiteList[] = {
    "采集", "打开", "触碰", "激活",
    "萤壳虫", "灼壳虫", "荞花", "灰芦麦", "苦叶椒", "柑实", "芽针", "砂叶",
    "柱状菌", "酮化灌木", "多齿叶", "血菌", "星门菌", "黯石", "武陵石", "燎石",
    "玉化叶", "岩天使叶", "荆刺芽针", "蓬茸锦草", "黯银柑实", "映火荞花",
    "蓝铁矿", "紫晶矿", "源矿", "原木",
    "兽肉", "虫肉", "新笋", "虬兽的须", "彪兽的长绒", "球刺兽的肝脏",
    "水灯虫的灯坠", "软骨碎屑", "驮兽粪便", "大斧角", "异色油脂", "刺鼻干肉",
    "草籽干粉", "苦涩麦粉", "异香石", "晶城锭", "肖像石", "陈酿",
    "黑水", "气泡水", "坚韧的水", "大弩", "拳甲", "斧刃"
};

struct KvPair {
    std::string_view zh;
    std::string_view en;
};

constexpr KvPair kWarehouseCatMap[] = {
    {"矿物", "minerals"},
    {"植物", "plants"},
    {"产物", "products"},
    {"采集材料", "gathering_materials"},
    {"培养素材", "cultivation_materials"},
    {"可用道具", "consumables"},
    {"生产工具", "industrial_equipment"},
};

constexpr KvPair kItemTranslationMap[] = {
    {"琼叶参种子", "qiongleaf_ginseng_seeds"},
    {"琼叶参", "qiongleaf_ginseng"},
    {"芽针", "bud_needle"},
    {"金石稻种子", "goldstone_rice_seeds"},
    {"金石稻", "goldstone_rice"},
    {"荆刺芽针", "thorned_bud_needle"},
    {"蓬茸锦草", "fluffy_brocade_grass"},
    {"芽针种子", "bud_needle_seeds"},
    {"锦草种子", "brocade_grass_seeds"},
    {"苦叶椒种子", "bitterleaf_pepper_seeds"},
    {"苦叶椒", "bitterleaf_pepper"},
    {"锦草", "brocade_grass"},
    {"砂叶种子", "sandleaf_seeds"},
    {"清水", "fresh_water"},
    {"砂叶", "sandleaf"},
    {"蓝铁矿", "bluesteel_ore"},
    {"荞花种子", "buckwheat_flower_seeds"},
    {"柑实种子", "citrusfruit_seeds"},
    {"酮化树种", "ketone_tree_seeds"},
    {"灰芦麦", "ash_reed_wheat"},
    {"灰芦麦种子", "ash_reed_wheat_seeds"},
    {"紫晶矿", "amethyst_ore"},
    {"源矿", "source_ore"},
    {"酮化灌木", "ketone_shrub"},
    {"原木", "raw_timber"},
    {"黯银柑实", "dusksilver_citrusfruit"},
    {"柑实", "citrusfruit"},
    {"映火荞花", "emberlit_buckwheat_flower"},
    {"荞花", "buckwheat_flower"},
    {"速成陈酿", "rapid_brew"},
    {"球刺兽的肝脏", "spinebeast_liver"},
    {"天然气泡水", "natural_sparkling_water"},
    {"坚韧的水", "toughened_water"},
    {"新笋", "fresh_bamboo_shoot"},
    {"导能肖像石", "conductive_portrait_stone"},
    {"彪兽的长绒", "fierce_beast_long_fur"},
    {"甜腻黑水", "sweet_blackwater"},
    {"破城者拳甲", "citybreaker_gauntlet"},
    {"天然晶城锭", "natural_crystal_ingot"},
    {"苦涩麦粉", "bitter_grain_flour"},
    {"灼壳虫", "scorchshell_bug"},
    {"浸雾大弩", "mist_soaked_great_crossbow"},
    {"中空异香石", "hollow_aromatic_stone"},
    {"刺鼻干肉", "pungent_dried_meat"},
    {"大斧角", "great_axe_horn"},
    {"崩碎斧刃", "shattered_axe_blade"},
    {"异色油脂", "iridescent_grease"},
    {"水灯虫的灯坠", "water_lantern_bug_pendant"},
    {"虫肉", "insect_meat"},
    {"软骨碎屑", "cartilage_fragments"},
    {"虬兽的须", "beast_whiskers"},
    {"坚硬异香石", "hard_aromatic_stone"},
    {"高能异香石", "high_energy_aromatic_stone"},
    {"兽肉", "beast_meat"},
    {"草籽干粉", "dried_grass_seed_powder"},
    {"萤壳虫", "glow_shell_bug"},
    {"驮兽粪便", "pack_beast_dung"},
    {"至晶多齿叶", "supreme_crystal_multitooth_leaf"},
    {"血菌", "blood_fungus"},
    {"中红柱状菌", "medium_red_column_fungus"},
    {"重黯石", "heavy_duskstone"},
    {"纯晶多齿叶", "pure_crystal_multitooth_leaf"},
    {"重红柱状菌", "heavy_red_column_fungus"},
    {"中黯石", "medium_duskstone"},
    {"受蚀玉化叶", "eroded_jade_leaf"},
    {"岩天使叶", "rock_angel_leaf"},
    {"星门菌", "star_gate_fungus"},
    {"武陵石", "wuling_stone"},
    {"燎石", "blazestone"},
    {"轻黯石", "light_duskstone"},
    {"晶化多齿叶", "crystallized_multitooth_leaf"},
    {"轻红柱状菌", "light_red_column_fungus"},
    {"液化息壤", "liquefied_xi_soil"},
    {"息壤", "xi_soil"},
    {"芽针溶液", "bud_needle_solution"},
    {"低容武陵电池", "low_capacity_wuling_battery"},
    {"中容谷地电池", "medium_capacity_valley_battery"},
    {"高容谷地电池", "high_capacity_valley_battery"},
    {"钢块", "steel_block"},
    {"高晶纤维", "high_crystal_fiber"},
    {"致密碳粉末", "dense_carbon_powder"},
    {"致密源石粉末", "dense_source_ore_powder"},
    {"蓝铁块", "bluesteel_block"},
    {"紫晶纤维", "amethyst_fiber"},
    {"碳块", "carbon_block"},
    {"晶体外壳", "crystal_shell"},
    {"紫晶粉末", "amethyst_powder"},
    {"竹笋炒肉", "stir_fried_bamboo_with_meat"},
    {"炝炒时蔬", "quick_fried_seasonal_vegetables"},
    {"武陵炒饭", "wuling_fried_rice"},
    {"锦草凉茶", "brocade_grass_herbal_tea"},
    {"神秘气泡饮料", "mysterious_sparkling_drink"},
    {"荞愈胶囊", "buckheal_capsule"},
    {"柑实冲剂", "citrusfruit_concentrate"},
    {"工业爆炸物", "industrial_explosive"},
    {"简易镇痛药膏", "basic_pain_relief_ointment"},
    {"秘方醒神茶", "secret_awakening_tea"},
    {"高级航天建材", "advanced_aerospace_materials"},
    {"基础航天建材", "basic_aerospace_materials"},
    {"武陵调度券", "wuling_dispatch_ticket"},
    {"谷地调度券", "valley_dispatch_ticket"},
    {"据点发展值", "outpost_development_points"},
    {"信用", "credits"},
};

} // namespace

bool AutoPickRules::should_skip_pick(std::string_view item_name, bool skip_producible) noexcept {
    for (auto blk : kPickBlackList) {
        if (item_name.find(blk) != std::string_view::npos)
            return true;
    }
    if (!skip_producible)
        return false;
    for (auto var : kPickablePlantVariants) {
        if (item_name.find(var) != std::string_view::npos)
            return false;
    }
    for (auto plant : kProduciblePlants) {
        if (item_name.find(plant) != std::string_view::npos)
            return true;
    }
    return false;
}

bool AutoPickRules::is_whitelisted(std::string_view item_name) noexcept {
    for (auto w : kPickWhiteList) {
        if (item_name.find(w) != std::string_view::npos)
            return true;
    }
    return false;
}

std::string_view ZhEnData::translate_item_en(std::string_view item_zh) noexcept {
    for (const auto& kv : kItemTranslationMap) {
        if (kv.zh == item_zh)
            return kv.en;
    }
    return {};
}

std::string_view ZhEnData::warehouse_category_en(std::string_view category_zh) noexcept {
    for (const auto& kv : kWarehouseCatMap) {
        if (kv.zh == category_zh)
            return kv.en;
    }
    return {};
}

std::optional<int> TaskContext::edit_distance_utf8(std::string_view left, std::string_view right,
                                                   std::optional<int> max_dist) {
    auto a = decode_utf8_codepoints(left);
    auto b = decode_utf8_codepoints(right);
    if (a.size() > b.size())
        std::swap(a, b);
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());
    if (max_dist.has_value() && (m - n) > *max_dist)
        return std::nullopt;

    std::vector<int> prev(static_cast<std::size_t>(n + 1));
    for (int j = 0; j <= n; ++j)
        prev[static_cast<std::size_t>(j)] = j;

    std::vector<int> cur(static_cast<std::size_t>(n + 1));
    for (int i = 1; i <= m; ++i) {
        cur[0] = i;
        int row_min = i;
        for (int j = 1; j <= n; ++j) {
            int cost = (a[static_cast<std::size_t>(j - 1)] == b[static_cast<std::size_t>(i - 1)]) ? 0 : 1;
            int v = std::min({cur[static_cast<std::size_t>(j - 1)] + 1,
                              prev[static_cast<std::size_t>(j)] + 1,
                              prev[static_cast<std::size_t>(j - 1)] + cost});
            cur[static_cast<std::size_t>(j)] = v;
            row_min = std::min(row_min, v);
        }
        if (max_dist.has_value() && row_min > *max_dist)
            return std::nullopt;
        prev.swap(cur);
    }
    int d = prev[static_cast<std::size_t>(n)];
    if (max_dist.has_value() && d > *max_dist)
        return std::nullopt;
    return d;
}

FrameBuffer TaskContext::apply_hsv_isolator(const ImageView& src, std::string_view hsv_preset, bool invert) {
    FrameBuffer out;
    if (!src.valid())
        return out;
    out.allocate(src.width, src.height, 0xFF000000u);

    std::string key = to_lower_copy(hsv_preset);
    int h_min = 0, h_max = 179, s_min = 0, s_max = 255, v_min = 0, v_max = 255;
    if (key == "white" || key == "white_text") {
        h_min = 0; h_max = 179; s_min = 0; s_max = 55; v_min = 185; v_max = 255;
    } else if (key == "gold_text" || key == "gold" || key == "yellow") {
        h_min = 14; h_max = 38; s_min = 90; s_max = 255; v_min = 150; v_max = 255;
    } else if (key == "dark_gray_text" || key == "dark_gray") {
        h_min = 0; h_max = 179; s_min = 0; s_max = 65; v_min = 30; v_max = 140;
    } else if (key == "cyan") {
        h_min = 78; h_max = 105; s_min = 90; s_max = 255; v_min = 130; v_max = 255;
    } else if (key == "red") {
        h_min = -15; h_max = 15; s_min = 100; s_max = 255; v_min = 130; v_max = 255;
    }

    for (int y = 0; y < src.height; ++y) {
        const std::uint32_t* srow = src.pixels + static_cast<std::size_t>(y) * src.stride;
        std::uint32_t* drow = out.pixels.data() + static_cast<std::size_t>(y) * out.width;
        for (int x = 0; x < src.width; ++x) {
            std::uint32_t px = srow[x];
            std::uint8_t b = static_cast<std::uint8_t>(px & 0xFFu);
            std::uint8_t g = static_cast<std::uint8_t>((px >> 8) & 0xFFu);
            std::uint8_t r = static_cast<std::uint8_t>((px >> 16) & 0xFFu);
            int h = 0, s = 0, v = 0;
            rgb_to_hsv_opencv(r, g, b, h, s, v);
            bool h_ok = (h_min >= 0) ? (h >= h_min && h <= h_max) : (h <= h_max || h >= (180 + h_min));
            bool keep = h_ok && (s >= s_min && s <= s_max) && (v >= v_min && v <= v_max);
            if (invert)
                keep = !keep;
            drow[x] = keep ? (px | 0xFF000000u) : 0xFF000000u;
        }
    }
    return out;
}

TaskContext::TaskContext(const PakArchive& pak,
                         AppConfigStore& store,
                         Win32Device& device,
                         TemplateBank& templates,
                         OcrEngine& ocr,
                         std::string task_name,
                         WaitFn wait_fn,
                         LogFn log_fn,
                         OverlayFn overlay_fn,
                         bool* daily_boat_confirmed)
    : pak_(pak),
      store_(store),
      device_(device),
      templates_(templates),
      ocr_(ocr),
      task_name_(std::move(task_name)),
      stage_banner_(task_name_),
      wait_fn_(std::move(wait_fn)),
      log_fn_(std::move(log_fn)),
      overlay_fn_(std::move(overlay_fn)),
      daily_boat_confirmed_(daily_boat_confirmed ? daily_boat_confirmed : &local_boat_confirmed_) {}

void TaskContext::publish_arrow_overlay(bool has_arrow, double angle_deg, std::string_view banner,
                                        const std::vector<OverlayBoxItem>& boxes) {
    if (arrow_overlay_fn_) {
        arrow_overlay_fn_(has_arrow, angle_deg, banner, boxes);
    } else {
        set_stage_banner(banner);
        publish_overlay(boxes);
    }
}

std::string TaskContext::select_resolution_feature(const TemplateBank& bank, std::string_view base_name, int frame_w) {
    std::array<std::string_view, 3> suffixes = {"", "_2k", "_4k"};
    if (frame_w >= 3800)
        suffixes = {"_4k", "_2k", ""};
    else if (frame_w >= 2500)
        suffixes = {"_2k", "_4k", ""};

    for (auto suf : suffixes) {
        std::string cand = std::string(base_name) + std::string(suf);
        if (bank.meta(cand) != nullptr)
            return cand;
    }
    return std::string(base_name);
}

std::string TaskContext::resolve_hotkey(const JsonVal& hotkey_cfg, std::string_view logical_key) {
    std::string k = to_lower_copy(logical_key);
    static constexpr KvPair kKeyConfigFields[] = {
        {"lshift", "Dodge Key"},
        {"shift", "Dodge Key"},
        {"space", "Jump Key"},
        {"f", "Interact Key"},
        {"b", "Backpack Key"},
        {"n", "Valuables Key"},
        {"u", "Team Key"},
        {"c", "Operator Key"},
        {"j", "Mission Key"},
        {"v", "Track Key"},
        {"m", "Map Key"},
        {"h", "Baker Key"},
        {"k", "Mail Key"},
        {"f8", "Handbook Key"},
        {"f9", "Recruitment Key"},
        {"r", "Quick Tool Key"},
        {"t", "Industry Plan Key"},
        {"z", "Equipment List Key"},
        {"x", "Storage Mode Key"},
        {"y", "Area Build Key"},
        {"f1", "Blueprint Key"},
        {"f4", "Product Icon Toggle Key"},
        {"e", "Link Skill Key"},
    };
    for (const auto& kv : kKeyConfigFields) {
        if (k == kv.zh) {
            if (const JsonVal* v = hotkey_cfg.find(kv.en); v && v->is_string() && !v->as_string().empty())
                return to_lower_copy(v->as_string());
            break;
        }
    }
    return k;
}

bool TaskContext::parse_ticket_pair(std::string_view ocr_text, int& cur_out, int& max_out) noexcept {
    std::string clean;
    clean.reserve(ocr_text.size());
    for (char c : ocr_text) {
        if (c == ',' || c == ' ' || c == '\t')
            continue;
        clean.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    auto parse_num = [](std::string_view sv, int& out) -> bool {
        std::size_t i = 0;
        while (i < sv.size() && !(sv[i] >= '0' && sv[i] <= '9'))
            ++i;
        if (i >= sv.size())
            return false;
        std::size_t start = i;
        bool has_dot = false;
        while (i < sv.size() && ((sv[i] >= '0' && sv[i] <= '9') || (sv[i] == '.' && !has_dot))) {
            if (sv[i] == '.')
                has_dot = true;
            ++i;
        }
        double val = std::strtod(std::string(sv.substr(start, i - start)).c_str(), nullptr);
        if (i < sv.size() && sv[i] == 'k')
            val *= 1000.0;
        out = static_cast<int>(std::llround(val));
        return true;
    };

    auto slash = clean.find('/');
    if (slash != std::string::npos) {
        int a = 0, b = 0;
        if (parse_num(std::string_view(clean).substr(0, slash), a)) {
            cur_out = a;
            if (parse_num(std::string_view(clean).substr(slash + 1), b))
                max_out = b;
            else
                max_out = 0;
            return true;
        }
    }
    int single = 0;
    if (parse_num(clean, single)) {
        cur_out = single;
        max_out = 0;
        return true;
    }
    return false;
}

bool TaskContext::parse_price_int(std::string_view ocr_text, int& val_out) noexcept {
    int dummy = 0;
    return parse_ticket_pair(ocr_text, val_out, dummy);
}

int TaskContext::calc_demo_draw_level(int tip_cx, int frame_w) noexcept {
    if (frame_w <= 0)
        return 0;
    const double start_x = 0.125 * frame_w;
    const double step_x = (frame_w * (0.802 - 0.125)) / 11.0;
    if (step_x <= 1e-3)
        return 0;
    int lv = static_cast<int>((tip_cx - start_x) / step_x);
    return std::clamp(lv, 0, 10);
}

bool TaskContext::sleep_ms(int ms) {
    if (ms <= 0)
        return wait_fn_ ? wait_fn_(0) : true;
    return wait_fn_ ? wait_fn_(ms) : true;
}

bool TaskContext::sleep_s(double sec) {
    return sleep_ms(static_cast<int>(std::llround(std::max(0.0, sec) * 1000.0)));
}

double TaskContext::once_sleep_s() const {
    JsonVal g = store_.get_global_config("Ensure Main Once Action Sleep");
    double v = g.get("SingleActionWithDelay").as_number(1.5);
    return std::clamp(v, 0.2, 8.0);
}

void TaskContext::log_info(std::string_view msg) {
    if (log_fn_)
        log_fn_("INFO", msg);
}

void TaskContext::log_warn(std::string_view msg) {
    if (log_fn_)
        log_fn_("WARN", msg);
}

void TaskContext::log_debug(std::string_view msg) {
    if (log_fn_)
        log_fn_("DEBUG", msg);
}

void TaskContext::set_stage_banner(std::string_view banner) {
    stage_banner_ = std::string(banner);
}

void TaskContext::publish_overlay(const std::vector<OverlayBoxItem>& boxes) {
    if (overlay_fn_ && !frame_.empty())
        overlay_fn_(frame_, stage_banner_, boxes);
}

bool TaskContext::capture(FrameBuffer& out) {
    if (!sleep_ms(0))
        return false;
    std::string err;
    if (!device_.capture_frame(out, &err))
        return false;
    frame_ = out;
    return true;
}

RectI TaskContext::to_roi(NormBox nb, int pad_px) const noexcept {
    return nb.to_pixels(frame_width(), frame_height(), pad_px);
}

std::string TaskContext::res_feature(std::string_view base_name) const {
    return select_resolution_feature(templates_, base_name, frame_width());
}

MatchHit TaskContext::find_feature_in_frame(const FrameBuffer& fb, std::string_view name,
                                            std::optional<NormBox> box, double threshold,
                                            bool use_default_roi) {
    if (fb.empty())
        return {};
    std::string eff_name = select_resolution_feature(templates_, name, fb.width);
    MatchHit hit;
    if (box.has_value()) {
        int pad = std::max(8, static_cast<int>(std::llround(16.0 * fb.width / 1920.0)));
        hit = templates_.find_in_roi(fb.view(), eff_name, box->to_pixels(fb.width, fb.height, pad), threshold);
    } else {
        hit = templates_.find_one(fb.view(), eff_name, threshold, use_default_roi, 36);
    }
    if (hit.found)
        publish_overlay({OverlayBoxItem{hit.box, std::string(eff_name), 0xFF00FFA2u}});
    return hit;
}

MatchHit TaskContext::find_feature(std::string_view name, std::optional<NormBox> box,
                                   double threshold, bool refresh) {
    if (refresh || frame_.empty()) {
        FrameBuffer fb;
        if (!capture(fb))
            return {};
    }
    return find_feature_in_frame(frame_, name, box, threshold, true);
}

MatchHit TaskContext::find_feature_hsv(std::string_view name, std::optional<NormBox> box,
                                       std::string_view hsv_preset, bool invert,
                                       double threshold, bool refresh) {
    if (refresh || frame_.empty()) {
        FrameBuffer fb;
        if (!capture(fb))
            return {};
    }
    if (hsv_preset.empty())
        return find_feature_in_frame(frame_, name, box, threshold, !box.has_value());
    FrameBuffer isolated = apply_hsv_isolator(frame_.view(), hsv_preset, invert);
    return find_feature_in_frame(isolated, name, box, threshold, !box.has_value());
}

std::vector<MatchHit> TaskContext::find_features(std::string_view name, std::optional<NormBox> box,
                                                 double threshold, int max_hits, bool refresh) {
    if (refresh || frame_.empty()) {
        FrameBuffer fb;
        if (!capture(fb))
            return {};
    }
    std::string eff_name = res_feature(name);
    RectI roi{};
    if (box.has_value()) {
        int pad = std::max(6, static_cast<int>(std::llround(12.0 * frame_.width / 1920.0)));
        roi = box->to_pixels(frame_.width, frame_.height, pad);
    }
    auto hits = templates_.find_all(frame_.view(), eff_name, roi, threshold, max_hits);
    if (!hits.empty()) {
        std::vector<OverlayBoxItem> ov;
        ov.reserve(hits.size());
        for (const auto& h : hits)
            ov.push_back({h.box, h.name, 0xFF00FFA2u});
        publish_overlay(ov);
    }
    return hits;
}

MatchHit TaskContext::wait_feature_any(std::span<const std::string_view> names, std::optional<NormBox> box,
                                       double timeout_s, double threshold) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(0.05, timeout_s) * 1000.0));
    do {
        FrameBuffer fb;
        if (!capture(fb))
            break;
        for (auto nm : names) {
            MatchHit hit = find_feature_in_frame(fb, nm, box, threshold, true);
            if (hit.found)
                return hit;
        }
        if (std::chrono::steady_clock::now() >= deadline)
            break;
    } while (sleep_ms(180));
    return {};
}

MatchHit TaskContext::wait_feature(std::string_view name, std::optional<NormBox> box,
                                   double timeout_s, double threshold) {
    std::string_view arr[1] = {name};
    return wait_feature_any(arr, box, timeout_s, threshold);
}

bool TaskContext::wait_click_feature(std::string_view name, std::optional<NormBox> box,
                                     double timeout_s, double threshold, int settle_ms) {
    MatchHit hit = wait_feature(name, box, timeout_s, threshold);
    if (!hit.found)
        return false;
    return click_box(hit.box, settle_ms);
}

std::vector<OcrBoxLine> TaskContext::ocr_region(std::optional<NormBox> box, bool refresh, double min_conf) {
    if (refresh || frame_.empty()) {
        FrameBuffer fb;
        if (!capture(fb))
            return {};
    }
    RectI roi = box.has_value() ? box->to_pixels(frame_.width, frame_.height) : RectI{};
    auto lines = ocr_.recognize(frame_.view(), roi, min_conf);
    if (!lines.empty()) {
        std::vector<OverlayBoxItem> ov;
        ov.reserve(lines.size());
        for (const auto& ln : lines)
            ov.push_back({ln.box, ln.text, 0xFFFFFA00u});
        publish_overlay(ov);
    }
    return lines;
}

std::vector<OcrBoxLine> TaskContext::ocr_region_hsv(NormBox box, std::string_view hsv_preset, bool invert,
                                                    bool refresh, double min_conf) {
    if (refresh || frame_.empty()) {
        FrameBuffer fb;
        if (!capture(fb))
            return {};
    }
    RectI roi = box.to_pixels(frame_.width, frame_.height);
    if (roi.empty())
        return {};
    FrameBuffer isolated = apply_hsv_isolator(frame_.view().subview(roi), hsv_preset, invert);
    auto lines = ocr_.recognize(isolated.view(), {}, min_conf);
    for (auto& ln : lines) {
        ln.box.x += roi.x;
        ln.box.y += roi.y;
    }
    return lines;
}

std::optional<OcrBoxLine> TaskContext::find_ocr_any(std::span<const std::string_view> substrs,
                                                    std::optional<NormBox> box, bool refresh) {
    auto lines = ocr_region(box, refresh);
    for (const auto& ln : lines) {
        for (auto sub : substrs) {
            if (!sub.empty() && ln.text.find(sub) != std::string::npos)
                return ln;
        }
    }
    return std::nullopt;
}

std::optional<OcrBoxLine> TaskContext::find_ocr(std::string_view substr, std::optional<NormBox> box, bool refresh) {
    std::string_view arr[1] = {substr};
    return find_ocr_any(arr, box, refresh);
}

std::optional<OcrBoxLine> TaskContext::wait_ocr_any(std::span<const std::string_view> substrs,
                                                    std::optional<NormBox> box, double timeout_s) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(0.05, timeout_s) * 1000.0));
    do {
        if (!sleep_ms(0))
            return std::nullopt;
        if (auto hit = find_ocr_any(substrs, box, true); hit.has_value())
            return hit;
        if (std::chrono::steady_clock::now() >= deadline)
            break;
    } while (sleep_ms(250));
    return std::nullopt;
}

std::optional<OcrBoxLine> TaskContext::wait_ocr(std::string_view substr, std::optional<NormBox> box, double timeout_s) {
    std::string_view arr[1] = {substr};
    return wait_ocr_any(arr, box, timeout_s);
}

std::optional<OcrBoxLine> TaskContext::wait_click_ocr_any(std::span<const std::string_view> substrs,
                                                          std::optional<NormBox> box, double timeout_s, int settle_ms) {
    auto hit = wait_ocr_any(substrs, box, timeout_s);
    if (!hit.has_value())
        return std::nullopt;
    if (!click_box(hit->box, settle_ms))
        return std::nullopt;
    return hit;
}

std::optional<OcrBoxLine> TaskContext::wait_click_ocr(std::string_view substr, std::optional<NormBox> box,
                                                      double timeout_s, int settle_ms) {
    std::string_view arr[1] = {substr};
    return wait_click_ocr_any(arr, box, timeout_s, settle_ms);
}

bool TaskContext::click_box(RectI r, int settle_ms) {
    if (r.empty())
        return false;
    return click_px(r.cx(), r.cy(), settle_ms);
}

bool TaskContext::click_px(int x, int y, int settle_ms) {
    if (!sleep_ms(0))
        return false;
    device_.click(x, y, 0, 35);
    return sleep_ms(settle_ms);
}

bool TaskContext::click_norm(double nx, double ny, int settle_ms) {
    if (!sleep_ms(0))
        return false;
    device_.click_norm(nx, ny, 0, 35);
    return sleep_ms(settle_ms);
}

bool TaskContext::middle_click_norm(double nx, double ny, int settle_ms) {
    if (!sleep_ms(0))
        return false;
    device_.click_norm(nx, ny, 2, 35);
    return sleep_ms(settle_ms);
}

bool TaskContext::alt_click_box(RectI r, int settle_ms) {
    if (r.empty() || !sleep_ms(0))
        return false;
    device_.click_with_modifier(VK_LMENU, r.cx(), r.cy(), 0, 35);
    return sleep_ms(settle_ms);
}

bool TaskContext::ctrl_click_box(RectI r, int settle_ms) {
    if (r.empty() || !sleep_ms(0))
        return false;
    device_.click_with_modifier(VK_LCONTROL, r.cx(), r.cy(), 0, 35);
    return sleep_ms(settle_ms);
}

bool TaskContext::scroll_norm(double nx, double ny, int ticks, int settle_ms) {
    if (!sleep_ms(0))
        return false;
    int cx = static_cast<int>(std::llround(nx * frame_width()));
    int cy = static_cast<int>(std::llround(ny * frame_height()));
    device_.scroll_client(cx, cy, ticks * WHEEL_DELTA);
    return sleep_ms(settle_ms);
}

bool TaskContext::press_key(std::string_view logical_key, int settle_ms, int hold_ms) {
    if (!sleep_ms(0))
        return false;
    JsonVal hk = store_.get_global_config("Game Hotkey Config");
    std::string mapped = resolve_hotkey(hk, logical_key);
    device_.send_key(mapped, hold_ms);
    return sleep_ms(settle_ms);
}

bool TaskContext::hold_key_ms(std::string_view logical_key, int duration_ms, bool sprint) {
    if (!sleep_ms(0))
        return false;
    JsonVal hk = store_.get_global_config("Game Hotkey Config");
    std::string mapped = resolve_hotkey(hk, logical_key);
    if (!device_.key_down(mapped))
        return false;
    if (sprint)
        press_key("lshift", 40, 35);
    bool ok = sleep_ms(std::max(1, duration_ms));
    device_.key_up(mapped);
    return ok;
}

bool TaskContext::dodge_forward(int settle_ms) {
    JsonVal hk = store_.get_global_config("Game Hotkey Config");
    std::string w_key = resolve_hotkey(hk, "w");
    std::string dodge_key = resolve_hotkey(hk, "lshift");
    device_.key_down(w_key);
    sleep_ms(30);
    device_.send_key(dodge_key, 45);
    bool ok = sleep_ms(120);
    device_.key_up(w_key);
    return ok && sleep_ms(settle_ms);
}

bool TaskContext::align_x_to_center(int target_cx, double deadzone_ratio, double gain_px_per_norm) {
    int fw = frame_width();
    if (fw <= 0)
        return false;
    double err_norm = (static_cast<double>(target_cx) - fw * 0.5) / static_cast<double>(fw);
    if (std::abs(err_norm) <= deadzone_ratio)
        return true;
    int dx = std::clamp(static_cast<int>(std::llround(err_norm * gain_px_per_norm * (fw / 1920.0))), -320, 320);
    return device_.move_mouse_delta(dx, 0, true, 2, 5);
}

bool TaskContext::rotate_search(const std::function<bool()>& check_fn, int segments, double step_ratio,
                                int detection_mult, int pitch_amp_1080p, int pitch_cycles) {
    if (segments <= 0 || !check_fn)
        return false;
    detection_mult = std::max(1, detection_mult);
    pitch_cycles = std::max(1, pitch_cycles);
    const int sample_count = segments * detection_mult;
    const int fw = frame_width();
    const int fh = frame_height();
    const int seg_dx = std::max(1, static_cast<int>(fw * step_ratio));
    const int total_dx = seg_dx * segments;
    const int pitch_amp = (pitch_amp_1080p <= 0) ? 0 : static_cast<int>(std::llround(pitch_amp_1080p * (fh / 1080.0)));

    int prev_x = 0;
    int prev_pitch = 0;
    for (int idx = 1; idx <= sample_count; ++idx) {
        if (!sleep_ms(0))
            return false;
        double progress = static_cast<double>(idx) / static_cast<double>(sample_count);
        int target_x = static_cast<int>(std::llround(total_dx * progress));
        int dx = target_x - prev_x;
        prev_x = target_x;

        double phase = 2.0 * kPi * pitch_cycles * progress;
        int target_pitch = static_cast<int>(std::llround(-pitch_amp * std::sin(phase)));
        int dy = target_pitch - prev_pitch;
        prev_pitch = target_pitch;

        device_.move_mouse_delta(dx, dy, true, 2, 4);
        if (check_fn())
            return true;
    }
    return false;
}

bool TaskContext::strafe_search(const std::function<bool()>& check_fn, int passes, double duration_s,
                                double timeout_s, bool reset_pos) {
    if (!check_fn)
        return false;
    const auto t0 = std::chrono::steady_clock::now();
    auto timed_out = [&]() {
        if (timeout_s <= 0.0)
            return false;
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return elapsed >= timeout_s;
    };

    if (check_fn())
        return true;
    if (timed_out())
        return false;

    static constexpr std::string_view kKeys[4] = {"w", "a", "s", "d"};
    static constexpr std::string_view kOpp[4] = {"s", "d", "w", "a"};
    const int dur_ms = std::max(50, static_cast<int>(std::llround(duration_s * 1000.0)));
    const int max_passes = (passes <= 0) ? 1000 : passes;

    for (int p = 0; p < max_passes; ++p) {
        for (int k = 0; k < 4; ++k) {
            if (!hold_key_ms(kKeys[k], dur_ms, false))
                return false;
            if (check_fn())
                return true;
            if (reset_pos)
                hold_key_ms(kOpp[k], dur_ms, false);
            if (timed_out())
                return false;
        }
    }
    return false;
}

bool TaskContext::hold_and_detect(std::string_view key, const std::function<bool()>& check_fn,
                                  double duration_s, double poll_s) {
    if (!check_fn || !sleep_ms(0))
        return false;
    JsonVal hk = store_.get_global_config("Game Hotkey Config");
    std::string mapped = resolve_hotkey(hk, key);
    if (!device_.key_down(mapped))
        return false;

    bool hit = false;
    const auto t0 = std::chrono::steady_clock::now();
    while (true) {
        if (check_fn()) {
            hit = true;
            break;
        }
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        double rem = duration_s - elapsed;
        if (rem < 0.002)
            break;
        int wait_m = std::max(1, static_cast<int>(std::llround(std::min(poll_s, rem) * 1000.0)));
        if (!sleep_ms(wait_m))
            break;
    }
    device_.key_up(mapped);
    return hit;
}

double TaskContext::color_percentage(NormBox box, std::uint8_t r_min, std::uint8_t r_max,
                                     std::uint8_t g_min, std::uint8_t g_max,
                                     std::uint8_t b_min, std::uint8_t b_max, bool refresh) {
    if (refresh || frame_.empty()) {
        FrameBuffer fb;
        if (!capture(fb))
            return 0.0;
    }
    return calculate_color_percentage(frame_.view(), to_roi(box), r_min, r_max, g_min, g_max, b_min, b_max);
}

bool TaskContext::click_until_color(double click_nx, double click_ny, NormBox check_box,
                                    std::uint8_t r_min, std::uint8_t r_max,
                                    std::uint8_t g_min, std::uint8_t g_max,
                                    std::uint8_t b_min, std::uint8_t b_max,
                                    double min_pct, int max_retries) {
    for (int i = 0; i < max_retries; ++i) {
        if (color_percentage(check_box, r_min, r_max, g_min, g_max, b_min, b_max, true) >= min_pct)
            return true;
        if (!click_norm(click_nx, click_ny, 400))
            return false;
    }
    return color_percentage(check_box, r_min, r_max, g_min, g_max, b_min, b_max, true) >= min_pct;
}

bool TaskContext::wait_ui_stable(double timeout_s, double interval_s, double max_luma_diff) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(0.3, timeout_s) * 1000.0));
    FrameBuffer prev;
    if (!capture(prev))
        return false;
    int wait_m = std::max(80, static_cast<int>(std::llround(interval_s * 1000.0)));
    while (std::chrono::steady_clock::now() < deadline) {
        if (!sleep_ms(wait_m))
            return false;
        FrameBuffer cur;
        if (!capture(cur))
            return false;
        if (cur.width == prev.width && cur.height == prev.height &&
            compute_frame_luma_diff(prev.view(), cur.view()) <= max_luma_diff) {
            return true;
        }
        prev = std::move(cur);
    }
    return false;
}

bool TaskContext::in_world(bool refresh) {
    MatchHit hit = find_feature("esc", std::nullopt, 0.78, refresh);
    return hit.found;
}

bool TaskContext::in_combat_world(bool refresh) {
    MatchHit hit = find_feature("top_left_tab", std::nullopt, 0.78, refresh);
    return hit.found;
}

bool TaskContext::is_main(bool use_esc) {
    FrameBuffer fb;
    if (!capture(fb))
        return false;

    if (find_feature_in_frame(fb, "esc", std::nullopt, 0.78, true).found) {
        logged_in_ = true;
        return true;
    }

    const double delay_s = once_sleep_s();

    // 1. Login / monthly card / daily check-in popup clearance
    if (!logged_in_) {
        static constexpr std::string_view kLoginCenterClicks[] = {
            "monthly_card", "monthly_card2", "logout", "login_reward_icon", "login_in"
        };
        for (auto feat : kLoginCenterClicks) {
            if (find_feature_in_frame(fb, feat, std::nullopt, 0.76, false).found) {
                click_norm(0.5, 0.5, static_cast<int>(delay_s * 1000));
                return false;
            }
        }
        for (auto feat : {std::string_view("one_click_claim"), std::string_view("check_in_close")}) {
            if (auto h = find_feature_in_frame(fb, feat, std::nullopt, 0.75, false); h.found) {
                click_box(h.box, static_cast<int>(delay_s * 1000));
                return false;
            }
        }
    }

    // 2. Modal popup & confirmation icons
    struct PopupSpec {
        std::string_view name;
        std::optional<NormBox> roi;
    };
    const PopupSpec popups[] = {
        {"skip_dialog_confirm", std::nullopt},
        {"to_max_produce_num", box_ltrb(0.550, 0.885, 0.573, 0.950)},
        {"left_battle", std::nullopt},
        {"log_out_confirm", box_ltrb(0.451, 0.572, 0.553, 0.620)},
        {"reward_ok", std::nullopt},
    };
    for (const auto& p : popups) {
        if (auto h = find_feature_in_frame(fb, p.name, p.roi, 0.78, !p.roi.has_value()); h.found) {
            click_box(h.box, static_cast<int>(delay_s * 1000));
            return false;
        }
    }

    // 3. Bottom-half OCR ("点击空白处继续" / "结束拜访") via Alt+Click
    static constexpr std::string_view kDismissTexts[] = {"点击空白处继续", "结束拜访"};
    if (auto oh = find_ocr_any(kDismissTexts, ScreenPos::kBottom, false); oh.has_value()) {
        alt_click_box(oh->box, static_cast<int>(delay_s * 1000));
        return false;
    }

    // 4. Cooldown-gated ESC back recovery
    if (use_esc && std::chrono::steady_clock::now() >= next_esc_recovery_at_) {
        if (in_world(true)) {
            logged_in_ = true;
            return true;
        }
        press_key("esc", 250);
        next_esc_recovery_at_ = std::chrono::steady_clock::now() +
                                std::chrono::milliseconds(static_cast<long long>(delay_s * 1000.0));
    }
    return false;
}

bool TaskContext::ensure_main(bool use_esc, double timeout_s) {
    set_stage_banner(task_name_ + " · 返回主界面");
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(3.0, timeout_s) * 1000.0));

    while (std::chrono::steady_clock::now() < deadline) {
        if (!sleep_ms(0))
            return false;
        if (is_main(use_esc)) {
            bool stable = true;
            for (int i = 0; i < 4; ++i) {
                if (!sleep_ms(450))
                    return false;
                if (!is_main(false)) {
                    stable = false;
                    break;
                }
            }
            if (stable)
                return true;
        }
        if (!sleep_ms(220))
            return false;
    }
    log_warn("ensure_main 等待主界面超时");
    return false;
}

bool TaskContext::click_confirm(double timeout_s) {
    MatchHit hit = wait_feature("skip_dialog_confirm", std::nullopt, timeout_s, 0.78);
    if (!hit.found)
        return false;
    click_box(hit.box, 320);
    for (int i = 0; i < 4 && sleep_ms(180); ++i) {
        if (!find_feature("skip_dialog_confirm", std::nullopt, 0.78, true).found)
            return true;
    }
    return true;
}

bool TaskContext::wait_pop_up(double timeout_s) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(0.5, timeout_s) * 1000.0));
    while (std::chrono::steady_clock::now() < deadline) {
        FrameBuffer fb;
        if (!capture(fb))
            return false;
        if (auto h = find_feature_in_frame(fb, "reward_ok", ScreenPos::kBottom, 0.78, false); h.found) {
            return click_box(h.box, 450);
        }
        if (auto oh = find_ocr("点击空白处继续", ScreenPos::kBottom, false); oh.has_value()) {
            return click_box(oh->box, 450);
        }
        if (!sleep_ms(240))
            return false;
    }
    return false;
}

bool TaskContext::skip_dialog(double timeout_s) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(1.0, timeout_s) * 1000.0));
    static constexpr std::string_view kDlgFeats[] = {"skip_dialog_esc", "skip_dialog_confirm"};
    while (std::chrono::steady_clock::now() < deadline) {
        MatchHit h = wait_feature_any(kDlgFeats, std::nullopt, 1.0, 0.78);
        if (!h.found)
            return true;
        if (h.name.find("skip_dialog_esc") != std::string::npos)
            press_key("esc", 300);
        click_confirm(2.0);
        if (!sleep_ms(400))
            return false;
    }
    return false;
}

bool TaskContext::safe_back_feature(std::string_view feature, std::optional<NormBox> box, double timeout_s) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(1.0, timeout_s) * 1000.0));
    while (std::chrono::steady_clock::now() < deadline) {
        if (find_feature(feature, box, 0.78, true).found)
            return true;
        press_key("esc", 350);
        if (wait_feature(feature, box, 1.8, 0.78).found)
            return true;
    }
    return false;
}

bool TaskContext::safe_back_ocr(std::span<const std::string_view> substrs, std::optional<NormBox> box, double timeout_s) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(1.0, timeout_s) * 1000.0));
    while (std::chrono::steady_clock::now() < deadline) {
        if (find_ocr_any(substrs, box, true).has_value())
            return true;
        press_key("esc", 350);
        if (wait_ocr_any(substrs, box, 1.8).has_value())
            return true;
    }
    return false;
}

bool TaskContext::in_map(bool refresh) {
    if (refresh || frame_.empty()) {
        FrameBuffer fb;
        if (!capture(fb))
            return false;
    }
    if (find_feature_in_frame(frame_, "in_map", box_ltrb(0.027, 0.531, 0.051, 0.896), 0.76, false).found)
        return true;
    if (find_feature_in_frame(frame_, "transaction_icon", std::nullopt, 0.78, true).found)
        return true;
    if (find_feature_in_frame(frame_, "main_centre_icon", std::nullopt, 0.78, true).found)
        return true;
    return false;
}

bool TaskContext::ensure_map(double timeout_s) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(2.0, timeout_s) * 1000.0));
    while (std::chrono::steady_clock::now() < deadline) {
        if (in_map(true))
            return true;
        press_key("m", 500);
        for (int i = 0; i < 6; ++i) {
            if (in_map(true))
                return true;
            if (!sleep_ms(280))
                return false;
        }
    }
    return false;
}

bool TaskContext::transfer_to_home_point(NormBox side_box, bool should_check_out_boat) {
    if (!ensure_main())
        return false;
    if (should_check_out_boat && *daily_boat_confirmed_)
        return true;
    if (!ensure_map())
        return false;

    bool clicked_boat_entry = wait_click_feature("boat_entrance_icon", std::nullopt, 2.2, 0.76, 550);
    if (should_check_out_boat && !clicked_boat_entry) {
        if (ensure_main()) {
            *daily_boat_confirmed_ = true;
            return true;
        }
    }

    if (!wait_click_feature("transfer_point", side_box, 4.0, 0.70, 450)) {
        log_warn("未在帝江号平面图找到目标传送锚点");
        return false;
    }
    if (!wait_click_feature("transfer_go", std::nullopt, 10.0, 0.76, 800)) {
        log_warn("未检测到传送确认按钮 transfer_go");
        return false;
    }
    if (!ensure_main(true, 60.0))
        return false;
    *daily_boat_confirmed_ = true;
    return true;
}

bool TaskContext::enter_home_room_list(double timeout_s) {
    if (!transfer_to_home_point(ScreenPos::kLeft, true))
        return false;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(2.0, timeout_s) * 1000.0));
    while (std::chrono::steady_clock::now() < deadline) {
        device_.send_key("i", 45);
        if (wait_feature("operation_report_icon", std::nullopt, 2.2, 0.76).found)
            return true;
    }
    return find_feature("operation_report_icon", std::nullopt, 0.76, true).found;
}

bool TaskContext::detect_ticket_number(int& cur, int& max_cap, NormBox box) {
    auto lines = ocr_region(box, true, 0.40);
    for (const auto& ln : lines) {
        if (parse_ticket_pair(ln.text, cur, max_cap))
            return true;
    }
    return false;
}

bool TaskContext::plus_max() {
    static constexpr std::string_view kPlusBtns[] = {"plus_button", "market_plus_button"};
    MatchHit hit;
    for (auto nm : kPlusBtns) {
        hit = wait_feature(nm, ScreenPos::kBottomRight, 1.0, 0.78);
        if (hit.found)
            break;
    }
    if (!hit.found)
        return false;
    int shift_px = static_cast<int>(std::llround((1849.0 - 1741.0) / 1920.0 * frame_width()));
    return click_px(std::max(0, hit.box.cx() - shift_px), hit.box.cy(), 500);
}

bool TaskContext::to_model_area(std::string_view area_zh, std::string_view model_zh) {
    static constexpr std::string_view kAllAreas[] = {"武陵", "四号谷地", "Wuling", "Valley IV"};
    std::optional<OcrBoxLine> cur_area;
    bool opened = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (!wait_feature("transaction_overview", std::nullopt, 0.5, 0.76).found) {
            press_key("y", 450);
            if (!wait_feature("transaction_overview", std::nullopt, 5.0, 0.76).found)
                continue;
        }
        cur_area = wait_ocr_any(kAllAreas, ScreenPos::kLeft, 1.2);
        if (cur_area.has_value()) {
            opened = true;
            break;
        }
    }
    if (!opened || !cur_area.has_value()) {
        log_warn("to_model_area: 未能识别地区建设界面");
        return false;
    }

    bool need_change = (cur_area->text.find(area_zh) == std::string::npos);
    if (need_change) {
        if (!wait_click_feature("change_area", std::nullopt, 2.5, 0.76, 400))
            return false;
        NormBox drop_box = box_ltrb(648.0 / 1920.0, 196.0 / 1080.0, 1276.0 / 1920.0, 388.0 / 1080.0);
        if (!wait_click_ocr(area_zh, drop_box, 4.0, 400).has_value())
            return false;
        if (!wait_click_feature("to_max_produce_num", box_ltrb(0.636, 0.585, 0.656, 0.622), 2.5, 0.76, 500))
            return false;
    }

    if (model_zh.empty()) {
        wait_ui_stable(2.5);
        return true;
    }

    std::string_view feat;
    if (model_zh == "物资调度")
        feat = "material_dispatch_enter";
    else if (model_zh == "仓储节点")
        feat = "warehouse_node_enter";
    else if (model_zh == "据点管理")
        feat = "outpost_manager_enter";
    else
        return false;

    if (!wait_click_feature(feat, ScreenPos::kRight, 5.0, 0.76, 500))
        return false;
    wait_ui_stable(2.5);
    return true;
}

bool TaskContext::switch_to_area_delivery_list(std::string_view target_area_zh) {
    const NormBox cur_box = box_ltrb(0.0, 960.0 / 1080.0, 260.0 / 1920.0, 1.0);
    const NormBox menu_box = box_ltrb(0.0, 840.0 / 1080.0, 260.0 / 1920.0, 960.0 / 1080.0);
    static constexpr std::string_view kAreas[] = {"武陵", "四号谷地"};

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!sleep_ms(0))
            return false;
        auto cur = wait_ocr_any(kAreas, cur_box, 3.0);
        if (!cur.has_value())
            continue;
        if (cur->text.find(target_area_zh) != std::string::npos)
            return true;
        if (wait_click_ocr(target_area_zh, menu_box, 1.0, 900).has_value())
            continue;
        if (!find_ocr_any(kAreas, menu_box, true).has_value())
            click_box(cur->box, 900);
        else
            sleep_ms(400);
    }
    return false;
}

bool TaskContext::ensure_in_friend_boat(double timeout_s) {
    return wait_feature("left_button", std::nullopt, timeout_s, 0.75).found;
}

bool TaskContext::zoom_map_out() {
    if (!click_norm(0.966, 0.565, 350))
        return false;
    wait_ui_stable(2.5);
    return color_percentage(box_ltrb(0.964, 0.559, 0.969, 0.570), 175, 235, 175, 235, 175, 235, true) >= 0.65;
}

bool TaskContext::clear_icon_in_map(std::string_view reserve_icon, bool by_ocr) {
    if (!wait_click_feature("map_filter_icon", std::nullopt, 8.0, 0.76, 400))
        return false;
    if (!wait_click_feature("to_max_produce_num", box_ltrb(0.117, 0.902, 0.141, 0.941), 8.0, 0.76, 400))
        return false;
    if (!reserve_icon.empty()) {
        NormBox list_box = box_ltrb(0.003, 0.063, 0.281, 0.993);
        for (int i = 0; i < 2; ++i) {
            bool found = by_ocr ? wait_click_ocr(reserve_icon, list_box, 2.0, 350).has_value()
                                : wait_click_feature(reserve_icon, list_box, 2.0, 0.76, 350);
            if (found)
                break;
            scroll_norm(0.10, 0.50, -1, 350);
        }
    }
    press_key("esc", 350);
    wait_ui_stable(2.0);
    return true;
}

bool TaskContext::wait_click_transfer_go() {
    MatchHit hit = wait_feature("transfer_go", std::nullopt, 10.0, 0.74);
    if (!hit.found) {
        // Wide fallback in right-side detail panel where transfer button appears
        hit = wait_feature("transfer_go", ScreenPos::kRight, 3.0, 0.70);
    }
    if (!hit.found)
        return false;
    return click_box(hit.box, 900);
}

bool TaskContext::wait_for_transfer_arrival(double timeout_s) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(5.0, timeout_s) * 1000.0));
    while (std::chrono::steady_clock::now() < deadline) {
        if (!sleep_ms(0))
            return false;
        if (in_world(true)) {
            bool stable = true;
            for (int i = 0; i < 4; ++i) {
                if (!sleep_ms(450))
                    return false;
                if (!in_world(true)) {
                    stable = false;
                    break;
                }
            }
            if (stable)
                return true;
        }
        if (!sleep_ms(300))
            return false;
    }
    return false;
}

bool TaskContext::to_near_transfer_point(bool need_track,
                                         std::span<const std::string_view> location_candidates,
                                         std::string* out_location,
                                         std::string_view reserve_icon) {
    if (!location_candidates.empty()) {
        if (auto loc = wait_ocr_any(location_candidates, ScreenPos::kTopRight, 3.0); loc.has_value() && out_location)
            *out_location = loc->text;
    }
    if (need_track) {
        MatchHit tracked = wait_feature("start_follow", ScreenPos::kBottomRight, 4.5, 0.76);
        if (tracked.found) {
            click_box(tracked.box, 900);
            if (!reserve_icon.empty() && !clear_icon_in_map(reserve_icon, false))
                return false;
            click_norm(0.5, 0.5, 900);
        }
    }
    if (!wait_click_transfer_go())
        return false;
    return wait_click_transfer_go();
}

bool TaskContext::task_to_transfer_point(std::span<const std::string_view> location_candidates,
                                         std::string* out_location) {
    if (!ensure_main())
        return false;
    press_key("j", 500);
    if (!wait_click_feature("one_task_to_map", ScreenPos::kBottomRight, 4.5, 0.78, 600))
        return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    bool map_ready = false;
    while (std::chrono::steady_clock::now() < deadline) {
        if (in_map(true)) {
            map_ready = true;
            break;
        }
        if (!sleep_ms(250))
            return false;
    }
    if (!map_ready)
        return false;
    wait_ui_stable(2.5);
    if (!to_near_transfer_point(false, location_candidates, out_location))
        return false;
    return wait_for_transfer_arrival(90.0);
}

std::vector<std::string> TaskContext::get_region_areas(const JsonVal& task_cfg) const {
    bool use_indep = false;
    if (const JsonVal* m = task_cfg.find("使用独立地区配置"); m) {
        if (m->is_bool())
            use_indep = m->as_bool();
        else if (m->is_string())
            use_indep = (m->as_string() == "使用独立配置" || m->as_string() == "true");
    }
    JsonVal src = use_indep ? task_cfg : store_.get_global_config("Daily Region Config");
    std::string mode = src.get("地区执行范围").is_string() ? src.get("地区执行范围").as_string() : "全部地区";
    std::vector<std::string> selected;
    for (const auto& item : src.get("指定地区").as_array()) {
        if (item.is_string())
            selected.push_back(item.as_string());
    }
    return store_.resolve_region_areas(mode, selected);
}

std::string TaskContext::lookup_warehouse_category_en(std::string_view item_zh) const {
    if (PakView pv = pak_.find("data/world_map.json"); pv.valid()) {
        JsonVal root = JsonVal::parse_or_null(pv.as_string());
        const JsonVal& dict = root.get("item_to_warehouse_dict");
        if (dict.is_object()) {
            if (const JsonVal* cat = dict.find(item_zh); cat && cat->is_string()) {
                auto en = ZhEnData::warehouse_category_en(cat->as_string());
                if (!en.empty())
                    return std::string(en);
            }
        }
    }
    return "minerals";
}

std::vector<std::string> TaskContext::contact_portrait_templates() const {
    std::vector<std::string> out;
    for (const auto& nm : templates_.names()) {
        if (nm.starts_with("contact_") && nm.find("__v") == std::string::npos)
            out.push_back(nm);
    }
    return out;
}

} // namespace okef
