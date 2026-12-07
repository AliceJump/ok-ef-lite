#include "rotation_ast.h"

#include <cstdlib>
#include <cstring>

namespace okef {

namespace {

bool parse_positive_double(std::string_view s, double& out) noexcept {
    if (s.empty())
        return false;
    bool seen_dot = false;
    bool seen_digit = false;
    for (char c : s) {
        if (c >= '0' && c <= '9') {
            seen_digit = true;
        } else if (c == '.' && !seen_dot) {
            seen_dot = true;
        } else {
            return false;
        }
    }
    if (!seen_digit || s.front() == '.' || s.back() == '.')
        return false;
    std::string tmp(s);
    char* endp = nullptr;
    out = std::strtod(tmp.c_str(), &endp);
    return endp == tmp.c_str() + tmp.size();
}

JsonVal normalize_cond_impl(const JsonVal& cond, std::vector<std::string>* warnings) {
    if (cond.is_string()) {
        if (RotationAst::is_valid_atom(cond.as_string()))
            return cond;
        if (warnings)
            warnings->push_back("非法条件原子已丢弃: " + cond.as_string());
        return JsonVal(nullptr);
    }
    if (cond.is_object()) {
        if (const auto* all_p = cond.find("all")) {
            if (!all_p->is_array()) {
                if (warnings)
                    warnings->push_back("all 非列表，已丢弃整个 all");
                return JsonVal(nullptr);
            }
            JsonVal cleaned = JsonVal::array();
            for (const auto& sub : all_p->as_array()) {
                JsonVal n = normalize_cond_impl(sub, warnings);
                if (!n.is_null())
                    cleaned.push_back(std::move(n));
            }
            if (cleaned.as_array().empty()) {
                if (warnings)
                    warnings->push_back("all 内无有效条件，已丢弃整个 all");
                return JsonVal(nullptr);
            }
            JsonVal out = JsonVal::object();
            out.set("all", std::move(cleaned));
            return out;
        }
        if (const auto* any_p = cond.find("any")) {
            JsonVal cleaned = JsonVal::array();
            if (any_p->is_array()) {
                for (const auto& sub : any_p->as_array()) {
                    JsonVal n = normalize_cond_impl(sub, warnings);
                    if (!n.is_null())
                        cleaned.push_back(std::move(n));
                }
            } else if (warnings) {
                warnings->push_back("any 非列表，已视为 []");
            }
            JsonVal out = JsonVal::object();
            out.set("any", std::move(cleaned));
            return out;
        }
        if (const auto* not_p = cond.find("not")) {
            JsonVal inner = normalize_cond_impl(*not_p, warnings);
            if (inner.is_null()) {
                if (warnings)
                    warnings->push_back("not 内部条件非法，已丢弃整个 not");
                return JsonVal(nullptr);
            }
            JsonVal out = JsonVal::object();
            out.set("not", std::move(inner));
            return out;
        }
    }
    if (warnings)
        warnings->push_back("未知条件结构已丢弃");
    return JsonVal(nullptr);
}

JsonVal normalize_node_impl(const JsonVal& node, std::vector<std::string>* warnings) {
    if (node.is_string()) {
        if (RotationAst::is_valid_action(node.as_string()))
            return node;
        if (warnings)
            warnings->push_back("非法动作 token 已丢弃: " + node.as_string());
        return JsonVal(nullptr);
    }
    if (node.is_object()) {
        const auto* if_p = node.find("if");
        if (!if_p) {
            if (warnings)
                warnings->push_back("不支持的结构化节点已丢弃");
            return JsonVal(nullptr);
        }
        JsonVal cond = normalize_cond_impl(*if_p, warnings);
        if (cond.is_null()) {
            if (warnings)
                warnings->push_back("条件非法，整个条件块已丢弃");
            return JsonVal(nullptr);
        }
        JsonVal then_clean = JsonVal::array();
        const auto* then_p = node.find("then");
        if (then_p && then_p->is_array()) {
            for (const auto& child : then_p->as_array()) {
                JsonVal n = normalize_node_impl(child, warnings);
                if (!n.is_null())
                    then_clean.push_back(std::move(n));
            }
        } else if (then_p && warnings) {
            warnings->push_back("then 非列表，已视为 []");
        }

        JsonVal out = JsonVal::object();
        out.set("if", std::move(cond));
        out.set("then", std::move(then_clean));
        if (const auto* en_p = node.find("enabled"); en_p && en_p->is_bool() && !en_p->as_bool()) {
            out.set("enabled", JsonVal(false));
        }
        if (const auto* else_p = node.find("else")) {
            if (else_p->is_array()) {
                JsonVal else_clean = JsonVal::array();
                for (const auto& child : else_p->as_array()) {
                    JsonVal n = normalize_node_impl(child, warnings);
                    if (!n.is_null())
                        else_clean.push_back(std::move(n));
                }
                out.set("else", std::move(else_clean));
            } else if (warnings) {
                warnings->push_back("else 非列表，已忽略");
            }
        }
        return out;
    }
    if (warnings)
        warnings->push_back("未知节点类型已丢弃");
    return JsonVal(nullptr);
}

void collect_actions(const JsonVal& nodes, const ICondProbe& probe, std::vector<std::string>& out) {
    if (!nodes.is_array())
        return;
    for (const auto& node : nodes.as_array()) {
        if (node.is_string()) {
            out.push_back(node.as_string());
        } else if (node.is_object() && node.contains("if")) {
            if (const auto* en = node.find("enabled"); en && en->is_bool() && !en->as_bool())
                continue;
            if (RotationAst::eval_cond(node.get("if"), probe)) {
                collect_actions(node.get("then"), probe, out);
            } else if (const auto* el = node.find("else")) {
                collect_actions(*el, probe, out);
            }
        }
    }
}

} // namespace

bool RotationAst::is_valid_action(std::string_view token) noexcept {
    if (token == "1" || token == "2" || token == "3" || token == "4" || token == "e")
        return true;
    if (token.size() == 5 && token.starts_with("ult_") && token[4] >= '1' && token[4] <= '4')
        return true;
    if (token.starts_with("sleep_")) {
        double v = 0.0;
        return parse_positive_double(token.substr(6), v) && v >= 0.0;
    }
    if (token.starts_with("normal_")) {
        double v = 0.0;
        return parse_positive_double(token.substr(7), v) && v > 0.0;
    }
    return false;
}

bool RotationAst::is_valid_atom(std::string_view atom) noexcept {
    if (atom == "link" || atom == "ult1" || atom == "ult2" || atom == "ult3" || atom == "ult4")
        return true;
    if (atom.starts_with("skill>=")) {
        double n = 0.0;
        if (!parse_positive_double(atom.substr(7), n))
            return false;
        return n >= kSkillMin && n <= kSkillMax;
    }
    return false;
}

JsonVal RotationAst::normalize(const JsonVal& raw, std::vector<std::string>* warnings) {
    if (warnings)
        warnings->clear();
    if (!raw.is_array()) {
        if (warnings)
            warnings->push_back("顶层必须为列表");
        return JsonVal::array();
    }
    JsonVal clean = JsonVal::array();
    for (const auto& node : raw.as_array()) {
        JsonVal n = normalize_node_impl(node, warnings);
        if (!n.is_null())
            clean.push_back(std::move(n));
    }
    return clean;
}

bool RotationAst::eval_cond(const JsonVal& cond, const ICondProbe& probe) {
    if (cond.is_string()) {
        std::string_view atom = cond.as_string();
        if (atom == "link")
            return probe.link_available();
        if (atom.size() == 4 && atom.starts_with("ult") && atom[3] >= '1' && atom[3] <= '4')
            return probe.ult_available(atom[3] - '0');
        if (atom.starts_with("skill>=")) {
            double need = 0.0;
            if (parse_positive_double(atom.substr(7), need) && need >= kSkillMin && need <= kSkillMax)
                return probe.skill_progress() >= need - kSkillEps;
        }
        return false;
    }
    if (cond.is_object()) {
        if (const auto* all_p = cond.find("all"); all_p && all_p->is_array()) {
            for (const auto& c : all_p->as_array()) {
                if (!eval_cond(c, probe))
                    return false;
            }
            return true;
        }
        if (const auto* any_p = cond.find("any"); any_p && any_p->is_array()) {
            for (const auto& c : any_p->as_array()) {
                if (eval_cond(c, probe))
                    return true;
            }
            return false;
        }
        if (const auto* not_p = cond.find("not")) {
            return !eval_cond(*not_p, probe);
        }
    }
    return false;
}

std::vector<std::string> RotationAst::eval_actions(const JsonVal& ast, const ICondProbe& probe) {
    std::vector<std::string> out;
    collect_actions(ast, probe, out);
    return out;
}

std::string RotationAst::summarize_cond(const JsonVal& cond) {
    if (cond.is_string()) {
        const auto& a = cond.as_string();
        if (a == "link") return "连携可用";
        if (a.size() == 4 && a.starts_with("ult")) return std::string("终结技#") + a[3] + "就绪";
        if (a.starts_with("skill>=")) return "技力≥" + a.substr(7);
        return a;
    }
    if (cond.is_object()) {
        if (const auto* all_p = cond.find("all"); all_p && all_p->is_array()) {
            std::string s = "全部满足(";
            for (std::size_t i = 0; i < all_p->size(); ++i) {
                if (i) s += " & ";
                s += summarize_cond(all_p->as_array()[i]);
            }
            return s + ")";
        }
        if (const auto* any_p = cond.find("any"); any_p && any_p->is_array()) {
            std::string s = "任一满足(";
            for (std::size_t i = 0; i < any_p->size(); ++i) {
                if (i) s += " | ";
                s += summarize_cond(any_p->as_array()[i]);
            }
            return s + ")";
        }
        if (const auto* not_p = cond.find("not")) {
            return "非(" + summarize_cond(*not_p) + ")";
        }
    }
    return "未知条件";
}

std::string RotationAst::summarize_node(const JsonVal& node) {
    if (node.is_string()) {
        const auto& t = node.as_string();
        if (t == "e") return "[E 连携技]";
        if (t.size() == 1 && t[0] >= '1' && t[0] <= '4') return std::string("[战技 ") + t + "]";
        if (t.starts_with("ult_")) return "[终结技 " + t.substr(4) + "]";
        if (t.starts_with("normal_")) return "[普攻 " + t.substr(7) + "s]";
        if (t.starts_with("sleep_")) return "[等待 " + t.substr(6) + "s]";
        return t;
    }
    if (node.is_object() && node.contains("if")) {
        bool en = true;
        if (const auto* ep = node.find("enabled"); ep && ep->is_bool())
            en = ep->as_bool();
        std::string s = en ? "IF " : "[停用] IF ";
        s += summarize_cond(node.get("if")) + " -> [";
        const auto& th = node.get("then").as_array();
        for (std::size_t i = 0; i < th.size(); ++i) {
            if (i) s += ", ";
            s += summarize_node(th[i]);
        }
        s += "]";
        if (const auto* el = node.find("else"); el && el->is_array() && !el->as_array().empty()) {
            s += " ELSE [";
            for (std::size_t i = 0; i < el->size(); ++i) {
                if (i) s += ", ";
                s += summarize_node(el->as_array()[i]);
            }
            s += "]";
        }
        return s;
    }
    return "";
}

} // namespace okef
