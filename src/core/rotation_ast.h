#pragma once

#include "json_val.h"

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace okef {

struct ICondProbe {
    virtual ~ICondProbe() = default;
    virtual bool ult_available(int slot_1_to_4) const = 0;
    virtual bool link_available() const = 0;
    virtual double skill_progress() const = 0;
};

struct FixedCondProbe final : ICondProbe {
    bool ult[4]{false, false, false, false};
    bool link{false};
    double skill{0.0};

    FixedCondProbe() = default;
    FixedCondProbe(std::initializer_list<bool> ults, bool lk, double sp) : link(lk), skill(sp) {
        int i = 0;
        for (bool b : ults) {
            if (i < 4) ult[i++] = b;
        }
    }

    bool ult_available(int slot) const override {
        return (slot >= 1 && slot <= 4) ? ult[slot - 1] : false;
    }
    bool link_available() const override { return link; }
    double skill_progress() const override { return skill; }
};

class RotationAst {
public:
    static constexpr double kSkillMin = 0.1;
    static constexpr double kSkillMax = 3.0;
    static constexpr double kSkillEps = 0.005;

    static bool is_valid_action(std::string_view token) noexcept;
    static bool is_valid_atom(std::string_view atom) noexcept;

    static JsonVal normalize(const JsonVal& raw, std::vector<std::string>* warnings = nullptr);
    static bool eval_cond(const JsonVal& cond, const ICondProbe& probe);
    static std::vector<std::string> eval_actions(const JsonVal& ast, const ICondProbe& probe);
    static std::string summarize_cond(const JsonVal& cond);
    static std::string summarize_node(const JsonVal& node);
};

} // namespace okef
