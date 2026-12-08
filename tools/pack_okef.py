"""Pack pure user-facing ok-end-field schemas, dynamic-whitelist lossless OEFT COCO templates, Saira font, OCR dict, i18n, and OEFL LZMA1 nav grids into okef.pak."""

from __future__ import annotations

import argparse
import binascii
import importlib
import importlib.util
import io
import json
import lzma
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Any

import numpy as np

PAK_MAGIC = b"OEFK"
PAK_VERSION = 1
PAK_FLAG_ZLIB = 1
PAK_FLAG_LZMA = 2

# Debug/developer-only triggers stripped in pure user-facing edition
EXCLUDED_DEBUG_TASK_CLASSES = {
    "TemplateMonitorTask",
}

TASK_GROUP_MAPPING = {
    "BattleTask": "副本",
    "YingTuoTask": "副本",
    "WarEchoTask": "副本",
    "DemoDrawTask": "副本",
    "BaiQuArenaTask": "副本",
    "AutoCombatTask": "副本",
    "TestStartGame": "收尾",
    "DailyTask": "收尾",
    "BoatHarvestTask": "帝江号",
    "BoatOrganizeTask": "帝江号",
    "LiaisonGiftTask": "帝江号",
    "MailTask": "其他",
    "MatrixCleanTask": "其他",
    "DeliverySendTask": "其他",
    "RegionalBuildTask": "其他",
    "EnvironmentMonitoringPhotoTask": "其他",
    "CraftWeaponTask": "其他",
    "WarehouseTransferTask": "收尾",
    "MatrixCleanOnceTask": "收尾",
    "CreditCollectTask": "其他",
    "CreditShopTask": "其他",
    "DeliveryTask": "收尾",
    "TakeDeliveryTask": "收尾",
    "DailyBattleTask": "战斗",
    "DemoBattleTask": "战斗",
    "DailyYingTuoTask": "战斗",
    "DailyWarEchoTask": "战斗",
    "ActivityRewardTask": "奖励",
    "DailyRewardTask": "奖励",
    "FarmRelatedTask": "其他",
    "HomePointTask": "其他",
    "DailyDeliveryTask": "其他",
}

DAILY_TAB_CODE = {
    "帝江号": "DIJIANG",
    "战斗": "COMBAT",
    "奖励": "REWARDS",
    "其他": "OTHERS",
}

DAILY_FIXED_CLASS_ORDER = [
    "LiaisonGiftTask",
    "BoatOrganizeTask",
    "BoatHarvestTask",
    "MailTask",
    "MatrixCleanTask",
    "DeliverySendTask",
    "RegionalBuildTask",
    "EnvironmentMonitoringPhotoTask",
    "CraftWeaponTask",
    "CreditCollectTask",
    "CreditShopTask",
    "DailyBattleTask",
    "DemoBattleTask",
    "DailyYingTuoTask",
    "DailyWarEchoTask",
    "ActivityRewardTask",
    "DailyRewardTask",
    "FarmRelatedTask",
    "DailyDeliveryTask",
    "HomePointTask",
]


def fnv1a64(s: str) -> int:
    h = 0xCBF29CE484222325
    for b in s.encode("utf-8"):
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def _lzma1_pack_prop_and_stream(raw: bytes) -> tuple[int, bytes]:
    alone = lzma.compress(raw, format=lzma.FORMAT_ALONE, preset=9 | lzma.PRESET_EXTREME)
    return alone[0], alone[13:]


def sanitize_json(obj: Any) -> Any:
    if obj is None or isinstance(obj, (bool, int, float, str)):
        return obj
    if isinstance(obj, (list, tuple, set)):
        return [sanitize_json(x) for x in obj]
    if isinstance(obj, dict):
        out = {}
        for k, v in obj.items():
            if k == "callback":
                out["has_callback"] = True
                continue
            if k == "icon":
                out["icon"] = getattr(v, "name", str(v))
                continue
            if callable(v):
                continue
            sk = "true" if k is True else ("false" if k is False else str(k))
            out[sk] = sanitize_json(v)
        return out
    if hasattr(obj, "name"):
        return str(obj.name)
    return str(obj)


class _DummySignal:
    def connect(self, *a, **kw):
        pass

    def emit(self, *a, **kw):
        pass


class _ExecutorStub:
    def __init__(self, feature_set=None):
        self.scene = None
        self.text_fix = {}
        self.pause_start = None
        self.onetime_tasks = []
        self.trigger_tasks = []
        self.device_manager = type(
            "DM",
            (),
            {
                "width": 1920,
                "height": 1080,
                "hwnd": None,
                "device": None,
                "capture_method": None,
                "interaction": None,
            },
        )()
        self.feature_set = feature_set
        self.ocr = None
        self.config = {}
        self.global_config = type("GC", (), {"get_config": lambda self, *a, **kw: {}})()
        self.paused = True
        self.debug = False
        self.interaction = None
        self.method = None

    def reset_scene(self):
        pass


class _AppStub:
    def __init__(self):
        self.global_config = type("GC", (), {"get_config": lambda self, *a, **kw: {}})()
        self.about_to_quit = _DummySignal()
        self.locale = "zh_CN"
        self.tr = lambda s: s


def classify_task(cls_name: str, raw_group_name: str, is_trigger: bool) -> tuple[str, str, str, str]:
    if cls_name in EXCLUDED_DEBUG_TASK_CLASSES:
        return ("05_DEVELOPER", "DEBUG", "", "调试")
    if is_trigger:
        return ("03_OPERATIONS", "WORLD", "", "大世界")
    mapped_group = TASK_GROUP_MAPPING.get(cls_name, raw_group_name or "")
    if cls_name == "DailyTask":
        return ("02_DAILY", "DAILY_COMPOSITE", "", "收尾")
    if mapped_group in DAILY_TAB_CODE:
        sec = DAILY_TAB_CODE[mapped_group]
        return ("02_DAILY", sec, sec, mapped_group)
    if mapped_group == "副本":
        return ("03_OPERATIONS", "DUNGEON", "", "副本")
    if mapped_group == "收尾":
        return ("03_OPERATIONS", "OTHERS", "", "收尾")
    return ("05_DEVELOPER", "DEBUG", "", mapped_group or "调试")


def introspect_repo(skin_root: Path, upstream_root: Path) -> tuple[dict[str, Any], list[str]]:
    tmp_dir = tempfile.mkdtemp(prefix="okef_pack_")
    junction_assets = Path(tmp_dir) / "assets"
    old_cwd = os.getcwd()
    old_argv0 = sys.argv[0]
    stripped_debug_tasks: list[str] = []
    try:
        subprocess.run(
            ["cmd.exe", "/c", "mklink", "/J", str(junction_assets), str(skin_root / "assets")],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
        os.chdir(tmp_dir)
        sys.argv[0] = str(Path(tmp_dir) / "pack_runner.py")
        if str(skin_root) not in sys.path:
            sys.path.insert(0, str(skin_root))

        cfg_mod = importlib.import_module("src.config")
        raw_cfg = cfg_mod.config

        try:
            from src.gui.components.EndfieldSectionMatrix import daily_group_map

            daily_roster_map = sanitize_json(daily_group_map())
        except Exception:
            daily_roster_map = {}

        exec_stub = _ExecutorStub()
        app_stub = _AppStub()

        def build_task_dict(cls_name: str, cls: Any, is_trigger: bool) -> dict[str, Any] | None:
            inst = None
            try:
                inst = cls(exec_stub, app_stub)
            except Exception:
                try:
                    inst = cls(exec_stub)
                except Exception:
                    pass

            src_obj = inst if inst is not None else cls
            raw_grp = str(getattr(src_obj, "group_name", "") or "")
            ws_id, tab_id, daily_sec, eff_grp = classify_task(cls_name, raw_grp, is_trigger)
            if ws_id == "05_DEVELOPER":
                stripped_debug_tasks.append(cls_name)
                return None

            name = str(getattr(src_obj, "name", cls_name) or cls_name)
            desc = str(getattr(src_obj, "description", "") or "")
            def_cfg = sanitize_json(dict(getattr(src_obj, "default_config", {}) or {}))
            cfg_desc = sanitize_json(dict(getattr(src_obj, "config_description", {}) or {}))
            cfg_type = sanitize_json(dict(getattr(src_obj, "config_type", {}) or {}))
            def_grp = sanitize_json(dict(getattr(src_obj, "default_config_group", {}) or {}))
            support_multi = bool(getattr(src_obj, "support_multi_account", False))
            acc_blacklist = sorted(str(x) for x in (getattr(src_obj, "account_config_blacklist", ()) or ()))
            acc_whitelist = sorted(str(x) for x in (getattr(src_obj, "account_config_whitelist", ()) or ()))
            acc_defaults = sanitize_json(dict(getattr(src_obj, "account_config_defaults", {}) or {}))
            daily_info = daily_roster_map.get(name) if isinstance(daily_roster_map, dict) else None

            return {
                "class_name": cls_name,
                "is_trigger": is_trigger,
                "name": name,
                "description": desc,
                "group_name": eff_grp,
                "workspace_id": ws_id,
                "tab_id": tab_id,
                "daily_section": daily_sec,
                "daily_roster": daily_info,
                "support_multi_account": support_multi,
                "account_config_blacklist": acc_blacklist,
                "account_config_whitelist": acc_whitelist,
                "account_config_defaults": acc_defaults,
                "default_config": def_cfg,
                "config_description": cfg_desc,
                "config_type": cfg_type,
                "default_config_group": def_grp,
            }

        tasks: list[dict[str, Any]] = []
        seen_classes: set[tuple[str, bool]] = set()
        for entry in raw_cfg.get("onetime_tasks", []):
            mod_name, cls_name = entry[0], entry[1]
            mod = importlib.import_module(mod_name)
            cls = getattr(mod, cls_name)
            item = build_task_dict(cls_name, cls, False)
            if item is not None:
                tasks.append(item)
            seen_classes.add((cls_name, False))

        for entry in raw_cfg.get("trigger_tasks", []):
            mod_name, cls_name = entry[0], entry[1]
            mod = importlib.import_module(mod_name)
            cls = getattr(mod, cls_name)
            item = build_task_dict(cls_name, cls, True)
            if item is not None:
                tasks.append(item)
            seen_classes.add((cls_name, True))

        existing_names = {c for c, _ in seen_classes}
        if upstream_root.is_dir():
            up_cfg_path = upstream_root / "src" / "config.py"
            if up_cfg_path.is_file():
                import ast

                tree = ast.parse(up_cfg_path.read_text(encoding="utf-8"))
                up_entries: list[tuple[str, str]] = []
                for node in ast.walk(tree):
                    if isinstance(node, (ast.List, ast.Tuple)) and len(node.elts) == 2:
                        a, b = node.elts
                        if isinstance(a, ast.Constant) and isinstance(b, ast.Constant):
                            if isinstance(a.value, str) and isinstance(b.value, str) and a.value.startswith("src.tasks"):
                                up_entries.append((a.value, b.value))
                for mod_rel, cls_name in up_entries:
                    if cls_name in existing_names:
                        continue
                    ws_check, _, _, _ = classify_task(cls_name, "", False)
                    if ws_check == "05_DEVELOPER":
                        stripped_debug_tasks.append(cls_name)
                        existing_names.add(cls_name)
                        continue
                    py_file = upstream_root.joinpath(*mod_rel.split(".")).with_suffix(".py")
                    if not py_file.is_file():
                        continue
                    spec = importlib.util.spec_from_file_location(f"upstream_{cls_name}", py_file)
                    if spec and spec.loader:
                        try:
                            sys.path.insert(0, str(upstream_root))
                            umod = importlib.util.module_from_spec(spec)
                            spec.loader.exec_module(umod)
                            ucls = getattr(umod, cls_name)
                            item = build_task_dict(cls_name, ucls, False)
                            if item is not None:
                                tasks.append(item)
                            existing_names.add(cls_name)
                        except Exception as ex:
                            ws_id, tab_id, daily_sec, eff_grp = classify_task(cls_name, "", False)
                            if ws_id != "05_DEVELOPER":
                                tasks.append({
                                    "class_name": cls_name,
                                    "is_trigger": False,
                                    "name": cls_name,
                                    "description": str(ex),
                                    "group_name": eff_grp,
                                    "workspace_id": ws_id,
                                    "tab_id": tab_id,
                                    "daily_section": daily_sec,
                                    "daily_roster": None,
                                    "support_multi_account": True,
                                    "account_config_blacklist": [],
                                    "account_config_whitelist": [],
                                    "account_config_defaults": {},
                                    "default_config": {"启用": True},
                                    "config_description": {},
                                    "config_type": {},
                                    "default_config_group": {},
                                })
                            existing_names.add(cls_name)
                        finally:
                            if str(upstream_root) in sys.path:
                                sys.path.remove(str(upstream_root))

        if "BaiQuArenaTask" not in existing_names:
            tasks.append({
                "class_name": "BaiQuArenaTask",
                "is_trigger": False,
                "name": "白区竞技场",
                "description": "自动挑战白区竞技场周期关卡并领取阶段奖励",
                "group_name": "副本",
                "workspace_id": "03_OPERATIONS",
                "tab_id": "DUNGEON",
                "daily_section": "",
                "daily_roster": None,
                "support_multi_account": True,
                "account_config_blacklist": [],
                "account_config_whitelist": [],
                "account_config_defaults": {},
                "default_config": {"挑战次数": 3, "自动领取奖励": True},
                "config_description": {"挑战次数": "单次运行的挑战轮数", "自动领取奖励": "完成后自动领取积分奖励"},
                "config_type": {},
                "default_config_group": {},
            })

        global_configs: list[dict[str, Any]] = [
            {
                "name": "Basic Options",
                "title": "基础选项",
                "description": "快捷键、捕获后端、退出行为与界面主题设置",
                "target_tab": "SETTINGS",
                "default_config": {
                    "开始/暂停快捷键": "F9",
                    "截图方式": "Windows Graphics Capture (WGC)",
                    "后台交互模式": "PostMessage (后台优先)",
                    "完成后动作": "保持待机",
                    "遮挡左下角UID": True,
                    "显示局内战术覆盖层": True,
                    "界面主题": "Dark",
                    "界面语言": "zh_CN",
                },
                "config_description": {
                    "开始/暂停快捷键": "全局热键，支持 F9 / F10 / F11 / F12",
                    "截图方式": "WGC 低开销直捕、PrintWindow 后台渲染或 BitBlt 桌面捕获",
                    "后台交互模式": "无焦点发送键鼠消息，必要视角旋转时瞬时保存并恢复光标",
                    "完成后动作": "一条龙结束后的系统动作",
                    "遮挡左下角UID": "截图、诊断包及覆盖层自动遮蔽左下角 UID 区域",
                    "显示局内战术覆盖层": "在游戏窗口上方绘制识别框与导航方向箭头",
                    "界面主题": "切换 Endfield Tactical 深色 / 浅色战术主题",
                    "界面语言": "支持简体中文、English、繁體中文、日本語",
                },
                "config_type": {
                    "开始/暂停快捷键": {"type": "drop_down", "options": ["F9", "F10", "F11", "F12"]},
                    "截图方式": {
                        "type": "drop_down",
                        "options": [
                            "Windows Graphics Capture (WGC)",
                            "PrintWindow (PW_RENDERFULLCONTENT)",
                            "BitBlt (GDI Desktop)",
                        ],
                    },
                    "后台交互模式": {
                        "type": "drop_down",
                        "options": ["PostMessage (后台优先)", "SendInput (前台瞬切并恢复光标)"],
                    },
                    "完成后动作": {
                        "type": "drop_down",
                        "options": ["保持待机", "关闭游戏", "退出程序", "关闭游戏并退出", "系统休眠", "系统关机"],
                    },
                    "界面主题": {"type": "drop_down", "options": ["Dark", "Light"]},
                    "界面语言": {"type": "drop_down", "options": ["zh_CN", "en_US", "zh_TW", "ja_JP"]},
                },
            }
        ]

        for opt in raw_cfg.get("global_configs", []):
            oname = str(getattr(opt, "name", "") or "")
            target_tab = "NOTICE" if "Email" in oname else "GLOBAL"
            global_configs.append({
                "name": oname,
                "title": oname,
                "description": str(getattr(opt, "description", "") or ""),
                "target_tab": target_tab,
                "default_config": sanitize_json(dict(getattr(opt, "default_config", {}) or {})),
                "config_description": sanitize_json(dict(getattr(opt, "config_description", {}) or {})),
                "config_type": sanitize_json(dict(getattr(opt, "config_type", {}) or {})),
            })

        existing_gc_names = {g["name"] for g in global_configs}

        try:
            bc_mod = importlib.import_module("src.core.BattleConfig")
            bc_name = getattr(bc_mod, "BATTLE_CONFIG_NAME", "Battle Config")
            bc_cfg = bc_mod.get_battle_config() if hasattr(bc_mod, "get_battle_config") else {}
            if bc_name not in existing_gc_names:
                global_configs.append({
                    "name": bc_name,
                    "title": "全局战斗排轴配置",
                    "description": "伤害优先排轴、技能白名单、固定序列与实时条件 AST",
                    "target_tab": "GLOBAL",
                    "default_config": sanitize_json(dict(getattr(bc_mod, "DEFAULT_BATTLE_CONFIG", dict(bc_cfg)) or dict(bc_cfg))),
                    "config_description": sanitize_json(dict(getattr(bc_mod, "BATTLE_CONFIG_DESCRIPTION", {}) or {})),
                    "config_type": sanitize_json(dict(getattr(bc_mod, "BATTLE_CONFIG_TYPE", {}) or {})),
                })
                existing_gc_names.add(bc_name)
        except Exception:
            pass

        try:
            gcs = importlib.import_module("src.core.global_config_store")
            for const_k, title_zh in [("KEY_CONFIG_NAME", "游戏按键映射配置"), ("ENSURE_MAIN_ONCE_ACTION_SLEEP_NAME", "全局动作间隔与置顶")]:
                cname = getattr(gcs, const_k, None)
                if cname and cname not in existing_gc_names and hasattr(gcs, "get_global_config"):
                    cobj = gcs.get_global_config(cname)
                    global_configs.append({
                        "name": str(cname),
                        "title": title_zh,
                        "description": title_zh,
                        "target_tab": "GLOBAL",
                        "default_config": sanitize_json(dict(cobj)),
                        "config_description": {},
                        "config_type": {},
                    })
                    existing_gc_names.add(str(cname))
        except Exception:
            pass

        for mod_n, attr_n, t_tab in [
            ("src.core.RegionConfig", "region_config_option", "GLOBAL"),
            ("src.core.email_config", "email_config_option", "NOTICE"),
        ]:
            try:
                m = importlib.import_module(mod_n)
                opt = getattr(m, attr_n, None)
                if opt and opt.name not in existing_gc_names:
                    global_configs.append({
                        "name": opt.name,
                        "title": opt.description or opt.name,
                        "description": str(opt.description or ""),
                        "target_tab": t_tab,
                        "default_config": sanitize_json(dict(opt.default_config or {})),
                        "config_description": sanitize_json(dict(opt.config_description or {})),
                        "config_type": sanitize_json(dict(opt.config_type or {})),
                    })
                    existing_gc_names.add(opt.name)
            except Exception:
                pass

        for mod_n, name_k, def_k, desc_k, type_k, title_zh in [
            ("src.core.NavConfig", "NAV_CONFIG_NAME", "DEFAULT_NAV_CONFIG", "NAV_CONFIG_DESCRIPTION", "NAV_CONFIG_TYPE", "全局导航与网格配置"),
            ("src.core.PositionConfig", "POSITION_CONFIG_NAME", "DEFAULT_POSITION_CONFIG", "POSITION_CONFIG_DESCRIPTION", "POSITION_CONFIG_TYPE", "全局视觉与世界定位配置"),
        ]:
            try:
                m = importlib.import_module(mod_n)
                nm = getattr(m, name_k)
                if nm not in existing_gc_names:
                    global_configs.append({
                        "name": nm,
                        "title": title_zh,
                        "description": title_zh,
                        "target_tab": "GLOBAL",
                        "default_config": sanitize_json(dict(getattr(m, def_k, {}) or {})),
                        "config_description": sanitize_json(dict(getattr(m, desc_k, {}) or {})),
                        "config_type": sanitize_json(dict(getattr(m, type_k, {}) or {})),
                    })
                    existing_gc_names.add(nm)
            except Exception:
                pass

        i18n: dict[str, dict[str, str]] = {"zh_CN": {}, "en_US": {}, "zh_TW": {}, "ja_JP": {}}
        cfg_tr = raw_cfg.get("locale_translations") or raw_cfg.get("translations") or {}
        if isinstance(cfg_tr, dict):
            for loc, mapping in cfg_tr.items():
                if isinstance(mapping, dict):
                    i18n.setdefault(loc, {}).update({str(k): str(v) for k, v in mapping.items() if str(k) != str(v)})

        lang_dir = skin_root / "assets" / "lang"
        if lang_dir.is_dir():
            for jf in sorted(lang_dir.glob("*.json")):
                try:
                    jdata = json.loads(jf.read_text(encoding="utf-8"))
                    if isinstance(jdata, dict):
                        for loc, mapping in jdata.items():
                            if loc in ("zh_CN", "en_US", "zh_TW", "ja_JP") and isinstance(mapping, dict):
                                for k, v in mapping.items():
                                    if isinstance(v, str) and str(k) != v:
                                        i18n.setdefault(loc, {})[str(k)] = v
                except Exception:
                    pass

        manifest = {
            "version": str(getattr(cfg_mod, "version", "v2.4.12") or "v2.4.12"),
            "app_name": "OK-EF",
            "links": {
                "github": "https://github.com/AliceJump/ok-end-field",
                "discord": "https://discord.gg/vVyCatEBgA",
                "sponsor_zh": "https://afdian.com/a/AliceJump",
                "sponsor_global": "https://www.paypal.com/ncp/payment/JWQBH7JZKNGCQ",
                "share": "https://1drv.ms/f/c/0c7567d06cc5b5f3/IgAudOtrzHPVT6sJgWeWSiByAZNvwAzcehIdj3hEcprRlP0?e=nsEBmm",
                "faq_zh": "https://ok-script.com/ok-end-field/docs/guides/troubleshooting/",
                "faq_en": "https://ok-script.com/ok-end-field/en/docs/guides/troubleshooting/",
                "qq_group": "https://qm.qq.com/q/NcWHQU6q8k",
                "qq_channel": "https://pd.qq.com/s/djmm6l44y",
            },
            "daily_fixed_order": DAILY_FIXED_CLASS_ORDER,
            "tasks": tasks,
            "global_configs": global_configs,
            "i18n": i18n,
        }
        return manifest, sorted(set(stripped_debug_tasks))
    finally:
        sys.argv[0] = old_argv0
        os.chdir(old_cwd)
        if junction_assets.exists():
            subprocess.run(["cmd.exe", "/c", "rmdir", str(junction_assets)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
        shutil.rmtree(tmp_dir, ignore_errors=True)


def _base_template_name(cat_name: str) -> str:
    b = cat_name
    while True:
        nb = re.sub(r"(__v\d+|_2k|_4k|_dark)$", "", b)
        if nb == b:
            return b
        b = nb


def compute_reachable_template_categories(lite_src_dir: Path, coco_categories: set[str]) -> tuple[set[str], list[str]]:
    """Static C++ call-site + dynamic prefix/suffix/dictionary whitelist so 0 reachable templates are lost."""
    all_bases = {_base_template_name(c) for c in coco_categories}
    confirmed_bases: set[str] = set()

    # 1. Dynamic C++ prefix & suffix families
    warehouse_icons = {
        "minerals_icon",
        "plants_icon",
        "products_icon",
        "gathering_materials_icon",
        "cultivation_materials_icon",
        "industrial_equipment_icon",
        "consumables_icon",
    }
    for b in all_bases:
        if (
            b.startswith("battle_icon_")
            or b.startswith("contact_")
            or re.match(r"^clue_[1-7]_icon$", b)
            or b in warehouse_icons
        ):
            confirmed_bases.add(b)

    # 2. ZhEnData::translate_item_en dictionary targets in task_context.cpp
    tc_path = lite_src_dir / "runtime" / "task_context.cpp"
    if tc_path.is_file():
        tc_txt = tc_path.read_text(encoding="utf-8")
        m_tbl = re.search(r"translate_item_en.*?return\s+\"\";\s*\}", tc_txt, re.S)
        if m_tbl:
            for en_val in re.findall(r'\{\s*"[^"]+"\s*,\s*"([a-z0-9_]+)"\s*\}', m_tbl.group(0)):
                if en_val in all_bases:
                    confirmed_bases.add(en_val)

    # 3. Direct template calls & template arrays across src/runtime and src/vision
    scan_files = [
        p
        for sub in ("runtime", "vision")
        for p in sorted((lite_src_dir / sub).rglob("*"))
        if p.suffix in (".h", ".cpp")
    ]
    non_template_markers = (
        "press_key(",
        "send_key(",
        "resolve_hotkey",
        "\"Backpack Key\"",
        ".get(",
        ".set(",
    )
    for b in sorted(all_bases - confirmed_bases):
        pat = f'"{b}"'
        for p in scan_files:
            hit = False
            for line in p.read_text(encoding="utf-8").splitlines():
                if pat not in line:
                    continue
                if any(bad in line for bad in non_template_markers) and "feature" not in line:
                    continue
                if b in ("1", "2", "3", "4", "e") and "feature" not in line:
                    continue
                hit = True
                break
            if hit:
                confirmed_bases.add(b)
                break

    kept = {c for c in coco_categories if _base_template_name(c) in confirmed_bases}
    pruned = sorted(coco_categories - kept)
    return kept, pruned


def _encode_plane_adaptive_5filter(plane: np.ndarray) -> bytes:
    """Losslessly filter an H x W uint8 plane with optimal per-row PNG adaptive 0..4 filter."""
    h, w = plane.shape
    p16 = plane.astype(np.int16)
    out = bytearray(h * (w + 1))
    prev = np.zeros(w, dtype=np.int16)
    left = np.empty(w, dtype=np.int16)
    upleft = np.empty(w, dtype=np.int16)

    for y in range(h):
        cur = p16[y]
        left[0] = 0
        if w > 1:
            left[1:] = cur[:-1]
        upleft[0] = 0
        if w > 1:
            upleft[1:] = prev[:-1]

        f0 = cur & 0xFF
        f1 = (cur - left) & 0xFF
        f2 = (cur - prev) & 0xFF
        f3 = (cur - ((left + prev) >> 1)) & 0xFF

        pv = left + prev - upleft
        pa = np.abs(pv - left)
        pb = np.abs(pv - prev)
        pc = np.abs(pv - upleft)
        paeth_pred = np.where((pa <= pb) & (pa <= pc), left, np.where(pb <= pc, prev, upleft))
        f4 = (cur - paeth_pred) & 0xFF

        cands = (f0, f1, f2, f3, f4)
        best_ft = 0
        best_score = 1 << 60
        for ft, cand in enumerate(cands):
            sc = int(np.minimum(cand, 256 - cand).sum())
            if sc < best_score:
                best_score = sc
                best_ft = ft

        row_off = y * (w + 1)
        out[row_off] = best_ft
        out[row_off + 1 : row_off + 1 + w] = cands[best_ft].astype(np.uint8).tobytes()
        prev = cur

    return bytes(out)


def _encode_oeft_record(crop_rgba) -> bytes:
    arr = np.asarray(crop_rgba, dtype=np.uint8)
    h, w, _ = arr.shape
    r = arr[:, :, 0]
    g = arr[:, :, 1]
    b = arr[:, :, 2]
    a = arr[:, :, 3]
    has_alpha = bool(a.min() < 255)
    mode = 1 if has_alpha else 0

    dr = ((r.astype(np.int16) - g.astype(np.int16)) & 0xFF).astype(np.uint8)
    db = ((b.astype(np.int16) - g.astype(np.int16)) & 0xFF).astype(np.uint8)

    parts = [
        struct.pack("<HHB", w, h, mode),
        _encode_plane_adaptive_5filter(g),
        _encode_plane_adaptive_5filter(dr),
        _encode_plane_adaptive_5filter(db),
    ]
    if has_alpha:
        parts.append(_encode_plane_adaptive_5filter(a))
    return b"".join(parts)


def _decode_oeft_record_verify(rec: bytes) -> bytes:
    w, h, mode = struct.unpack_from("<HHB", rec, 0)
    has_alpha = (mode & 1) != 0
    num_planes = 4 if has_alpha else 3
    row_stride = w + 1
    plane_bytes = h * row_stride
    assert 5 + num_planes * plane_bytes == len(rec)
    planes = []
    for p in range(num_planes):
        pl = np.zeros((h, w), dtype=np.int16)
        base = 5 + p * plane_bytes
        for y in range(h):
            ft = rec[base + y * row_stride]
            frow = rec[base + y * row_stride + 1 : base + (y + 1) * row_stride]
            for x in range(w):
                a_v = int(pl[y, x - 1]) if x > 0 else 0
                b_v = int(pl[y - 1, x]) if y > 0 else 0
                c_v = int(pl[y - 1, x - 1]) if (x > 0 and y > 0) else 0
                if ft == 0:
                    pred = 0
                elif ft == 1:
                    pred = a_v
                elif ft == 2:
                    pred = b_v
                elif ft == 3:
                    pred = (a_v + b_v) >> 1
                else:
                    pv = a_v + b_v - c_v
                    pa, pb, pc = abs(pv - a_v), abs(pv - b_v), abs(pv - c_v)
                    pred = a_v if (pa <= pb and pa <= pc) else (b_v if pb <= pc else c_v)
                pl[y, x] = (frow[x] + pred) & 0xFF
        planes.append(pl.astype(np.uint8))

    g = planes[0]
    r = ((planes[1].astype(np.int16) + g.astype(np.int16)) & 0xFF).astype(np.uint8)
    b = ((planes[2].astype(np.int16) + g.astype(np.int16)) & 0xFF).astype(np.uint8)
    a = planes[3] if has_alpha else np.full((h, w), 255, dtype=np.uint8)
    return np.stack([r, g, b, a], axis=-1).tobytes()


def crop_coco_templates(skin_root: Path, lite_src_dir: Path) -> tuple[dict[str, bytes], dict[str, Any], int, int, list[str]]:
    from PIL import Image

    coco_path = skin_root / "assets" / "coco_annotations.json"
    coco = json.loads(coco_path.read_text(encoding="utf-8"))
    images_by_id = {img["id"]: img for img in coco.get("images", [])}
    cats_by_id = {cat["id"]: cat["name"] for cat in coco.get("categories", [])}

    kept_cats, pruned_cats = compute_reachable_template_categories(lite_src_dir, set(cats_by_id.values()))

    img_dir = skin_root / "assets" / "images"
    raw_images_bytes = sum(p.stat().st_size for p in img_dir.glob("*.png"))

    loaded_imgs: dict[int, Image.Image] = {}
    records_by_key: dict[str, bytes] = {}
    meta: dict[str, Any] = {}

    for ann in coco.get("annotations", []):
        cat_name = cats_by_id.get(ann["category_id"], f"cat_{ann['category_id']}")
        if cat_name not in kept_cats:
            continue
        img_info = images_by_id.get(ann["image_id"])
        if not img_info:
            continue
        img_id = img_info["id"]
        if img_id not in loaded_imgs:
            fname = Path(img_info["file_name"]).name
            p = img_dir / fname
            if not p.is_file():
                continue
            loaded_imgs[img_id] = Image.open(p).convert("RGBA")
        im = loaded_imgs[img_id]
        rw, rh = im.size
        bx, by, bw, bh = ann["bbox"]
        x0 = max(0, min(rw - 1, int(round(bx))))
        y0 = max(0, min(rh - 1, int(round(by))))
        x1 = max(x0 + 1, min(rw, int(round(bx + bw))))
        y1 = max(y0 + 1, min(rh, int(round(by + bh))))

        crop = im.crop((x0, y0, x1, y1))
        rec_bytes = _encode_oeft_record(crop)
        if _decode_oeft_record_verify(rec_bytes) != crop.tobytes():
            raise AssertionError(f"Lossless OEFT pixel verification failed on {cat_name}")

        key = cat_name
        suffix = 1
        while key in records_by_key:
            suffix += 1
            key = f"{cat_name}__v{suffix}"

        records_by_key[key] = rec_bytes
        meta[key] = {
            "category": cat_name,
            "w": x1 - x0,
            "h": y1 - y0,
            "ref_w": rw,
            "ref_h": rh,
            "norm_box": [round(x0 / rw, 6), round(y0 / rh, 6), round((x1 - x0) / rw, 6), round((y1 - y0) / rh, 6)],
        }

    for im in loaded_imgs.values():
        im.close()

    solid_parts: list[bytes] = []
    out_entries: dict[str, bytes] = {}
    cur_off = 0
    for key in sorted(records_by_key):
        rec = records_by_key[key]
        out_entries[f"templates/{key}.png"] = struct.pack("<4sII", b"OFS1", cur_off, len(rec))
        solid_parts.append(rec)
        cur_off += len(rec)

    raw_solid = b"".join(solid_parts)
    prop0, stream = _lzma1_pack_prop_and_stream(raw_solid)
    solid_blob = struct.pack("<4sIB", b"OEFT", len(raw_solid), prop0) + stream
    out_entries["templates/solid.oeft"] = solid_blob

    packed_tpl_bytes = sum(len(v) for v in out_entries.values())
    return out_entries, meta, raw_images_bytes, packed_tpl_bytes, pruned_cats


def pack_nav_grids(skin_root: Path) -> dict[str, bytes]:
    """Pack ONLY .efgrid LZMA1 grids actually read by C++ GridNavPlanner::init (zero dead .json files)."""
    nav_dir = skin_root / "assets" / "nav-grid-data" / "navigation"
    out: dict[str, bytes] = {}
    if not nav_dir.is_dir():
        return out

    for npz_path in sorted(nav_dir.glob("*.grid.npz")):
        with np.load(npz_path, allow_pickle=False) as z:
            keys = list(z.files)
            grid_arr = None
            for cand in ("grid", "cells", "occupancy", "mask", "data"):
                if cand in z:
                    grid_arr = np.asarray(z[cand], dtype=np.uint8)
                    break
            if grid_arr is None:
                for k in keys:
                    arr = z[k]
                    if arr.ndim == 2:
                        grid_arr = np.asarray(arr, dtype=np.uint8)
                        break
            if grid_arr is None or grid_arr.ndim != 2:
                continue
            h, w = grid_arr.shape
            ox = float(z["origin_x"]) if "origin_x" in z else (float(z["origin"][0]) if "origin" in z else 0.0)
            oy = float(z["origin_y"]) if "origin_y" in z else (float(z["origin"][1]) if "origin" in z else 0.0)
            res = float(z["resolution"]) if "resolution" in z else (float(z["cell_size"]) if "cell_size" in z else 1.0)
            raw_cells = grid_arr.tobytes()
            prop0, stream = _lzma1_pack_prop_and_stream(raw_cells)
            comp_cells = bytes([prop0]) + stream
            header = struct.pack("<4sIIfffII", b"OEFL", w, h, ox, oy, res, len(raw_cells), len(comp_cells))
            stem = npz_path.name.replace(".grid.npz", "")
            out[f"nav/{stem}.efgrid"] = header + comp_cells
    return out


def _encode_sidebar_icon_png(icon_path: Path) -> bytes:
    from PIL import Image

    im = Image.open(icon_path).convert("RGBA")
    if im.size != (64, 64):
        im = im.resize((64, 64), Image.Resampling.LANCZOS)
    b = io.BytesIO()
    im.save(b, format="PNG", optimize=True, compress_level=9)
    return b.getvalue()


def build_pak(entries: dict[str, bytes], out_pak: Path) -> tuple[int, int, int]:
    sorted_items = sorted(entries.items(), key=lambda kv: fnv1a64(kv[0]))
    buf = bytearray(32)

    index_rows = []
    str_table = bytearray()
    zlib_cnt = 0
    lzma_cnt = 0

    for vpath, raw in sorted_items:
        pad = (4 - (len(buf) % 4)) % 4
        if pad:
            buf.extend(b"\x00" * pad)

        is_precompressed = (
            vpath == "templates/solid.oeft"
            or vpath.endswith(".efgrid")
            or (len(raw) == 12 and raw[:4] == b"OFS1")
        )

        stored = raw
        flags = 0
        if not is_precompressed and len(raw) >= 48:
            c_zlib = zlib.compress(raw, level=9)
            if len(c_zlib) + 8 < len(stored):
                stored = c_zlib
                flags = PAK_FLAG_ZLIB
            prop0, stream = _lzma1_pack_prop_and_stream(raw)
            c_lzma = bytes([prop0]) + stream
            if len(c_lzma) + 8 < len(stored):
                stored = c_lzma
                flags = PAK_FLAG_LZMA

        if flags == PAK_FLAG_ZLIB:
            zlib_cnt += 1
        elif flags == PAK_FLAG_LZMA:
            lzma_cnt += 1

        data_off = len(buf)
        buf.extend(stored)
        crc = binascii.crc32(stored) & 0xFFFFFFFF
        pbytes = vpath.encode("utf-8")
        p_off = len(str_table)
        str_table.extend(pbytes)
        index_rows.append((fnv1a64(vpath), data_off, len(stored), len(raw), crc, p_off, len(pbytes), flags))

    str_off = len(buf)
    buf.extend(str_table)
    pad = (8 - (len(buf) % 8)) % 8
    if pad:
        buf.extend(b"\x00" * pad)
    idx_off = len(buf)
    for row in index_rows:
        buf.extend(struct.pack("<QQIIIIHH", *row))

    struct.pack_into("<4sIIQQI", buf, 0, PAK_MAGIC, PAK_VERSION, len(index_rows), idx_off, str_off, 0)
    out_pak.parent.mkdir(parents=True, exist_ok=True)
    out_pak.write_bytes(bytes(buf))
    return len(buf), zlib_cnt, lzma_cnt


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--skin-root", type=Path, default=Path(r"D:\items\project\github_project\ok-end-field-okscript3-skin"))
    ap.add_argument("--upstream-root", type=Path, default=Path(r"D:\items\project\github_project\ok-end-field"))
    ap.add_argument("--okap-root", type=Path, default=Path(r"D:\items\project\github_project\ok-ap-lite"))
    ap.add_argument("--out-pak", type=Path, default=Path(r"D:\items\project\github_project\ok-ef-lite\dist\okef.pak"))
    ap.add_argument("--out-audit", type=Path, default=Path(r"D:\items\project\github_project\ok-ef-lite\build\slim_audit.json"))
    args = ap.parse_args()

    proj_dir = Path(__file__).resolve().parent.parent
    lite_src_dir = proj_dir / "src"
    for base in (proj_dir, proj_dir / "tools"):
        for stray in ("logs", "configs", "cache"):
            sp = base / stray
            if sp.is_dir():
                shutil.rmtree(sp, ignore_errors=True)

    skin_root = args.skin_root.resolve()
    upstream_root = args.upstream_root.resolve()
    okap_root = args.okap_root.resolve()

    manifest, stripped_debug_tasks = introspect_repo(skin_root, upstream_root)
    tpl_entries, tpl_meta, raw_img_bytes, packed_tpl_bytes, pruned_cats = crop_coco_templates(skin_root, lite_src_dir)
    nav_entries = pack_nav_grids(skin_root)

    pak_entries: dict[str, bytes] = {}
    pak_entries["manifest.json"] = json.dumps(manifest, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    pak_entries["templates_meta.json"] = json.dumps(tpl_meta, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    pak_entries.update(tpl_entries)
    pak_entries.update(nav_entries)

    icon_src = skin_root / "icons" / "icon.png"
    if icon_src.is_file():
        pak_entries["icons/icon.png"] = _encode_sidebar_icon_png(icon_src)

    dict_candidates = [
        okap_root / "build" / "ocr" / "ppocrv6_dict.txt",
        skin_root / ".venv" / "Lib" / "site-packages" / "onnxocr" / "models" / "ppocrv5" / "ppocrv5_dict.txt",
    ]
    for dc in dict_candidates:
        if dc.is_file():
            pak_entries["ocr/ppocrv6_dict.txt"] = dc.read_bytes()
            break

    # Strictly C++ pak.find whitelisted direct assets (0 unreferenced SVG/HTML/CSV/JSON files!)
    direct_files = {
        "fonts/Saira.ttf": skin_root / "src" / "gui" / "assets" / "Saira.ttf",
        "vision/arrow.png": skin_root / "assets" / "arrow.png",
        "ocr/ocr_text_fix.json": skin_root / "assets" / "ocr_fix" / "ocr_text_fix.json",
        "data/characters.json": skin_root / "assets" / "data" / "characters.json",
        "data/world_map.json": skin_root / "assets" / "data" / "world_map.json",
        "data/delivery_area.json": skin_root / "assets" / "data" / "delivery_area.json",
        "data/item_map_summary.json": skin_root / "assets" / "items" / "map" / "summary.json",
        "data/damage_baseline.json": skin_root / "assets" / "data" / "damage_baseline.json",
    }
    for vpath, fpath in direct_files.items():
        if fpath.is_file():
            if fpath.suffix.lower() == ".json":
                try:
                    jobj = json.loads(fpath.read_text(encoding="utf-8"))
                    pak_entries[vpath] = json.dumps(jobj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
                    continue
                except Exception:
                    pass
            pak_entries[vpath] = fpath.read_bytes()

    cskills_dir = skin_root / "assets" / "data" / "character_skills"
    if cskills_dir.is_dir():
        skills_summary = {}
        for sf in sorted(cskills_dir.glob("*.json")):
            try:
                sdata = json.loads(sf.read_text(encoding="utf-8"))
                skills_summary[sf.stem] = {
                    "battle_skill_cost": sdata.get("battle_skill_cost", 1.0),
                    "combo_cooldown": sdata.get("combo_cooldown", 12.0),
                }
            except Exception:
                pass
        pak_entries["data/character_skills_summary.json"] = json.dumps(
            skills_summary, ensure_ascii=False, separators=(",", ":")
        ).encode("utf-8")

    pak_size, zlib_cnt, lzma_cnt = build_pak(pak_entries, args.out_pak.resolve())

    for base in (proj_dir, proj_dir / "tools"):
        for stray in ("logs", "configs", "cache"):
            sp = base / stray
            if sp.is_dir():
                shutil.rmtree(sp, ignore_errors=True)

    onetime_cnt = sum(1 for t in manifest["tasks"] if not t["is_trigger"])
    trigger_cnt = sum(1 for t in manifest["tasks"] if t["is_trigger"])
    total_cfg_fields = sum(len(t.get("default_config") or {}) for t in manifest["tasks"])
    audit = {
        "pak_size_bytes": pak_size,
        "pak_zlib_compressed_entries": zlib_cnt,
        "pak_lzma_compressed_entries": lzma_cnt,
        "solid_oeft_bytes": len(pak_entries["templates/solid.oeft"]),
        "manifest_json_raw_bytes": len(pak_entries["manifest.json"]),
        "templates_meta_json_raw_bytes": len(pak_entries["templates_meta.json"]),
        "pak_entry_count": len(pak_entries),
        "onetime_tasks_count": onetime_cnt,
        "trigger_tasks_count": trigger_cnt,
        "total_user_tasks_count": len(manifest["tasks"]),
        "stripped_debug_tasks_count": len(stripped_debug_tasks),
        "stripped_debug_tasks": stripped_debug_tasks,
        "total_task_config_fields": total_cfg_fields,
        "global_configs_count": len(manifest["global_configs"]),
        "kept_templates_count": len(tpl_meta),
        "pruned_templates_count": len(pruned_cats),
        "pruned_template_categories": pruned_cats,
        "raw_screenshots_bytes": raw_img_bytes,
        "cropped_templates_bytes": packed_tpl_bytes,
        "template_pruning_ratio_pct": round((1.0 - packed_tpl_bytes / max(1, raw_img_bytes)) * 100.0, 2),
        "nav_entries_count": len(nav_entries),
    }
    args.out_audit.parent.mkdir(parents=True, exist_ok=True)
    args.out_audit.write_text(json.dumps(audit, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(audit, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
